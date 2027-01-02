// No build uses this file yet: P34-03 adopts it (docs/bob-security-test-tools-plan-2026-12-31.md).
//
// Host heap over the C allocator, so AddressSanitizer's redzones and quarantine cover bob's own blocks
// (roadmap P34-03). Drop-in for pageHeap.cpp in a host ASan/UBSan build.
#include "platform.h"
#include <cstdlib>
#include <cstring>
#include <malloc.h>

namespace bob::runtime {
void* platformAllocate(uint64_t size) { return std::calloc(1, size ? size : 1); }
uint64_t platformBlockSize(void* block) { return malloc_usable_size(block); }
void platformFree(void* block) { std::free(block); }
void* platformReallocate(void* block, uint64_t size)
{
    uint64_t old = block ? malloc_usable_size(block) : 0;
    void* grown = std::realloc(block, size ? size : 1);
    if (grown && size > old) {
        std::memset(static_cast<char*>(grown) + old, 0, size - old);   // the runtime requires growth zeroed
    }
    return grown;
}
void platformReleaseThreadHeap(void*) {}
}
