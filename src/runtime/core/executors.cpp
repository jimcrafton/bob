// Executors (docs/semantics.md "Executors"): a name for the one thread that does some work. Tasks sent
// to it wait in a list, first in, first out, that its thread takes them from.
#include "abi.h"
#include "atomics.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "platform.h"
#include "runtimeInternal.h"

using namespace bob::runtime;

static_assert(sizeof(BobExecutor) == bob::abi::executorSize);

namespace {

enum State : uint32_t {
    neverRun = 0,
    running = 1,
    ended = 2,
    // No `run:`, but its last user's thread is destroying an object of its.
    destroying = 3,
};

void writeError(const char* text)
{
    uint64_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(text), length);
}

class Guard {
public:
    explicit Guard(BobExecutor* executor) : executor_(executor)
    {
        while (atomic::exchange(&executor_->guard, 1) != 0) {
            while (atomic::peek(&executor_->guard) != 0) {
                atomic::spinPause();
            }
        }
    }
    ~Guard() { atomic::exchange(&executor_->guard, 0); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

private:
    BobExecutor* executor_;
};

// The program's `wakeWith:` block, held so that it can run after the guard is let go.
struct Wake {
    void (*function)(void* environment) = nullptr;
    void* environment = nullptr;

    void hold(const BobExecutor* executor)
    {
        function = executor->wakeFunction;
        environment = executor->wakeEnvironment;
        bobRetain(environment);
    }
    void run() const
    {
        if (function != nullptr) {
            function(environment);
            bobRelease(environment);
        }
    }
};

[[noreturn]] void trapNotRunning(const BobExecutor* executor, const char* what, uint32_t state)
{
    writeError("bob: '");
    writeError(what);
    writeError("' needs the executor '");
    writeError(executor->name);
    writeError(state == ended     ? "', whose 'run:' has ended\n"
               : state != neverRun ? "', which another thread runs\n"
                                  : "', which no thread runs yet; start it with 'run: { … }'\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::executorNotRunning));
    for (;;) {
    }
}

BobTask* take(BobExecutor* executor)
{
    auto* task = static_cast<BobTask*>(executor->first);
    if (task != nullptr) {
        executor->first = task->nextQueued;
        if (executor->first == nullptr) {
            executor->last = nullptr;
        }
        task->nextQueued = nullptr;
        --executor->count;
    }
    return task;
}

// Called with the guard held and the executor running; `wake` is run after the guard is let go.
void push(BobExecutor* executor, BobTask* task, Wake& wake)
{
    if (executor->first == nullptr) {
        executor->first = task;
        wake.hold(executor);
    }
    else {
        static_cast<BobTask*>(executor->last)->nextQueued = task;
    }
    executor->last = task;
    ++executor->count;
    platformSemaphoreRelease(executor->semaphore);
}

void destroyLater(void* task)
{
    auto* work = static_cast<BobTask*>(task);
    void* object = work->environment;
    work->environment = nullptr;
    reinterpret_cast<void (*)(void*)>(work->function)(object);
    bobWeakRelease(object);
}

// For what does the work of a `run:`.
void requireRun(BobExecutor* executor, const char* what)
{
    if (atomic::load(&executor->state) != running || !executorRunsHere(executor)) {
        trapNotRunning(executor, what, atomic::load(&executor->state));
    }
}

BobTask* takeUnlessStopped(BobExecutor* executor)
{
    Guard guard(executor);
    return executor->stopped != 0 ? nullptr : take(executor);
}

}

namespace bob::runtime {

bool executorRunsHere(const BobExecutor* executor)
{
    const uint32_t state = atomic::load(&executor->state);
    return (state == running || state == destroying) && atomic::load(&executor->owner) == platformCurrentThread();
}

}

extern "C" {

// The compiler checks the code of `run:`, but a block made there may be kept and used after it.
void bobExecutorRequire(BobExecutor* executor, const char* what)
{
    if (!executorRunsHere(executor)) {
        trapNotRunning(executor, what, atomic::load(&executor->state));
    }
}

void bobExecutorEnter(BobExecutor* executor, void (*wake)(void* environment), void* environment)
{
    for (;;) {
        Guard guard(executor);
        if (executor->state == destroying && executor->owner != platformCurrentThread()) {
            continue;   // soon over
        }
        if (executor->state == neverRun || executor->state == ended) {
            atomic::store(&executor->state, running);
            atomic::store(&executor->owner, platformCurrentThread());
            executor->semaphore = platformSemaphoreCreate();
            executor->stopped = 0;
            executor->wakeFunction = wake;
            executor->wakeEnvironment = environment;
            bobRetain(environment);
            return;
        }
        break;
    }
    writeError("bob: '");
    writeError(executor->name);
    writeError("' was given a second 'run:' while the first one hasn't ended\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::executorBusy));
}

void bobExecutorLeave(BobExecutor* executor)
{
    for (;;) {
        BobTask* task = nullptr;
        void* environment = nullptr;
        {
            Guard guard(executor);
            task = take(executor);
            if (task == nullptr) {
                atomic::store(&executor->state, ended);
                atomic::store(&executor->owner, 0);
                platformSemaphoreClose(executor->semaphore);
                executor->semaphore = 0;
                environment = executor->wakeEnvironment;
                executor->wakeFunction = nullptr;
                executor->wakeEnvironment = nullptr;
            }
        }
        if (task == nullptr) {
            bobRelease(environment);
            return;
        }
        runQueuedTask(task);
    }
}

void bobExecutorRunUntilStopped(BobExecutor* executor)
{
    requireRun(executor, "runUntilStopped");
    for (;;) {
        if (BobTask* task = takeUnlessStopped(executor)) {
            runQueuedTask(task);
            continue;
        }
        {
            Guard guard(executor);
            if (executor->stopped != 0) {
                executor->stopped = 0;
                return;
            }
        }
        waitForSemaphore(executor->semaphore);
    }
}

bool bobExecutorRunPending(BobExecutor* executor)
{
    requireRun(executor, "runPending");
    uint64_t left = 0;
    {
        Guard guard(executor);
        left = executor->count;
    }
    // Not what these add: the program's own loop has other things to do.
    for (; left != 0; --left) {
        BobTask* task = takeUnlessStopped(executor);
        if (task == nullptr) {
            break;
        }
        runQueuedTask(task);
    }
    Wake wake;
    bool goesOn = false;
    {
        Guard guard(executor);
        goesOn = executor->stopped == 0;
        if (goesOn && executor->first != nullptr) {
            wake.hold(executor);
        }
    }
    wake.run();
    return goesOn;
}

void bobExecutorStop(BobExecutor* executor)
{
    Wake wake;
    {
        Guard guard(executor);
        if (executor->state == running) {
            executor->stopped = 1;
            platformSemaphoreRelease(executor->semaphore);
            wake.hold(executor);
        }
    }
    if (atomic::load(&executor->state) == neverRun) {
        trapNotRunning(executor, "stop", neverRun);
    }
    wake.run();
}

void* bobTaskStartOnExecutor(BobExecutor* executor, const char* what, void (*run)(void* task), void* function, void* environment, uint64_t resultSize,
                             const BobElementType* resultType)
{
    BobTask* task = newTask(run, function, environment, resultSize, resultType);
    task->executor = executor;
    task->what = what;
    Wake wake;
    uint32_t state = running;
    {
        Guard guard(executor);
        state = executor->state;
        if (state == running) {
            push(executor, task, wake);
        }
    }
    if (state != running) {
        trapNotRunning(executor, what, state == destroying ? ended : state);
    }
    wake.run();
    return task;
}

// The last reference to an object of a `@[runsOn:]` class is gone. Its `destroy` runs on the executor's thread;
// when none is, here, with a `run:` kept waiting meanwhile. The caller holds the memory until this returns.
void bobExecutorDestroy(BobExecutor* executor, void* object, void (*destroy)(void* object))
{
    if (executorRunsHere(executor)) {
        destroy(object);
        return;
    }
    BobTask* task = nullptr;
    for (;;) {
        uint32_t state = running;
        Wake wake;
        {
            Guard guard(executor);
            state = executor->state;
            if (state == running && task != nullptr) {
                push(executor, task, wake);
            }
            else if (state == neverRun || state == ended) {
                atomic::store(&executor->state, destroying);
                atomic::store(&executor->owner, platformCurrentThread());
            }
        }
        if (state == running && task == nullptr) {
            // Made outside the guard: making one may take other locks.
            bobWeakRetain(object);
            task = newTask(destroyLater, reinterpret_cast<void*>(destroy), object, 0, nullptr);
            task->executor = executor;
            task->what = "destroy";
            continue;
        }
        if (state == running) {
            wake.run();
            bobRelease(task);
            return;
        }
        if (state == destroying) {
            atomic::spinPause();
            continue;
        }
        if (task != nullptr) {
            runQueuedTask(task);
            bobRelease(task);
        }
        else {
            destroy(object);
        }
        Guard guard(executor);
        atomic::store(&executor->state, state);
        atomic::store(&executor->owner, 0);
        return;
    }
}

}
