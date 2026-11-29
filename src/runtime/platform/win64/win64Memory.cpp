#include "abi.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <Windows.h>

// Page source for platform/common/pageHeap.cpp: VirtualAlloc. Runs arrive zeroed and
// 64 KB-aligned, and pageHeap can decommit the pages of a chunk nobody uses
// (giving the memory back to Windows) and recommit them, zeroed, when it's needed again.
// Each run reserves twice its size, uncommitted, so it can grow in place.
namespace bob::runtime {

namespace {

SIZE_T bytesOf(uint64_t pages)
{
    return static_cast<SIZE_T>(pages * abi::platformPageSize);
}

}

void* platformAllocatePages(uint64_t count)
{
    void* run = VirtualAlloc(nullptr, bytesOf(count * 2), MEM_RESERVE, PAGE_NOACCESS);
    if (run == nullptr) {
        run = VirtualAlloc(nullptr, bytesOf(count), MEM_RESERVE, PAGE_NOACCESS);
    }
    if (run == nullptr || VirtualAlloc(run, bytesOf(count), MEM_COMMIT, PAGE_READWRITE) == nullptr) {
        if (run != nullptr) {
            VirtualFree(run, 0, MEM_RELEASE);
        }
        return nullptr;
    }
    return run;
}

void platformFreePages(void* pages, uint64_t)
{
    VirtualFree(pages, 0, MEM_RELEASE);
}

// In place while the run's own reservation has room (checked, so a neighbouring
// reservation is never touched); otherwise a new run and a copy.
void* platformReallocatePages(void* pages, uint64_t oldCount, uint64_t newCount)
{
    if (newCount <= oldCount) {
        return pages;
    }
    auto* next = static_cast<uint8_t*>(pages) + bytesOf(oldCount);
    MEMORY_BASIC_INFORMATION region{};
    if (VirtualQuery(next, &region, sizeof(region)) == sizeof(region) && region.AllocationBase == pages && region.State == MEM_RESERVE &&
        region.RegionSize >= bytesOf(newCount - oldCount) && VirtualAlloc(next, bytesOf(newCount - oldCount), MEM_COMMIT, PAGE_READWRITE) != nullptr) {
        return pages;
    }
    void* grown = platformAllocatePages(newCount);
    if (grown == nullptr) {
        return nullptr;
    }
    copyBytes(grown, pages, bytesOf(oldCount));
    platformFreePages(pages, oldCount);
    return grown;
}

bool platformDecommitPages(void* pages, uint64_t count)
{
    return VirtualFree(pages, bytesOf(count), MEM_DECOMMIT) != 0;
}

bool platformRecommitPages(void* pages, uint64_t count)
{
    return VirtualAlloc(pages, bytesOf(count), MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

}
