#include "platform.h"

#include <Windows.h>

namespace {

struct ThreadStart {
    void (*entry)(void*);
    void* argument;
};

DWORD WINAPI threadMain(LPVOID parameter)
{
    ThreadStart start = *static_cast<ThreadStart*>(parameter);
    bob::runtime::platformFree(parameter);
    start.entry(start.argument);
    return 0;
}

}

namespace bob::runtime {

bool platformThreadStart(void (*entry)(void*), void* argument)
{
    auto* start = static_cast<ThreadStart*>(platformAllocate(sizeof(ThreadStart)));
    if (start == nullptr) {
        return false;
    }
    start->entry = entry;
    start->argument = argument;
    HANDLE thread = CreateThread(nullptr, 0, threadMain, start, 0, nullptr);
    if (thread == nullptr) {
        platformFree(start);
        return false;
    }
    CloseHandle(thread);
    return true;
}

int64_t platformEventCreate()
{
    return reinterpret_cast<int64_t>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
}

void platformEventSet(int64_t event)
{
    SetEvent(reinterpret_cast<HANDLE>(event));
}

bool platformEventWait(int64_t event, int64_t timeoutNanoseconds)
{
    DWORD milliseconds = INFINITE;
    if (timeoutNanoseconds >= 0) {
        // Rounded up, so a short timeout still waits rather than polling.
        int64_t ms = (timeoutNanoseconds + 999999) / 1000000;
        milliseconds = ms >= static_cast<int64_t>(INFINITE) ? INFINITE - 1 : static_cast<DWORD>(ms);
    }
    return WaitForSingleObject(reinterpret_cast<HANDLE>(event), milliseconds) == WAIT_OBJECT_0;
}

void platformEventClose(int64_t event)
{
    if (event != 0) {
        CloseHandle(reinterpret_cast<HANDLE>(event));
    }
}

}
