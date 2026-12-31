#include "abi.h"
#include "platform.h"
#include "win64Platform.h"

#include <Windows.h>

#include <initializer_list>

namespace {

struct StartRecord {
    void (*entry)(void*);
    void* argument;
};

// The start record comes from the process heap, not bob's: the new thread frees it
// before it has a heap of its own, and a free from bob's heap there would be taken
// for the creating thread's own and race with it.
DWORD WINAPI threadMain(LPVOID parameter)
{
    StartRecord start = *static_cast<StartRecord*>(parameter);
    HeapFree(GetProcessHeap(), 0, parameter);
    start.entry(start.argument);
    // The runtime's state for it has gone. A C library's callback for the thread's end may still call bob: that
    // registers the thread again, as one of C's.
    bob::runtime::platformSetThreadValue(nullptr);
    return 0;
}

int priorityOf(int32_t priority)
{
    switch (static_cast<bob::abi::ThreadPriority>(priority)) {
    case bob::abi::ThreadPriority::idle:
        return THREAD_PRIORITY_IDLE;
    case bob::abi::ThreadPriority::low:
        return THREAD_PRIORITY_LOWEST;
    case bob::abi::ThreadPriority::high:
        return THREAD_PRIORITY_HIGHEST;
    case bob::abi::ThreadPriority::realtime:
        return THREAD_PRIORITY_TIME_CRITICAL;
    default:
        return THREAD_PRIORITY_NORMAL;
    }
}

// Only for debuggers and profilers, so a name that can't be set is no failure. Windows
// before 10 1607 has no SetThreadDescription, so it isn't linked against.
void nameThread(HANDLE thread, const uint8_t* name, uint64_t count)
{
    using Describe = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    auto describe = reinterpret_cast<Describe>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"));
    if (describe == nullptr || count > 32767) {
        return;
    }
    auto* wide = static_cast<wchar_t*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (count + 1) * sizeof(wchar_t)));
    if (wide == nullptr) {
        return;
    }
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(name), static_cast<int>(count), wide, static_cast<int>(count));
    describe(thread, wide);
    HeapFree(GetProcessHeap(), 0, wide);
}

FARPROC oleFunction(const char* name)
{
    HMODULE ole = LoadLibraryExW(L"ole32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return ole == nullptr ? nullptr : GetProcAddress(ole, name);
}

}

namespace bob::runtime {

ThreadStart platformThreadStart(void (*entry)(void*), void* argument, const ThreadOptions* options, int64_t* handle)
{
    if (options != nullptr && options->processors != 0) {
        DWORD_PTR usable = 0;
        DWORD_PTR all = 0;
        // 0 when the process already spans processor groups: then SetThreadAffinityMask decides.
        if (GetProcessAffinityMask(GetCurrentProcess(), &usable, &all) && usable != 0 && (options->processors & ~usable) != 0) {
            return ThreadStart::badProcessor;
        }
    }
    auto* start = static_cast<StartRecord*>(HeapAlloc(GetProcessHeap(), 0, sizeof(StartRecord)));
    if (start == nullptr) {
        return ThreadStart::failed;
    }
    start->entry = entry;
    start->argument = argument;
    const SIZE_T stackSize = options != nullptr ? options->stackSize : 0;
    // Suspended until its options are set, so the block never runs without them.
    const DWORD flags = (options != nullptr ? CREATE_SUSPENDED : 0) | (stackSize != 0 ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0);
    HANDLE thread = CreateThread(nullptr, stackSize, threadMain, start, flags, nullptr);
    if (thread == nullptr) {
        HeapFree(GetProcessHeap(), 0, start);
        return ThreadStart::failed;
    }
    ThreadStart result = ThreadStart::started;
    if (options != nullptr) {
        if (options->nameCount != 0) {
            nameThread(thread, options->name, options->nameCount);
        }
        if (options->processors != 0 && SetThreadAffinityMask(thread, options->processors) == 0) {
            result = ThreadStart::badProcessor;
        }
        else if (options->priority != abi::threadOptionUnset && !SetThreadPriority(thread, priorityOf(options->priority))) {
            result = ThreadStart::failed;
        }
        // The caller traps on a failure, so the thread it leaves behind never runs.
        if (result == ThreadStart::started) {
            ResumeThread(thread);
        }
    }
    if (handle != nullptr && result == ThreadStart::started) {
        *handle = reinterpret_cast<int64_t>(thread);
    }
    else {
        CloseHandle(thread);
    }
    return result;
}

namespace {

// Fiber-local storage, for its callback: it closes the handle when a thread ends, also one
// that C code started. Slot + 1, so 0 is "none yet".
volatile LONG threadHandleSlot = 0;

void WINAPI closeThreadHandle(void* handle)
{
    if (handle != nullptr) {
        CloseHandle(handle);
    }
}

HANDLE duplicate(HANDLE handle)
{
    HANDLE made = nullptr;
    return DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &made, 0, FALSE, DUPLICATE_SAME_ACCESS) ? made : nullptr;
}

}

int64_t platformThreadHandle()
{
    LONG slot = InterlockedCompareExchange(&threadHandleSlot, 0, 0);
    if (slot == 0) {
        const DWORD made = FlsAlloc(closeThreadHandle);
        if (made == FLS_OUT_OF_INDEXES) {
            return 0;
        }
        slot = InterlockedCompareExchange(&threadHandleSlot, static_cast<LONG>(made) + 1, 0);
        if (slot == 0) {
            slot = static_cast<LONG>(made) + 1;
        }
        else {
            FlsFree(made);
        }
    }
    HANDLE handle = FlsGetValue(static_cast<DWORD>(slot - 1));
    if (handle == nullptr) {
        // GetCurrentThread's own answer means "whoever asks", so it's no use to another thread.
        handle = duplicate(GetCurrentThread());
        if (handle != nullptr && !FlsSetValue(static_cast<DWORD>(slot - 1), handle)) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }
    return reinterpret_cast<int64_t>(handle);
}

int64_t platformThreadHandleDuplicate(int64_t handle)
{
    return reinterpret_cast<int64_t>(duplicate(reinterpret_cast<HANDLE>(handle)));
}

void platformThreadHandleClose(int64_t handle)
{
    if (handle != 0) {
        CloseHandle(reinterpret_cast<HANDLE>(handle));
    }
}

// ole32 is loaded only here, so a program without COM doesn't depend on it.
bool platformApartmentOpen(int32_t apartment)
{
    using Open = HRESULT(WINAPI*)(LPVOID, DWORD);
    auto open = reinterpret_cast<Open>(oleFunction("CoInitializeEx"));
    constexpr DWORD multithreadedApartment = 0;
    constexpr DWORD singleThreadedApartment = 2;
    return open != nullptr &&
           open(nullptr, static_cast<abi::ComApartment>(apartment) == abi::ComApartment::sta ? singleThreadedApartment : multithreadedApartment) >= 0;
}

void platformApartmentClose()
{
    using Close = void(WINAPI*)();
    if (auto close = reinterpret_cast<Close>(oleFunction("CoUninitialize"))) {
        close();
    }
}

namespace {

// Windows 8's futex, in KernelBase.dll, which every process has. Not linked against: bobc's own
// kernel32.lib is all a program needs, and kernel32.dll doesn't export these.
void* volatile waitOnAddress = nullptr;
void* volatile wakeByAddressSingle = nullptr;
void* volatile wakeByAddressAll = nullptr;

template <typename Function>
Function addressFunction(void* volatile& known, const char* name)
{
    void* function = known;
    if (function == nullptr) {
        function = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), name));
        known = function;
    }
    return reinterpret_cast<Function>(function);
}

}

void platformWaitWhile(const volatile uint32_t* word, uint32_t value, int64_t timeoutNanoseconds)
{
    DWORD milliseconds = INFINITE;
    if (timeoutNanoseconds >= 0) {
        // Rounded up, so a short timeout still waits rather than polling.
        const int64_t ms = timeoutNanoseconds / 1000000 + (timeoutNanoseconds % 1000000 != 0 ? 1 : 0);
        milliseconds = ms >= static_cast<int64_t>(INFINITE) ? INFINITE - 1 : static_cast<DWORD>(ms);
    }
    using Wait = BOOL(WINAPI*)(volatile VOID*, PVOID, SIZE_T, DWORD);
    addressFunction<Wait>(waitOnAddress, "WaitOnAddress")(const_cast<uint32_t*>(word), &value, sizeof(value), milliseconds);
}

void platformWakeOne(const volatile uint32_t* word)
{
    using Wake = void(WINAPI*)(PVOID);
    addressFunction<Wake>(wakeByAddressSingle, "WakeByAddressSingle")(const_cast<uint32_t*>(word));
}

void platformWakeAll(const volatile uint32_t* word)
{
    using Wake = void(WINAPI*)(PVOID);
    addressFunction<Wake>(wakeByAddressAll, "WakeByAddressAll")(const_cast<uint32_t*>(word));
}

// The ones this process may use: a program started with an affinity has fewer than the machine.
uint32_t platformProcessorCount()
{
    DWORD_PTR usable = 0;
    DWORD_PTR all = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &usable, &all) && usable != 0) {
        uint32_t count = 0;
        for (; usable != 0; usable &= usable - 1) {
            ++count;
        }
        return count;
    }
    // A process in several processor groups has no single mask.
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors == 0 ? 1 : info.dwNumberOfProcessors;
}

namespace {

// Slots are kept + 1, so 0 is "none yet". Any thread may be the first to need one, so the first stored wins.
volatile LONG threadValueSlot = 0;
volatile LONG threadNumberSlot = 0;
volatile LONG64 threadsNumbered = 0;

LONG tlsSlot(volatile LONG* where)
{
    LONG slot = InterlockedCompareExchange(where, 0, 0);
    if (slot == 0) {
        const DWORD made = TlsAlloc();
        if (made == TLS_OUT_OF_INDEXES) {
            return 0;
        }
        slot = InterlockedCompareExchange(where, static_cast<LONG>(made) + 1, 0);
        if (slot == 0) {
            slot = static_cast<LONG>(made) + 1;
        }
        else {
            TlsFree(made);
        }
    }
    return slot;
}

// Fiber-local storage, for its callback when a thread ends. Windows runs those once: a room made by a later
// callback is still in the thread's `openRoomSlot`, for `endThread`.
volatile LONG threadRoomSlot = 0;
volatile LONG openRoomSlot = 0;
volatile bool unloading = false;

struct ThreadRoom {
    bool (*ended)(void* room);
    void* padding;
};
static_assert(sizeof(ThreadRoom) == 16);   // the room follows, 16-byte aligned

// A process that ends calls this too, after it has stopped its other threads: they may have held locks.
bool isProcessEnding()
{
    using Ending = BOOLEAN(WINAPI*)();
    auto ending = reinterpret_cast<Ending>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress"));
    return ending != nullptr && ending();
}

void WINAPI endThreadRoom(void* value)
{
    auto* room = static_cast<ThreadRoom*>(value);
    if (room == nullptr || (!unloading && (isProcessEnding() || !room->ended(room + 1)))) {
        return;
    }
    const LONG slot = openRoomSlot;
    if (slot != 0 && TlsGetValue(static_cast<DWORD>(slot - 1)) == room) {
        TlsSetValue(static_cast<DWORD>(slot - 1), nullptr);
    }
    HeapFree(GetProcessHeap(), 0, room);
}

}

void* platformThreadValue()
{
    const LONG slot = threadValueSlot;
    return slot == 0 ? nullptr : TlsGetValue(static_cast<DWORD>(slot - 1));
}

void platformSetThreadValue(void* value)
{
    if (const LONG slot = tlsSlot(&threadValueSlot)) {
        TlsSetValue(static_cast<DWORD>(slot - 1), value);
    }
}

bool platformThreadHasValue()
{
    const DWORD error = GetLastError();
    const bool hasValue = platformThreadValue() != nullptr;
    SetLastError(error);
    return hasValue;
}

const bool platformHasThreads = true;

void* platformThreadRoom(uint64_t size, bool (*ended)(void* room))
{
    const DWORD error = GetLastError();
    LONG slot = InterlockedCompareExchange(&threadRoomSlot, 0, 0);
    if (slot == 0) {
        const DWORD made = FlsAlloc(endThreadRoom);
        if (made == FLS_OUT_OF_INDEXES) {
            return nullptr;
        }
        slot = InterlockedCompareExchange(&threadRoomSlot, static_cast<LONG>(made) + 1, 0);
        if (slot == 0) {
            slot = static_cast<LONG>(made) + 1;
        }
        else {
            FlsFree(made);
        }
    }
    auto* room = static_cast<ThreadRoom*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ThreadRoom) + size));
    if (room == nullptr) {
        return nullptr;
    }
    room->ended = ended;
    platformSetThreadValue(room + 1);
    if (platformThreadValue() != room + 1 || !FlsSetValue(static_cast<DWORD>(slot - 1), room)) {
        platformSetThreadValue(nullptr);
        HeapFree(GetProcessHeap(), 0, room);
        return nullptr;
    }
    if (const LONG open = tlsSlot(&openRoomSlot)) {
        TlsSetValue(static_cast<DWORD>(open - 1), room);
    }
    SetLastError(error);
    return room + 1;
}

void win64::endThread()
{
    const LONG open = openRoomSlot;
    void* room = open == 0 ? nullptr : TlsGetValue(static_cast<DWORD>(open - 1));
    if (room != nullptr) {
        // Not again, should its own callback still come.
        FlsSetValue(static_cast<DWORD>(threadRoomSlot - 1), nullptr);
        endThreadRoom(room);
    }
}

void win64::forgetThreads()
{
    unloading = true;
    for (volatile LONG* where : {&threadHandleSlot, &threadRoomSlot}) {
        if (const LONG slot = InterlockedExchange(where, 0)) {
            FlsFree(static_cast<DWORD>(slot - 1));
        }
    }
    for (volatile LONG* where : {&threadValueSlot, &threadNumberSlot, &openRoomSlot}) {
        if (const LONG slot = InterlockedExchange(where, 0)) {
            TlsFree(static_cast<DWORD>(slot - 1));
        }
    }
}

uint64_t platformCurrentThread()
{
    return static_cast<uint64_t>(GetCurrentThreadId()) + 1;
}

uint64_t platformThreadNumber()
{
    const LONG slot = tlsSlot(&threadNumberSlot);
    if (slot == 0) {
        return platformCurrentThread();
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
