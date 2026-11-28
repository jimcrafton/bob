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

}

extern "C" {

BobClass bobTaskClass = {nullptr, nullptr, 0, destroyTask, nullptr, 0, 0, nullptr};

// `function`/`environment` are the block value (borrowed: the task retains the
// environment). `resultType` describes the block's result (null for none).
void* bobTaskStart(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType)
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
    // The thread's own reference, released when the block has run.
    bobRetain(task);
    atomic::fetchAdd(&tasksRunning, 1);
    if (!platformThreadStart(taskMain, task)) {
        // No threads (freestanding): run it now, so wait finds it done.
        taskMain(task);
    }
    return task;
}

// True when the task is done; `timeoutNanoseconds` < 0 waits for ever.
bool bobTaskWait(void* object, int64_t timeoutNanoseconds)
{
    auto* task = static_cast<BobTask*>(object);
    if (task->done != 0) {
        return true;
    }
    platformEventWait(task->event, timeoutNanoseconds);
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
