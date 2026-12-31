#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "atomics.h"
#include "classRegistry.h"
#include "platform.h"
#include "runtimeInternal.h"

namespace atomic = bob::runtime::atomic;

namespace {

// The leak report's counts, per thread so allocating threads share no cache line.
void countLive(int64_t objects, int64_t bytes)
{
    bob::runtime::ThreadState* state = bob::runtime::currentThreadState();
    state->liveObjects += objects;
    state->liveBytes += bytes;
}

struct CacheEntry {
    const char* selector;
    void* imp;
};

}

struct BobMethodCache {
    uint64_t mask;
    CacheEntry entries[1];
};

namespace {

constexpr uint64_t cacheCapacity = 64;

bob::runtime::SpinLock cacheLock;

}

// The flush looks at `multithreaded` with the lock held, so none starts after this.
void bob::runtime::settleMethodCaches()
{
    LockScope scope(cacheLock);
}

namespace {

void writeError(const char* text)
{
    uint64_t length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(text), length);
}

void writeClassName(const BobClass* cls)
{
    if (cls->name == nullptr) {
        writeError("(unnamed class: reflect level 'none')");
        return;
    }
    bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), cls->name->bytes, cls->name->byteCount);
}

bool sameCString(const char* a, const char* b)
{
    if (a == b) {
        return true;
    }
    if (a == nullptr || b == nullptr) {
        return false;
    }
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

bool sameProtocol(const BobProtocol* a, const BobProtocol* b)
{
    return a == b || (a != nullptr && b != nullptr && sameCString(a->qualifiedName, b->qualifiedName));
}

// By address first: only a protocol from another image that shares the runtime needs its name compared.
const BobConformance* findConformance(const BobClass* cls, const BobProtocol* protocol)
{
    const uint32_t count = cls->conformanceCount;
    for (uint32_t i = 0; i < count; ++i) {
        if (cls->conformances[i].protocol == protocol) {
            return &cls->conformances[i];
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (sameProtocol(cls->conformances[i].protocol, protocol)) {
            return &cls->conformances[i];
        }
    }
    return nullptr;
}

bool sameText(const char* text, const BobStr* string)
{
    uint64_t count = bobStrCount(string);
    const uint8_t* bytes = bobStrBytes(string);
    for (uint64_t i = 0; i < count; ++i) {
        if (text[i] == '\0' || static_cast<uint8_t>(text[i]) != bytes[i]) {
            return false;
        }
    }
    return text[count] == '\0';
}

void writeNumber(long long value)
{
    char digits[24];
    int count = 0;
    unsigned long long magnitude = value < 0 ? static_cast<unsigned long long>(-value) : static_cast<unsigned long long>(value);
    do {
        digits[count++] = static_cast<char>('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude != 0 && count < 23);
    char text[26];
    int length = 0;
    if (value < 0) {
        text[length++] = '-';
    }
    while (count > 0) {
        text[length++] = digits[--count];
    }
    text[length] = '\0';
    writeError(text);
}

volatile uint32_t* flagsOf(BobObjectHeader* header)
{
    return &header->flags;
}

// An object whose count gets here is never freed: retains and releases of it stop counting. Other threads
// may still add to the count until they see the flag, hence the room above.
constexpr uint32_t referenceLimit = 0x80000000;

void stopCountingAtLimit(BobObjectHeader* header, uint32_t before)
{
    if (before >= referenceLimit - 1) {
        atomic::fetchOr(flagsOf(header), bobObjectImmortal);
    }
}

void countGone(BobObjectHeader* header)
{
    BobClass* cls = header->isa;
    uint64_t size = cls->instanceSize != 0 ? cls->instanceSize : bob::runtime::platformBlockSize(header);
    countLive(-1, -static_cast<int64_t>(size));
}

void freeObject(BobObjectHeader* header)
{
    countGone(header);
    bob::runtime::platformFree(header);
}

constexpr uint32_t weakReferenceLimit = 1u << 23;

// `flag` is bobObjectDestroyed or bobObjectWeakStuck. An object with both is gone but keeps its memory, which
// isn't a leak of the program's: whoever sets the second one takes it out of the count.
void setFlagOfTheGone(BobObjectHeader* header, uint32_t flag)
{
    constexpr uint32_t both = bobObjectDestroyed | bobObjectWeakStuck;
    const uint32_t before = atomic::fetchOr(flagsOf(header), flag);
    if ((before & both) != both && ((before | flag) & both) == both) {
        countGone(header);
    }
}

BobMethodCache* cacheOf(BobClass* cls)
{
    if (cls->cache == nullptr) {
        uint64_t size = sizeof(BobMethodCache) + (cacheCapacity - 1) * sizeof(CacheEntry);
        auto* cache = static_cast<BobMethodCache*>(bob::runtime::platformAllocate(size));
        cache->mask = cacheCapacity - 1;
        atomic::store(&cls->cache, cache);
    }
    return cls->cache;
}

}

extern "C" {

void* bobAllocObject(BobClass* cls)
{
    auto* header = static_cast<BobObjectHeader*>(bob::runtime::platformAllocate(cls->instanceSize));
    if (header == nullptr) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
    }
    header->isa = cls;
    header->refCount = 1;
    countLive(1, static_cast<int64_t>(cls->instanceSize));
    return header;
}

// Strings, arrays and tables have a runtime class with instanceSize 0: their size
// varies, so it comes from the heap.
void* bobAllocBuffer(BobClass* cls, uint64_t size)
{
    auto* header = static_cast<BobObjectHeader*>(bob::runtime::platformAllocate(size));
    if (header == nullptr) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
    }
    header->isa = cls;
    header->refCount = 1;
    // What the block holds, as freeObject counts it back (the heap may round up).
    countLive(1, static_cast<int64_t>(bob::runtime::platformBlockSize(header)));
    return header;
}

void* bobGrowBuffer(void* buffer, uint64_t size)
{
    uint64_t old = bob::runtime::platformBlockSize(buffer);
    void* grown = bob::runtime::platformReallocate(buffer, size);
    if (grown == nullptr) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
    }
    countLive(0, static_cast<int64_t>(bob::runtime::platformBlockSize(grown)) - static_cast<int64_t>(old));
    return grown;
}

// An object bound to an interrupt handler lives for ever: the hardware can enter the
// handler at any time. It's no longer counted (it isn't a leak), and retains and
// releases of it do nothing, which also makes them safe inside the handler.
void bobPin(void* object)
{
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((atomic::fetchOr(flagsOf(header), bobObjectImmortal) & bobObjectImmortal) != 0) {
        return;
    }
    countGone(header);
}

// Once destroyed, an object's count stays 0: a `destroy` message that retains and
// releases `self` can't bring it back or destroy it a second time.
void bobRetain(void* object)
{
    if (object == nullptr) {
        return;
    }
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((atomic::load(flagsOf(header)) & (bobObjectImmortal | bobObjectDestroyed)) == 0) {
        stopCountingAtLimit(header, atomic::fetchAdd(&header->refCount, 1));
    }
}

void bobRelease(void* object)
{
    if (object == nullptr) {
        return;
    }
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((atomic::load(flagsOf(header)) & (bobObjectImmortal | bobObjectDestroyed)) != 0) {
        return;
    }
    if (atomic::fetchAdd(&header->refCount, static_cast<uint32_t>(-1)) != 1) {
        return;
    }
    // Hold the memory while destroying: the object's own fields may drop the
    // last weak reference to it.
    atomic::fetchAdd(flagsOf(header), bobWeakCountUnit);
    setFlagOfTheGone(header, bobObjectDestroyed);
    BobClass* cls = header->isa;
    if (cls->destroy != nullptr) {
        cls->destroy(object);
    }
    bobWeakRelease(object);
}

void bobWeakRetain(void* object)
{
    if (object == nullptr) {
        return;
    }
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((atomic::load(flagsOf(header)) & (bobObjectImmortal | bobObjectWeakStuck)) != 0) {
        return;
    }
    const uint32_t before = atomic::fetchAdd(flagsOf(header), bobWeakCountUnit);
    if ((before >> bobWeakCountShift) >= weakReferenceLimit - 1) {
        setFlagOfTheGone(header, bobObjectWeakStuck);
    }
}

void bobWeakRelease(void* object)
{
    if (object == nullptr) {
        return;
    }
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((atomic::load(flagsOf(header)) & (bobObjectImmortal | bobObjectWeakStuck)) != 0) {
        return;
    }
    uint32_t after = atomic::fetchAdd(flagsOf(header), 0u - bobWeakCountUnit) - bobWeakCountUnit;
    if ((after >> bobWeakCountShift) == 0 && (after & bobObjectDestroyed) != 0) {
        freeObject(header);
    }
}

void* bobWeakLoad(void* object)
{
    if (object == nullptr) {
        return nullptr;
    }
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((atomic::load(flagsOf(header)) & bobObjectImmortal) != 0) {
        return object;
    }
    // Retain only while the count is above 0: once it reaches 0 the object is gone for good.
    volatile uint32_t* count = &header->refCount;
    uint32_t seen = atomic::load(count);
    while (seen != 0) {
        uint32_t previous = atomic::compareExchange(count, seen, seen + 1);
        if (previous == seen) {
            stopCountingAtLimit(header, seen);
            return object;
        }
        seen = previous;
    }
    return nullptr;
}

void* bobUnownedLoad(void* object)
{
    void* strong = bobWeakLoad(object);
    if (strong == nullptr && object != nullptr) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::unownedDestroyed));
    }
    return strong;
}

bool bobObjectIsOnStack(void* object)
{
    return object != nullptr && (atomic::load(flagsOf(static_cast<BobObjectHeader*>(object))) & bobObjectStack) != 0;
}

bool bobClassConforms(const BobClass* cls, const void* protocol)
{
    return findConformance(cls, static_cast<const BobProtocol*>(protocol)) != nullptr;
}

void* const* bobWitness(const BobClass* cls, const void* protocol)
{
    if (const BobConformance* found = findConformance(cls, static_cast<const BobProtocol*>(protocol))) {
        return found->witness;
    }
    writeError("bob: '");
    writeClassName(cls);
    writeError("' doesn't conform to '");
    writeError(static_cast<const BobProtocol*>(protocol)->name);
    writeError("'\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::doesNotUnderstand));
}

// Slow path of bob_msgSend: walk the class chain for the selector, remember the result
// in the receiver class's cache. Selectors are unique pointers within an image; one from
// another image that shares the runtime (a bob DLL) matches by its text.
void* bobMsgSendLookup(BobClass* cls, const char* selector)
{
    for (BobClass* current = cls; current != nullptr; current = current->superclass) {
        for (uint32_t i = 0; i < current->methodCount; ++i) {
            if (sameCString(current->methods[i].selector, selector)) {
                void* imp = current->methods[i].imp;
                if (imp == nullptr) {
                    writeError("bob: '");
                    writeClassName(cls);
                    writeError("' can't be sent '");
                    writeError(selector);
                    writeError("' by reflection; declare it @[reflect: invoke]\n");
                    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::doesNotUnderstand));
                }
                // bob_msgSend reads the cache without a lock. Entries go from empty to
                // filled, imp first, so a reader that sees the selector sees its imp; a
                // full cache is only flushed while the program has one thread.
                bob::runtime::LockScope scope(cacheLock);
                BobMethodCache* cache = cacheOf(cls);
                uint64_t slot = (reinterpret_cast<uint64_t>(selector) >> 3) & cache->mask;
                bool stored = false;
                for (uint64_t probe = 0; probe < cache->mask && !stored; ++probe) {
                    CacheEntry& entry = cache->entries[(slot + probe) & cache->mask];
                    if (entry.selector == selector) {
                        stored = true;
                    }
                    else if (entry.selector == nullptr) {
                        entry.imp = imp;
                        atomic::store(&entry.selector, selector);
                        stored = true;
                    }
                }
                // Keep at least one empty entry so the probe loop in bob_msgSend terminates.
                if (!stored && !atomic::load(&bob::runtime::multithreaded)) {
                    for (uint64_t k = 0; k <= cache->mask; ++k) {
                        cache->entries[k].selector = nullptr;
                        cache->entries[k].imp = nullptr;
                    }
                    cache->entries[slot].selector = selector;
                    cache->entries[slot].imp = imp;
                }
                return imp;
            }
        }
    }
    writeError("bob: '");
    writeClassName(cls);
    writeError("' doesn't understand '");
    writeError(selector);
    writeError("'\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::doesNotUnderstand));
}

bool bobClassSame(const BobClass* cls, const BobClass* other)
{
    return cls == other || (cls != nullptr && other != nullptr && cls->identity != nullptr && other->identity != nullptr &&
                            sameCString(cls->identity, other->identity));
}

bool bobClassIsKindOf(const BobClass* cls, const BobClass* other)
{
    for (const BobClass* current = cls; current != nullptr; current = current->superclass) {
        if (current == other) {
            return true;
        }
    }
    if (other == nullptr || other->identity == nullptr) {
        return false;
    }
    for (const BobClass* current = cls; current != nullptr; current = current->superclass) {
        if (bobClassSame(current, other)) {
            return true;
        }
    }
    return false;
}

// By text, so a selector built at runtime works too; superclasses' messages count.
bool bobClassRespondsTo(const BobClass* cls, const BobStr* selector)
{
    for (const BobClass* current = cls; current != nullptr; current = current->superclass) {
        for (uint32_t i = 0; i < current->methodCount; ++i) {
            if (sameText(current->methods[i].selector, selector)) {
                return true;
            }
        }
    }
    return false;
}

namespace {

// A metadata string against a bob string value.
bool sameString(const BobString* a, const BobStr* b)
{
    uint64_t count = a != nullptr ? a->byteCount : 0;
    if (count != bobStrCount(b)) {
        return false;
    }
    return count == 0 || bob::runtime::sameBytes(a->bytes, bobStrBytes(b), count);
}

bool sameObjects(const BobString* a, const BobString* b)
{
    BobStr value = bob::runtime::stringOfObject(b);
    return sameString(a, &value);
}

// The fields of FieldMeta and MessageMeta (analyzerCompileTime.cpp), after the header.
struct FieldMetaFields {
    BobStr name;
    BobStr typeName;
    uint64_t offset;
    uint64_t size;
};

struct MessageMetaFields {
    BobStr selector;
    void* argumentTypes;
    BobStr resultType;
};

uint8_t* metaFields(void* object)
{
    return static_cast<uint8_t*>(object) + bob::abi::metaFirstFieldOffset;
}

void appendFields(const BobClass* cls, void** array, BobClass* metaClass, const BobElementType* metaElement)
{
    if (cls == nullptr) {
        return;
    }
    appendFields(cls->superclass, array, metaClass, metaElement);
    if (cls->meta == nullptr) {
        return;
    }
    for (uint64_t i = 0; i < cls->meta->fieldCount; ++i) {
        const BobFieldEntry& field = cls->meta->fields[i];
        void* object = bobAllocObject(metaClass);
        auto* fields = reinterpret_cast<FieldMetaFields*>(metaFields(object));
        fields->name = bob::runtime::stringOfObject(field.name);
        fields->typeName = bob::runtime::stringOfObject(field.typeName);
        fields->offset = field.offset;
        fields->size = field.size;
        bobArrayPush(array, &object, metaElement);
    }
}

void appendMessages(const BobClass* cls, void** array, BobClass* metaClass, const BobElementType* metaElement, const BobElementType* stringElement)
{
    if (cls == nullptr) {
        return;
    }
    appendMessages(cls->superclass, array, metaClass, metaElement, stringElement);
    if (cls->meta == nullptr) {
        return;
    }
    for (uint64_t i = 0; i < cls->meta->messageCount; ++i) {
        const BobMessageEntry& message = cls->meta->messages[i];
        void* argumentTypes = nullptr;
        for (uint64_t k = 0; k < message.argumentCount; ++k) {
            BobStr type = bob::runtime::stringOfObject(message.argumentTypes[k]);
            bobArrayPush(&argumentTypes, &type, stringElement);
        }
        void* object = bobAllocObject(metaClass);
        auto* fields = reinterpret_cast<MessageMetaFields*>(metaFields(object));
        fields->selector = bob::runtime::stringOfObject(message.selector);
        fields->argumentTypes = argumentTypes;
        fields->resultType = bob::runtime::stringOfObject(message.resultType);
        bobArrayPush(array, &object, metaElement);
    }
}

[[noreturn]] void fieldMismatch(const BobClass* cls, const BobStr* name, const char* problem)
{
    writeError("bob: reflection: '");
    writeClassName(cls);
    writeError(" ");
    if (bobStrCount(name) != 0) {
        bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), bobStrBytes(name), bobStrCount(name));
    }
    writeError("' ");
    writeError(problem);
    writeError("\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::reflectionMismatch));
}

}

void* bobClassFields(const BobClass* cls, BobClass* metaClass, const BobElementType* metaElement)
{
    void* array = nullptr;
    appendFields(cls, &array, metaClass, metaElement);
    return array;
}

void* bobClassMessages(const BobClass* cls, BobClass* metaClass, const BobElementType* metaElement, const BobElementType* stringElement)
{
    void* array = nullptr;
    appendMessages(cls, &array, metaClass, metaElement, stringElement);
    return array;
}

void* bobClassProtocols(const BobClass* cls, const BobElementType* stringElement)
{
    void* array = nullptr;
    if (cls->meta != nullptr) {
        for (uint64_t i = 0; i < cls->meta->protocolCount; ++i) {
            BobStr name = bob::runtime::stringOfObject(cls->meta->protocols[i]);
            bobArrayPush(&array, &name, stringElement);
        }
    }
    return array;
}

namespace {

constexpr uint32_t invokeLevel = 3;

void requireKindOf(const BobClass* cls, const void* object)
{
    if (!bobClassIsKindOf(static_cast<const BobObjectHeader*>(object)->isa, cls)) {
        writeError("bob: reflection: the object isn't a '");
        writeClassName(cls);
        writeError("'\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::reflectionMismatch));
    }
}

}

uint64_t bobClassFieldOffset(const BobClass* cls, const void* object, const BobStr* name, const BobString* typeKey, uint32_t write)
{
    requireKindOf(cls, object);
    for (const BobClass* current = cls; current != nullptr; current = current->superclass) {
        if (current->meta == nullptr) {
            continue;
        }
        for (uint64_t i = 0; i < current->meta->fieldCount; ++i) {
            const BobFieldEntry& field = current->meta->fields[i];
            if (!sameString(field.name, name)) {
                continue;
            }
            if (!sameObjects(field.typeKey, typeKey)) {
                fieldMismatch(cls, name, "has a different type");
            }
            if (field.ownership != 0) {
                fieldMismatch(cls, name, "is weak or unowned and can't be read or written by reflection");
            }
            if (write != 0 && field.readOnly != 0) {
                fieldMismatch(cls, name, "is in a 'readable { }' section, so reflection only reads it");
            }
            if (write != 0 && current->meta->level < invokeLevel) {
                fieldMismatch(cls, name, "can't be written by reflection; declare its class @[reflect: invoke]");
            }
            return field.offset;
        }
    }
    fieldMismatch(cls, name, "isn't a public field (or the class is below @[reflect: introspect])");
}

void* bobClassMethod(const BobClass* cls, const void* object, const BobStr* selector, const BobString* signatureKey)
{
    requireKindOf(cls, object);
    // From the object's own class, so an override is the one that runs.
    for (const BobClass* current = static_cast<const BobObjectHeader*>(object)->isa; current != nullptr; current = current->superclass) {
        if (current->meta == nullptr) {
            continue;
        }
        for (uint64_t i = 0; i < current->meta->messageCount; ++i) {
            const BobMessageEntry& message = current->meta->messages[i];
            if (!sameString(message.selector, selector)) {
                continue;
            }
            if (!sameObjects(message.signatureKey, signatureKey)) {
                fieldMismatch(current, selector, "has a different signature than the call");
            }
            if (message.imp == nullptr) {
                fieldMismatch(current, selector, "can't be performed by reflection; declare its class @[reflect: invoke]");
            }
            return message.imp;
        }
    }
    fieldMismatch(static_cast<const BobObjectHeader*>(object)->isa, selector, "isn't a message the object understands");
}

void* bobClassNew(const BobClass* cls, const BobClass* expectedClass, const void* expectedProtocol)
{
    if (cls->meta == nullptr || cls->meta->create == nullptr) {
        writeError("bob: reflection: '");
        writeClassName(cls);
        writeError("' can't be created by reflection: it needs @[reflect: invoke], a default for every field and no abstract messages\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::reflectionMismatch));
    }
    bool fits = expectedProtocol == nullptr ? bobClassIsKindOf(cls, expectedClass) : false;
    for (uint32_t i = 0; expectedProtocol != nullptr && i < cls->conformanceCount; ++i) {
        fits = fits || sameProtocol(cls->conformances[i].protocol, static_cast<const BobProtocol*>(expectedProtocol));
    }
    if (!fits) {
        writeError("bob: reflection: a new '");
        writeClassName(cls);
        writeError("' isn't the type the call expects\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::reflectionMismatch));
    }
    return cls->meta->create();
}

// Each image that shares this runtime (a program and its bob DLLs, design §6.9) registers
// its own registry range when it starts; the runtime's own (platform/classRegistry.h) covers a statically
// linked program. Images are never unloaded, so a range stays valid.
namespace {

struct RegistryRange {
    const BobClass* const* first;
    const BobClass* const* last;
    const void* image;
};

// `array of: Class`: class objects are static, so nothing to retain.
const BobElementType classElement = {8, nullptr, nullptr, 0, 0, nullptr, nullptr};
constexpr uint32_t maxImages = 256;
RegistryRange registryRanges[maxImages];
volatile uint32_t registryRangeCount = 0;
bob::runtime::SpinLock registryLock;

using ClassVisitor = void (*)(const BobClass* cls, const void* image, void* context);

void forEachClass(ClassVisitor visit, void* context)
{
    for (const BobClass* const* entry = bob::runtime::classRegistry::first(); entry < bob::runtime::classRegistry::last(); ++entry) {
        if (*entry != nullptr) {
            visit(*entry, nullptr, context);
        }
    }
    uint32_t count = atomic::load(&registryRangeCount);
    for (uint32_t i = 0; i < count; ++i) {
        for (const BobClass* const* entry = registryRanges[i].first; entry < registryRanges[i].last; ++entry) {
            if (*entry != nullptr) {
                visit(*entry, registryRanges[i].image, context);
            }
        }
    }
}

struct NameSearch {
    const BobStr* name;
    const BobClass* qualified;
    const BobClass* found;
    bool ambiguous;
};

struct ProtocolSearch {
    const void* image;
    const BobProtocol* protocol;
    void* result;
};

void inheritSlots(void** slots, void* const* inherited, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (slots[i] == nullptr) {
            slots[i] = inherited[i];
        }
    }
}

}

void* bobLibraryLoad(const BobStr* path, int32_t* error)
{
    return bob::runtime::platformLoadLibrary(bobStrBytes(path), bobStrCount(path), error);
}

void bobLinkClasses(const BobClassLink* first, const BobClassLink* last)
{
    bool isDone = false;
    for (uint32_t depth = 1; !isDone; ++depth) {
        isDone = true;
        for (const BobClassLink* link = first; link < last; ++link) {
            isDone = isDone && link->depth <= depth;
            if (link->depth != depth) {
                continue;
            }
            link->cls->superclass = *link->superclass;
            inheritSlots(reinterpret_cast<void**>(link->cls + 1), reinterpret_cast<void* const*>(link->cls->superclass + 1), link->vtableSlots);
            if (link->classSlots != 0) {
                inheritSlots(const_cast<void**>(link->cls->classTable) + bob::abi::classTableFirstMessage,
                             link->cls->superclass->classTable + bob::abi::classTableFirstMessage, link->classSlots);
            }
        }
    }
}

void bobRegisterClasses(const BobClass* const* first, const BobClass* const* last, const void* image)
{
    bob::runtime::LockScope scope(registryLock);
    uint32_t count = registryRangeCount;
    if (count == maxImages) {
        writeError("bob: more than 256 images share the runtime\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
    }
    registryRanges[count] = {first, last, image};
    atomic::exchange(&registryRangeCount, count + 1);
}

const BobClass* bobClassNamed(const BobStr* name)
{
    NameSearch search = {name, nullptr, nullptr, false};
    forEachClass(
        [](const BobClass* cls, const void*, void* context) {
            auto* s = static_cast<NameSearch*>(context);
            if (s->qualified == nullptr && cls->meta != nullptr && sameString(cls->meta->qualifiedName, s->name)) {
                s->qualified = cls;
            }
        },
        &search);
    if (search.qualified != nullptr) {
        return search.qualified;
    }
    forEachClass(
        [](const BobClass* cls, const void*, void* context) {
            auto* s = static_cast<NameSearch*>(context);
            if (!sameString(cls->name, s->name)) {
                return;
            }
            if (s->found != nullptr && !bobClassSame(s->found, cls)) {
                s->ambiguous = true;
            }
            s->found = cls;
        },
        &search);
    return search.ambiguous ? nullptr : search.found;
}

// `library classesImplementing: P`: the invoke-level classes the image registered that
// conform to the protocol (design §6.9), into a new array of Class.
void* bobImageClassesImplementing(const void* image, const void* protocol)
{
    ProtocolSearch search = {image, static_cast<const BobProtocol*>(protocol), nullptr};
    forEachClass(
        [](const BobClass* cls, const void* owner, void* context) {
            auto* s = static_cast<ProtocolSearch*>(context);
            if (owner != s->image || cls->meta == nullptr || cls->meta->create == nullptr) {
                return;
            }
            for (const BobClass* current = cls; current != nullptr; current = current->superclass) {
                for (uint32_t i = 0; i < current->conformanceCount; ++i) {
                    if (sameProtocol(current->conformances[i].protocol, s->protocol)) {
                        const BobClass* element = cls;
                        bobArrayPush(&s->result, &element, &classElement);
                        return;
                    }
                }
            }
        },
        &search);
    return search.result;
}

void bobRuntimeReportLeaks()
{
    int64_t objects = 0;
    int64_t bytes = 0;
    bob::runtime::sumLiveCounts(objects, bytes);
    if (objects == 0) {
        return;
    }
    writeError("bob: leak: ");
    writeNumber(objects);
    writeError(" object(s), ");
    writeNumber(bytes);
    writeError(" bytes still allocated at exit\n");
}

}
