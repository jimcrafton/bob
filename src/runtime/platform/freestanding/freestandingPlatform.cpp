#include "abi.h"
#include "bobRuntime.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <cstring>
#include <intrin.h>

// The compiler generates these from the program's `extends Platform` hooks (abi.h).
extern "C" {
void* bobPlatformAllocatePages(uint64_t count);
void bobPlatformFreePages(void* pages, uint64_t count);
void bobPlatformWrite(int32_t stream, const uint8_t* bytes, uint64_t count);
void bobPlatformHalt(int32_t reason);
int64_t bobPlatformNanoseconds();
}

extern "C" void bobRuntimeWrite(int32_t stream, const uint8_t* bytes, uint64_t count)
{
    if (bytes == nullptr || count == 0) {
        return;
    }
    bobPlatformWrite(stream, bytes, count);
}

namespace bob::runtime {

// The hooks' pages needn't be zeroed (design §6.4); platform.h promises they are.
void* platformAllocatePages(uint64_t count)
{
    void* pages = bobPlatformAllocatePages(count);
    if (pages != nullptr) {
        std::memset(pages, 0, static_cast<size_t>(count * abi::platformPageSize));
    }
    return pages;
}

void platformFreePages(void* pages, uint64_t count)
{
    bobPlatformFreePages(pages, count);
}

// The hooks have no resize: a new run, a copy, and the old run given back.
void* platformReallocatePages(void* pages, uint64_t oldCount, uint64_t newCount)
{
    void* grown = platformAllocatePages(newCount);
    if (grown == nullptr) {
        return nullptr;
    }
    copyBytes(grown, pages, (oldCount < newCount ? oldCount : newCount) * abi::platformPageSize);
    bobPlatformFreePages(pages, oldCount);
    return grown;
}

// The hooks hand out whole runs only, so a free chunk's pages stay with the program
// (pageHeap still reuses the chunk for any size class).
bool platformDecommitPages(void*, uint64_t)
{
    return false;
}

bool platformRecommitPages(void*, uint64_t)
{
    return true;
}

// No file system: `File` is rejected at compile time (sema.platformHosted), so
// these only answer for completeness.
int64_t platformFileOpen(const uint8_t*, uint64_t, int32_t, int32_t* error)
{
    *error = static_cast<int32_t>(abi::IoError::other);
    return 0;
}

void* platformLoadLibrary(const uint8_t*, uint64_t, int32_t* error)
{
    *error = static_cast<int32_t>(abi::IoError::other);
    return nullptr;
}

int64_t platformFileRead(int64_t, uint8_t*, uint64_t, int32_t* error)
{
    *error = static_cast<int32_t>(abi::IoError::other);
    return -1;
}

bool platformFileWrite(int64_t, const uint8_t*, uint64_t, int32_t* error)
{
    *error = static_cast<int32_t>(abi::IoError::other);
    return false;
}

bool platformFileSeek(int64_t, int64_t, int32_t* error)
{
    *error = static_cast<int32_t>(abi::IoError::other);
    return false;
}

int64_t platformFileSize(int64_t, int32_t* error)
{
    *error = static_cast<int32_t>(abi::IoError::other);
    return -1;
}

void platformFileClose(int64_t)
{
}

int64_t platformReadInput(uint8_t*, uint64_t)
{
    return 0;
}

// No threads: a started task runs in place, so its event is never waited on.
ThreadStart platformThreadStart(void (*)(void*), void*, const ThreadOptions*, int64_t*)
{
    return ThreadStart::none;
}

int64_t platformThreadHandle()
{
    return 0;
}

int64_t platformThreadHandleDuplicate(int64_t)
{
    return 0;
}

void platformThreadHandleClose(int64_t)
{
}

bool platformApartmentOpen(int32_t)
{
    return false;
}

void platformApartmentClose()
{
}

int64_t platformEventCreate()
{
    return 0;
}

void platformEventSet(int64_t)
{
}

bool platformEventWait(int64_t, int64_t)
{
    return true;
}

void platformEventClose(int64_t)
{
}

// No threads, so no pool: tasks run in place.
uint32_t platformProcessorCount()
{
    return 1;
}

int64_t platformSemaphoreCreate()
{
    return 0;
}

void platformSemaphoreRelease(int64_t)
{
}

void platformSemaphoreWait(int64_t)
{
}

void platformSemaphoreClose(int64_t)
{
}

namespace {

void* threadValue = nullptr;

}

void* platformThreadValue()
{
    return threadValue;
}

void platformSetThreadValue(void* value)
{
    threadValue = value;
}

bool platformThreadHasValue()
{
    return true;
}

const bool platformHasThreads = false;

void* platformThreadRoom(uint64_t, bool (*)(void*))
{
    return nullptr;
}

uint64_t platformCurrentThread()
{
    return 1;
}

uint64_t platformThreadNumber()
{
    return 1;
}

// The program's `nanoseconds` hook, or processor timestamp ticks without one.
int64_t platformMonotonicNanoseconds()
{
    return bobPlatformNanoseconds();
}

// No wall clock without an OS.
int64_t platformWallNanoseconds()
{
    return 0;
}

void platformTrapExit(int32_t reason)
{
    bobPlatformHalt(reason);
    for (;;) {
        _disable();
        __halt();
    }
}

}
