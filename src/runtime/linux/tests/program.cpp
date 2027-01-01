#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "atomics.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <pthread/qos.h>
#include <sys/resource.h>
#endif

// What runtimeTests.cpp runs, on Linux and on macOS: the first argument picks what it does.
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

// A large block grows (through mremap on Linux), keeping its bytes, with zeros after them. The run in between makes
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

// bob_msgSend leaves every argument as it was: in registers, on the stack, and %al, which variadic calls use
// (on arm64 x8, where a large result goes).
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

#ifdef __aarch64__
// Answers the caller's x8.
__attribute__((naked)) uint64_t raxOf(Receiver*, const char*)
{
    asm("mov x0, x8\n\tret");
}

__attribute__((naked)) uint64_t sendWithRax(Receiver*, const char*, uint64_t)
{
    asm("mov x8, x2\n\tb _bob_msgSend");
}
#else
// Answers the caller's %rax.
__attribute__((naked)) uint64_t raxOf(Receiver*, const char*)
{
    asm("ret");
}

__attribute__((naked)) uint64_t sendWithRax(Receiver*, const char*, uint64_t)
{
    asm("movq %rdx, %rax\n\tjmp bob_msgSend");
}
#endif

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

// tests/referenceCountTests.cpp tests more of this, on Windows.
bool countsStopAtTheLimit()
{
    static int destroyed = 0;
    static BobClass counted = derived;
    counted.destroy = [](void*) { ++destroyed; };
    using Add = void* (*)(void*);
    const Add ways[] = {[](void* object) { bobRetain(object); return object; }, &bobWeakLoad};
    for (const Add add : ways) {
        destroyed = 0;
        auto* object = static_cast<BobObjectHeader*>(bobAllocObject(&counted));
        object->refCount = 0x7FFFFFFE;
        add(object);
        const bool counts = object->refCount == 0x7FFFFFFF && (object->flags & bobObjectImmortal) == 0;
        for (int i = 0; i < 5; ++i) {
            add(object);
        }
        for (int i = 0; i < 10; ++i) {
            bobRelease(object);
        }
        const bool stays = object->refCount == 0x80000000 && destroyed == 0;
        object->flags = 0;
        object->refCount = 1;
        bobRelease(object);
        if (!counts || !stays || destroyed != 1) {
            return false;
        }
    }
    // Weak ones: the object goes, before the limit or after it, and the memory that stays isn't reported as a leak.
    for (int round = 0; round < 2; ++round) {
        const bool goesFirst = round == 1;
        destroyed = 0;
        auto* object = static_cast<BobObjectHeader*>(bobAllocObject(&counted));
        object->flags = ((1u << 23) - 1) << bobWeakCountShift;
        if (goesFirst) {
            bobRelease(object);
        }
        bobWeakRetain(object);
        for (int i = 0; i < 10; ++i) {
            bobWeakRelease(object);
        }
        if (!goesFirst) {
            bobRelease(object);
        }
        if ((object->flags & (bobWeakCountUnit - 1)) != (bobObjectDestroyed | bobObjectWeakStuck) || destroyed != 1 || bobWeakLoad(object) != nullptr) {
            return false;
        }
    }
    return true;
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
#ifdef __APPLE__
#define BOB_LISTED __attribute__((section("__DATA,__bobcls"), used))
#else
#define BOB_LISTED __attribute__((section("bobcls"), used, retain))
#endif
BOB_LISTED const BobClass* const zeroEntry = nullptr;
BOB_LISTED const BobClass* const listedEntry = &listed;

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

// Files, in the scratch directory args[1]: `scratch/` + name.
struct Path {
    uint8_t bytes[512];
    uint64_t count = 0;

    Path(const BobStr& directory, const char* name)
    {
        for (uint64_t i = 0; i < bobStrCount(&directory); ++i) {
            bytes[count++] = bobStrBytes(&directory)[i];
        }
        bytes[count++] = '/';
        for (uint64_t i = 0; i < lengthOf(name); ++i) {
            bytes[count++] = static_cast<uint8_t>(name[i]);
        }
    }
};

using bob::abi::FileMode;
using bob::abi::IoError;

int64_t open(const Path& path, FileMode mode, IoError& error)
{
    int32_t code = 0;
    const int64_t handle = bob::runtime::platformFileOpen(path.bytes, path.count, static_cast<int32_t>(mode), &code);
    error = static_cast<IoError>(code);
    return handle;
}

bool openFails(const Path& path, FileMode mode, IoError expected)
{
    IoError error = IoError::none;
    return open(path, mode, error) == 0 && error == expected;
}

const uint8_t* bytesOf(const char* text)
{
    return reinterpret_cast<const uint8_t*>(text);
}

// Answers the number of the first check that fails, or 0. `isRoot`: permissions don't stop it.
int32_t filesWork(const BobStr& directory, bool isRoot)
{
    using namespace bob::runtime;
    const Path notes(directory, "notes");
    IoError error = IoError::none;
    int32_t code = 0;
    uint8_t buffer[16] = {};

    // Not there: read and readWrite don't create, nor does a missing folder or a file used as one.
    if (!openFails(notes, FileMode::read, IoError::notFound) || !openFails(notes, FileMode::readWrite, IoError::notFound) ||
        !openFails(Path(directory, "none/notes"), FileMode::write, IoError::notFound)) {
        return 1;
    }
    int64_t file = open(notes, FileMode::write, error);
    if (file == 0 || !platformFileWrite(file, bytesOf("abcdef"), 6, &code) || platformFileSize(file, &code) != 6) {
        return 2;
    }
    // Reading what's open for writing.
    if (platformFileRead(file, buffer, 1, &code) != -1 || static_cast<IoError>(code) != IoError::accessDenied) {
        return 3;
    }
    platformFileClose(file);
    if (!openFails(Path(directory, "notes/inside"), FileMode::read, IoError::notFound)) {
        return 4;
    }
    file = open(notes, FileMode::append, error);
    if (file == 0 || !platformFileSeek(file, 0, &code) || !platformFileWrite(file, bytesOf("ghi"), 3, &code)) {
        return 5;
    }
    platformFileClose(file);
    file = open(notes, FileMode::readWrite, error);
    code = 0;
    if (file == 0 || !platformFileSeek(file, 5, &code) || platformFileRead(file, buffer, 16, &code) != 4 || buffer[0] != 'f' || buffer[3] != 'i' ||
        platformFileRead(file, buffer, 16, &code) != 0 || !platformFileSeek(file, 0, &code) || !platformFileWrite(file, bytesOf("X"), 1, &code) || code != 0) {
        return 6;
    }
    platformFileClose(file);
    file = open(notes, FileMode::read, error);
    if (file == 0 || platformFileSize(file, &code) != 9 || platformFileWrite(file, bytesOf("x"), 1, &code) || static_cast<IoError>(code) != IoError::accessDenied) {
        return 7;
    }
    platformFileClose(file);
    // Folders, in every mode.
    const FileMode modes[] = {FileMode::read, FileMode::write, FileMode::append, FileMode::readWrite};
    for (FileMode mode : modes) {
        if (!openFails(Path(directory, "folder"), mode, IoError::accessDenied)) {
            return 8;
        }
    }
    if (!isRoot && (!openFails(Path(directory, "secret"), FileMode::read, IoError::accessDenied) ||
                    !openFails(Path(directory, "folder/locked/new"), FileMode::write, IoError::accessDenied))) {
        return 9;
    }
    // A full disk, and a symbolic link that leads to itself.
#ifdef __APPLE__
    // There's no /dev/full, but a limit on the size of files ends the same way, after the part that fits.
    static uint8_t tooMuch[8192];
    const rlimit limit = {4096, 4096};
    signal(SIGXFSZ, SIG_IGN);
    setrlimit(RLIMIT_FSIZE, &limit);
    file = open(notes, FileMode::write, error);
    code = 0;
    if (file == 0 || platformFileWrite(file, tooMuch, sizeof(tooMuch), &code) || static_cast<IoError>(code) != IoError::other || platformFileSize(file, &code) != 4096) {
        return 10;
    }
#else
    static const uint8_t fullName[] = "/dev/full";
    file = platformFileOpen(fullName, sizeof(fullName) - 1, static_cast<int32_t>(FileMode::write), &code);
    code = 0;
    if (file == 0 || platformFileWrite(file, bytesOf("x"), 1, &code) || static_cast<IoError>(code) != IoError::other) {
        return 10;
    }
#endif
    platformFileClose(file);
    if (!openFails(Path(directory, "loop"), FileMode::read, IoError::other)) {
        return 11;
    }
    // Names that can't be: a part over 255 bytes, a NUL, and a path over 4095.
    char longName[300];
    for (char& c : longName) {
        c = 'n';
    }
    longName[299] = '\0';
    static uint8_t longPath[5000];
    for (uint8_t& c : longPath) {
        c = '/';
    }
    Path cut = notes;
    cut.bytes[cut.count++] = 0;
    code = 0;
    if (!openFails(Path(directory, longName), FileMode::write, IoError::notFound) || !openFails(cut, FileMode::read, IoError::notFound) ||
        platformFileOpen(longPath, sizeof(longPath), 0, &code) != 0 || static_cast<IoError>(code) != IoError::notFound) {
        return 12;
    }
    return 0;
}

// Prints how each library loads: args[1] and on.
void loadLibraries(const BobStr* first, const BobStr* last)
{
    for (const BobStr* path = first; path < last; ++path) {
        int32_t code = 0;
        void* library = bob::runtime::platformLoadLibrary(bobStrBytes(path), bobStrCount(path), &code);
        print(library != nullptr ? "loaded" : code == static_cast<int32_t>(IoError::notFound) ? "notFound" : code == static_cast<int32_t>(IoError::other) ? "other" : "?");
        print("\n");
    }
}

bool clocksRun()
{
    using namespace bob::runtime;
    const int64_t start = platformMonotonicNanoseconds();
    int64_t now = start;
    for (int i = 0; i < 100000000 && now == start; ++i) {
        now = platformMonotonicNanoseconds();
    }
    return start > 0 && now > start && platformWallNanoseconds() > 1700000000000000000;
}

#ifdef __APPLE__
int64_t pagesMapped()
{
    task_vm_info_data_t about;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&about), &count) == KERN_SUCCESS ? static_cast<int64_t>(about.virtual_size / 4096) : 0;
}
#else
// What the system says about the thread that asks: the start of a file in /proc.
struct Facts {
    char text[4096] = {};

    explicit Facts(const char* path)
    {
        int32_t error = 0;
        const int64_t file = bob::runtime::platformFileOpen(bytesOf(path), lengthOf(path), static_cast<int32_t>(FileMode::read), &error);
        bob::runtime::platformFileRead(file, reinterpret_cast<uint8_t*>(text), sizeof(text) - 1, &error);
        bob::runtime::platformFileClose(file);
    }

    // What follows `label`, up to the line's end, is `value`.
    bool say(const char* label, const char* value) const
    {
        for (const char* at = text; *at != '\0'; ++at) {
            uint64_t i = 0;
            while (label[i] != '\0' && at[i] == label[i]) {
                ++i;
            }
            if (label[i] == '\0') {
                const char* rest = at + i;
                for (i = 0; value[i] != '\0' && rest[i] == value[i]; ++i) {
                }
                return value[i] == '\0' && (rest[i] == '\n' || rest[i] == '\0');
            }
        }
        return false;
    }

    // The number after `skipped` spaces, counted from the last ')', if there is one.
    int64_t number(int skipped) const
    {
        const char* at = text;
        for (const char* c = text; *c != '\0'; ++c) {
            at = *c == ')' ? c : at;
        }
        for (; skipped > 0 && *at != '\0'; ++at) {
            skipped -= *at == ' ' ? 1 : 0;
        }
        const bool isNegative = *at == '-';
        int64_t value = 0;
        for (at += isNegative ? 1 : 0; *at >= '0' && *at <= '9'; ++at) {
            value = value * 10 + (*at - '0');
        }
        return isNegative ? -value : value;
    }
};

// /proc/<thread>/stat, fields 19 and 41.
int64_t niceValue()
{
    return Facts("/proc/thread-self/stat").number(17);
}

int64_t schedulingPolicy()
{
    return Facts("/proc/thread-self/stat").number(39);
}

int64_t pagesMapped()
{
    return Facts("/proc/self/statm").number(0);
}
#endif

using bob::runtime::ThreadOptions;
using bob::runtime::ThreadStart;

ThreadOptions optionsWith(const char* name, uint64_t stackSize = 0, int32_t priority = bob::abi::threadOptionUnset, uint64_t processors = 0)
{
    return {bytesOf(name), lengthOf(name), stackSize, priority, processors};
}

// Opened once, by one thread for others. It may be gone as soon as a waiter has seen it open.
class Gate {
public:
    void open()
    {
        bob::runtime::atomic::store(&isOpen_, 1);
        bob::runtime::platformWakeAll(&isOpen_);
    }
    void wait() const
    {
        while (bob::runtime::atomic::load(&isOpen_) == 0) {
            bob::runtime::platformWaitWhile(&isOpen_, 0, -1);
        }
    }

private:
    volatile uint32_t isOpen_ = 0;
};

void sleepOneMillisecond()
{
    const volatile uint32_t never = 0;
    bob::runtime::platformWaitWhile(&never, 0, 1000000);
}

// Runs `body` on a thread of its own and waits for it.
struct Run {
    bool (*body)();
    Gate done;
    bool good;
};

bool onThread(const ThreadOptions* options, bool (*body)())
{
    using namespace bob::runtime;
    Run run = {body, {}, false};
    const auto entry = [](void* argument) {
        auto* mine = static_cast<Run*>(argument);
        mine->good = mine->body();
        mine->done.open();
    };
    if (platformThreadStart(entry, &run, options, nullptr) != ThreadStart::started) {
        return false;
    }
    run.done.wait();
    return run.good;
}

bool usesStack()
{
    volatile uint8_t room[12 << 20];   // more than a thread gets by default
    for (uint64_t i = 0; i < sizeof(room); i += 4096) {
        room[i] = 1;
    }
    return room[4096] == 1;
}

#ifndef __APPLE__
volatile uint32_t refusedRuns = 0;

// Without the right to it, a priority is refused and the thread's entry never runs; with it, the thread has it.
bool isGivenOrRefused(int32_t priority, bool (*hasIt)())
{
    const ThreadOptions options = optionsWith("", 0, priority);
    const auto entry = [](void*) { bob::runtime::atomic::fetchAdd(&refusedRuns, 1); };
    const uint32_t before = refusedRuns;
    int64_t handle = 0;
    const ThreadStart start = bob::runtime::platformThreadStart(entry, nullptr, &options, &handle);
    if (start == ThreadStart::failed) {
        return handle == 0 && refusedRuns == before;
    }
    bob::runtime::platformThreadHandleClose(handle);
    return start == ThreadStart::started && onThread(&options, hasIt);
}
#endif

#ifdef __APPLE__
bool isNamed(const char* name)
{
    char text[64] = {};
    pthread_getname_np(pthread_self(), text, sizeof(text));
    uint64_t i = 0;
    while (name[i] != '\0' && text[i] == name[i]) {
        ++i;
    }
    return name[i] == text[i];
}

qos_class_t qualityOfService()
{
    qos_class_t quality = QOS_CLASS_UNSPECIFIED;
    int relative = 0;
    pthread_get_qos_class_np(pthread_self(), &quality, &relative);
    return quality;
}

// Neither low nor high: what a thread has that asked for nothing.
bool isOrdinary()
{
    const qos_class_t quality = qualityOfService();
    return quality == QOS_CLASS_DEFAULT || quality == QOS_CLASS_UNSPECIFIED;
}

// Answers the number of the first check that fails, or 0.
int32_t optionsWork()
{
    using namespace bob::runtime;
    // macOS keeps 63 bytes, and the note is the 62nd to 64th.
    const ThreadOptions named = optionsWith("zvuk \u266A");
    const ThreadOptions cut = optionsWith("0123456789012345678901234567890123456789012345678901234567890\u266As");
    if (!onThread(&named, [] { return isNamed("zvuk \u266A"); }) ||
        !onThread(&cut, [] { return isNamed("0123456789012345678901234567890123456789012345678901234567890"); })) {
        return 1;
    }
    const ThreadOptions large = optionsWith("", (16 << 20) + 1);
    const ThreadOptions small = optionsWith("", 1);
    const ThreadOptions impossible = optionsWith("", ~uint64_t(0));
    if (!onThread(&large, usesStack) || !onThread(&small, [] { return true; }) ||
        !onThread(nullptr, [] { const uint64_t size = pthread_get_stacksize_np(pthread_self()); return size >= 8 << 20 && size < 9 << 20; }) ||
        platformThreadStart([](void*) {}, nullptr, &impossible, nullptr) != ThreadStart::failed) {
        return 2;
    }
    // Each has its own, and what it starts is ordinary again.
    const auto with = [](bob::abi::ThreadPriority priority) { return optionsWith("", 0, static_cast<int32_t>(priority)); };
    const ThreadOptions idle = with(bob::abi::ThreadPriority::idle);
    const ThreadOptions low = with(bob::abi::ThreadPriority::low);
    const ThreadOptions normal = with(bob::abi::ThreadPriority::normal);
    const ThreadOptions high = with(bob::abi::ThreadPriority::high);
    const ThreadOptions realtime = with(bob::abi::ThreadPriority::realtime);
    if (!onThread(&idle, [] { return qualityOfService() == QOS_CLASS_BACKGROUND && onThread(nullptr, isOrdinary); }) ||
        !onThread(&low, [] { return qualityOfService() == QOS_CLASS_UTILITY && onThread(nullptr, isOrdinary); }) ||
        !onThread(&normal, isOrdinary) ||
        !onThread(&high, [] { return qualityOfService() == QOS_CLASS_USER_INTERACTIVE && onThread(nullptr, isOrdinary); })) {
        return 3;
    }
    const auto isRealtime = [] {
        int policy = 0;
        sched_param parameters = {};
        return pthread_getschedparam(pthread_self(), &policy, &parameters) == 0 && policy == SCHED_FIFO && parameters.sched_priority == sched_get_priority_max(SCHED_FIFO);
    };
    if (!onThread(&realtime, isRealtime)) {
        return 4;
    }
    // Only all the processors, as macOS can't keep a thread on some; and one that's past the machine's.
    const uint32_t count = platformProcessorCount();
    const uint64_t all = count >= 64 ? ~uint64_t(0) : (uint64_t(1) << count) - 1;
    const ThreadOptions every = optionsWith("", 0, bob::abi::threadOptionUnset, all);
    const ThreadOptions some = optionsWith("", 0, bob::abi::threadOptionUnset, 1);
    const ThreadOptions missing = optionsWith("", 0, bob::abi::threadOptionUnset, 1 | uint64_t(1) << 63);
    if (!onThread(&every, [] { return true; }) || (count > 1 && platformThreadStart([](void*) {}, nullptr, &some, nullptr) != ThreadStart::failed) ||
        (count < 64 && platformThreadStart([](void*) {}, nullptr, &missing, nullptr) != ThreadStart::badProcessor)) {
        return 5;
    }
    return 0;
}
#else
// Answers the number of the first check that fails, or 0.
int32_t optionsWork()
{
    using namespace bob::runtime;
    const ThreadOptions named = optionsWith("zvuk \u266A");
    const ThreadOptions cut = optionsWith("thirteen byte\u266As");   // Linux keeps 15 bytes, and the note is the 14th to 16th
    if (!onThread(&named, [] { return Facts("/proc/thread-self/status").say("Name:\t", "zvuk \u266A"); }) ||
        !onThread(&cut, [] { return Facts("/proc/thread-self/status").say("Name:\t", "thirteen byte"); })) {
        return 1;
    }
    const ThreadOptions large = optionsWith("", (16 << 20) + 1);
    const ThreadOptions small = optionsWith("", 1);
    const ThreadOptions impossible = optionsWith("", ~uint64_t(0));
    if (!onThread(&large, usesStack) || !onThread(&small, [] { return true; }) ||
        platformThreadStart([](void*) {}, nullptr, &impossible, nullptr) != ThreadStart::failed) {
        return 2;
    }
    const ThreadOptions idle = optionsWith("", 0, static_cast<int32_t>(bob::abi::ThreadPriority::idle));
    const ThreadOptions low = optionsWith("", 0, static_cast<int32_t>(bob::abi::ThreadPriority::low));
    const ThreadOptions normal = optionsWith("", 0, static_cast<int32_t>(bob::abi::ThreadPriority::normal));
    static const int64_t ours = niceValue();
    if (!onThread(&idle, [] { return schedulingPolicy() == 5; }) || !onThread(&low, [] { return niceValue() == (ours + 10 > 19 ? 19 : ours + 10); }) ||
        !onThread(&normal, [] { return niceValue() == ours && schedulingPolicy() == 0; }) || niceValue() != ours) {
        return 3;
    }
    if (!isGivenOrRefused(static_cast<int32_t>(bob::abi::ThreadPriority::high), [] { return niceValue() == (ours < -10 ? -20 : ours - 10); }) ||
        !isGivenOrRefused(static_cast<int32_t>(bob::abi::ThreadPriority::realtime), [] { return schedulingPolicy() == 1; })) {
        return 4;
    }
    // The lowest processor the program has, and one that's past the machine's (unless it has 64).
    uint64_t first = 1;
    while (first != 0) {
        const ThreadOptions pinned = optionsWith("", 0, bob::abi::threadOptionUnset, first);
        if (platformThreadStart([](void*) {}, nullptr, &pinned, nullptr) == ThreadStart::started) {
            break;
        }
        first <<= 1;
    }
    const ThreadOptions pinned = optionsWith("", 0, bob::abi::threadOptionUnset, first);
    const ThreadOptions missing = optionsWith("", 0, bob::abi::threadOptionUnset, first | uint64_t(1) << 63);
    static const auto processors = [] {
        const Facts now("/proc/thread-self/status");
        const char* label = "Cpus_allowed:";
        for (uint64_t i = 0; now.text[i] != '\0'; ++i) {
            uint64_t j = 0;
            while (label[j] != '\0' && now.text[i + j] == label[j]) {
                ++j;
            }
            if (label[j] == '\0') {
                uint64_t bits = 0;
                for (i += j; now.text[i] != '\n' && now.text[i] != '\0'; ++i) {
                    bits += now.text[i] >= '0' && now.text[i] <= '9' ? __builtin_popcount(now.text[i] - '0') : now.text[i] >= 'a' ? __builtin_popcount(now.text[i] - 'a' + 10) : 0;
                }
                return bits;
            }
        }
        return uint64_t(0);
    };
    // A thread that's pinned starts others that aren't.
    if (first == 0 || processors() != platformProcessorCount() ||
        !onThread(&pinned, [] { return processors() == 1 && onThread(nullptr, [] { return processors() == platformProcessorCount(); }); }) ||
        (platformProcessorCount() < 64 && platformThreadStart([](void*) {}, nullptr, &missing, nullptr) != ThreadStart::badProcessor)) {
        return 5;
    }
    return 0;
}

#endif

struct Sleepers {
    volatile uint32_t word;
    volatile uint32_t awake;
    volatile uint32_t tokens;
    volatile uint32_t served;
};

// Until `*word` is `value`.
void waitUntil(const volatile uint32_t* word, uint32_t value)
{
    using namespace bob::runtime;
    for (uint32_t now = atomic::load(word); now != value; now = atomic::load(word)) {
        platformWaitWhile(word, now, -1);
    }
}

int32_t waitsWork()
{
    using namespace bob::runtime;
    Sleepers sleepers = {};
    const int64_t start = platformMonotonicNanoseconds();
    errno = 7;
    platformWaitWhile(&sleepers.word, 1, -1);   // it isn't 1, so this returns
    platformWaitWhile(&sleepers.word, 0, 0);
    platformWaitWhile(&sleepers.word, 0, 20000000);
    platformWakeOne(&sleepers.word);
    platformWakeAll(&sleepers.word);
    if (platformMonotonicNanoseconds() - start < 20000000 || errno != 7) {
        return 11;
    }
    // One wake of all wakes every sleeper; then each token, with a wake of one, lets one through.
    constexpr uint32_t count = 8;
    for (uint32_t i = 0; i < count; ++i) {
        const auto entry = [](void* argument) {
            auto* mine = static_cast<Sleepers*>(argument);
            while (atomic::load(&mine->word) == 0) {
                platformWaitWhile(&mine->word, 0, INT64_MAX);
            }
            atomic::fetchAdd(&mine->awake, 1);
            platformWakeOne(&mine->awake);
            for (;;) {
                const uint32_t tokens = atomic::load(&mine->tokens);
                if (tokens == 0) {
                    platformWaitWhile(&mine->tokens, 0, -1);
                }
                else if (atomic::compareExchange(&mine->tokens, tokens, tokens - 1) == tokens) {
                    break;
                }
            }
            atomic::fetchAdd(&mine->served, 1);
            platformWakeOne(&mine->served);
        };
        if (platformThreadStart(entry, &sleepers, nullptr, nullptr) != ThreadStart::started) {
            return 12;
        }
    }
    sleepOneMillisecond();
    atomic::store(&sleepers.word, 1);
    platformWakeAll(&sleepers.word);
    waitUntil(&sleepers.awake, count);
    for (uint32_t i = 0; i < count; ++i) {
        sleepOneMillisecond();
        atomic::fetchAdd(&sleepers.tokens, 1);
        platformWakeOne(&sleepers.tokens);
    }
    waitUntil(&sleepers.served, count);
    if (atomic::load(&sleepers.tokens) != 0) {
        return 13;
    }
    // Each gate is gone, and its memory the next one's, with the other thread perhaps still about to wake it.
    static volatile uint32_t turn = 0;
    static Gate* next = nullptr;
    constexpr uint32_t rounds = 20000;
    const auto opener = [](void*) {
        for (uint32_t i = 1; i <= rounds; ++i) {
            waitUntil(&turn, i);
            next->open();
        }
    };
    if (platformThreadStart(opener, nullptr, nullptr, nullptr) != ThreadStart::started) {
        return 14;
    }
    for (uint32_t i = 1; i <= rounds; ++i) {
        Gate gate;
        next = &gate;
        atomic::store(&turn, i);
        platformWakeOne(&turn);
        gate.wait();
    }
    return 0;
}

volatile uint32_t roomsEnded = 0;

int32_t valuesWork()
{
    using namespace bob::runtime;
    static const uint64_t thread = platformCurrentThread();
    static const uint64_t number = platformThreadNumber();
    void* const before = platformThreadValue();
    static int mine = 0;
    platformSetThreadValue(&mine);
    const bool good = onThread(nullptr, [] {
        static int own = 0;
        if (platformThreadHasValue() || platformThreadValue() != nullptr || platformCurrentThread() == thread || platformThreadNumber() == number ||
            platformThreadNumber() != platformThreadNumber()) {
            return false;
        }
        platformSetThreadValue(&own);
        return platformThreadHasValue() && platformThreadValue() == &own;
    });
    const bool kept = platformThreadValue() == &mine && platformThreadNumber() == number && platformCurrentThread() == thread;
    platformSetThreadValue(before);
    if (!good || !kept) {
        return 21;
    }
    // Rooms are for threads that C started. Each has ended by the time it can be joined.
    const auto useRoom = [](void* isGood) -> void* {
        constexpr uint64_t size = 10000;
        const auto ended = [](void* room) {
            atomic::fetchAdd(&roomsEnded, room == platformThreadValue() ? 1 : 100);
            return true;
        };
        auto* room = static_cast<uint8_t*>(platformThreadRoom(size, ended));
        if (room == nullptr || reinterpret_cast<uint64_t>(room) % 16 != 0 || platformThreadValue() != room || !allZero(room, 0, size)) {
            return nullptr;
        }
        fill(room, 0, size);
        return isGood;
    };
    for (uint32_t i = 1; i <= 3; ++i) {
        pthread_t foreign;
        void* answer = nullptr;
        if (pthread_create(&foreign, nullptr, useRoom, &mine) != 0 || pthread_join(foreign, &answer) != 0 || answer != &mine) {
            return 22;
        }
        if (roomsEnded != i) {
            return 23;
        }
    }
    return 0;
}

// A handle stays its thread's, though that has ended, until every holder has closed it; then its stack is freed.
int32_t handlesWork()
{
    using namespace bob::runtime;
    static volatile int64_t inside = 0;
    const auto tell = [](void* done) {
        inside = platformThreadHandle();
        static_cast<Gate*>(done)->open();
    };
    const auto start = [tell] {
        Gate done;
        int64_t handle = 0;
        platformThreadStart(tell, &done, nullptr, &handle);
        done.wait();
        return handle;
    };
    const int64_t held = start();
    if (held == 0 || inside != held || platformThreadHandleDuplicate(held) != held) {
        return 31;
    }
    platformThreadHandleClose(held);   // the duplicate still holds it
    for (int i = 0; i < 200; ++i) {
        const int64_t handle = start();
        if (handle == 0 || handle == held) {
            return 32;
        }
        platformThreadHandleClose(handle);
    }
    platformThreadHandleClose(held);
    int64_t before = pagesMapped();
    for (int i = 0; i < 100; ++i) {   // the last of those may not have ended yet
        sleepOneMillisecond();
        const int64_t now = pagesMapped();
        before = now < before ? now : before;
    }
    for (int i = 0; i < 1000; ++i) {
        platformThreadHandleClose(start());
    }
    // 1000 stacks of 8 MB would be 2 million pages. libc keeps a few, and ThreadSanitizer some memory for each. macOS
    // frees the stack when the thread ends, and 8 pages with the handle; there ThreadSanitizer reports what's kept.
#if defined(__APPLE__) && !__has_feature(thread_sanitizer)
    constexpr int64_t most = 4000;
#else
    constexpr int64_t most = 1000000;
#endif
    // A thread opens the gate before it ends, so on a busy machine many may still have theirs: up to 10 seconds.
    for (int i = 0; i < 10000 && pagesMapped() - before >= most; ++i) {
        sleepOneMillisecond();
    }
    return before > 0 && pagesMapped() - before < most ? 0 : 33;
}

int32_t threadsWork()
{
    const int32_t options = optionsWork();
    const int32_t waits = options != 0 ? options : waitsWork();
    const int32_t values = waits != 0 ? waits : valuesWork();
    return values != 0 ? values : handlesWork();
}

// Threads that C started (docs/semantics.md): this file is the C, so it uses pthread itself. `bobThreadEnter`
// is what each function that C calls starts with.
volatile uint32_t valuesMade = 0;
volatile uint32_t valuesReleased = 0;

const BobElementType countedType = [] {
    BobElementType type = {};
    type.size = sizeof(void*);
    type.release = [](void* value) {
        bob::runtime::platformFree(*static_cast<void**>(value));
        bob::runtime::atomic::fetchAdd(&valuesReleased, 1);
    };
    return type;
}();

BobThreadLocal counted = {0, 0, &countedType, [](void* value) {
    *static_cast<void**>(value) = bob::runtime::platformAllocate(100);
    bob::runtime::atomic::fetchAdd(&valuesMade, 1);
}};

BobStr longString()
{
    BobStr made{nullptr, 0};
    const char* text = "a string too long to be kept inline";
    bobStringFromBytes(bytesOf(text), lengthOf(text), &made);
    return made;
}

void* callBob(void*)
{
    errno = 1234;
    bobThreadEnter();
    const bool keptError = errno == 1234;
    bobThreadLocalValue(&counted);
    for (int i = 0; i < 2000; ++i) {
        BobStr made = longString();
        bob::runtime::releaseString(&made);
    }
    return keptError ? &counted : nullptr;
}

// Waits for threads that bob started and nobody can join.
bool allReleased(uint32_t count)
{
    for (int i = 0; i < 5000 && bob::runtime::atomic::load(&valuesReleased) < count; ++i) {
        sleepOneMillisecond();
    }
    return bob::runtime::atomic::load(&valuesReleased) == count && bob::runtime::atomic::load(&valuesMade) == count;
}

int32_t foreignThreadsWork()
{
    // A library's own cleanup may call bob as a thread ends: before bob's own, or after it, as here the first
    // key was made before bob's and the second after. Then the thread is registered, and cleaned up, again.
    pthread_key_t early;
    pthread_key_t late;
    const auto cleanUp = [](void*) { callBob(nullptr); };
    if (pthread_key_create(&early, cleanUp) != 0) {
        return 1;
    }
    constexpr uint32_t count = 8;
    uint32_t expected = 0;
    // Later waves take over the heaps of the ones before.
    for (int wave = 0; wave < 20; ++wave) {
        pthread_t threads[count];
        for (pthread_t& thread : threads) {
            if (pthread_create(&thread, nullptr, callBob, nullptr) != 0) {
                return 2;
            }
        }
        for (pthread_t thread : threads) {
            void* answer = nullptr;
            pthread_join(thread, &answer);
            if (answer == nullptr) {
                return 3;
            }
        }
        expected += count;
        // All of it was done by the time the thread could be joined.
        if (bob::runtime::atomic::load(&valuesReleased) != expected || bob::runtime::atomic::load(&valuesMade) != expected) {
            return 4;
        }
    }
    if (pthread_key_create(&late, cleanUp) != 0) {
        return 5;
    }
    static pthread_key_t keys[2];
    keys[0] = early;
    keys[1] = late;
    pthread_t thread;
    const auto withKeys = [](void*) -> void* {
        callBob(nullptr);
        pthread_setspecific(keys[0], &keys);
        pthread_setspecific(keys[1], &keys);
        return nullptr;
    };
    if (pthread_create(&thread, nullptr, withKeys, nullptr) != 0) {
        return 6;
    }
    pthread_join(thread, nullptr);
    expected += 2;   // the thread's, which the early cleanup used too, and the late one's
    if (!allReleased(expected)) {
        return 7;
    }
    // The same on threads that bob started, whose own state has gone by then.
    for (uint32_t i = 0; i < count; ++i) {
        const auto run = [](void*) {
            bobThreadLocalValue(&counted);
            pthread_setspecific(keys[0], &keys);
            pthread_setspecific(keys[1], &keys);
        };
        bobRelease(bobTaskStartThread(run, nullptr, nullptr, 0, nullptr));
    }
    // Both cleanups run before bob's destructor or after it, so there's one more value or two.
    for (int i = 0; i < 5000 && (bob::runtime::atomic::load(&valuesReleased) < expected + 2 * count || bob::runtime::atomic::load(&valuesReleased) != bob::runtime::atomic::load(&valuesMade) || !bobTasksQuiesce()); ++i) {
        sleepOneMillisecond();
    }
    return bob::runtime::atomic::load(&valuesReleased) >= expected + 2 * count && bob::runtime::atomic::load(&valuesReleased) == bob::runtime::atomic::load(&valuesMade) ? 0 : 8;
}

// Leaves a thread of C's behind that holds a value and a string.
void leaveThread()
{
    static Gate ready;
    static Gate never;
    pthread_t thread;
    pthread_create(&thread, nullptr, [](void*) -> void* {
        callBob(nullptr);
        longString();
        ready.open();
        never.wait();
        return nullptr;
    }, nullptr);
    ready.wait();
}

__attribute__((noinline)) int32_t useStack(int32_t levels)
{
    volatile int32_t room[256];
    room[levels & 255] = levels;   // any of them, so optimizing can't make the frame smaller
    return levels == 0 ? 0 : useStack(levels - 1) + room[levels & 255];
}

constexpr int32_t tooManyLevels = 1 << 20;   // 1 GB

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
    if (is(args[0], "counts")) {
        return countsStopAtTheLimit() ? 0 : 1;
    }
    if (is(args[0], "hash")) {
        char digits[17] = {};
        const uint64_t hash = bobStringHash(&args[0]);
        for (int i = 0; i < 16; ++i) {
            digits[i] = "0123456789abcdef"[hash >> (4 * i) & 15];
        }
        print(digits);
        print("\n");
        return 0;
    }
    if (is(args[0], "files")) {
        return filesWork(args[1], is(args[2], "root"));
    }
    if (is(args[0], "libraries")) {
        loadLibraries(args + 1, args + array->count);
        return 0;
    }
    if (is(args[0], "clocks")) {
        return clocksRun() ? 0 : 1;
    }
    if (is(args[0], "threads")) {
        return threadsWork();
    }
    if (is(args[0], "foreign")) {
        return foreignThreadsWork();
    }
    if (is(args[0], "foreign stays")) {
        leaveThread();
        return bob::runtime::atomic::load(&valuesMade) == 1 && bob::runtime::atomic::load(&valuesReleased) == 0 ? 0 : 1;
    }
    if (is(args[0], "foreign leaks") || is(args[0], "foreign traps")) {
        pthread_t thread;
        static const bool traps = is(args[0], "foreign traps");
        pthread_create(&thread, nullptr, [](void*) -> void* {
            bobThreadEnter();
            longString();
            if (traps) {
                bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::indexOutOfRange));
            }
            return nullptr;
        }, nullptr);
        pthread_join(thread, nullptr);
        return 0;
    }
    if (is(args[0], "overflow")) {
        return useStack(tooManyLevels);
    }
    if (is(args[0], "overflow there")) {
        static volatile uint32_t done = 0;
        const ThreadOptions options = optionsWith("deep", 1 << 20);
        bob::runtime::platformThreadStart([](void*) {
            useStack(tooManyLevels);
            bob::runtime::atomic::store(&done, 1);
            bob::runtime::platformWakeAll(&done);
        }, nullptr, &options, nullptr);
        while (bob::runtime::atomic::load(&done) == 0) {   // a wait may return early
            bob::runtime::platformWaitWhile(&done, 0, -1);
        }
        return 1;
    }
    if (is(args[0], "bad address")) {
        *reinterpret_cast<volatile int*>(startedBy * 64) = 1;
    }
    if (is(args[0], "sent signal")) {
        raise(SIGSEGV);
    }
    if (is(args[0], "input")) {
        static uint8_t bytes[4096];
        int64_t got = 0;
        while ((got = bob::runtime::platformReadInput(bytes, sizeof(bytes))) > 0) {
            bobRuntimeWrite(1, bytes, static_cast<uint64_t>(got));
        }
        return 0;
    }
    if (is(args[0], "unknown")) {
        nameSelectors();
        Receiver receiver = {&derived, 0};
        reinterpret_cast<decltype(&other)>(&bob_msgSend)(&receiver, selectors + 1536);
    }
    return 99;
}
