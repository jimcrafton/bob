#pragma once

#include <cstdint>

// Layouts shared by the runtime (C++) and generated code. The code generator
// builds matching LLVM types in codegen/codeGenerator.cpp; keep them in step.
extern "C" {

// Every object starts with this header; fields follow at offset 16.
struct BobObjectHeader {
    struct BobClass* isa;
    uint32_t refCount;
    uint32_t flags;
};

// `flags` bits.
enum : uint32_t {
    // Compile-time constants (string literals), stack objects, and objects whose
    // count reached its limit: never retained, released or freed.
    bobObjectImmortal = 1,
    // Lives in a stack frame (an object placed by escape analysis, or a block's environment).
    bobObjectStack = 2,
    // The object was destroyed (its count reached 0) but weak or unowned
    // references keep its memory until the last of them lets go.
    bobObjectDestroyed = 4,
    // Its count of weak and unowned references reached its limit: they're no longer
    // counted, and the memory is never freed. The object is still destroyed.
    bobObjectWeakStuck = 8,
};
// The upper bits of `flags` count weak and unowned references.
inline constexpr uint32_t bobWeakCountShift = 8;
inline constexpr uint32_t bobWeakCountUnit = 1u << bobWeakCountShift;

// `imp` is null for a class emitted below the `invoke` reflection level: its
// selectors are listed (for respondsTo:) but bob_msgSend can't reach them.
struct BobMethodEntry {
    const char* selector;
    void* imp;
};

struct BobMethodCache;

// One per protocol, emitted by every module that uses it as a link-once global,
// so its address is its identity within an image (like selectors). Images that share
// a runtime (bob DLLs) each have a copy, which `qualifiedName` matches up.
struct BobProtocol {
    const char* name;
    // Witness slots: refined protocols' messages first, then the protocol's own.
    uint64_t messageCount;
    // "unit.Name".
    const char* qualifiedName;
};

// A class's witness table for one protocol it conforms to (directly, through
// refinement or through a superclass): one implementation per protocol slot.
struct BobConformance {
    const BobProtocol* protocol;
    void* const* witness;
};

// Introspection metadata (reflection level `introspect` and above). Each class
// lists only what it declares itself; readers walk the superclass chain.
// `typeKey` identifies the field's type for `get:of:` (class types are
// qualified by their unit); `ownership` is 0 strong, 1 weak, 2 unowned; `readOnly` is 1 in `readable { }`.
struct BobFieldEntry {
    const struct BobString* name;
    const struct BobString* typeName;
    const struct BobString* typeKey;
    uint64_t offset;
    uint64_t size;
    uint32_t ownership;
    uint32_t readOnly;
};

// `signatureKey` is the argument type keys and the result's, "int64,string>bool"
// (">void" for none); `perform:` compares it with the call site's. `imp` is the
// `.msgSend` thunk at `invoke`, null below.
struct BobMessageEntry {
    const struct BobString* selector;
    const struct BobString* resultType;
    const struct BobString* const* argumentTypes;
    uint64_t argumentCount;
    const struct BobString* signatureKey;
    void* imp;
};

struct BobClassMeta {
    const BobFieldEntry* fields;
    uint64_t fieldCount;
    const BobMessageEntry* messages;
    uint64_t messageCount;
    // Every protocol the class conforms to, by name.
    const struct BobString* const* protocols;
    uint64_t protocolCount;
    // "unit.Class", what `Class named:` matches first.
    const struct BobString* qualifiedName;
    // The default constructor, for `c new`: at `invoke` when every field has a default, else null.
    void* (*create)();
    // The class's reflection level: 0 none ... 3 invoke.
    uint32_t level;
    uint32_t reserved;
};

// An entry of the section `bob::abi::classLinkSection`.
struct BobClassLink {
    struct BobClass* cls;
    struct BobClass* const* superclass;
    // The superclass's vtable slots and class-side message slots. Those null in `cls` are
    // inherited, and set from the superclass.
    uint32_t vtableSlots;
    uint32_t classSlots;
    // How many superclasses it has: they're linked first.
    uint32_t depth;
    uint32_t reserved;
};

// One per class, emitted by the compiler as a mutable global. The vtable (one
// implementation pointer per slot) follows the fixed part.
struct BobClass {
    BobClass* superclass;
    // An immortal string, or null (the empty string) for a class emitted below
    // the `identity` reflection level and for the runtime's own classes.
    const struct BobString* name;
    uint64_t instanceSize;
    void (*destroy)(void* object);
    const BobMethodEntry* methods;
    uint32_t methodCount;
    uint32_t conformanceCount;
    // Used only by bob_msgSend (reflection); protocol sends go through `conformances`.
    BobMethodCache* cache;
    const BobConformance* conformances;
    // Null below the `introspect` reflection level.
    const BobClassMeta* meta;
    // "unit.Class#fingerprint" for a class of a module or lib, else null. A static module
    // linked into several images that share a runtime has a copy of its classes in each;
    // class identity matches the copies up by this.
    const char* identity;
    // For sends to a class that may be one of several (`self`, `Class of: C`); null without a super- or
    // subclass. `fields` and `inits`, which construct one, then a slot per class-side message (null unless it's overridden).
    void* const* classTable;
    // void* vtable[];
};

// How generated code describes a container's element (or key/value) type to the
// runtime. `retain`/`release` take the element's address; both are null for
// plain data. `kind` picks equality and hashing: 0 = the raw bytes, 1 = string,
// 2 = the `equals` and `hash` callbacks (payload enums, whose unused payload bytes
// and string payloads rule out comparing bytes).
struct BobElementType {
    uint64_t size;
    void (*retain)(void* element);
    void (*release)(void* element);
    uint32_t kind;
    uint32_t reserved;
    bool (*equals)(const void* a, const void* b);
    uint64_t (*hash)(const void* element);
};

// A `@[threadLocal]` variable, one mutable global in the image that declares it. `slot` is its
// place in each thread's table, given on first use (0 before); `make` writes a new value (+1).
struct BobThreadLocal {
    volatile uint32_t slot;
    uint32_t reserved;
    const BobElementType* type;
    void (*make)(void* value);
};

// A string's heap buffer. Its bytes are always valid UTF-8. Literals are immortal
// constants emitted by the compiler; the runtime's own metadata (class names,
// selectors) points at these directly.
struct BobString {
    BobObjectHeader header;
    uint64_t byteCount;
    uint8_t bytes[1];
};

// A `string` value: 16 bytes, two words (design §7.1, decided 2026-11-29).
// - Inline: up to 15 bytes in place, bytes 0..14, and byte 15 (the top of `info`)
//   is 0x80 | the count. Nothing is allocated or reference counted.
// - Heap: `word` is a BobString (null with count 0: the empty string, so zeroed
//   memory is ""), and `info` is its byte count.
// Either form may hold any length; nothing assumes short strings are inline.
struct BobStr {
    void* word;
    uint64_t info;
};

inline constexpr uint64_t bobStringInlineFlag = uint64_t(1) << 63;
inline constexpr uint64_t bobStringInlineCapacity = 15;

inline bool bobStrIsInline(const BobStr* s)
{
    return (s->info & bobStringInlineFlag) != 0;
}

inline uint64_t bobStrCount(const BobStr* s)
{
    return bobStrIsInline(s) ? (s->info >> 56) & 0x7F : s->info;
}

// The bytes, inside `s` itself for an inline string.
inline const uint8_t* bobStrBytes(const BobStr* s)
{
    if (bobStrIsInline(s)) {
        return reinterpret_cast<const uint8_t*>(s);
    }
    return s->word != nullptr ? static_cast<const BobString*>(s->word)->bytes : nullptr;
}

// The heap buffer, or null (inline or empty).
inline BobString* bobStrObject(const BobStr* s)
{
    return bobStrIsInline(s) ? nullptr : static_cast<BobString*>(s->word);
}

// `array`: a pointer to this (null = empty), copied on write when shared.
struct BobArray {
    BobObjectHeader header;
    uint64_t count;
    uint64_t capacity;
    const BobElementType* element;
    // elements follow at offset 40
};

// `dictionary`, `hashtable` and `set` (value == null): open addressing. Each
// entry is { hash: uint64 (0 = empty, 1 = removed), key, value } with key and
// value each padded to a multiple of 8 bytes.
struct BobTable {
    BobObjectHeader header;
    uint64_t count;
    uint64_t capacity;
    uint64_t used;
    const BobElementType* key;
    const BobElementType* value;
    uint8_t* entries;
};

// A `Task` (design §10.4). `done` goes 0 → 1 once, after `result` is written.
// `run` is the compiler's thunk for the start site: it calls the block
// (`function`, `environment`) and stores its result, owned, at offset 64.
// The turn of a @[shareable] object (design §10.4 decision 6), right after its
// header: which thread is inside (`owner`, 0 = none) running which message, and
// the threads and queued @[async] tasks waiting, first come first served.
// While the owner checks a protocol's contract (`contractDepth`, design §5.6 item 3),
// a send back into the object from its thread runs nested (`nested` counts them)
// instead of trapping: a contract only reads, between the message's steps.
struct BobTurn {
    volatile uint32_t guard;
    uint16_t contractDepth;
    uint16_t nested;
    volatile uint64_t owner;
    const char* running;
    struct BobTurnWaiter* head;
    struct BobTurnWaiter* tail;
};

// The lock in front of a @[mutex] field's value (design §10.4 decision 7): who holds it,
// a FIFO of threads waiting for it, and those parked in `waitUntil:then:` until the
// next release. Zero is unlocked.
struct BobMutex {
    volatile uint32_t guard;
    uint32_t reserved;
    volatile uint64_t owner;
    struct BobLockWaiter* head;
    struct BobLockWaiter* tail;
    struct BobLockWaiter* parkedHead;
    struct BobLockWaiter* parkedTail;
};

struct BobTask {
    BobObjectHeader header;
    uint32_t done;   // a Signal (core/waiting.h)
    uint32_t resultSize;
    void (*run)(void* task);
    void* function;
    void* environment;
    const BobElementType* resultType;
    // An @[async] message of a @[shareable] object runs in that object's turn.
    BobTurn* turn;
    const char* what;
    // The pool it was queued on: null for the default pool and its own thread.
    void* pool;
    // The native handle of its own thread, open as long as the task; 0 without one.
    int64_t threadHandle;
    // The executor it was sent to, and the next task waiting there.
    struct BobExecutor* executor;
    void* nextQueued;
    uint8_t result[8];
};

// `@[executor] ui;` (core/executors.cpp): the compiler makes one with its name, the rest 0.
struct BobExecutor {
    const char* name;
    volatile uint32_t guard;
    volatile uint32_t state;
    uint64_t owner;     // the thread in its `run:`
    volatile uint32_t arrivals;   // goes up with each task and `stop`, for `runUntilStopped`
    volatile uint32_t sleeping;   // whether that waits for one
    void* first;        // the tasks waiting (BobTask)
    void* last;
    uint64_t count;
    void (*wakeFunction)(void* environment);   // the `wakeWith:` block
    void* wakeEnvironment;
    uint64_t stopped;
};

extern BobClass bobStringClass;
extern BobClass bobArrayClass;
extern BobClass bobTableClass;
extern BobClass bobTaskClass;

}

namespace bob::abi {

inline constexpr uint32_t objectHeaderSize = 16;
inline constexpr uint32_t classTableOffset = 80;
inline constexpr uint32_t classVtableOffset = 88;
// Class table slots before those of the class-side messages.
inline constexpr uint32_t classTableFields = 0;
inline constexpr uint32_t classTableInits = 1;
inline constexpr uint32_t classTableFirstMessage = 2;
// FieldMeta { name, typeName, offset, size } and MessageMeta { selector,
// argumentTypes, resultType }: the fields of the synthesized classes behind
// `c fields` / `T meta fields` and `c messages`, after the object header.
inline constexpr uint32_t metaFirstFieldOffset = 16;
// Classes at `invoke` are listed for `Class named:`: every module puts a pointer
// to each in one section, so the linker builds the program-wide list. In COFF the
// runtime brackets `.bobcls$m` with `.bobcls$a` and `.bobcls$z`; in ELF the linker
// defines `__start_bobcls` and `__stop_bobcls` (platform/classRegistry.h).
inline constexpr const char* classRegistrySection = ".bobcls$m";
inline constexpr const char* elfClassRegistrySection = "bobcls";
// Segment and section, which the linker brackets with `section$start$__DATA$__bobcls` and `section$end$…`.
inline constexpr const char* machOClassRegistrySection = "__DATA,__bobcls";
// A class with a superclass in another DLL starts without what it inherits: a constant can't
// hold an imported address, and another version of the DLL may override more. Each has a
// BobClassLink here, bracketed the same way, which the image's entry gives to bobLinkClasses.
inline constexpr const char* classLinkSection = ".bobsup$m";
inline constexpr const char* machOClassLinkSection = "__DATA,__bobsup";
inline constexpr uint32_t stringCountOffset = 16;
inline constexpr uint32_t stringBytesOffset = 24;
inline constexpr uint32_t arrayCountOffset = 16;
inline constexpr uint32_t arrayDataOffset = 40;
inline constexpr uint32_t taskFunctionOffset = 32;
inline constexpr uint32_t taskEnvironmentOffset = 40;
inline constexpr uint32_t taskResultOffset = 104;
inline constexpr uint32_t executorSize = 80;
// A @[shareable] class's BobTurn sits between the header and the first field.
inline constexpr uint32_t shareableTurnSize = 40;
// A @[mutex] field is stored as { BobMutex, value }; a @[spinLock] one as { lock word (8 bytes), value }.
inline constexpr uint32_t mutexSize = 48;
inline constexpr uint32_t spinLockSize = 8;

}

static_assert(sizeof(BobClass) == bob::abi::classVtableOffset);
static_assert(sizeof(BobMutex) == bob::abi::mutexSize);
