#include "abi.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <sys/mman.h>

// Page source for platform/common/pageHeap.cpp: mmap. Runs arrive zeroed and page-aligned; pageHeap aligns
// its regions itself.
namespace bob::runtime {

namespace {

size_t bytesOf(uint64_t pages)
{
    return static_cast<size_t>(pages * abi::platformPageSize);
}

void* map(void* where, uint64_t pages, int flags)
{
    void* run = mmap(where, bytesOf(pages), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | flags, -1, 0);
    return run == MAP_FAILED ? nullptr : run;
}

}

void* platformAllocatePages(uint64_t count)
{
    return map(nullptr, count, 0);
}

void platformFreePages(void* pages, uint64_t count)
{
    munmap(pages, bytesOf(count));
}

// macOS has no mremap. The new pages go after the run when there's room, which the system takes the address for;
// otherwise the run is copied.
void* platformReallocatePages(void* pages, uint64_t oldCount, uint64_t newCount)
{
    auto* oldEnd = static_cast<uint8_t*>(pages) + bytesOf(oldCount);
    if (newCount <= oldCount) {
        if (newCount < oldCount) {
            munmap(static_cast<uint8_t*>(pages) + bytesOf(newCount), bytesOf(oldCount - newCount));
        }
        return pages;
    }
    void* more = map(oldEnd, newCount - oldCount, 0);
    if (more == oldEnd) {
        return pages;
    }
    if (more != nullptr) {
        platformFreePages(more, newCount - oldCount);
    }
    void* run = platformAllocatePages(newCount);
    if (run != nullptr) {
        copyBytes(run, pages, bytesOf(oldCount));
        platformFreePages(pages, oldCount);
    }
    return run;
}

// New pages in place of the old ones: madvise's MADV_DONTNEED and MADV_FREE don't promise zeros here.
bool platformDecommitPages(void* pages, uint64_t count)
{
    return map(pages, count, MAP_FIXED) != nullptr;
}

bool platformRecommitPages(void*, uint64_t)
{
    return true;
}

}
