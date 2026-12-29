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

// bob_msgSend leaves every argument as it was: in registers, on the stack, and %al, which variadic calls use.
struct Receiver {
    BobClass* isa;
    int64_t calls;
};

constexpr double halves[] = {0.5, 1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5};

bool take(Receiver* self, const char* selector, int64_t a, int64_t b, int64_t c, int64_t d, double x0, double x1, double x2, double x3,
          double x4, double x5, double x6, double x7, int64_t e, double x8)
{
    ++self->calls;
    return *selector == 't' && a == 1 && b == 2 && c == 3 && d == 4 && x0 == halves[0] && x1 == halves[1] && x2 == halves[2] &&
           x3 == halves[3] && x4 == halves[4] && x5 == halves[5] && x6 == halves[6] && x7 == halves[7] && e == 5 && x8 == 8.5;
}

int64_t other(Receiver*, const char*)
{
    return 77;
}

// Answers the caller's %rax.
__attribute__((naked)) uint64_t raxOf(Receiver*, const char*)
{
    asm("ret");
}

__attribute__((naked)) uint64_t sendWithRax(Receiver*, const char*, uint64_t)
{
    asm("movq %rdx, %rax\n\tjmp bob_msgSend");
}

// Selectors 512 bytes apart share a slot of the 64-entry cache, so the probe has to go past the others.
alignas(8) char selectors[4 * 512 + 1];
const BobMethodEntry baseMethods[] = {{selectors, reinterpret_cast<void*>(&take)}, {selectors + 512, reinterpret_cast<void*>(&other)}};
const BobMethodEntry derivedMethods[] = {{selectors + 1024, reinterpret_cast<void*>(&raxOf)}};
BobClass base = {.superclass = nullptr, .name = nullptr, .instanceSize = 16, .destroy = nullptr, .methods = baseMethods, .methodCount = 2,
                 .conformanceCount = 0, .cache = nullptr, .conformances = nullptr, .meta = nullptr, .identity = nullptr, .classTable = nullptr};
BobClass derived = {.superclass = &base, .name = nullptr, .instanceSize = 16, .destroy = nullptr, .methods = derivedMethods, .methodCount = 1,
                    .conformanceCount = 0, .cache = nullptr, .conformances = nullptr, .meta = nullptr, .identity = nullptr, .classTable = nullptr};

void nameSelectors()
{
    for (int i = 0; i < 4; ++i) {
        selectors[i * 512] = "torx"[i];
    }
}

bool sendsReachTheirMethods()
{
    nameSelectors();
    Receiver receiver = {&derived, 0};
    auto send = reinterpret_cast<decltype(&take)>(&bob_msgSend);
    auto sendOther = reinterpret_cast<decltype(&other)>(&bob_msgSend);
    constexpr uint64_t rax = 0x123456789ABCDEF0;
    for (int64_t round = 1; round <= 3; ++round) {   // the first fills the cache, the others hit it
        if (!send(&receiver, selectors, 1, 2, 3, 4, halves[0], halves[1], halves[2], halves[3], halves[4], halves[5], halves[6], halves[7], 5, 8.5) ||
            receiver.calls != round || sendOther(&receiver, selectors + 512) != 77 || sendWithRax(&receiver, selectors + 1024, rax) != rax) {
            return false;
        }
    }
    return derived.cache != nullptr && base.cache == nullptr;
}

// Two entries as generated code writes them (codegenReflection.cpp), with a zero, which the walk skips.
struct Name {
    BobObjectHeader header;
    uint64_t byteCount;
    char bytes[16];
};
const Name shortName = {{}, 6, "Listed"};
const Name longName = {{}, 11, "unit.Listed"};
const BobClassMeta listedMeta = {.fields = nullptr, .fieldCount = 0, .messages = nullptr, .messageCount = 0, .protocols = nullptr, .protocolCount = 0,
                                 .qualifiedName = reinterpret_cast<const BobString*>(&longName), .create = nullptr, .level = 3, .reserved = 0};
const BobClass listed = {.superclass = nullptr, .name = reinterpret_cast<const BobString*>(&shortName), .instanceSize = 16, .destroy = nullptr,
                         .methods = nullptr, .methodCount = 0, .conformanceCount = 0, .cache = nullptr, .conformances = nullptr,
                         .meta = &listedMeta, .identity = nullptr, .classTable = nullptr};
__attribute__((section("bobcls"), used, retain)) const BobClass* const zeroEntry = nullptr;
__attribute__((section("bobcls"), used, retain)) const BobClass* const listedEntry = &listed;

const BobClass* classNamed(const char* text)
{
    BobStr name{nullptr, 0};
    bobStringFromBytes(reinterpret_cast<const uint8_t*>(text), lengthOf(text), &name);   // short: owns nothing
    return bobClassNamed(&name);
}

bool classesAreListed()
{
    return classNamed("Listed") == &listed && classNamed("unit.Listed") == &listed && classNamed("Missing") == nullptr;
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
    if (is(args[0], "classes")) {
        return !sendsReachTheirMethods() ? 1 : !classesAreListed() ? 2 : 0;
    }
    if (is(args[0], "unknown")) {
        nameSelectors();
        Receiver receiver = {&derived, 0};
        reinterpret_cast<decltype(&other)>(&bob_msgSend)(&receiver, selectors + 1536);
    }
    return 99;
}
