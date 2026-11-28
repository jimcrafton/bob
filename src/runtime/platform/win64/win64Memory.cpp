#include "abi.h"
#include "platform.h"

#include <Windows.h>

// Page source for platform/common/pageHeap.cpp: the process heap. Its blocks are
// 16-byte aligned, which is all pageHeap needs; small objects then come from
// pageHeap's size-class free lists instead of a HeapAlloc each.
namespace bob::runtime {

void* platformAllocatePages(uint64_t count)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, static_cast<SIZE_T>(count * abi::platformPageSize));
}

void platformFreePages(void* pages, uint64_t)
{
    HeapFree(GetProcessHeap(), 0, pages);
}

void* platformReallocatePages(void* pages, uint64_t, uint64_t newCount)
{
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, pages, static_cast<SIZE_T>(newCount * abi::platformPageSize));
}

}
