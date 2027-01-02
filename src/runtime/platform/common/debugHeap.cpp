// No build uses this file yet: P34-02 adopts it (docs/bob-security-test-tools-plan-2026-12-31.md).
//
// A debugging heap for bob's runtime: drop-in for platform/common/pageHeap.cpp in a host/debug build
// (NOT freestanding — it uses mmap/mprotect). Every object block gets its own pages and ends flush against
// a PROT_NONE guard page, and a freed block's pages are unmapped (poisoned), never reused. So a read or
// write past the end of a block, or any use of a freed block, is a hard fault at the instruction that does
// it, with poison-on-free and no reuse (roadmap P34-02). Select it with a build flag in place of pageHeap.
#include "abi.h"
#include "platform.h"

#include <sys/mman.h>
#include <cstdint>
#include <cstring>

namespace bob::runtime {

namespace {

constexpr uint64_t page = abi::platformPageSize;   // 4096
constexpr uint64_t guardMagic = 0xB0BDEB06B0BDEB06ull;

// Kept in the page just before the block, so the block itself is flush against the trailing guard.
struct Header {
    uint64_t size;    // bytes the caller asked for (rounded up to 16)
    uint64_t pages;   // total pages mapped for this allocation
    uint64_t magic;
};

Header* headerOf(void* block)
{
    uint64_t base = reinterpret_cast<uint64_t>(block) & ~(page - 1);
    return reinterpret_cast<Header*>(base - page);
}

}

void* platformAllocate(uint64_t size)
{
    uint64_t rounded = (size + 15) & ~uint64_t(15);
    if (rounded < size) {
        return nullptr;   // overflow
    }
    uint64_t dataPages = rounded == 0 ? 1 : (rounded + page - 1) / page;
    uint64_t total = dataPages + 2;   // one leading header page, one trailing guard page
    if (total < dataPages) {
        return nullptr;
    }
    auto* run = static_cast<uint8_t*>(mmap(nullptr, total * page, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    if (run == MAP_FAILED) {
        return nullptr;
    }
    // The trailing page faults on any access: a one-byte overrun is caught.
    mprotect(run + (dataPages + 1) * page, page, PROT_NONE);
    // Place the block so its end is flush against that guard page.
    uint8_t* block = run + (dataPages + 1) * page - rounded;
    if (rounded == 0) {
        block = run + page;
    }
    *reinterpret_cast<Header*>(run) = {rounded, total, guardMagic};
    // mmap gives zeroed pages, as the runtime requires.
    return block;
}

uint64_t platformBlockSize(void* block)
{
    return headerOf(block)->size;
}

void platformFree(void* block)
{
    if (block == nullptr) {
        return;
    }
    Header* header = headerOf(block);
    if (header->magic != guardMagic) {
        __builtin_trap();   // double free, or a pointer that didn't come from here
    }
    header->magic = 0;      // poison, so a second free trips the check above
    // Unmap the whole run: any later read or write of this block now faults.
    munmap(header, header->pages * page);
}

void* platformReallocate(void* block, uint64_t size)
{
    void* grown = platformAllocate(size);
    if (grown == nullptr) {
        return nullptr;
    }
    if (block != nullptr) {
        uint64_t old = platformBlockSize(block);
        std::memcpy(grown, block, old < size ? old : size);
        platformFree(block);
    }
    return grown;
}

void platformReleaseThreadHeap(void*)
{
}

}
