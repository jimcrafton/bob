#pragma once

#include <cstdint>

// The thread that compile-time code runs on, and how a trap or a time limit ends it: what differs between the
// systems bobc runs on (compileThreadWindows.cpp, compileThreadPosix.cpp).
namespace bob::hosted {

enum class ThreadEnd {
    finished,
    // endCompileThread() was called.
    trapped,
    timedOut,
    // It couldn't be ended when its time was up, and may still be running.
    stillRunning,
    notStarted,
};

// Runs `body(entry, argument)` on a new thread with `stackSize` bytes of stack.
ThreadEnd runCompileThread(void (*body)(void (*entry)(void*), void* argument), void (*entry)(void*), void* argument, uint64_t stackSize,
                           uint32_t timeoutMilliseconds);

// Ends the calling thread, without running destructors of the frames it is in.
[[noreturn]] void endCompileThread();

}
