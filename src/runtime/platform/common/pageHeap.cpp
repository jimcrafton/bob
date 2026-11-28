#include "abi.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <cstring>

// platform.h's block functions as a size-class allocator over whole pages from
// platformAllocatePages (design §6.2, §6.4; docs/porting.md). Shared by every
// platform that has a page source: the freestanding hooks, mmap, VirtualAlloc.
// One lock around each call, taken only once a task has started a second
// thread; interrupt handlers can't allocate (§6.8), so nothing re-enters it.

namespace {

struct BlockHeader {
    uint64_t size;
    uint32_t sizeClass;
    uint32_t magic;
};
static_assert(sizeof(BlockHeader) == 16);

struct FreeBlock {
    FreeBlock* next;
};

constexpr uint64_t pageSize = bob::abi::platformPageSize;
constexpr uint32_t classCount = 8;
constexpr uint64_t smallestBlock = 32;
constexpr uint64_t largestBlock = smallestBlock << (classCount - 1);
static_assert(largestBlock == pageSize);
constexpr uint32_t largeClass = 0xFFFFFFFFu;
constexpr uint32_t blockMagic = 0xB0B0B10Cu;
constexpr uint64_t chunkPages = 16;

FreeBlock* freeLists[classCount];

// Free once the program has a second thread (runtimeInternal.h).
bob::runtime::SpinLock heapLock;

void zeroBytes(void* start, uint64_t count)
{
    std::memset(start, 0, static_cast<size_t>(count));
}

uint64_t pagesFor(uint64_t total)
{
    return (total + pageSize - 1) / pageSize;
}

uint64_t capacityOf(const BlockHeader* header)
{
    if (header->sizeClass == largeClass) {
        return pagesFor(header->size + sizeof(BlockHeader)) * pageSize - sizeof(BlockHeader);
    }
    return (smallestBlock << header->sizeClass) - sizeof(BlockHeader);
}

bool refill(uint32_t sizeClass)
{
    auto* pages = static_cast<uint8_t*>(bob::runtime::platformAllocatePages(chunkPages));
    if (pages == nullptr) {
        return false;
    }
    uint64_t blockSize = smallestBlock << sizeClass;
    for (uint64_t offset = 0; offset + blockSize <= chunkPages * pageSize; offset += blockSize) {
        auto* block = reinterpret_cast<FreeBlock*>(pages + offset);
        block->next = freeLists[sizeClass];
        freeLists[sizeClass] = block;
    }
    return true;
}

BlockHeader* headerOf(void* block)
{
    return static_cast<BlockHeader*>(block) - 1;
}

}

namespace {

using namespace bob::runtime;

// Small blocks are zeroed as they leave a free list (they may have been used);
// large runs come zeroed from the page source.
void* allocateBlock(uint64_t size)
{
    uint64_t total = size + sizeof(BlockHeader);
    if (total < size) {
        return nullptr;
    }
    BlockHeader* header = nullptr;
    if (total <= largestBlock) {
        uint32_t sizeClass = 0;
        while ((smallestBlock << sizeClass) < total) {
            ++sizeClass;
        }
        if (freeLists[sizeClass] == nullptr && !refill(sizeClass)) {
            return nullptr;
        }
        FreeBlock* block = freeLists[sizeClass];
        freeLists[sizeClass] = block->next;
        zeroBytes(block, total);
        header = reinterpret_cast<BlockHeader*>(block);
        header->sizeClass = sizeClass;
    }
    else {
        uint64_t pages = pagesFor(total);
        header = static_cast<BlockHeader*>(platformAllocatePages(pages));
        if (header == nullptr) {
            return nullptr;
        }
        header->sizeClass = largeClass;
    }
    header->size = size;
    header->magic = blockMagic;
    return header + 1;
}

void freeBlock(void* block)
{
    if (block == nullptr) {
        return;
    }
    BlockHeader* header = headerOf(block);
    header->magic = 0;
    if (header->sizeClass == largeClass) {
        platformFreePages(header, pagesFor(header->size + sizeof(BlockHeader)));
        return;
    }
    auto* free = reinterpret_cast<FreeBlock*>(header);
    free->next = freeLists[header->sizeClass];
    freeLists[header->sizeClass] = free;
}

void* reallocateBlock(void* block, uint64_t size)
{
    BlockHeader* header = headerOf(block);
    if (size <= capacityOf(header)) {
        if (size > header->size) {
            zeroBytes(static_cast<uint8_t*>(block) + header->size, size - header->size);
        }
        // A large run keeps its pages when it shrinks; its size still says how many.
        if (header->sizeClass != largeClass || pagesFor(size + sizeof(BlockHeader)) == pagesFor(header->size + sizeof(BlockHeader))) {
            header->size = size;
            return block;
        }
    }
    uint64_t total = size + sizeof(BlockHeader);
    if (header->sizeClass == largeClass && total > largestBlock && total > size) {
        uint64_t oldSize = header->size;
        uint64_t oldPages = pagesFor(oldSize + sizeof(BlockHeader));
        auto* moved = static_cast<BlockHeader*>(platformReallocatePages(header, oldPages, pagesFor(total)));
        if (moved == nullptr) {
            return nullptr;
        }
        // New pages arrive zeroed; the old run's tail past its size may not be (a shrink in place).
        uint64_t oldEnd = oldPages * pageSize - sizeof(BlockHeader);
        if (size > oldSize) {
            zeroBytes(reinterpret_cast<uint8_t*>(moved + 1) + oldSize, (size < oldEnd ? size : oldEnd) - oldSize);
        }
        moved->size = size;
        return moved + 1;
    }
    void* grown = allocateBlock(size);
    if (grown == nullptr) {
        return nullptr;
    }
    copyBytes(grown, block, header->size < size ? header->size : size);
    freeBlock(block);
    return grown;
}

}

namespace bob::runtime {

void* platformAllocate(uint64_t size)
{
    LockScope scope(heapLock);
    return allocateBlock(size);
}

void platformFree(void* block)
{
    LockScope scope(heapLock);
    freeBlock(block);
}

uint64_t platformBlockSize(void* block)
{
    return headerOf(block)->size;
}

void* platformReallocate(void* block, uint64_t size)
{
    LockScope scope(heapLock);
    return reallocateBlock(block, size);
}

}
