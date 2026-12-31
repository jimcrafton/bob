#include "compileThread.h"

#include <Windows.h>

namespace bob::hosted {

namespace {

struct Start {
    void (*body)(void (*entry)(void*), void* argument);
    void (*entry)(void*);
    void* argument;
};

DWORD WINAPI runThread(LPVOID parameter)
{
    auto* start = static_cast<Start*>(parameter);
    start->body(start->entry, start->argument);
    return 0;
}

}

ThreadEnd runCompileThread(void (*body)(void (*entry)(void*), void* argument), void (*entry)(void*), void* argument, uint64_t stackSize,
                           uint32_t timeoutMilliseconds)
{
    Start start{body, entry, argument};
    HANDLE thread = CreateThread(nullptr, static_cast<SIZE_T>(stackSize), runThread, &start, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread == nullptr) {
        return ThreadEnd::notStarted;
    }
    const bool timedOut = WaitForSingleObject(thread, timeoutMilliseconds) == WAIT_TIMEOUT;
    if (timedOut) {
        TerminateThread(thread, 2);
        WaitForSingleObject(thread, INFINITE);
    }
    DWORD code = 0;
    GetExitCodeThread(thread, &code);
    CloseHandle(thread);
    return timedOut ? ThreadEnd::timedOut : code == 0 ? ThreadEnd::finished : ThreadEnd::trapped;
}

void endCompileThread()
{
    ExitThread(1);
}

}
