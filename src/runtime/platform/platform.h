#pragma once

#include <cstdint>

// What the runtime core needs from an operating system: everything a port
// (win64/, linux/, freestanding/) implements. See docs/porting.md.
//
// Besides these, a platform defines the C functions
//   void bobRuntimeWrite(int32_t stream, const uint8_t* bytes, uint64_t count);  // stream: abi::StreamId
// and, for a hosted program, the image entry (abi::entrySymbol) that sets up
// output, seeds the hashes (startHashes, core/runtimeInternal.h), builds the
// argument array, calls bobMain(args), reports leaks with
// bobRuntimeReportLeaks() and exits with bobMain's result.
namespace bob::runtime {

// Zeroed, 16-byte aligned; nullptr when out of memory.
void* platformAllocate(uint64_t size);
// Growth is zero-filled; the old block is freed on success, kept on failure.
void* platformReallocate(void* block, uint64_t size);
// What the block can hold: at least the size last asked for (the heap may round
// up), and all of it belongs to the caller.
uint64_t platformBlockSize(void* block);
void platformFree(void* block);
// A thread is ending: `heap` (its ThreadState's, null if it never allocated) passes to
// the next thread that starts. Blocks it holds stay valid wherever they went.
void platformReleaseThreadHeap(void* heap);
// After a trap's message: ends the process with abi::trapExitCode (hosted)
// or halts the processor (freestanding).
[[noreturn]] void platformTrapExit(int32_t reason);

// Files (Console, File: design §10.3). A handle is an opaque nonzero int64; 0 is
// "not open". `error` receives an abi::IoError code on failure and is untouched on
// success. Paths are UTF-8, not NUL-terminated.
int64_t platformFileOpen(const uint8_t* path, uint64_t pathCount, int32_t mode, int32_t* error);
// Bytes read (0 at the end), or -1 on failure.
int64_t platformFileRead(int64_t handle, uint8_t* bytes, uint64_t count, int32_t* error);
// Writes all of them; false on failure.
bool platformFileWrite(int64_t handle, const uint8_t* bytes, uint64_t count, int32_t* error);
// To `offset` bytes from the start.
bool platformFileSeek(int64_t handle, int64_t offset, int32_t* error);
// -1 on failure.
int64_t platformFileSize(int64_t handle, int32_t* error);
void platformFileClose(int64_t handle);
// Standard input, as UTF-8 bytes (a console's input converted); 0 at the end.
int64_t platformReadInput(uint8_t* bytes, uint64_t count);
// `Library load:` (design §6.9): maps a DLL into the process (running its entry, which
// registers its classes) and answers its image handle, or null with `error` set. A name
// without a folder isn't looked for in the current directory, nor is what that DLL needs.
void* platformLoadLibrary(const uint8_t* path, uint64_t pathCount, int32_t* error);

// Threads (Task, design §10.4). What `ThreadOptions` asks of a new thread, checked by the
// runtime: a UTF-8 name (count 0: none), stack bytes (0: the default), an abi::ThreadPriority
// or abi::threadOptionUnset, and a bit per processor it may use (0: all).
struct ThreadOptions {
    const uint8_t* name;
    uint64_t nameCount;
    uint64_t stackSize;
    int32_t priority;
    uint64_t processors;
};
enum class ThreadStart {
    started,
    // The platform has no threads: the runtime runs the entry in place.
    none,
    failed,
    // `processors` has one the program can't use.
    badProcessor,
};
// Start `entry(argument)` on a new thread; `options` may be null. `handle` may be null too, else
// it receives the thread's native handle, for the caller to close.
ThreadStart platformThreadStart(void (*entry)(void*), void* argument, const ThreadOptions* options, int64_t* handle);
// The calling thread's own native handle, open until the thread ends, whoever started it; a
// new handle to the same thread; and closing one. 0 on failure.
int64_t platformThreadHandle();
int64_t platformThreadHandleDuplicate(int64_t handle);
void platformThreadHandleClose(int64_t handle);
// Joins the calling thread to an abi::ComApartment (false when it can't), and leaves it.
bool platformApartmentOpen(int32_t apartment);
void platformApartmentClose();
// Sleeping on a word (core/waiting.h): sleeps if `*word` is `value`, checked in one step with going to
// sleep, until a wake of `word` or `timeoutNanoseconds` pass (< 0: for ever). It may also return for no
// reason: the caller looks at the word again. A wake only uses the address, whose memory may be gone.
void platformWaitWhile(const volatile uint32_t* word, uint32_t value, int64_t timeoutNanoseconds);
void platformWakeOne(const volatile uint32_t* word);
void platformWakeAll(const volatile uint32_t* word);
// Task pools: how many workers the default pool keeps runnable, and one runtime-wide thread-local
// value that names a worker's pool. The first set happens on the main thread before
// any worker starts; reading it before then answers null.
uint32_t platformProcessorCount();
void* platformThreadValue();
void platformSetThreadValue(void* value);
// Whether the calling thread's value is set, keeping the OS's error value for C code around the call.
bool platformThreadHasValue();
// Whether there can be more than one thread. If so, C may start some: `platformThreadRoom` sets the calling
// thread's value to `size` zeroed bytes that don't come from bob's heap (nullptr when there are none), and
// `ended` is called with them on that thread as it ends; they're freed if it answers true. It isn't called
// when the process ends or this code is unloaded.
extern const bool platformHasThreads;
void* platformThreadRoom(uint64_t size, bool (*ended)(void* room));
// A nonzero number identifying the calling thread while it runs: which thread is
// inside a @[shareable] object (design §10.4 decision 6).
uint64_t platformCurrentThread();
// The same, but never given to another thread later, as an OS may do with its own numbers
// (`Thread current`). Numbered when first asked, whoever started the thread.
uint64_t platformThreadNumber();

// Clocks (Clock): a monotonic count of nanoseconds from an arbitrary start, and
// wall-clock nanoseconds since 1970-01-01 UTC.
int64_t platformMonotonicNanoseconds();
int64_t platformWallNanoseconds();

// Only for platforms that build platform/common/pageHeap.cpp, which implements
// the four block functions above over runs of pages (abi::platformPageSize each,
// 16-byte aligned at least, **zeroed**: OSes hand out fresh pages zeroed for free).
// nullptr when there are none.
void* platformAllocatePages(uint64_t count);
void platformFreePages(void* pages, uint64_t count);
// Resize a run, keeping its contents and zeroing any new pages (in place when the
// OS can: mremap); nullptr on failure, with the old run kept.
void* platformReallocatePages(void* pages, uint64_t oldCount, uint64_t newCount);
// Give the memory behind whole pages inside a run back to the OS while keeping the
// addresses (VirtualFree MEM_DECOMMIT, madvise DONTNEED); false if the platform can't,
// in which case the pages stay as they are. Recommit makes them usable again, zeroed.
bool platformDecommitPages(void* pages, uint64_t count);
bool platformRecommitPages(void* pages, uint64_t count);

}
