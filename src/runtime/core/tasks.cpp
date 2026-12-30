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
    // Hosted, C may call in on a thread of its own while a lock is held.
    if (!platformHasThreads && !atomic::load(&multithreaded)) {
        return;
    }
    while (atomic::exchange(&word_, 1) != 0) {
        while (atomic::peek(&word_) != 0) {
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

// One thread or queued task waiting for a @[shareable] object's turn. A thread's
// lives on its stack; a task's is allocated.
struct BobTurnWaiter {
    BobTurnWaiter* next;
    BobTask* task;
    int64_t event;
    uint64_t thread;
    const char* what;
};

namespace {

void destroyTask(void* object)
{
    auto* task = static_cast<BobTask*>(object);
    if (atomic::load(&task->done) != 0 && task->resultType != nullptr && task->resultType->release != nullptr) {
        task->resultType->release(task->result);
    }
    bobRelease(task->environment);
    platformEventClose(task->event);
    platformThreadHandleClose(task->threadHandle);
}

// Tasks started and not yet past their last release, and those of them already
// done but still letting go: the exit path waits for the second and skips the
// leak report while the first is nonzero (their objects are still in use).
volatile uint32_t tasksRunning = 0;
volatile uint32_t tasksFinishing = 0;

void writeError(const char* text);
void turnClaim(BobTurn* turn, const char* what);
void turnLeave(BobTurn* turn);

// On the task's own thread: run the block, publish the result, let go. A task
// queued on a @[shareable] object was handed its turn; it runs inside it.
void taskMain(void* argument, int32_t apartment = bob::abi::threadOptionUnset)
{
    auto* task = static_cast<BobTask*>(argument);
    const bool inApartment = apartment != bob::abi::threadOptionUnset;
    if (inApartment && !platformApartmentOpen(apartment)) {
        writeError("bob: COM couldn't be set up on a new thread for its 'ThreadOptions apartment:'\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::threadNotStarted));
    }
    if (task->turn != nullptr) {
        turnClaim(task->turn, task->what);
        task->run(task);
        turnLeave(task->turn);
    }
    else {
        task->run(task);
    }
    // Let go of what the block captured before reporting done, so a `wait` that returns
    // finds them released (docs/semantics.md "Scope exit").
    void* environment = task->environment;
    task->environment = nullptr;
    bobRelease(environment);
    ThreadState* state = currentThreadState();
    // One sent to an executor doesn't end the thread that runs it.
    const bool endsThread = state->ownThread && task->executor == nullptr;
    if (endsThread) {
        releaseThreadLocals(state);
    }
    atomic::fetchAdd(&tasksFinishing, 1);
    atomic::exchange(&task->done, 1);
    platformEventSet(task->event);
    bobRelease(task);
    if (endsThread) {
        releaseThreadLocals(state);   // a result's `destroy` may have made some again
    }
    // Last: what the block captured and a result nobody kept may be COM objects.
    if (inApartment) {
        platformApartmentClose();
    }
    atomic::fetchAdd(&tasksRunning, static_cast<uint32_t>(-1));
    atomic::fetchAdd(&tasksFinishing, static_cast<uint32_t>(-1));
}

// A pool of workers sleeping on a semaphore that counts queued tasks (design §10.4
// decision 9), first in, first out.
// - The default pool has one worker per processor, started on first use. One of
//   its workers that blocks in `wait` is replaced while it waits, so a task waiting
//   for another queued task can't starve it; surplus workers leave after their
//   next task.
// - A `TaskPool threads: n` keeps exactly n, since capping them is its point. Its
//   memory is shared by the TaskPool object and each worker (`references`); once
//   the object is gone, each worker is woken once more and leaves when it finds the
//   queue empty, after every task queued before.
// A worker's thread value is its pool.
struct Pool {
    SpinLock lock;
    int64_t semaphore;
    uint32_t target;
    uint32_t workers;
    uint32_t blocked;
    bool replacesBlocked;
    bool closed;
    volatile uint32_t references;
    void** queue;
    uint32_t head;
    uint32_t count;
    uint32_t capacity;
};

Pool defaultPool;
volatile bool defaultReady = false;
bool defaultFailed = false;

// Before the program's first task or pool, or a thread that C started (attachThread), whichever is first.
void beginThreads()
{
    if (!atomic::load(&multithreaded)) {
        if (platformThreadValue() == nullptr) {
            platformSetThreadValue(&mainThreadState);
        }
        atomic::store(&multithreaded, true);
    }
}

Pool* currentPool()
{
    return static_cast<Pool*>(currentThreadState()->pool);
}

// Running threads' states, and what ended threads left in the leak counts.
SpinLock registryLock;
ThreadState* registry = &mainThreadState;
int64_t endedObjects = 0;
int64_t endedBytes = 0;
// `main` has returned: a worker woken without a task lets go of its @[threadLocal] values.
volatile bool programEnding = false;

void* popTask(Pool* pool)
{
    void* task = pool->queue[pool->head];
    pool->head = (pool->head + 1) % pool->capacity;
    --pool->count;
    return task;
}

void pushTask(Pool* pool, void* task)
{
    if (pool->count == pool->capacity) {
        uint32_t capacity = pool->capacity == 0 ? 64 : pool->capacity * 2;
        auto* grown = static_cast<void**>(platformAllocate(uint64_t(capacity) * sizeof(void*)));
        for (uint32_t i = 0; i < pool->count; ++i) {
            grown[i] = pool->queue[(pool->head + i) % pool->capacity];
        }
        if (pool->queue != nullptr) {
            platformFree(pool->queue);
        }
        pool->queue = grown;
        pool->head = 0;
        pool->capacity = capacity;
    }
    pool->queue[(pool->head + pool->count) % pool->capacity] = task;
    ++pool->count;
}

void releasePool(Pool* pool)
{
    if (atomic::fetchAdd(&pool->references, static_cast<uint32_t>(-1)) == 1) {
        platformSemaphoreClose(pool->semaphore);
        if (pool->queue != nullptr) {
            platformFree(pool->queue);
        }
        platformFree(pool);
    }
}

// A task on a thread of its own.
void runTaskThread(void* argument, int32_t apartment)
{
    ThreadState state{};
    state.ownThread = true;
    beginThreadState(&state);
    taskMain(argument, apartment);
    endThreadState(&state);
}

void taskThread(void* argument)
{
    runTaskThread(argument, bob::abi::threadOptionUnset);
}

void staTaskThread(void* argument)
{
    runTaskThread(argument, static_cast<int32_t>(bob::abi::ComApartment::sta));
}

void mtaTaskThread(void* argument)
{
    runTaskThread(argument, static_cast<int32_t>(bob::abi::ComApartment::mta));
}

void workerLoop(Pool* pool);

void poolWorker(void* argument)
{
    ThreadState state{};
    state.pool = argument;
    beginThreadState(&state);
    workerLoop(static_cast<Pool*>(argument));
    releaseThreadLocals(&state);
    endThreadState(&state);
}

void workerLoop(Pool* pool)
{
    for (;;) {
        platformSemaphoreWait(pool->semaphore);
        pool->lock.lock();
        void* task = pool->count != 0 ? popTask(pool) : nullptr;
        const bool closed = pool->closed;
        pool->lock.unlock();
        if (task == nullptr && !closed) {
            if (atomic::load(&programEnding)) {
                releaseThreadLocals(currentThreadState());
            }
            continue;
        }
        if (task == nullptr) {
            {
                LockScope scope(registryLock);
                currentThreadState()->pool = nullptr;
            }
            releasePool(pool);
            return;
        }
        taskMain(task);
        if (pool->replacesBlocked) {
            pool->lock.lock();
            bool surplus = pool->workers - pool->blocked > pool->target;
            if (surplus) {
                --pool->workers;
            }
            pool->lock.unlock();
            if (surplus) {
                return;
            }
        }
    }
}

// Called with the pool's lock held.
void addWorker(Pool* pool)
{
    if (!pool->replacesBlocked) {
        atomic::fetchAdd(&pool->references, 1);
    }
    if (platformThreadStart(poolWorker, pool, nullptr, nullptr) == ThreadStart::started) {
        ++pool->workers;
    }
    else if (!pool->replacesBlocked) {
        atomic::fetchAdd(&pool->references, static_cast<uint32_t>(-1));
    }
}

bool ensureDefaultPool()
{
    if (atomic::load(&defaultReady)) {
        return true;
    }
    beginThreads();
    LockScope scope(defaultPool.lock);
    if (!defaultReady && !defaultFailed) {
        defaultPool.replacesBlocked = true;
        defaultPool.semaphore = platformSemaphoreCreate();
        defaultPool.target = platformProcessorCount();
        for (uint32_t i = 0; i < defaultPool.target; ++i) {
            addWorker(&defaultPool);
        }
        defaultFailed = defaultPool.workers == 0;
        atomic::store(&defaultReady, !defaultFailed);
    }
    return atomic::load(&defaultReady);
}

void enqueue(Pool* pool, BobTask* task)
{
    pool->lock.lock();
    pushTask(pool, task);
    pool->lock.unlock();
    platformSemaphoreRelease(pool->semaphore);
}

// Around a wait: a default-pool worker that blocks is replaced for as long as it waits.
class Blocked {
public:
    explicit Blocked(bool waits) : pool_(waits ? currentPool() : nullptr)
    {
        if (pool_ != nullptr && !pool_->replacesBlocked) {
            pool_ = nullptr;
        }
        if (pool_ != nullptr) {
            LockScope scope(pool_->lock);
            ++pool_->blocked;
            if (pool_->workers - pool_->blocked < pool_->target) {
                addWorker(pool_);
            }
        }
    }
    ~Blocked()
    {
        if (pool_ != nullptr) {
            LockScope scope(pool_->lock);
            --pool_->blocked;
        }
    }
    Blocked(const Blocked&) = delete;
    Blocked& operator=(const Blocked&) = delete;

private:
    Pool* pool_;
};

bool waitBlocking(int64_t event, int64_t timeoutNanoseconds)
{
    const Blocked blocked(timeoutNanoseconds != 0);
    return platformEventWait(event, timeoutNanoseconds);
}

}

namespace bob::runtime {

bool waitForEvent(int64_t event, int64_t timeoutNanoseconds)
{
    return waitBlocking(event, timeoutNanoseconds);
}

void waitForSemaphore(int64_t semaphore)
{
    const Blocked blocked(true);
    platformSemaphoreWait(semaphore);
}

ThreadState mainThreadState;

namespace {

volatile uint32_t attachedThreads = 0;

// On the thread itself, as it ends. False when that isn't so: a fiber was deleted from elsewhere, and the
// thread may go on.
bool detachThread(void* room)
{
    if (platformThreadValue() != room) {
        return false;
    }
    auto* state = static_cast<ThreadState*>(room);
    releaseThreadLocals(state);
    endThreadState(state);
    platformSetThreadValue(nullptr);
    atomic::fetchAdd(&attachedThreads, static_cast<uint32_t>(-1));
    return true;
}

// A thread bob didn't start gets a state of its own (docs/semantics.md "Threads that C started").
ThreadState* attachThread()
{
    auto* state = static_cast<ThreadState*>(platformThreadRoom(sizeof(ThreadState), detachThread));
    if (state == nullptr) {
        writeError("bob: the system had no room to register a thread that C started\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
    }
    if (!atomic::load(&multithreaded)) {
        atomic::store(&multithreaded, true);
        settleMethodCaches();
    }
    state->attached = true;
    atomic::fetchAdd(&attachedThreads, 1);
    beginThreadState(state);
    return state;
}

}

uint32_t runningTasks()
{
    return atomic::load(&tasksRunning);
}

BobTask* newTask(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType)
{
    beginThreads();
    uint64_t room = resultSize < 8 ? 8 : resultSize;
    auto* task = static_cast<BobTask*>(bobAllocBuffer(&bobTaskClass, bob::abi::taskResultOffset + room));
    task->resultSize = static_cast<uint32_t>(resultSize);
    task->run = run;
    task->function = function;
    task->environment = environment;
    task->resultType = resultType;
    task->turn = nullptr;
    task->what = nullptr;
    task->pool = nullptr;
    task->threadHandle = 0;
    task->executor = nullptr;
    task->nextQueued = nullptr;
    bobRetain(environment);
    task->event = platformEventCreate();
    atomic::store(&multithreaded, true);
    // The runner's own reference, released when the block has run.
    bobRetain(task);
    atomic::fetchAdd(&tasksRunning, 1);
    return task;
}

void runQueuedTask(BobTask* task)
{
    taskMain(task);
}

ThreadState* lookupThreadState()
{
    auto* state = static_cast<ThreadState*>(platformThreadValue());
    if (state != nullptr) {
        return state;
    }
    return platformHasThreads ? attachThread() : &mainThreadState;
}

void beginThreadState(ThreadState* state)
{
    platformSetThreadValue(state);
    LockScope scope(registryLock);
    state->next = registry;
    registry = state;
}

void endThreadState(ThreadState* state)
{
    platformReleaseThreadHeap(state->heap);
    state->heap = nullptr;
    LockScope scope(registryLock);
    endedObjects += state->liveObjects;
    endedBytes += state->liveBytes;
    for (ThreadState** link = &registry; *link != nullptr; link = &(*link)->next) {
        if (*link == state) {
            *link = state->next;
            break;
        }
    }
}

void sumLiveCounts(int64_t& objects, int64_t& bytes)
{
    LockScope scope(registryLock);
    objects = endedObjects;
    bytes = endedBytes;
    for (const ThreadState* state = registry; state != nullptr; state = state->next) {
        objects += state->liveObjects;
        bytes += state->liveBytes;
    }
}

BobTrace* currentTrace()
{
    return &currentThreadState()->trace;
}

}

namespace {

// On the default pool.
void dispatch(BobTask* task)
{
    if (!ensureDefaultPool()) {
        taskMain(task);
        return;
    }
    enqueue(&defaultPool, task);
}

void wakeHolders()
{
    LockScope scope(registryLock);
    for (const ThreadState* state = registry; state != nullptr; state = state->next) {
        if (atomic::load(&state->newestLocal) == nullptr || state->pool == nullptr) {
            continue;
        }
        // Any idle worker may take a wake-up, so there's one for each.
        auto* pool = static_cast<Pool*>(state->pool);
        pool->lock.lock();
        const uint32_t workers = pool->workers;
        pool->lock.unlock();
        for (uint32_t i = 0; i < workers; ++i) {
            platformSemaphoreRelease(pool->semaphore);
        }
    }
}

struct BobTaskPool {
    BobObjectHeader header;
    // Null when the platform has no threads: its tasks then run in place.
    Pool* pool;
};

void destroyTaskPool(void* object)
{
    Pool* pool = static_cast<BobTaskPool*>(object)->pool;
    if (pool == nullptr) {
        return;
    }
    pool->lock.lock();
    uint32_t workers = pool->workers;
    pool->closed = true;
    pool->lock.unlock();
    for (uint32_t i = 0; i < workers; ++i) {
        platformSemaphoreRelease(pool->semaphore);
    }
    releasePool(pool);
}

// ---------------------------------------------------------------------------
// @[shareable] objects (design §10.4 decision 6). A plain send enters the turn on
// the caller's thread; an @[async] send queues a task. Both wait in one FIFO
// list, and leaving hands the turn straight to the first waiter.

// The owner of a turn handed to a queued task that hasn't started yet.
const uint64_t pendingOwner = ~uint64_t(0);

void writeError(const char* text)
{
    uint64_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(text), length);
}

void lockGuard(BobTurn* turn)
{
    while (atomic::exchange(&turn->guard, 1) != 0) {
        while (atomic::peek(&turn->guard) != 0) {
            atomic::spinPause();
        }
    }
}

void unlockGuard(BobTurn* turn)
{
    atomic::exchange(&turn->guard, 0);
}

void append(BobTurn* turn, BobTurnWaiter* waiter)
{
    waiter->next = nullptr;
    if (turn->tail == nullptr) {
        turn->head = waiter;
    }
    else {
        turn->tail->next = waiter;
    }
    turn->tail = waiter;
}

void turnClaim(BobTurn* turn, const char* what)
{
    lockGuard(turn);
    atomic::store(&turn->owner, platformCurrentThread());
    turn->running = what;
    unlockGuard(turn);
}

void turnLeave(BobTurn* turn)
{
    lockGuard(turn);
    BobTurnWaiter* next = turn->head;
    if (next == nullptr) {
        atomic::store(&turn->owner, 0);
        turn->running = nullptr;
        unlockGuard(turn);
        return;
    }
    turn->head = next->next;
    if (turn->head == nullptr) {
        turn->tail = nullptr;
    }
    turn->running = next->what;
    if (next->task == nullptr) {
        atomic::store(&turn->owner, next->thread);
        unlockGuard(turn);
        platformEventSet(next->event);
        return;
    }
    atomic::store(&turn->owner, pendingOwner);
    unlockGuard(turn);
    BobTask* task = next->task;
    platformFree(next);
    dispatch(task);
}

}

extern "C" {

static void startTaskThread(BobTask* task, void (*entry)(void*), const ThreadOptions* options)
{
    switch (platformThreadStart(entry, task, options, &task->threadHandle)) {
    case ThreadStart::started:
        return;
    case ThreadStart::none:
        taskMain(task);
        return;
    case ThreadStart::badProcessor:
        writeError("bob: 'ThreadOptions processors:' has a processor this program can't use\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::valueOutOfRange));
    case ThreadStart::failed:
        writeError("bob: the system couldn't create a thread for 'startOnNewThread'\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::threadNotStarted));
    }
}

BobClass bobTaskClass = {nullptr, nullptr, 0, destroyTask, nullptr, 0, 0, nullptr};
BobClass bobTaskPoolClass = {nullptr, nullptr, 0, destroyTaskPool, nullptr, 0, 0, nullptr};

// `function`/`environment` are the block value (borrowed: the task retains the
// environment). `resultType` describes the block's result (null for none).
// Queued on the default pool; with no threads (freestanding) it runs now, so
// wait finds it done.
void* bobTaskStart(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType)
{
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    dispatch(task);
    return task;
}

void* bobTaskPoolCreate(int64_t threads)
{
    if (threads < 1 || threads > 0xFFFF) {
        writeError("bob: 'TaskPool threads:' takes 1 to 65535 threads\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::valueOutOfRange));
    }
    auto* object = static_cast<BobTaskPool*>(bobAllocBuffer(&bobTaskPoolClass, sizeof(BobTaskPool)));
    beginThreads();
    auto* pool = static_cast<Pool*>(platformAllocate(sizeof(Pool)));
    pool->semaphore = platformSemaphoreCreate();
    pool->target = static_cast<uint32_t>(threads);
    pool->references = 1;
    {
        LockScope scope(pool->lock);
        for (uint32_t i = 0; i < pool->target; ++i) {
            addWorker(pool);
        }
    }
    if (pool->workers == 0) {
        releasePool(pool);
        pool = nullptr;
    }
    object->pool = pool;
    return object;
}

// `pool start: { … }`; a null `taskPool` is the default pool.
void* bobTaskStartIn(void* taskPool, void (*run)(void* task), void* function, void* environment, uint64_t resultSize,
                     const BobElementType* resultType)
{
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    if (taskPool == nullptr) {
        dispatch(task);
        return task;
    }
    Pool* pool = static_cast<BobTaskPool*>(taskPool)->pool;
    if (pool == nullptr) {
        taskMain(task);
        return task;
    }
    task->pool = pool;
    enqueue(pool, task);
    return task;
}

// `startOnNewThread`: a thread of its own, for long or blocking work.
void* bobTaskStartThread(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType)
{
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    startTaskThread(task, taskThread, nullptr);
    return task;
}

void* bobTaskStartThreadWith(void (*run)(void* task), void* function, void* environment, uint64_t resultSize, const BobElementType* resultType,
                             const BobStr* name, int64_t stackSize, int32_t priority, const int64_t* processors, uint64_t processorCount,
                             int32_t apartment)
{
    if (stackSize < 0) {
        writeError("bob: 'ThreadOptions stackSize:' takes a number of bytes, or 0 for the default\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::valueOutOfRange));
    }
    ThreadOptions options{stringBytes(name), stringCount(name), static_cast<uint64_t>(stackSize), priority, 0};
    for (uint64_t i = 0; i < processorCount; ++i) {
        if (processors[i] < 0 || processors[i] > 63) {
            writeError("bob: 'ThreadOptions processors:' takes numbers from 0 to 63\n");
            bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::valueOutOfRange));
        }
        options.processors |= uint64_t(1) << processors[i];
    }
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    const bool sta = apartment == static_cast<int32_t>(bob::abi::ComApartment::sta);
    startTaskThread(task, apartment == bob::abi::threadOptionUnset ? taskThread : sta ? staTaskThread : mtaTaskThread, &options);
    return task;
}

// True when the task is done; `timeoutNanoseconds` < 0 waits for ever. A pool
// worker that blocks is replaced for as long as it waits.
bool bobTaskWait(void* object, int64_t timeoutNanoseconds)
{
    auto* task = static_cast<BobTask*>(object);
    if (atomic::load(&task->done) != 0) {
        return true;
    }
    // Queued behind the message that's waiting: it can never start.
    if (task->turn != nullptr && atomic::load(&task->turn->owner) == platformCurrentThread() && timeoutNanoseconds != 0) {
        writeError("bob: '");
        writeError(task->turn->running != nullptr ? task->turn->running : "?");
        writeError("' is waiting for '");
        writeError(task->what);
        writeError("', which is queued behind it on the same object; answer the Task instead of waiting\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::waitOnOwnQueue));
    }
    // Queued on the executor that this thread runs: it can't start until this returns.
    if (task->executor != nullptr && timeoutNanoseconds != 0 && executorRunsHere(task->executor)) {
        writeError("bob: the thread that runs '");
        writeError(task->executor->name);
        writeError("' is waiting for '");
        writeError(task->what);
        writeError("', which is queued for that same thread; answer the Task instead of waiting, or send a plain (not @[async]) message\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::waitOnOwnQueue));
    }
    // The only worker of its pool, waiting for a task only that worker could run.
    if (task->pool != nullptr && timeoutNanoseconds < 0 && task->pool == currentPool() && static_cast<Pool*>(task->pool)->target == 1) {
        writeError("bob: a task on a 'TaskPool threads: 1' is waiting for a task queued behind it on the same pool, which can't start until "
                   "the first one finishes; start it on another pool, or answer the Task instead of waiting\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::waitOnOwnPool));
    }
    waitBlocking(task->event, timeoutNanoseconds);
    return atomic::load(&task->done) != 0;
}

// A plain send from outside a @[shareable] object: wait for the turn (first come,
// first served), then run on this thread. `what` names the message ("Cache at:").
void bobTurnEnter(void* object, const char* what)
{
    auto* turn = static_cast<BobTurn*>(object);
    uint64_t me = platformCurrentThread();
    lockGuard(turn);
    if (turn->owner == me && turn->contractDepth != 0) {
        ++turn->nested;
        unlockGuard(turn);
        return;
    }
    if (turn->owner == me) {
        const char* running = turn->running;
        unlockGuard(turn);
        writeError("bob: '");
        writeError(what);
        writeError("' was sent back into the object on the thread that's running its '");
        writeError(running != nullptr ? running : "?");
        writeError("'; make the callback @[async] so it runs after that message\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::shareableReentry));
    }
    if (turn->owner == 0 && turn->head == nullptr) {
        atomic::store(&turn->owner, me);
        turn->running = what;
        unlockGuard(turn);
        return;
    }
    BobTurnWaiter waiter{nullptr, nullptr, platformEventCreate(), me, what};
    append(turn, &waiter);
    unlockGuard(turn);
    waitBlocking(waiter.event, -1);
    platformEventClose(waiter.event);
}

void bobTurnLeave(void* object)
{
    auto* turn = static_cast<BobTurn*>(object);
    if (turn->nested != 0 && turn->owner == platformCurrentThread()) {
        lockGuard(turn);
        --turn->nested;
        unlockGuard(turn);
        return;
    }
    turnLeave(turn);
}

// Around a protocol's contract checked inside a @[shareable] object's message: `delta`
// is 1 before it and -1 after. Only the thread that owns the turn changes it.
void bobTurnContract(void* object, int32_t delta)
{
    auto* turn = static_cast<BobTurn*>(object);
    turn->contractDepth = static_cast<uint16_t>(turn->contractDepth + delta);
}

// An @[async] send to a @[shareable] object: a task that runs in the object's
// turn, after everything sent to the object before it.
void* bobTaskStartOn(void* object, const char* what, void (*run)(void* task), void* function, void* environment, uint64_t resultSize,
                     const BobElementType* resultType)
{
    auto* turn = static_cast<BobTurn*>(object);
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    task->turn = turn;
    task->what = what;
    lockGuard(turn);
    if (turn->owner == 0 && turn->head == nullptr) {
        atomic::store(&turn->owner, pendingOwner);
        turn->running = what;
        unlockGuard(turn);
        dispatch(task);
        return task;
    }
    auto* waiter = static_cast<BobTurnWaiter*>(platformAllocate(sizeof(BobTurnWaiter)));
    *waiter = BobTurnWaiter{nullptr, task, 0, 0, what};
    append(turn, waiter);
    unlockGuard(turn);
    return task;
}

// The generated `copy` of a @[shareable] class with a field that isn't shareable,
// reached through a base class the compiler allowed it on.
[[noreturn]] void bobShareableCopyTrap(const char* className, const char* fieldName)
{
    writeError("bob: @[shareable] '");
    writeError(className);
    writeError("' can't be copied: its field '");
    writeError(fieldName);
    writeError("' isn't shareable, and a copy would share it with the original\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::shareableCopy));
}

// The generated `copy` of a class with a `destroy`, reached through a base class without one.
[[noreturn]] void bobDestroyCopyTrap(const char* className, const char* destroyingClass)
{
    writeError("bob: '");
    writeError(className);
    writeError("' can't be copied: '");
    writeError(destroyingClass);
    writeError("' has a 'destroy', and two copies would both release what it holds\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::destroyCopy));
}

uint64_t bobTaskNativeHandle(void* object)
{
    const int64_t handle = static_cast<BobTask*>(object)->threadHandle;
    if (handle == 0) {
        writeError("bob: only a task started with 'startOnNewThread' has a thread of its own, and so a native handle\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::noThreadHandle));
    }
    return static_cast<uint64_t>(handle);
}

uint64_t bobThreadNativeHandle()
{
    const int64_t handle = platformThreadHandle();
    if (handle == 0) {
        writeError("bob: the system gave no handle for the current thread\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::noThreadHandle));
    }
    return static_cast<uint64_t>(handle);
}

uint64_t bobNativeHandleDuplicate(uint64_t handle)
{
    const int64_t made = platformThreadHandleDuplicate(static_cast<int64_t>(handle));
    if (made == 0) {
        writeError("bob: the system couldn't duplicate a thread's native handle\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::noThreadHandle));
    }
    return static_cast<uint64_t>(made);
}

uint64_t bobNativeHandleCheck(uint64_t handle)
{
    if (handle == 0) {
        writeError("bob: this 'NativeThread' has no handle; 'duplicateNativeHandle' makes one that does\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::noThreadHandle));
    }
    return handle;
}

void bobNativeHandleClose(uint64_t handle)
{
    platformThreadHandleClose(static_cast<int64_t>(handle));
}

uint64_t bobThreadCurrent()
{
    return platformThreadNumber();
}

bool bobTaskIsDone(void* object)
{
    return atomic::load(&static_cast<BobTask*>(object)->done) != 0;
}

// Used only by the code that runs the `Tasks run:` block, so it needs no lock.
struct BobTaskGroup {
    void** tasks;
    uint32_t count;
    uint32_t capacity;
    void* taskPool;
};

// `taskPool` (borrowed, may be null) is the pool of `Tasks run: { … } on: pool`,
// held until the group has waited.
void* bobTaskGroupCreate(void* taskPool)
{
    auto* group = static_cast<BobTaskGroup*>(platformAllocate(sizeof(BobTaskGroup)));
    group->tasks = nullptr;
    group->count = 0;
    group->capacity = 0;
    group->taskPool = taskPool;
    if (taskPool != nullptr) {
        bobRetain(taskPool);
    }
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
    if (group->taskPool != nullptr) {
        bobRelease(group->taskPool);
    }
    platformFree(group);
}

// At exit: let finished tasks complete their last release, and idle workers release their
// @[threadLocal] values; true when no task is still running (only then does the leak
// report mean anything).
bool bobTasksQuiesce()
{
    atomic::store(&programEnding, true);
    int64_t pause = 0;
    for (;;) {
        while (atomic::load(&tasksFinishing) != 0) {
            atomic::spinPause();
        }
        if (atomic::load(&tasksRunning) != 0 || threadLocalHolders() == 0) {
            break;
        }
        wakeHolders();
        if (pause == 0) {
            pause = platformEventCreate();
        }
        platformEventWait(pause, 1000000);
    }
    if (pause != 0) {
        platformEventClose(pause);
    }
    // A thread of C's that's still there may hold values, or be running bob code.
    return atomic::load(&tasksRunning) == 0 && atomic::load(&attachedThreads) == 0;
}

void bobThreadMain()
{
    platformSetThreadValue(&mainThreadState);
}

void bobThreadEnter()
{
    if (!platformThreadHasValue()) {
        lookupThreadState();
    }
}

}
