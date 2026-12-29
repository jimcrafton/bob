#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "platform.h"

// What runtimeTests.cpp runs: the first argument picks what it does.
namespace {

int32_t startedBy = 0;

uint64_t lengthOf(const char* text)
{
    uint64_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

void print(const char* text)
{
    bobRuntimeWrite(1, reinterpret_cast<const uint8_t*>(text), lengthOf(text));
}

void print(const BobStr& s)
{
    bobRuntimeWrite(1, bobStrBytes(&s), bobStrCount(&s));
}

bool is(const BobStr& s, const char* text)
{
    BobStr other{nullptr, 0};
    bobStringFromBytes(reinterpret_cast<const uint8_t*>(text), lengthOf(text), &other);
    return bobStringEquals(&s, &other);   // only short names, which own nothing
}

bool allZero(const uint8_t* bytes, uint64_t from, uint64_t to)
{
    for (uint64_t i = from; i < to; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

void fill(uint8_t* bytes, uint64_t from, uint64_t to)
{
    for (uint64_t i = from; i < to; ++i) {
        bytes[i] = static_cast<uint8_t>(i * 7 + 1);
    }
}

bool filled(const uint8_t* bytes, uint64_t to)
{
    for (uint64_t i = 0; i < to; ++i) {
        if (bytes[i] != static_cast<uint8_t>(i * 7 + 1)) {
            return false;
        }
    }
    return true;
}

// A large block grows through mremap, keeping its bytes, with zeros after them. The run in between makes
// the first one move.
bool largeBlocksGrow()
{
    using namespace bob::runtime;
    uint64_t size = 300 * 1024;
    auto* block = static_cast<uint8_t*>(platformAllocate(size));
    if (block == nullptr || !allZero(block, 0, size)) {
        return false;
    }
    fill(block, 0, size);
    for (int i = 0; i < 6; ++i) {
        void* neighbour = platformAllocate(300 * 1024);
        const uint64_t held = platformBlockSize(block);
        fill(block, size, held);
        size = held * 3;
        block = static_cast<uint8_t*>(platformReallocate(block, size));
        if (neighbour == nullptr || block == nullptr || !filled(block, held) || !allZero(block, held, size)) {
            return false;
        }
        fill(block, held, size);
        platformFree(neighbour);
    }
    platformFree(block);
    return true;
}

// Enough of one size to fill more chunks than the pool keeps, dirty when they're freed: the next ones are
// zeroed, whether their pages were given back or not.
bool blocksAreZeroed()
{
    using namespace bob::runtime;
    constexpr int count = 4000;
    constexpr uint64_t size = 16 * 1024;
    auto** blocks = static_cast<uint8_t**>(platformAllocate(count * sizeof(uint8_t*)));
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < count; ++i) {
            blocks[i] = static_cast<uint8_t*>(platformAllocate(size));
            if (blocks[i] == nullptr || reinterpret_cast<uint64_t>(blocks[i]) % 16 != 0 || !allZero(blocks[i], 0, size)) {
                return false;
            }
            fill(blocks[i], 0, size);
        }
        for (int i = 0; i < count; ++i) {
            platformFree(blocks[i]);
        }
    }
    platformFree(blocks);
    return true;
}

bool pagesComeBackZeroed()
{
    using namespace bob::runtime;
    constexpr uint64_t page = bob::abi::platformPageSize;
    auto* pages = static_cast<uint8_t*>(platformAllocatePages(4));
    fill(pages, 0, page * 4);
    if (!platformDecommitPages(pages + page, 2) || !platformRecommitPages(pages + page, 2)) {
        return false;
    }
    const bool good = filled(pages, page) && allZero(pages, page, page * 3) && pages[page * 3] == static_cast<uint8_t>(page * 3 * 7 + 1);
    platformFreePages(pages, 4);
    return good;
}

bool tooMuchIsRefused()
{
    using namespace bob::runtime;
    auto* block = static_cast<uint8_t*>(platformAllocate(300 * 1024));
    block[5] = 9;
    const bool good = platformAllocate(uint64_t(1) << 50) == nullptr && platformReallocate(block, uint64_t(1) << 50) == nullptr && block[5] == 9;
    platformFree(block);
    return good;
}

// libc's start-up runs the first; `exit` runs the second, and a trap's `_exit` doesn't.
__attribute__((constructor)) void begin()
{
    startedBy = 1;
}

__attribute__((destructor)) void end()
{
    print("cleaned up\n");
}

}

extern "C" int32_t bobMain(void* arguments)
{
    const auto* array = static_cast<const BobArray*>(arguments);
    if (array == nullptr) {
        print("no arguments\n");
        return startedBy == 1 ? 0 : 1;
    }
    const auto* args = reinterpret_cast<const BobStr*>(array + 1);
    if (is(args[0], "arguments")) {
        for (uint64_t i = 1; i < array->count; ++i) {
            print("[");
            print(args[i]);
            print("]");
        }
        print("\n");
        return 0;
    }
    if (is(args[0], "result")) {
        return 42;
    }
    if (is(args[0], "trap")) {
        print("before\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::indexOutOfRange));
    }
    if (is(args[0], "leak")) {
        BobStr lost{nullptr, 0};
        const char* text = "a string too long to be kept inline";
        bobStringFromBytes(reinterpret_cast<const uint8_t*>(text), lengthOf(text), &lost);
        return 3;
    }
    if (is(args[0], "write")) {
        static uint8_t bytes[1 << 20];
        for (uint8_t& b : bytes) {
            b = 'x';
        }
        bobRuntimeWrite(1, bytes, sizeof(bytes));
        return 7;
    }
    if (is(args[0], "memory")) {
        return !largeBlocksGrow() ? 1 : !blocksAreZeroed() ? 2 : !pagesComeBackZeroed() ? 3 : !tooMuchIsRefused() ? 4 : 0;
    }
    return 99;
}
