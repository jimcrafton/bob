#include "platform.h"

#include <Windows.h>

namespace {

struct ThreadStart {
    void (*entry)(void*);
    void* argument;
};

// The start record comes from the process heap, not bob's: the new thread frees it
// before it has a heap of its own, and a free from bob's heap there would be taken
// for the creating thread's own and race with it.
DWORD WINAPI threadMain(LPVOID parameter)
{
    ThreadStart start = *static_cast<ThreadStart*>(parameter);
    HeapFree(GetProcessHeap(), 0, parameter);
    start.entry(start.argument);
    return 0;
}

}

namespace bob::runtime {

bool platformThreadStart(void (*entry)(void*), void* argument)
{
    auto* start = static_cast<ThreadStart*>(HeapAlloc(GetProcessHeap(), 0, sizeof(ThreadStart)));
    if (start == nullptr) {
        return false;
    }
    start->entry = entry;
    start->argument = argument;
    HANDLE thread = CreateThread(nullptr, 0, threadMain, start, 0, nullptr);
    if (thread == nullptr) {
        HeapFree(GetProcessHeap(), 0, start);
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

uint32_t platformProcessorCount()
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors == 0 ? 1 : info.dwNumberOfProcessors;
}

int64_t platformSemaphoreCreate()
{
    return reinterpret_cast<int64_t>(CreateSemaphoreW(nullptr, 0, 0x7fffffff, nullptr));
}

void platformSemaphoreRelease(int64_t semaphore)
{
    ReleaseSemaphore(reinterpret_cast<HANDLE>(semaphore), 1, nullptr);
}

void platformSemaphoreWait(int64_t semaphore)
{
    WaitForSingleObject(reinterpret_cast<HANDLE>(semaphore), INFINITE);
}

void platformSemaphoreClose(int64_t semaphore)
{
    if (semaphore != 0) {
        CloseHandle(reinterpret_cast<HANDLE>(semaphore));
    }
}

namespace {

DWORD threadValueSlot = TLS_OUT_OF_INDEXES;

}

void* platformThreadValue()
{
    return threadValueSlot == TLS_OUT_OF_INDEXES ? nullptr : TlsGetValue(threadValueSlot);
}

void platformSetThreadValue(void* value)
{
    if (threadValueSlot == TLS_OUT_OF_INDEXES) {
        threadValueSlot = TlsAlloc();
    }
    TlsSetValue(threadValueSlot, value);
}

uint64_t platformCurrentThread()
{
    return static_cast<uint64_t>(GetCurrentThreadId()) + 1;
}

namespace {

// Slot + 1, so 0 is "none yet". Any thread may be the first to ask, so the first slot stored wins.
volatile LONG threadNumberSlot = 0;
volatile LONG64 threadsNumbered = 0;

}

uint64_t platformThreadNumber()
{
    LONG slot = InterlockedCompareExchange(&threadNumberSlot, 0, 0);
    if (slot == 0) {
        const DWORD made = TlsAlloc();
        if (made == TLS_OUT_OF_INDEXES) {
            return platformCurrentThread();
        }
        slot = InterlockedCompareExchange(&threadNumberSlot, static_cast<LONG>(made) + 1, 0);
        if (slot == 0) {
            slot = static_cast<LONG>(made) + 1;
        }
        else {
            TlsFree(made);
        }
    }
    const DWORD error = GetLastError();   // TlsGetValue clears it, and C code's may still be wanted
    auto number = reinterpret_cast<uint64_t>(TlsGetValue(static_cast<DWORD>(slot - 1)));
    if (number == 0) {
        number = static_cast<uint64_t>(InterlockedIncrement64(&threadsNumbered));
        TlsSetValue(static_cast<DWORD>(slot - 1), reinterpret_cast<void*>(number));
    }
    SetLastError(error);
    return number;
}

}
