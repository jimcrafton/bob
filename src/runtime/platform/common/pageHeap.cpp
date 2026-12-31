#include "abi.h"
#include "atomics.h"
#include "intrinsics.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <cstring>

// platform.h's block functions as a size-class allocator over pages from
// platformAllocatePages (design §6.2, §6.4; docs/porting.md, docs/benchmarks.md
// "The object heap"). Shared by every platform that has a page source.
//
// - Small and medium blocks (up to 256 KB) have no header. They're carved from
//   chunks of whole slots (64 KB, or 256 KB with 16 KB pages) inside slot-aligned regions. A slot map with one
//   entry per slot gives a block's size class and how far back its chunk starts.
// - Classes are 16-byte steps up to 128, then four per power of two, so a block
//   wastes under a fifth of itself.
// - A chunk starts with a small header: its owner, class, how many of its blocks
//   are live, its own free list, and a lock-free list of blocks other threads freed.
// - Each thread has a heap of its own (in its ThreadState): per class, the chunk it
//   allocates from, all its chunks, and those with free blocks. Its own frees need
//   no lock. Another thread's free goes on the chunk's remote list and flags the
//   class, and the owner collects those lists when it runs out.
// - A chunk whose blocks are all free goes to a shared pool, where any class or
//   thread can reuse it. Past `poolKeep` bytes of pooled chunks (adaptive, below), a
//   chunk's pages (all but the first, which holds its header) are decommitted, so
//   the memory goes back to the OS. A heap whose thread ends passes to the next thread.
// - Regions, the slot map, the pool and the heaps themselves are shared, under
//   one lock taken once per chunk at most; interrupt handlers can't allocate (§6.8).
// - Large blocks are page runs of their own with a 16-byte header, freed to the
//   page source at once; their slots aren't in the map.
// - Every block is zeroed before it's handed out.
// - A block's size (platformBlockSize) is what it can hold: its class, or its pages.

namespace {

using namespace bob::runtime;
namespace atomic = bob::runtime::atomic;

constexpr uint64_t pageSize = bob::abi::platformPageSize;
// A slot is 16 pages: a free chunk keeps its first page, which should stay a small part of it.
constexpr uint64_t slotSize = pageSize * 16;
constexpr uint64_t slotShift = slotSize == uint64_t(64) * 1024 ? 16 : 18;
static_assert(slotSize == uint64_t(1) << slotShift);
constexpr uint32_t classCount = 52;
constexpr uint64_t largestClass = uint64_t(256) * 1024;
constexpr uint32_t largeMagic = 0xB0B0B10Cu;
constexpr uint64_t chunkHeaderSize = 128;
constexpr uint32_t maxChunkSlots = 17;
constexpr uint64_t poolKeepMax = uint64_t(256) << 20;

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
    uint32_t exponent = bob::runtime::intrinsic::highestBit64(n);
    return 8 + (exponent - 7) * 4 + static_cast<uint32_t>((n >> (exponent - 2)) & 3);
}

// A chunk holds its header and a class's blocks: one slot, or enough slots for four blocks.
uint64_t chunkBytes(uint32_t sizeClass)
{
    uint64_t needed = chunkHeaderSize + classSize(sizeClass) * 4;
    return needed <= slotSize ? slotSize : (needed + slotSize - 1) / slotSize * slotSize;
}

struct ThreadHeap;

struct Chunk {
    ThreadHeap* heap;
    uint32_t sizeClass;
    uint32_t slots;
    uint64_t live;
    FreeBlock* freeList;
    uint8_t* next;
    uint8_t* end;
    // In the heap's list of all its chunks of this class, and in its list of those with free blocks.
    Chunk* previous;
    Chunk* following;
    Chunk* availablePrevious;
    Chunk* availableNext;
    Chunk* nextPooled;
    bool available;
    // Blocks not yet handed out are zero (a fresh chunk from a region).
    bool zeroed;
    bool decommitted;
    void* volatile remote;
};
static_assert(sizeof(Chunk) <= chunkHeaderSize);

// One thread's allocator, per class.
struct ThreadHeap {
    ThreadHeap* nextIdle;
    Chunk* current[classCount];
    Chunk* chunks[classCount];
    Chunk* available[classCount];
    // Set by another thread's free: some chunk of the class has a remote list to collect.
    volatile uint32_t remotePending[classCount];
};

// Shared state, under `heapLock`.
SpinLock heapLock;
ThreadHeap* idleHeaps = nullptr;
Chunk* pooled[maxChunkSlots + 1];
uint64_t pooledCommitted = 0;
// How many bytes of pooled chunks stay committed. It starts at 4 MB and grows by
// each chunk the program needs again after it was decommitted (up to poolKeepMax),
// so a program whose memory falls and rises in cycles pays the page faults once,
// while one that frees and moves on gives the memory back (glibc's adaptive trim
// threshold works the same way).
uint64_t poolKeep = uint64_t(4) << 20;

// The slot map: per 4 GB window of addresses, a table of one entry per slot,
// `slots back to the chunk's start << 8 | class + 1` (0: not a chunk). Programs touch
// few windows. A window, once published, never changes, so lookups need no lock.
struct Window {
    uint64_t key;
    uint32_t* entries;
};
constexpr uint32_t windowCount = 64;
constexpr uint64_t windowSlots = (uint64_t(1) << 32) / slotSize;
constexpr uint64_t windowTableBytes = windowSlots * sizeof(uint32_t);
static_assert(windowTableBytes % pageSize == 0);
Window windows[windowCount];
volatile uint32_t windowsUsed = 0;
Window* volatile lastWindow = nullptr;

uint32_t* windowFor(uint64_t address, bool create)
{
    uint64_t key = address >> 32;
    Window* last = atomic::load(&lastWindow);
    if (last != nullptr && last->key == key) {
        return last->entries;
    }
    uint32_t used = atomic::load(&windowsUsed);
    for (uint32_t i = 0; i < used; ++i) {
        if (windows[i].key == key) {
            atomic::store(&lastWindow, &windows[i]);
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
    atomic::store(&windowsUsed, used + 1);
    return entries;
}

uint32_t slotEntry(const void* block)
{
    auto address = reinterpret_cast<uint64_t>(block);
    const uint32_t* entries = windowFor(address, false);
    return entries != nullptr ? entries[(address >> slotShift) & (windowSlots - 1)] : 0;
}

Chunk* chunkOf(const void* block, uint32_t entry)
{
    uint64_t slot = reinterpret_cast<uint64_t>(block) & ~(slotSize - 1);
    return reinterpret_cast<Chunk*>(slot - uint64_t(entry >> 8) * slotSize);
}

// Regions: slot-aligned runs that chunks are cut from, growing as the program does.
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

// Called with heapLock held: a pooled chunk of `slots` slots, recommitted if need be.
Chunk* takePooled(uint32_t slots)
{
    Chunk* chunk = pooled[slots];
    if (chunk == nullptr) {
        return nullptr;
    }
    uint64_t bytes = uint64_t(slots) * slotSize;
    if (chunk->decommitted && !platformRecommitPages(reinterpret_cast<uint8_t*>(chunk) + pageSize, (bytes - pageSize) / pageSize)) {
        return nullptr;
    }
    pooled[slots] = chunk->nextPooled;
    if (chunk->decommitted) {
        poolKeep = poolKeep + bytes < poolKeepMax ? poolKeep + bytes : poolKeepMax;
    }
    else {
        pooledCommitted -= bytes;
    }
    return chunk;
}

Chunk* newChunk(ThreadHeap* heap, uint32_t sizeClass)
{
    uint64_t bytes = chunkBytes(sizeClass);
    auto slots = static_cast<uint32_t>(bytes / slotSize);
    LockScope scope(heapLock);
    Chunk* chunk = takePooled(slots);
    bool fresh = chunk == nullptr;
    // Recommitted pages arrive zeroed; only the first page (the header's, never decommitted) is stale.
    bool clean = fresh || chunk->decommitted;
    if (!fresh && chunk->decommitted) {
        std::memset(chunk, 0, static_cast<size_t>(pageSize));
    }
    if (fresh) {
        if (static_cast<uint64_t>(regionEnd - regionNext) < bytes && !newRegion(bytes)) {
            return nullptr;
        }
        chunk = reinterpret_cast<Chunk*>(regionNext);
    }
    for (uint32_t i = 0; i < slots; ++i) {
        uint64_t address = reinterpret_cast<uint64_t>(chunk) + uint64_t(i) * slotSize;
        uint32_t* entries = windowFor(address, true);
        if (entries == nullptr) {
            return nullptr;
        }
        entries[(address >> slotShift) & (windowSlots - 1)] = i << 8 | (sizeClass + 1);
    }
    if (fresh) {
        regionNext += bytes;
    }
    auto* base = reinterpret_cast<uint8_t*>(chunk);
    std::memset(chunk, 0, sizeof(Chunk));
    chunk->heap = heap;
    chunk->sizeClass = sizeClass;
    chunk->slots = slots;
    chunk->next = base + chunkHeaderSize;
    chunk->end = base + bytes;
    chunk->zeroed = clean;
    chunk->following = heap->chunks[sizeClass];
    if (chunk->following != nullptr) {
        chunk->following->previous = chunk;
    }
    heap->chunks[sizeClass] = chunk;
    return chunk;
}

void removeAvailable(ThreadHeap* heap, Chunk* chunk)
{
    if (!chunk->available) {
        return;
    }
    if (chunk->availablePrevious != nullptr) {
        chunk->availablePrevious->availableNext = chunk->availableNext;
    }
    else {
        heap->available[chunk->sizeClass] = chunk->availableNext;
    }
    if (chunk->availableNext != nullptr) {
        chunk->availableNext->availablePrevious = chunk->availablePrevious;
    }
    chunk->available = false;
    chunk->availablePrevious = nullptr;
    chunk->availableNext = nullptr;
}

void addAvailable(ThreadHeap* heap, Chunk* chunk)
{
    if (chunk->available) {
        return;
    }
    chunk->available = true;
    chunk->availablePrevious = nullptr;
    chunk->availableNext = heap->available[chunk->sizeClass];
    if (chunk->availableNext != nullptr) {
        chunk->availableNext->availablePrevious = chunk;
    }
    heap->available[chunk->sizeClass] = chunk;
}

// Every block is free: the chunk leaves its heap for the pool.
void releaseChunk(ThreadHeap* heap, Chunk* chunk)
{
    uint32_t sizeClass = chunk->sizeClass;
    removeAvailable(heap, chunk);
    if (chunk->previous != nullptr) {
        chunk->previous->following = chunk->following;
    }
    else {
        heap->chunks[sizeClass] = chunk->following;
    }
    if (chunk->following != nullptr) {
        chunk->following->previous = chunk->previous;
    }
    if (heap->current[sizeClass] == chunk) {
        heap->current[sizeClass] = nullptr;
    }
    uint64_t bytes = uint64_t(chunk->slots) * slotSize;
    LockScope scope(heapLock);
    chunk->heap = nullptr;
    chunk->decommitted = false;
    if (pooledCommitted + bytes > poolKeep) {
        chunk->decommitted = platformDecommitPages(reinterpret_cast<uint8_t*>(chunk) + pageSize, (bytes - pageSize) / pageSize);
    }
    if (!chunk->decommitted) {
        pooledCommitted += bytes;
    }
    chunk->nextPooled = pooled[chunk->slots];
    pooled[chunk->slots] = chunk;
}

// Moves the blocks other threads freed onto the chunk's own list.
void collectRemote(Chunk* chunk)
{
    auto* list = static_cast<FreeBlock*>(atomic::exchangePointer(&chunk->remote, nullptr));
    if (list == nullptr) {
        return;
    }
    uint64_t count = 1;
    FreeBlock* tail = list;
    while (tail->next != nullptr) {
        tail = tail->next;
        ++count;
    }
    tail->next = chunk->freeList;
    chunk->freeList = list;
    chunk->live -= count;
}

// Collects every chunk of the class that other threads freed blocks into.
void collectClass(ThreadHeap* heap, uint32_t sizeClass)
{
    // A full barrier: a plain store could land after the reads of `remote` below and
    // erase a flag a remote free set after they ran.
    atomic::exchange(&heap->remotePending[sizeClass], 0);
    for (Chunk* chunk = heap->chunks[sizeClass]; chunk != nullptr;) {
        Chunk* following = chunk->following;
        if (atomic::load(&chunk->remote) != nullptr) {
            collectRemote(chunk);
            if (chunk != heap->current[sizeClass]) {
                if (chunk->live == 0) {
                    releaseChunk(heap, chunk);
                }
                else {
                    addAvailable(heap, chunk);
                }
            }
        }
        chunk = following;
    }
}

bool hasRoom(const Chunk* chunk)
{
    return chunk->freeList != nullptr || static_cast<uint64_t>(chunk->end - chunk->next) >= classSize(chunk->sizeClass);
}

// A chunk to allocate from: one with free blocks, else a new one.
bool refill(ThreadHeap* heap, uint32_t sizeClass)
{
    if (atomic::load(&heap->remotePending[sizeClass]) != 0) {
        collectClass(heap, sizeClass);
    }
    while (Chunk* chunk = heap->available[sizeClass]) {
        removeAvailable(heap, chunk);
        if (hasRoom(chunk)) {
            heap->current[sizeClass] = chunk;
            return true;
        }
    }
    Chunk* chunk = newChunk(heap, sizeClass);
    if (chunk == nullptr) {
        return false;
    }
    heap->current[sizeClass] = chunk;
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
    return static_cast<ThreadHeap*>(platformAllocatePages((sizeof(ThreadHeap) + pageSize - 1) / pageSize));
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
    for (;;) {
        Chunk* chunk = heap->current[sizeClass];
        if (chunk != nullptr) {
            if (FreeBlock* block = chunk->freeList) {
                chunk->freeList = block->next;
                ++chunk->live;
                std::memset(block, 0, static_cast<size_t>(size));
                return block;
            }
            if (static_cast<uint64_t>(chunk->end - chunk->next) >= size) {
                void* block = chunk->next;
                chunk->next += size;
                ++chunk->live;
                if (!chunk->zeroed) {
                    std::memset(block, 0, static_cast<size_t>(size));
                }
                return block;
            }
            if (atomic::load(&chunk->remote) != nullptr) {
                collectRemote(chunk);
                continue;
            }
        }
        if (!refill(heap, sizeClass)) {
            return nullptr;
        }
    }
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
    Chunk* chunk = chunkOf(block, entry);
    ThreadHeap* owner = chunk->heap;
    auto* free = static_cast<FreeBlock*>(block);
    if (owner == currentThreadState()->heap) {
        free->next = chunk->freeList;
        chunk->freeList = free;
        --chunk->live;
        if (chunk != owner->current[chunk->sizeClass]) {
            if (chunk->live == 0) {
                releaseChunk(owner, chunk);
            }
            else {
                addAvailable(owner, chunk);
            }
        }
        return;
    }
    // Read first: once the block is pushed the owner may collect it and pool the chunk.
    uint32_t sizeClass = chunk->sizeClass;
    void* head = atomic::load(&chunk->remote);
    for (;;) {
        free->next = static_cast<FreeBlock*>(head);
        void* seen = atomic::compareExchangePointer(&chunk->remote, head, free);
        if (seen == head) {
            break;
        }
        head = seen;
    }
    atomic::store(&owner->remotePending[sizeClass], 1u);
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

// The ending thread still owns its heap here: what other threads freed into it is
// collected, chunks left empty go to the pool, and the heap waits for the next thread.
void platformReleaseThreadHeap(void* heap)
{
    if (heap == nullptr) {
        return;
    }
    auto* ended = static_cast<ThreadHeap*>(heap);
    for (uint32_t sizeClass = 0; sizeClass < classCount; ++sizeClass) {
        ended->current[sizeClass] = nullptr;
        atomic::store(&ended->remotePending[sizeClass], 0u);
        for (Chunk* chunk = ended->chunks[sizeClass]; chunk != nullptr;) {
            Chunk* following = chunk->following;
            collectRemote(chunk);
            if (chunk->live == 0) {
                releaseChunk(ended, chunk);
            }
            else if (hasRoom(chunk)) {
                addAvailable(ended, chunk);
            }
            chunk = following;
        }
    }
    LockScope scope(heapLock);
    ended->nextIdle = idleHeaps;
    idleHeaps = ended;
}

}
