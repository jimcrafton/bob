#include "abi.h"
#include "platform.h"

#include <sys/mman.h>

// Page source for platform/common/pageHeap.cpp: mmap. Runs arrive zeroed and page-aligned; pageHeap aligns
// its regions itself.
namespace bob::runtime {

namespace {

size_t bytesOf(uint64_t pages)
{
    return static_cast<size_t>(pages * abi::platformPageSize);
}

}

void* platformAllocatePages(uint64_t count)
{
    void* run = mmap(nullptr, bytesOf(count), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return run == MAP_FAILED ? nullptr : run;
}

void platformFreePages(void* pages, uint64_t count)
{
    munmap(pages, bytesOf(count));
}

// In place when there's room after the run; otherwise the kernel moves the pages without copying them.
void* platformReallocatePages(void* pages, uint64_t oldCount, uint64_t newCount)
{
    void* run = mremap(pages, bytesOf(oldCount), bytesOf(newCount), MREMAP_MAYMOVE);
    return run == MAP_FAILED ? nullptr : run;
}

// Private anonymous pages read as zero after this, and come back by being used.
bool platformDecommitPages(void* pages, uint64_t count)
{
    return madvise(pages, bytesOf(count), MADV_DONTNEED) == 0;
}

bool platformRecommitPages(void*, uint64_t)
{
    return true;
}

}
