#include "platform.h"

#include <malloc/malloc.h>
#include <stdlib.h>

// platform.h's block functions straight on malloc, as win64/win64HeapBlocks.cpp has them on the process heap: for
// bobrtHosted, where compile-time code runs on worker threads.
namespace bob::runtime {

namespace {

void clear(void* block, uint64_t from, uint64_t to)
{
    auto* bytes = static_cast<uint8_t*>(block);
    for (uint64_t i = from; i < to; ++i) {
        bytes[i] = 0;
    }
}

}

// calloc clears the bytes asked for; all of the block is the caller's.
void* platformAllocate(uint64_t size)
{
    void* block = calloc(1, static_cast<size_t>(size));
    if (block != nullptr) {
        clear(block, size, malloc_size(block));
    }
    return block;
}

void* platformReallocate(void* block, uint64_t size)
{
    const uint64_t before = malloc_size(block);
    void* grown = realloc(block, static_cast<size_t>(size));
    if (grown != nullptr) {
        clear(grown, before < size ? before : size, malloc_size(grown));
    }
    return grown;
}

uint64_t platformBlockSize(void* block)
{
    return malloc_size(block);
}

void platformFree(void* block)
{
    free(block);
}

// One shared heap: nothing is kept per thread.
void platformReleaseThreadHeap(void*)
{
}

}
