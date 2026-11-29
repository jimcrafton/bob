#include "abi.h"
#include "atomics.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <cstring>
#include <intrin.h>

// platform.h's block functions as a size-class allocator over pages from
// platformAllocatePages (design §6.2, §6.4; docs/porting.md, docs/benchmarks.md
// "The object heap"). Shared by every platform that has a page source.
//
// - Small and medium blocks (up to 256 KB) have no header. They're carved from
//   chunks of whole 64 KB slots inside 64 KB-aligned regions, and a slot map with
//   one entry per slot says which size class, and which heap, a block belongs to.
// - Classes are 16-byte steps up to 128, then four per power of two, so a block
//   wastes under a fifth of itself.
// - Each thread has a heap of its own (in its ThreadState): its free lists and
//   chunks need no lock. A block freed by another thread goes on its owner's
//   remote list for that class (a lock-free push), which the owner takes whole when
//   its own list runs out. A heap whose thread ends passes to the next thread.
// - Regions, chunks and heaps themselves come from shared state under one lock,
//   taken once per 64 KB chunk at most; interrupt handlers can't allocate (§6.8).
// - Large blocks are page runs of their own with a 16-byte header; their slots
//   aren't in the map.
// - Every block is zeroed before it's handed out (fresh pages arrive zeroed).
// - A block's size (platformBlockSize) is what it can hold: its class, or its pages.

namespace {

using namespace bob::runtime;
namespace atomic = bob::runtime::atomic;

constexpr uint64_t pageSize = bob::abi::platformPageSize;
constexpr uint64_t slotShift = 16;
constexpr uint64_t slotSize = uint64_t(1) << slotShift;
constexpr uint32_t classCount = 52;
constexpr uint64_t largestClass = uint64_t(256) * 1024;
constexpr uint32_t largeMagic = 0xB0B0B10Cu;
constexpr uint32_t maxHeaps = 4096;

struct LargeHeader {
    uint64_t pages;
    uint32_t reserved;
    uint32_t magic;
};
static_assert(sizeof(LargeHeader) == 16);

struct FreeBlock {
    FreeBlock* next;
};

constexpr uint64_t computeClassSize(uint32_t sizeClass)
{
    if (sizeClass < 8) {
        return uint64_t(sizeClass + 1) * 16;
    }
    uint32_t k = sizeClass - 8;
    uint32_t exponent = 7 + k / 4;
    return (uint64_t(1) << exponent) + uint64_t(k % 4 + 1) * (uint64_t(1) << (exponent - 2));
}

struct ClassSizes {
    uint64_t sizes[classCount];
    constexpr ClassSizes() : sizes()
    {
        for (uint32_t i = 0; i < classCount; ++i) {
            sizes[i] = computeClassSize(i);
        }
    }
};
constexpr ClassSizes classSizes;
static_assert(classSizes.sizes[classCount - 1] == largestClass);

uint64_t classSize(uint32_t sizeClass)
{
    return classSizes.sizes[sizeClass];
}

uint32_t classFor(uint64_t size)
{
    if (size <= 128) {
        return size == 0 ? 0 : static_cast<uint32_t>((size + 15) / 16 - 1);
    }
    uint64_t n = size - 1;
    unsigned long exponent = 0;
    _BitScanReverse64(&exponent, n);
    return 8 + (static_cast<uint32_t>(exponent) - 7) * 4 + static_cast<uint32_t>((n >> (exponent - 2)) & 3);
}

// A chunk holds a class's blocks: one 64 KB slot, or enough slots for four blocks.
uint64_t chunkBytes(uint32_t sizeClass)
{
    uint64_t four = classSize(sizeClass) * 4;
    return four <= slotSize ? slotSize : (four + slotSize - 1) / slotSize * slotSize;
}

// One thread's allocator. The remote lists are written by other threads, so they
// sit on cache lines of their own.
struct ThreadHeap {
    uint32_t id;
    ThreadHeap* nextIdle;
    FreeBlock* freeLists[classCount];
    uint8_t* chunkNext[classCount];
    uint8_t* chunkEnd[classCount];
    uint8_t separator[64];
    void* volatile remote[classCount];
};

// Shared state, under `heapLock`.
SpinLock heapLock;
ThreadHeap* heapsById[maxHeaps];
uint32_t heapCount = 0;
ThreadHeap* idleHeaps = nullptr;

// The slot map: per 4 GB window of addresses, a table of one entry per 64 KB slot,
// `heap id << 8 | class + 1` (0: not a chunk). Programs touch few windows. A window,
// once published, never changes, so lookups of a block's own slot need no lock.
struct Window {
    uint64_t key;
    uint32_t* entries;
};
constexpr uint32_t windowCount = 64;
constexpr uint64_t windowTableBytes = (uint64_t(1) << 16) * sizeof(uint32_t);
Window windows[windowCount];
volatile uint32_t windowsUsed = 0;
Window* volatile lastWindow = nullptr;

uint32_t* windowFor(uint64_t address, bool create)
{
    uint64_t key = address >> 32;
    Window* last = lastWindow;
    if (last != nullptr && last->key == key) {
        return last->entries;
    }
    uint32_t used = windowsUsed;
    for (uint32_t i = 0; i < used; ++i) {
        if (windows[i].key == key) {
            lastWindow = &windows[i];
            return windows[i].entries;
        }
    }
    if (!create || used == windowCount) {
        return nullptr;
    }
    auto* entries = static_cast<uint32_t*>(platformAllocatePages(windowTableBytes / pageSize));
    if (entries == nullptr) {
        return nullptr;
    }
    windows[used] = Window{key, entries};
    _ReadWriteBarrier();
    windowsUsed = used + 1;
    return entries;
}

uint32_t slotEntry(const void* block)
{
    auto address = reinterpret_cast<uint64_t>(block);
    const uint32_t* entries = windowFor(address, false);
    return entries != nullptr ? entries[(address >> slotShift) & 0xFFFF] : 0;
}

// Regions: 64 KB-aligned runs that chunks are cut from, growing as the program does.
uint8_t* regionNext = nullptr;
uint8_t* regionEnd = nullptr;
uint64_t regionTarget = uint64_t(1) << 20;
constexpr uint64_t regionLimit = uint64_t(16) << 20;

bool newRegion(uint64_t needed)
{
    uint64_t sizes[] = {regionTarget > needed ? regionTarget : needed, needed};
    for (uint64_t size : sizes) {
        uint64_t pages = (size + slotSize - pageSize) / pageSize;
        auto* run = static_cast<uint8_t*>(platformAllocatePages(pages));
        if (run == nullptr) {
            continue;
        }
        auto start = (reinterpret_cast<uint64_t>(run) + slotSize - 1) & ~(slotSize - 1);
        regionNext = reinterpret_cast<uint8_t*>(start);
        regionEnd = run + pages * pageSize;
        if (regionTarget < regionLimit) {
            regionTarget *= 2;
        }
        return true;
    }
    return false;
}

bool newChunk(ThreadHeap* heap, uint32_t sizeClass)
{
    LockScope scope(heapLock);
    uint64_t bytes = chunkBytes(sizeClass);
    if (static_cast<uint64_t>(regionEnd - regionNext) < bytes && !newRegion(bytes)) {
        return false;
    }
    uint8_t* chunk = regionNext;
    for (uint64_t offset = 0; offset < bytes; offset += slotSize) {
        uint64_t address = reinterpret_cast<uint64_t>(chunk + offset);
        uint32_t* entries = windowFor(address, true);
        if (entries == nullptr) {
            return false;
        }
        entries[(address >> slotShift) & 0xFFFF] = heap->id << 8 | (sizeClass + 1);
    }
    regionNext += bytes;
    heap->chunkNext[sizeClass] = chunk;
    heap->chunkEnd[sizeClass] = chunk + bytes;
    return true;
}

ThreadHeap* acquireHeap()
{
    LockScope scope(heapLock);
    if (ThreadHeap* idle = idleHeaps) {
        idleHeaps = idle->nextIdle;
        idle->nextIdle = nullptr;
        return idle;
    }
    if (heapCount + 1 == maxHeaps) {
        return nullptr;
    }
    auto* heap = static_cast<ThreadHeap*>(platformAllocatePages((sizeof(ThreadHeap) + pageSize - 1) / pageSize));
    if (heap == nullptr) {
        return nullptr;
    }
    heap->id = ++heapCount;
    heapsById[heap->id] = heap;
    return heap;
}

// The calling thread's heap, made (or taken over from an ended thread) on first use.
ThreadHeap* currentHeap()
{
    ThreadState* state = currentThreadState();
    auto* heap = static_cast<ThreadHeap*>(state->heap);
    if (heap == nullptr) {
        heap = acquireHeap();
        state->heap = heap;
    }
    return heap;
}

void* allocateSmall(uint32_t sizeClass)
{
    ThreadHeap* heap = currentHeap();
    if (heap == nullptr) {
        return nullptr;
    }
    uint64_t size = classSize(sizeClass);
    FreeBlock* block = heap->freeLists[sizeClass];
    if (block == nullptr && heap->remote[sizeClass] != nullptr) {
        block = static_cast<FreeBlock*>(atomic::exchangePointer(&heap->remote[sizeClass], nullptr));
    }
    if (block != nullptr) {
        heap->freeLists[sizeClass] = block->next;
        std::memset(block, 0, static_cast<size_t>(size));
        return block;
    }
    if (static_cast<uint64_t>(heap->chunkEnd[sizeClass] - heap->chunkNext[sizeClass]) < size && !newChunk(heap, sizeClass)) {
        return nullptr;
    }
    // Never handed out before: still zero from the page source.
    void* fresh = heap->chunkNext[sizeClass];
    heap->chunkNext[sizeClass] += size;
    return fresh;
}

uint64_t largePages(uint64_t size)
{
    return (size + sizeof(LargeHeader) + pageSize - 1) / pageSize;
}

void* allocateBlock(uint64_t size)
{
    if (size <= largestClass) {
        return allocateSmall(classFor(size));
    }
    if (size + sizeof(LargeHeader) < size) {
        return nullptr;
    }
    uint64_t pages = largePages(size);
    auto* header = static_cast<LargeHeader*>(platformAllocatePages(pages));
    if (header == nullptr) {
        return nullptr;
    }
    header->pages = pages;
    header->magic = largeMagic;
    return header + 1;
}

LargeHeader* largeHeaderOf(void* block)
{
    return static_cast<LargeHeader*>(block) - 1;
}

uint64_t capacityOf(void* block)
{
    uint32_t entry = slotEntry(block);
    if (entry != 0) {
        return classSize((entry & 0xFF) - 1u);
    }
    return largeHeaderOf(block)->pages * pageSize - sizeof(LargeHeader);
}

void freeBlock(void* block)
{
    if (block == nullptr) {
        return;
    }
    uint32_t entry = slotEntry(block);
    if (entry == 0) {
        LargeHeader* header = largeHeaderOf(block);
        header->magic = 0;
        platformFreePages(header, header->pages);
        return;
    }
    uint32_t sizeClass = (entry & 0xFF) - 1u;
    ThreadHeap* owner = heapsById[entry >> 8];
    auto* free = static_cast<FreeBlock*>(block);
    if (owner == currentThreadState()->heap) {
        free->next = owner->freeLists[sizeClass];
        owner->freeLists[sizeClass] = free;
        return;
    }
    void* head = owner->remote[sizeClass];
    for (;;) {
        free->next = static_cast<FreeBlock*>(head);
        void* seen = atomic::compareExchangePointer(&owner->remote[sizeClass], head, free);
        if (seen == head) {
            return;
        }
        head = seen;
    }
}

void* reallocateBlock(void* block, uint64_t size)
{
    uint64_t capacity = capacityOf(block);
    if (size <= capacity) {
        return block;
    }
    // A large run grows in place when the page source can; new pages arrive zeroed.
    if (slotEntry(block) == 0 && size > largestClass) {
        LargeHeader* header = largeHeaderOf(block);
        uint64_t pages = largePages(size);
        auto* moved = static_cast<LargeHeader*>(platformReallocatePages(header, header->pages, pages));
        if (moved == nullptr) {
            return nullptr;
        }
        moved->pages = pages;
        return moved + 1;
    }
    void* grown = allocateBlock(size);
    if (grown == nullptr) {
        return nullptr;
    }
    copyBytes(grown, block, capacity);
    freeBlock(block);
    return grown;
}

}

namespace bob::runtime {

void* platformAllocate(uint64_t size)
{
    return allocateBlock(size);
}

void platformFree(void* block)
{
    freeBlock(block);
}

// The caller owns the block, so its slot's entry and its large header are settled.
uint64_t platformBlockSize(void* block)
{
    return capacityOf(block);
}

void* platformReallocate(void* block, uint64_t size)
{
    return reallocateBlock(block, size);
}

void platformReleaseThreadHeap(void* heap)
{
    if (heap == nullptr) {
        return;
    }
    LockScope scope(heapLock);
    auto* ended = static_cast<ThreadHeap*>(heap);
    ended->nextIdle = idleHeaps;
    idleHeaps = ended;
}

}
