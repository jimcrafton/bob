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
            while (executor_->guard != 0) {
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
               : state == running ? "', which another thread runs\n"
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

BobTask* takeUnlessStopped(BobExecutor* executor)
{
    Guard guard(executor);
    return executor->stopped != 0 ? nullptr : take(executor);
}

}

namespace bob::runtime {

bool executorRunsHere(const BobExecutor* executor)
{
    return executor->state == running && executor->owner == platformCurrentThread();
}

}

extern "C" {

// The compiler checks the code of `run:`, but a block made there may be kept and used after it.
void bobExecutorRequire(BobExecutor* executor, const char* what)
{
    if (!executorRunsHere(executor)) {
        trapNotRunning(executor, what, executor->state);
    }
}

void bobExecutorEnter(BobExecutor* executor, void (*wake)(void* environment), void* environment)
{
    {
        Guard guard(executor);
        if (executor->state != running) {
            executor->state = running;
            executor->owner = platformCurrentThread();
            executor->semaphore = platformSemaphoreCreate();
            executor->stopped = 0;
            executor->wakeFunction = wake;
            executor->wakeEnvironment = environment;
            bobRetain(environment);
            return;
        }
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
                executor->state = ended;
                executor->owner = 0;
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
    bobExecutorRequire(executor, "runUntilStopped");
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
    bobExecutorRequire(executor, "runPending");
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
    if (executor->state == neverRun) {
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
    }
    if (state != running) {
        trapNotRunning(executor, what, state);
    }
    wake.run();
    return task;
}

}
