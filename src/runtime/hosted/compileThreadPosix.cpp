#include "compileThread.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

#include <pthread.h>
#include <setjmp.h>

namespace bob::hosted {

namespace {

// Shared with the thread, which may outlive the call that started it.
struct Run {
    void (*body)(void (*entry)(void*), void* argument);
    void (*entry)(void*);
    void* argument;
    std::mutex mutex;
    std::condition_variable ended;
    bool hasEnded = false;
    bool trapped = false;
    jmp_buf start;
};

// On the thread that runs compile-time code; null on a thread which that code started.
thread_local Run* running = nullptr;

// In a function of its own, so that no variable has to survive the jump.
bool runBody(Run& run)
{
    if (_setjmp(run.start) != 0) {
        return false;
    }
    run.body(run.entry, run.argument);
    return true;
}

void* runThread(void* parameter)
{
    std::unique_ptr<std::shared_ptr<Run>> run(static_cast<std::shared_ptr<Run>*>(parameter));
    running = run->get();
    const bool finished = runBody(**run);
    running = nullptr;
    const std::lock_guard lock((*run)->mutex);
    (*run)->trapped = !finished;
    (*run)->hasEnded = true;
    (*run)->ended.notify_all();
    return nullptr;
}

}

ThreadEnd runCompileThread(void (*body)(void (*entry)(void*), void* argument), void (*entry)(void*), void* argument, uint64_t stackSize,
                           uint32_t timeoutMilliseconds)
{
    // POSIX has no safe way to end a thread from outside. What it runs goes on using its memory and the main
    // thread's place in the runtime, so nothing else runs after it.
    static bool isOneStillRunning = false;
    if (isOneStillRunning) {
        return ThreadEnd::stillRunning;
    }
    auto run = std::make_shared<Run>();
    run->body = body;
    run->entry = entry;
    run->argument = argument;
    auto parameter = std::make_unique<std::shared_ptr<Run>>(run);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, static_cast<size_t>(stackSize));
    pthread_t thread;
    const int failure = pthread_create(&thread, &attributes, runThread, parameter.get());
    pthread_attr_destroy(&attributes);
    if (failure != 0) {
        return ThreadEnd::notStarted;
    }
    static_cast<void>(parameter.release());   // the thread's
    {
        std::unique_lock lock(run->mutex);
        if (!run->ended.wait_for(lock, std::chrono::milliseconds(timeoutMilliseconds), [&] { return run->hasEnded; })) {
            isOneStillRunning = true;
            pthread_detach(thread);
            return ThreadEnd::stillRunning;
        }
    }
    pthread_join(thread, nullptr);
    return run->trapped ? ThreadEnd::trapped : ThreadEnd::finished;
}

void endCompileThread()
{
    if (running != nullptr) {
        _longjmp(running->start, 1);
    }
    pthread_exit(nullptr);
}

}
