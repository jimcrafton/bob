#pragma once

#include <cstdint>

namespace bob::abi {

inline constexpr const char* entrySymbol = "bobStart";
// A DLL's entry (`bobc --dll`): DllMain's signature, no bobMain.
inline constexpr const char* dllEntrySymbol = "bobDllMain";
// The entry of a bob DLL that shares bobrt.dll (`bobc --dll=bob`): it registers the DLL's classes.
inline constexpr const char* sharedDllEntrySymbol = "bobImageDllMain";
// What bobc links an image that shares the runtime against: bobrt.dll's import library,
// and the pieces every image needs of its own (mem*, _fltused, __chkstk).
inline constexpr const char* sharedRuntimeLibraryName = "bobrtShared.lib";
inline constexpr const char* sharedRuntimeDllName = "bobrt.dll";
inline constexpr const char* imageRuntimeLibraryName = "bobrtImage.lib";
inline constexpr const char* mainSymbol = "bobMain";
inline constexpr const char* runtimeLibraryName = "bobrt.lib";
inline constexpr const char* kernel32LibraryName = "kernel32.lib";
inline constexpr const char* freestandingRuntimeLibraryName = "bobrtFreestanding.lib";
// Hosted Linux (docs/bob-proposal-linux-port.md §3.1): the runtime, its entry, and the stub that
// stands in for the system's libc while linking. The name is the one programs load.
inline constexpr const char* linuxRuntimeLibraryName = "libbobrt.a";
inline constexpr const char* linuxLibcStubName = "libc.so.6";
inline constexpr const char* linuxEntrySymbol = "_start";
inline constexpr const char* linuxDynamicLinker = "/lib64/ld-linux-x86-64.so.2";
// Hosted macOS (docs/bob-proposal-macos-port.md): the runtime, the stub that stands in for libSystem while linking,
// the entry dyld calls, and the oldest system.
inline constexpr const char* macosRuntimeLibraryName = "libbobrt.a";
inline constexpr const char* macosSystemStubName = "libSystem.tbd";
// Shared by a program and its bob libraries, and what each image still needs of its own (mem*).
inline constexpr const char* macosSharedRuntimeName = "libbobrt.dylib";
inline constexpr const char* macosImageRuntimeName = "libbobrtImage.a";
// A bob library exports this: its address stands for the library in the class registry.
inline constexpr const char* libraryImageSymbol = "bobLibraryImage";
inline constexpr const char* macosVersion = "14.4";
inline constexpr const char* uefiEntrySymbol = "efi_main";

// The freestanding runtime's hooks (design §6.4), C functions the compiler
// generates from the program's `extends Platform { … }` (or defaults):
//   void* allocatePages(uint64 count); void freePages(void* pages, uint64 count);
//   void write(int32 stream, const uint8* bytes, uint64 count); void halt(int32 reason).
inline constexpr const char* platformAllocatePagesSymbol = "bobPlatformAllocatePages";
inline constexpr const char* platformFreePagesSymbol = "bobPlatformFreePages";
inline constexpr const char* platformWriteSymbol = "bobPlatformWrite";
inline constexpr const char* platformHaltSymbol = "bobPlatformHalt";
//   int64 nanoseconds(): optional; without it `Clock nanoseconds` counts processor timestamp ticks.
inline constexpr const char* platformNanosecondsSymbol = "bobPlatformNanoseconds";

// Built-in I/O (Console, File, Clock): the runtime reports failures through an
// int32* out-parameter, 0 for success. The built-in enum IoError has these
// members in this order, so a member's value is its code - 1.
enum class IoError : int32_t {
    none = 0,
    notFound = 1,
    accessDenied = 2,
    alreadyExists = 3,
    invalidUtf8 = 4,
    closed = 5,
    other = 6,
};
inline constexpr const char* ioErrorNames[] = {"notFound", "accessDenied", "alreadyExists", "invalidUtf8", "closed", "other"};

// The built-in enum FileMode, values in order: read (existing file), write
// (create or truncate), append (create, writes go to the end), readWrite (existing file).
enum class FileMode : int32_t {
    read = 0,
    write = 1,
    append = 2,
    readWrite = 3,
};
inline constexpr const char* fileModeNames[] = {"read", "write", "append", "readWrite"};

// The built-in enums of `ThreadOptions`, values in order. bobTaskStartThreadWith takes
// threadOptionUnset for a field that is nil.
inline constexpr int32_t threadOptionUnset = -1;
enum class ThreadPriority : int32_t {
    idle = 0,
    low = 1,
    normal = 2,
    high = 3,
    realtime = 4,
};
inline constexpr const char* threadPriorityNames[] = {"idle", "low", "normal", "high", "realtime"};
enum class ComApartment : int32_t {
    sta = 0,
    mta = 1,
};
inline constexpr const char* comApartmentNames[] = {"sta", "mta"};
// The runtime's unit of memory from the system, and at least the system's own page: 16 KB on Apple's arm64.
#if defined(__APPLE__) && defined(__aarch64__)
inline constexpr uint64_t platformPageSize = 16384;
#else
inline constexpr uint64_t platformPageSize = 4096;
#endif

enum class StreamId : int32_t {
    out = 1,
    error = 2,
};

inline constexpr const char* trapSymbol = "bobRuntimeTrap";

// Process exit code for every runtime trap (the same code Rust uses for panics);
// the reason is printed to stderr.
inline constexpr int32_t trapExitCode = 101;

enum class TrapReason : int32_t {
    integerOverflow = 1,
    divideByZero = 2,
    conversionOutOfRange = 3,
    shiftOutOfRange = 4,
    unreachable = 5,
    // phase 5
    valueOutOfRange = 6,   // assigning into a subrange
    ordinalOutOfRange = 7, // `succ` past the last member, `pred` before the first
    indexOutOfRange = 8,
    keyNotFound = 9,
    invalidUtf8 = 10,
    outOfMemory = 11,
    doesNotUnderstand = 12,
    // phase 8
    unownedDestroyed = 13, // reading an unowned reference whose object is gone
    reflectionMismatch = 14, // `get:of:` on a missing field, the wrong type or an object of another class
    // phase 9
    invalidPointer = 15, // `asPointer` of address 0 (to a non-optional pointer) or of a misaligned address
    // concurrency (design §10.4 decision 6)
    shareableReentry = 16, // a send came back into a @[shareable] object on the thread already inside it
    waitOnOwnQueue = 17,   // waiting, inside a @[shareable] object, for a task queued behind it
    waitOnOwnPool = 18,    // the only worker of a `TaskPool threads: 1` waiting for a task queued on that pool
    shareableCopy = 19,    // `copy` of a @[shareable] subclass with a field a copy would share
    // design §10.4 decision 7
    lockReentry = 20,      // `use:` of a @[mutex] field whose lock the thread already holds
    waitAlone = 21,        // waiting for a lock, condition or Semaphore that no other task is running to change
    interruptBound = 22,   // binding a second object to an interrupt handler (design §6.8 decision 8)
    linkedLater = 23,      // compile-time code calling a C function that only the final link supplies
    // error handling (design §5.6 item 4)
    unhandledFailure = 24, // a message reached through `perform:` failed, and reflection has no caller to hand the failure to
    contractFailed = 25,   // a plain `pre`/`post` check was false (design §5.6 item 3); reported by bobContractFailed
    // design §6.9 step 2
    nulInCString = 26,     // a string passed to C holds a NUL, which would cut it short there
    // phase 18
    destroyCopy = 27,      // `copy` of a class with a `destroy`, reached through a base class without one
    // phase 19 (D19)
    loopBodyAfterStop = 28, // a `do:` behind `for x in obj` ran the body after it answered false, or after the loop ended
    // phase 21
    bufferTooSmall = 29,   // `utf16Into:` a buffer without room for the text and its NUL
    // phase 26
    threadNotStarted = 30, // the OS couldn't create the thread of a `startOnNewThread`, or set up COM on it
    noThreadHandle = 31,   // the native handle of a task without a thread of its own, or of an empty NativeThread
    threadLocalCycle = 32, // a @[threadLocal] variable needed to make itself, or made again without end as its thread ends
    // phase 30
    executorNotRunning = 33, // work for an executor that no thread runs, or whose `run:` has ended
    executorBusy = 34,       // `run:` of an executor that a thread runs already
    changedWhileSorted = 35, // the block of a `sort:` put something into the array being sorted
    // phase 34
    stackOverflow = 36,      // a thread ran out of stack: Linux and macOS (platform/common/stackOverflow.cpp)
};

// One past the last reason: the size of bobTrapReasonText, which has a text for each (0: an unknown one).
inline constexpr int32_t trapReasonCount = 37;

// The part a contract check belongs to, as bobContractFailed and `ContractPart` number it.
// `body` is a `check that:` in ordinary code; it has no guard, so the built-in enum
// `ContractPart` (what a guard sees) only has pre and post.
enum class ContractPart : int32_t {
    pre = 0,
    post = 1,
    body = 2,
};

// The built-in enum TraceKind (error-return traces, design §5.6 item 4): a step where a
// failure starts, where a handler passes it on with `fail`, and where a send's failure is caught.
enum class TraceKind : int32_t {
    fails = 0,
    passesOn = 1,
    caught = 2,
};
inline constexpr const char* traceKindNames[] = {"fails", "passesOn", "caught"};

}
