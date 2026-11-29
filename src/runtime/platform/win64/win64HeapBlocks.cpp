#include "platform.h"

#include <Windows.h>

// platform.h's block functions straight on the process heap, which is locked:
// for bobrtHosted, where compile-time code runs on worker threads.
namespace bob::runtime {

void* platformAllocate(uint64_t size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, static_cast<SIZE_T>(size));
}

void* platformReallocate(void* block, uint64_t size)
{
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, block, static_cast<SIZE_T>(size));
}

uint64_t platformBlockSize(void* block)
{
    return HeapSize(GetProcessHeap(), 0, block);
}

void platformFree(void* block)
{
    HeapFree(GetProcessHeap(), 0, block);
}

// One shared heap: nothing is kept per thread.
void platformReleaseThreadHeap(void*)
{
}

}
