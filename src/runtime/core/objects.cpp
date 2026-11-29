#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "atomics.h"
#include "platform.h"
#include "runtimeInternal.h"

namespace atomic = bob::runtime::atomic;

namespace {

volatile int64_t liveObjects = 0;
volatile int64_t liveBytes = 0;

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

bool sameText(const char* text, const BobString* string)
{
    uint64_t count = string != nullptr ? string->byteCount : 0;
    for (uint64_t i = 0; i < count; ++i) {
        if (text[i] == '\0' || static_cast<uint8_t>(text[i]) != string->bytes[i]) {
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

void freeObject(BobObjectHeader* header)
{
    BobClass* cls = header->isa;
    atomic::fetchAdd(&liveObjects, -1);
    uint64_t size = cls->instanceSize != 0 ? cls->instanceSize : bob::runtime::platformBlockSize(header);
    atomic::fetchAdd(&liveBytes, -static_cast<int64_t>(size));
    bob::runtime::platformFree(header);
}

BobMethodCache* cacheOf(BobClass* cls)
{
    if (cls->cache == nullptr) {
        uint64_t size = sizeof(BobMethodCache) + (cacheCapacity - 1) * sizeof(CacheEntry);
        auto* cache = static_cast<BobMethodCache*>(bob::runtime::platformAllocate(size));
        cache->mask = cacheCapacity - 1;
        atomic::compilerBarrier();
        cls->cache = cache;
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
    atomic::fetchAdd(&liveObjects, 1);
    atomic::fetchAdd(&liveBytes, static_cast<int64_t>(cls->instanceSize));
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
    atomic::fetchAdd(&liveObjects, 1);
    atomic::fetchAdd(&liveBytes, static_cast<int64_t>(size));
    return header;
}

void* bobGrowBuffer(void* buffer, uint64_t size)
{
    uint64_t old = bob::runtime::platformBlockSize(buffer);
    void* grown = bob::runtime::platformReallocate(buffer, size);
    if (grown == nullptr) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::outOfMemory));
    }
    atomic::fetchAdd(&liveBytes, static_cast<int64_t>(size) - static_cast<int64_t>(old));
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
    BobClass* cls = header->isa;
    uint64_t size = cls->instanceSize != 0 ? cls->instanceSize : bob::runtime::platformBlockSize(header);
    atomic::fetchAdd(&liveObjects, -1);
    atomic::fetchAdd(&liveBytes, -static_cast<int64_t>(size));
}

void bobRetain(void* object)
{
    if (object != nullptr && (static_cast<BobObjectHeader*>(object)->flags & bobObjectImmortal) == 0) {
        atomic::fetchAdd(&static_cast<BobObjectHeader*>(object)->refCount, 1);
    }
}

void bobRelease(void* object)
{
    if (object == nullptr) {
        return;
    }
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((header->flags & bobObjectImmortal) != 0) {
        return;
    }
    if (atomic::fetchAdd(&header->refCount, static_cast<uint32_t>(-1)) != 1) {
        return;
    }
    // Hold the memory while destroying: the object's own fields may drop the
    // last weak reference to it.
    atomic::fetchAdd(flagsOf(header), bobWeakCountUnit);
    atomic::fetchOr(flagsOf(header), bobObjectDestroyed);
    BobClass* cls = header->isa;
    if (cls->destroy != nullptr) {
        cls->destroy(object);
    }
    bobWeakRelease(object);
}

void bobWeakRetain(void* object)
{
    if (object != nullptr && (static_cast<BobObjectHeader*>(object)->flags & bobObjectImmortal) == 0) {
        atomic::fetchAdd(flagsOf(static_cast<BobObjectHeader*>(object)), bobWeakCountUnit);
    }
}

void bobWeakRelease(void* object)
{
    if (object == nullptr) {
        return;
    }
    auto* header = static_cast<BobObjectHeader*>(object);
    if ((header->flags & bobObjectImmortal) != 0) {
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
    if ((header->flags & bobObjectImmortal) != 0) {
        return object;
    }
    // Retain only while the count is above 0: once it reaches 0 the object is gone for good.
    volatile uint32_t* count = &header->refCount;
    uint32_t seen = *count;
    while (seen != 0) {
        uint32_t previous = atomic::compareExchange(count, seen, seen + 1);
        if (previous == seen) {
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
    return object != nullptr && (static_cast<BobObjectHeader*>(object)->flags & bobObjectStack) != 0;
}

void* const* bobWitness(const BobClass* cls, const void* protocol)
{
    for (uint32_t i = 0; i < cls->conformanceCount; ++i) {
        if (cls->conformances[i].protocol == protocol) {
            return cls->conformances[i].witness;
        }
    }
    writeError("bob: '");
    writeClassName(cls);
    writeError("' doesn't conform to '");
    writeError(static_cast<const BobProtocol*>(protocol)->name);
    writeError("'\n");
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::doesNotUnderstand));
}

// Slow path of bob_msgSend: walk the class chain for the selector (selectors
// are unique pointers), remember the result in the receiver class's cache.
void* bobMsgSendLookup(BobClass* cls, const char* selector)
{
    for (BobClass* current = cls; current != nullptr; current = current->superclass) {
        for (uint32_t i = 0; i < current->methodCount; ++i) {
            if (current->methods[i].selector == selector) {
                void* imp = current->methods[i].imp;
                if (imp == nullptr) {
                    writeError("bob: '");
                    writeClassName(cls);
                    writeError("' can't be sent '");
                    writeError(selector);
                    writeError("' by reflection; declare it @[reflect: invoke]\n");
                    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::doesNotUnderstand));
                }
                // msgSend.asm reads the cache without a lock. Entries go from empty to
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
                        atomic::compilerBarrier();
                        entry.selector = selector;
                        stored = true;
                    }
                }
                // Keep at least one empty entry so the probe loop in msgSend.asm terminates.
                if (!stored && !bob::runtime::multithreaded) {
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

bool bobClassIsKindOf(const BobClass* cls, const BobClass* other)
{
    for (const BobClass* current = cls; current != nullptr; current = current->superclass) {
        if (current == other) {
            return true;
        }
    }
    return false;
}

// By text, so a selector built at runtime works too; superclasses' messages count.
bool bobClassRespondsTo(const BobClass* cls, const BobString* selector)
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

bool sameString(const BobString* a, const BobString* b)
{
    uint64_t count = a != nullptr ? a->byteCount : 0;
    if (count != (b != nullptr ? b->byteCount : 0)) {
        return false;
    }
    return count == 0 || bob::runtime::sameBytes(a->bytes, b->bytes, count);
}

void* metaObject(BobClass* metaClass, const void* const* values, uint32_t count)
{
    void* object = bobAllocObject(metaClass);
    auto slots = reinterpret_cast<const void**>(static_cast<uint8_t*>(object) + bob::abi::metaFirstFieldOffset);
    for (uint32_t i = 0; i < count; ++i) {
        slots[i] = values[i];
    }
    return object;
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
        const void* values[] = {field.name, field.typeName, reinterpret_cast<const void*>(field.offset), reinterpret_cast<const void*>(field.size)};
        void* object = metaObject(metaClass, values, 4);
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
            bobArrayPush(&argumentTypes, &message.argumentTypes[k], stringElement);
        }
        const void* values[] = {message.selector, argumentTypes, message.resultType};
        void* object = metaObject(metaClass, values, 3);
        bobArrayPush(array, &object, metaElement);
    }
}

[[noreturn]] void fieldMismatch(const BobClass* cls, const BobString* name, const char* problem)
{
    writeError("bob: reflection: '");
    writeClassName(cls);
    writeError(" ");
    if (name != nullptr) {
        bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), name->bytes, name->byteCount);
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
            bobArrayPush(&array, &cls->meta->protocols[i], stringElement);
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

uint64_t bobClassFieldOffset(const BobClass* cls, const void* object, const BobString* name, const BobString* typeKey, uint32_t write)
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
            if (!sameString(field.typeKey, typeKey)) {
                fieldMismatch(cls, name, "has a different type");
            }
            if (field.ownership != 0) {
                fieldMismatch(cls, name, "is weak or unowned and can't be read or written by reflection");
            }
            if (write != 0 && current->meta->level < invokeLevel) {
                fieldMismatch(cls, name, "can't be written by reflection; declare its class @[reflect: invoke]");
            }
            return field.offset;
        }
    }
    fieldMismatch(cls, name, "isn't a public field (or the class is below @[reflect: introspect])");
}

void* bobClassMethod(const BobClass* cls, const void* object, const BobString* selector, const BobString* signatureKey)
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
            if (!sameString(message.signatureKey, signatureKey)) {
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
        writeError("' can't be created by reflection: it needs @[reflect: invoke] and a default for every field\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::reflectionMismatch));
    }
    bool fits = expectedProtocol == nullptr ? bobClassIsKindOf(cls, expectedClass) : false;
    for (uint32_t i = 0; expectedProtocol != nullptr && i < cls->conformanceCount; ++i) {
        fits = fits || cls->conformances[i].protocol == expectedProtocol;
    }
    if (!fits) {
        writeError("bob: reflection: a new '");
        writeClassName(cls);
        writeError("' isn't the type the call expects\n");
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::reflectionMismatch));
    }
    return cls->meta->create();
}

// The registry's brackets (see bob::abi::classRegistrySection). The linker sorts
// `.bobcls$…` contributions by suffix and may pad between them with zeros.
#pragma section(".bobcls$a", read)
#pragma section(".bobcls$z", read)
extern "C" __declspec(allocate(".bobcls$a")) const BobClass* const bobClassRegistryStart[] = {nullptr};
extern "C" __declspec(allocate(".bobcls$z")) const BobClass* const bobClassRegistryEnd[] = {nullptr};

const BobClass* bobClassNamed(const BobString* name)
{
    const BobClass* const* first = bobClassRegistryStart + 1;
    const BobClass* const* last = bobClassRegistryEnd;
    for (const BobClass* const* entry = first; entry < last; ++entry) {
        if (*entry != nullptr && (*entry)->meta != nullptr && sameString((*entry)->meta->qualifiedName, name)) {
            return *entry;
        }
    }
    const BobClass* found = nullptr;
    for (const BobClass* const* entry = first; entry < last; ++entry) {
        if (*entry == nullptr || !sameString((*entry)->name, name)) {
            continue;
        }
        if (found != nullptr && found != *entry) {
            return nullptr;
        }
        found = *entry;
    }
    return found;
}

void bobRuntimeReportLeaks()
{
    long long objects = liveObjects;
    if (objects == 0) {
        return;
    }
    writeError("bob: leak: ");
    writeNumber(objects);
    writeError(" object(s), ");
    writeNumber(liveBytes);
    writeError(" bytes still allocated at exit\n");
}

}
