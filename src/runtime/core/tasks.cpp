// Tasks (design §10.4): `{ … } start` runs a block on another thread and
// answers a Task; `wait` blocks until it's done (or a timeout passes). The
// compiler makes a `run` thunk per start site that calls the block and stores
// its result in the task; the runtime owns threads, events and lifetimes.

#include "abi.h"
#include "atomics.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <cstddef>

namespace atomic = bob::runtime::atomic;

static_assert(offsetof(BobTask, function) == bob::abi::taskFunctionOffset);
static_assert(offsetof(BobTask, environment) == bob::abi::taskEnvironmentOffset);
static_assert(offsetof(BobTask, result) == bob::abi::taskResultOffset);

namespace bob::runtime {

volatile bool multithreaded = false;

void SpinLock::lock()
{
    if (!multithreaded) {
        return;
    }
    while (atomic::exchange(&word_, 1) != 0) {
        while (word_ != 0) {
            atomic::spinPause();
        }
    }
    held_ = true;
}

void SpinLock::unlock()
{
    if (held_) {
        held_ = false;
        atomic::exchange(&word_, 0);
    }
}

}

using namespace bob::runtime;

namespace {

void destroyTask(void* object)
{
    auto* task = static_cast<BobTask*>(object);
    if (task->done != 0 && task->resultType != nullptr && task->resultType->release != nullptr) {
        task->resultType->release(task->result);
    }
    bobRelease(task->environment);
    platformEventClose(task->event);
}

// Tasks started and not yet past their last release, and those of them already
// done but still letting go: the exit path waits for the second and skips the
// leak report while the first is nonzero (their objects are still in use).
volatile uint32_t tasksRunning = 0;
volatile uint32_t tasksFinishing = 0;

// On the task's own thread: run the block, publish the result, let go.
void taskMain(void* argument)
{
    auto* task = static_cast<BobTask*>(argument);
    task->run(task);
    atomic::fetchAdd(&tasksFinishing, 1);
    atomic::exchange(&task->done, 1);
    platformEventSet(task->event);
    bobRelease(task);
    atomic::fetchAdd(&tasksRunning, static_cast<uint32_t>(-1));
    atomic::fetchAdd(&tasksFinishing, static_cast<uint32_t>(-1));
}

// The default pool (design §10.4): one worker per processor, started on first use,
// sleeping on a semaphore that counts queued tasks. A worker that blocks in
// `wait` is replaced while it waits, so the runnable workers stay at `target`
// and a task waiting for another queued task can't starve the pool; surplus
// workers leave after their next task.
SpinLock poolLock;
volatile bool poolReady = false;
bool poolFailed = false;
int64_t poolSemaphore = 0;
uint32_t poolTarget = 0;
uint32_t poolWorkers = 0;
uint32_t poolBlocked = 0;
void** poolQueue = nullptr;
uint32_t poolHead = 0;
uint32_t poolCount = 0;
uint32_t poolCapacity = 0;
const char workerMark = 0;

void* popTask()
{
    void* task = poolQueue[poolHead];
    poolHead = (poolHead + 1) % poolCapacity;
    --poolCount;
    return task;
}

void pushTask(void* task)
{
    if (poolCount == poolCapacity) {
        uint32_t capacity = poolCapacity == 0 ? 64 : poolCapacity * 2;
        auto* grown = static_cast<void**>(platformAllocate(uint64_t(capacity) * sizeof(void*)));
        for (uint32_t i = 0; i < poolCount; ++i) {
            grown[i] = poolQueue[(poolHead + i) % poolCapacity];
        }
        if (poolQueue != nullptr) {
            platformFree(poolQueue);
        }
        poolQueue = grown;
        poolHead = 0;
        poolCapacity = capacity;
    }
    poolQueue[(poolHead + poolCount) % poolCapacity] = task;
    ++poolCount;
}

void poolWorker(void*)
{
    platformSetThreadValue(const_cast<char*>(&workerMark));
    for (;;) {
        platformSemaphoreWait(poolSemaphore);
        poolLock.lock();
        void* task = popTask();
        poolLock.unlock();
        taskMain(task);
        poolLock.lock();
        bool surplus = poolWorkers - poolBlocked > poolTarget;
        if (surplus) {
            --poolWorkers;
        }
        poolLock.unlock();
        if (surplus) {
            return;
        }
    }
}

// Called with poolLock held.
void addWorker()
{
    if (platformThreadStart(poolWorker, nullptr)) {
        ++poolWorkers;
    }
}

bool ensurePool()
{
    if (poolReady) {
        return true;
    }
    multithreaded = true;
    LockScope scope(poolLock);
    if (!poolReady && !poolFailed) {
        platformSetThreadValue(nullptr);
        poolSemaphore = platformSemaphoreCreate();
        poolTarget = platformProcessorCount();
        for (uint32_t i = 0; i < poolTarget; ++i) {
            addWorker();
        }
        poolFailed = poolWorkers == 0;
        poolReady = !poolFailed;
    }
    return poolReady;
}

bool onPoolWorker()
{
    return platformThreadValue() == &workerMark;
}

BobTask* newTask(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType)
{
    uint64_t room = resultSize < 8 ? 8 : resultSize;
    auto* task = static_cast<BobTask*>(bobAllocBuffer(&bobTaskClass, bob::abi::taskResultOffset + room));
    task->resultSize = static_cast<uint32_t>(resultSize);
    task->run = run;
    task->function = function;
    task->environment = environment;
    task->resultType = resultType;
    bobRetain(environment);
    task->event = platformEventCreate();
    multithreaded = true;
    // The runner's own reference, released when the block has run.
    bobRetain(task);
    atomic::fetchAdd(&tasksRunning, 1);
    return task;
}

}

extern "C" {

BobClass bobTaskClass = {nullptr, nullptr, 0, destroyTask, nullptr, 0, 0, nullptr};

// `function`/`environment` are the block value (borrowed: the task retains the
// environment). `resultType` describes the block's result (null for none).
// Queued on the default pool.
void* bobTaskStart(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType)
{
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    if (!ensurePool()) {
        // No threads (freestanding): run it now, so wait finds it done.
        taskMain(task);
        return task;
    }
    poolLock.lock();
    pushTask(task);
    poolLock.unlock();
    platformSemaphoreRelease(poolSemaphore);
    return task;
}

// `startOnNewThread`: a thread of its own, for long or blocking work.
void* bobTaskStartThread(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType)
{
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    if (!platformThreadStart(taskMain, task)) {
        taskMain(task);
    }
    return task;
}

// True when the task is done; `timeoutNanoseconds` < 0 waits for ever. A pool
// worker that blocks is replaced for as long as it waits.
bool bobTaskWait(void* object, int64_t timeoutNanoseconds)
{
    auto* task = static_cast<BobTask*>(object);
    if (task->done != 0) {
        return true;
    }
    bool compensate = timeoutNanoseconds != 0 && onPoolWorker();
    if (compensate) {
        LockScope scope(poolLock);
        ++poolBlocked;
        if (poolWorkers - poolBlocked < poolTarget) {
            addWorker();
        }
    }
    platformEventWait(task->event, timeoutNanoseconds);
    if (compensate) {
        LockScope scope(poolLock);
        --poolBlocked;
    }
    return task->done != 0;
}

bool bobTaskIsDone(void* object)
{
    return static_cast<BobTask*>(object)->done != 0;
}

// Used only by the code that runs the `Tasks run:` block, so it needs no lock.
struct BobTaskGroup {
    void** tasks;
    uint32_t count;
    uint32_t capacity;
};

void* bobTaskGroupCreate()
{
    auto* group = static_cast<BobTaskGroup*>(platformAllocate(sizeof(BobTaskGroup)));
    group->tasks = nullptr;
    group->count = 0;
    group->capacity = 0;
    return group;
}

void bobTaskGroupAdd(void* object, void* task)
{
    auto* group = static_cast<BobTaskGroup*>(object);
    if (group->count == group->capacity) {
        uint32_t capacity = group->capacity == 0 ? 8 : group->capacity * 2;
        uint64_t size = uint64_t(capacity) * sizeof(void*);
        void* grown = group->tasks == nullptr ? platformAllocate(size) : platformReallocate(group->tasks, size);
        group->tasks = static_cast<void**>(grown);
        group->capacity = capacity;
    }
    bobRetain(task);
    group->tasks[group->count++] = task;
}

void bobTaskGroupWait(void* object)
{
    auto* group = static_cast<BobTaskGroup*>(object);
    for (uint32_t i = 0; i < group->count; ++i) {
        bobTaskWait(group->tasks[i], -1);
        bobRelease(group->tasks[i]);
    }
    if (group->tasks != nullptr) {
        platformFree(group->tasks);
    }
    platformFree(group);
}

// At exit: let finished tasks complete their last release; true when no task
// is still running (only then does the leak report mean anything).
bool bobTasksQuiesce()
{
    while (tasksFinishing != 0) {
        atomic::spinPause();
    }
    return tasksRunning == 0;
}

}
