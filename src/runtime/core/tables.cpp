// `dictionary`, `hashtable` and `set`: open addressing with linear probing.
// Like arrays they have value semantics: shared until changed, then copied.

#include "abi.h"
#include "atomics.h"
#include "bobRuntime.h"
#include "intrinsics.h"
#include "objectModel.h"
#include "runtimeInternal.h"

#include <cstring>

namespace atomic = bob::runtime::atomic;

namespace {

constexpr uint64_t emptyHash = 0;
constexpr uint64_t removedHash = 1;
// Entries live in a separate runtime buffer (counted in the leak report) after
// its 16-byte object header.
constexpr uint64_t entriesHeader = 16;

BobClass entriesClass = {nullptr, nullptr, 0, nullptr, nullptr, 0, 0, nullptr};

// MurmurHash3's fmix64: the low bits, which the probe uses, depend on every bit.
constexpr uint64_t mixHash(uint64_t hash)
{
    hash ^= hash >> 33;
    hash *= 0xFF51AFD7ED558CCDull;
    hash ^= hash >> 33;
    hash *= 0xC4CEB9FE1A85EC53ull;
    hash ^= hash >> 33;
    return hash;
}

// What makes a hash unknown to whoever chooses the keys (docs/semantics.md, "The seed of the hashes").
// The multiplier is part of it: with a public one, keys can be made that collide under every seed.
struct HashKeys {
    uint64_t first;
    uint64_t second;
    uint64_t multiplier;
};

constexpr HashKeys keysFrom(uint64_t seed)
{
    constexpr uint64_t step = 0x9E3779B97F4A7C15ull;
    return {mixHash(seed + step), mixHash(seed + 2 * step), mixHash(seed + 3 * step) | 1};
}

// Until startHashes, and for good in a freestanding program and in compile-time code: the seed 0.
constinit HashKeys hashKeys = keysFrom(0);

uint64_t foldedProduct(uint64_t a, uint64_t b)
{
    uint64_t high = 0;
    uint64_t low = bob::runtime::intrinsic::multiplyFull(a, b, high);
    return low ^ high;
}

// Different words have different hashes.
uint64_t hashWord(uint64_t word)
{
    uint64_t hash = (word ^ hashKeys.first) * hashKeys.multiplier;
    return mixHash(hash ^ hash >> 29);
}

bool parseSeed(const uint8_t* text, uint64_t count, uint64_t& seed)
{
    uint64_t value = 0;
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t digit = static_cast<uint64_t>(text[i]) - '0';
        if (digit > 9 || value > (~uint64_t(0) - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    seed = value;
    return true;
}

uint64_t padded(uint64_t size)
{
    return (size + 7) & ~uint64_t(7);
}

uint64_t entrySize(const BobTable* table)
{
    return 8 + padded(table->key->size) + (table->value != nullptr ? padded(table->value->size) : 0);
}

uint8_t* entryAt(const BobTable* table, uint64_t index)
{
    return table->entries + entriesHeader + index * entrySize(table);
}

uint64_t& hashOf(uint8_t* entry)
{
    return *reinterpret_cast<uint64_t*>(entry);
}

uint8_t* keyOf(uint8_t* entry)
{
    return entry + 8;
}

uint8_t* valueOf(const BobTable* table, uint8_t* entry)
{
    return entry + 8 + padded(table->key->size);
}

void forEachEntry(BobTable* table, void (*visit)(BobTable*, uint8_t*))
{
    for (uint64_t i = 0; i < table->capacity; ++i) {
        uint8_t* entry = entryAt(table, i);
        if (hashOf(entry) > removedHash) {
            visit(table, entry);
        }
    }
}

void releaseEntry(BobTable* table, uint8_t* entry)
{
    if (table->key->release != nullptr) {
        table->key->release(keyOf(entry));
    }
    if (table->value != nullptr && table->value->release != nullptr) {
        table->value->release(valueOf(table, entry));
    }
}

void retainEntry(BobTable* table, uint8_t* entry)
{
    if (table->key->retain != nullptr) {
        table->key->retain(keyOf(entry));
    }
    if (table->value != nullptr && table->value->retain != nullptr) {
        table->value->retain(valueOf(table, entry));
    }
}

void destroyTable(void* object)
{
    auto* table = static_cast<BobTable*>(object);
    forEachEntry(table, releaseEntry);
    bobRelease(table->entries);
}

uint8_t* newEntries(const BobTable* table, uint64_t capacity)
{
    return static_cast<uint8_t*>(bobAllocBuffer(&entriesClass, entriesHeader + capacity * entrySize(table)));
}

BobTable* newTable(const BobElementType* key, const BobElementType* value, uint64_t capacity)
{
    auto* table = static_cast<BobTable*>(bobAllocBuffer(&bobTableClass, sizeof(BobTable)));
    table->key = key;
    table->value = value;
    table->capacity = capacity;
    table->entries = newEntries(table, capacity);
    return table;
}

// The entry holding `key`, or the free entry where it would go.
uint8_t* probe(const BobTable* table, const void* key, uint64_t hash, bool& found)
{
    uint64_t mask = table->capacity - 1;
    uint8_t* firstFree = nullptr;
    for (uint64_t i = hash & mask;; i = (i + 1) & mask) {
        uint8_t* entry = entryAt(table, i);
        uint64_t h = hashOf(entry);
        if (h == emptyHash) {
            found = false;
            return firstFree != nullptr ? firstFree : entry;
        }
        if (h == removedHash) {
            firstFree = firstFree != nullptr ? firstFree : entry;
        }
        else if (h == hash && bob::runtime::elementsEqual(table->key, keyOf(entry), key)) {
            found = true;
            return entry;
        }
    }
}

uint64_t hashKey(const BobTable* table, const void* key)
{
    uint64_t hash = bob::runtime::elementHash(table->key, key);
    return hash <= removedHash ? hash + 2 : hash;
}

// Rebuilds the entries with `capacity` slots (dropping removed markers).
void rehash(BobTable* table, uint64_t capacity)
{
    uint8_t* old = table->entries;
    uint64_t oldCapacity = table->capacity;
    uint64_t size = entrySize(table);
    table->capacity = capacity;
    table->entries = newEntries(table, capacity);
    table->used = table->count;
    for (uint64_t i = 0; i < oldCapacity; ++i) {
        uint8_t* entry = old + entriesHeader + i * size;
        if (hashOf(entry) > removedHash) {
            bool found = false;
            uint8_t* target = probe(table, keyOf(entry), hashOf(entry), found);
            bob::runtime::copyBytes(target, entry, size);
        }
    }
    bobRelease(old);
}

BobTable* makeUnique(void** slot, const BobElementType* key, const BobElementType* value)
{
    auto* table = static_cast<BobTable*>(*slot);
    if (table == nullptr) {
        table = newTable(key, value, 8);
        *slot = table;
        return table;
    }
    if (atomic::load(&table->header.refCount) == 1) {
        return table;
    }
    BobTable* copy = newTable(key, value, table->capacity);
    bob::runtime::copyBytes(copy->entries + entriesHeader, table->entries + entriesHeader, table->capacity * entrySize(table));
    copy->count = table->count;
    copy->used = table->used;
    forEachEntry(copy, retainEntry);
    bobRelease(table);
    *slot = copy;
    return copy;
}

}

namespace bob::runtime {

void retainPointer(void* element)
{
    bobRetain(*static_cast<void**>(element));
}

void releasePointer(void* element)
{
    bobRelease(*static_cast<void**>(element));
}

void seedHashes(uint64_t seed)
{
    hashKeys = keysFrom(seed);
}

void startHashes(const uint8_t* text, uint64_t count, uint64_t random)
{
    uint64_t seed = random;
    if (count > 0 && !parseSeed(text, count, seed)) {
        static const char message[] = "bob: BOB_HASH_SEED isn't a whole number from 0 to 18446744073709551615, so this run has a random seed\n";
        bobRuntimeWrite(static_cast<int32_t>(abi::StreamId::error), reinterpret_cast<const uint8_t*>(message), sizeof(message) - 1);
    }
    seedHashes(seed);
}

bool elementsEqual(const BobElementType* type, const void* a, const void* b)
{
    if (type->kind == 1) {
        return bobStringEquals(static_cast<const BobStr*>(a), static_cast<const BobStr*>(b));
    }
    if (type->kind == 2) {
        return type->equals(a, b);
    }
    return sameBytes(a, b, type->size);
}

// Eight bytes at a time. The length comes last: mixed in first, it could be cancelled by the
// first word, whatever the seed.
uint64_t hashBytes(const uint8_t* bytes, uint64_t count)
{
    uint64_t hash = hashKeys.second;
    uint64_t left = count;
    while (left >= 8) {
        uint64_t word;
        std::memcpy(&word, bytes, 8);
        hash = foldedProduct(hash ^ word, hashKeys.multiplier);
        bytes += 8;
        left -= 8;
    }
    if (left > 0) {
        uint64_t word = 0;
        for (uint64_t i = 0; i < left; ++i) {
            word |= static_cast<uint64_t>(bytes[i]) << (8 * i);
        }
        hash = foldedProduct(hash ^ word, hashKeys.multiplier);
    }
    return mixHash(hash ^ count);
}

// The usual integer keys come first: in a big table, lookups overlap their cache misses,
// and each instruction here limits by how much (docs/benchmarks.md, "What moved since November").
uint64_t elementHash(const BobElementType* type, const void* element)
{
    if (type->kind == 0 && type->size == 8) {
        uint64_t word;
        std::memcpy(&word, element, 8);
        return hashWord(word);
    }
    if (type->kind == 0 && type->size == 4) {
        uint32_t word;
        std::memcpy(&word, element, 4);
        return hashWord(word);
    }
    if (type->kind == 2) {
        return mixHash(type->hash(element));
    }
    if (type->kind == 1) {
        return bobStringHash(static_cast<const BobStr*>(element));
    }
    return hashBytes(static_cast<const uint8_t*>(element), type->size);
}

}

extern "C" {

BobClass bobTableClass = {nullptr, nullptr, 0, destroyTable, nullptr, 0, 0, nullptr};

uint64_t bobHashWord(uint64_t word)
{
    return hashWord(word);
}

uint64_t bobHashCombine(uint64_t hash, uint64_t value)
{
    return foldedProduct(hash ^ hashKeys.first, value ^ hashKeys.second);
}

void* bobTableAt(void* object, const void* key)
{
    auto* table = static_cast<BobTable*>(object);
    if (table == nullptr || table->count == 0) {
        return nullptr;
    }
    bool found = false;
    uint8_t* entry = probe(table, key, hashKey(table, key), found);
    if (!found) {
        return nullptr;
    }
    return table->value != nullptr ? valueOf(table, entry) : keyOf(entry);
}

void bobTableAtPut(void** slot, const void* key, const void* value, const BobElementType* keyType, const BobElementType* valueType)
{
    BobTable* table = makeUnique(slot, keyType, valueType);
    if ((table->used + 1) * 4 > table->capacity * 3) {
        rehash(table, table->count * 2 + 2 > table->capacity ? table->capacity * 2 : table->capacity);
    }
    uint64_t hash = hashKey(table, key);
    bool found = false;
    uint8_t* entry = probe(table, key, hash, found);
    if (found) {
        // The table keeps its key; the incoming copy is dropped.
        if (keyType->release != nullptr) {
            keyType->release(const_cast<void*>(key));
        }
        if (valueType != nullptr) {
            if (valueType->release != nullptr) {
                valueType->release(valueOf(table, entry));
            }
            bob::runtime::copyBytes(valueOf(table, entry), value, valueType->size);
        }
        return;
    }
    if (hashOf(entry) == emptyHash) {
        ++table->used;
    }
    hashOf(entry) = hash;
    bob::runtime::copyBytes(keyOf(entry), key, keyType->size);
    if (valueType != nullptr) {
        bob::runtime::copyBytes(valueOf(table, entry), value, valueType->size);
    }
    ++table->count;
}

bool bobTableRemove(void** slot, const void* key, const BobElementType* keyType, const BobElementType* valueType)
{
    if (*slot == nullptr || bobTableAt(*slot, key) == nullptr) {
        return false;
    }
    BobTable* table = makeUnique(slot, keyType, valueType);
    bool found = false;
    uint8_t* entry = probe(table, key, hashKey(table, key), found);
    releaseEntry(table, entry);
    hashOf(entry) = removedHash;
    --table->count;
    if (table->count == 0) {
        bobRelease(table);
        *slot = nullptr;
    }
    return true;
}

int64_t bobTableCount(void* object)
{
    return object != nullptr ? static_cast<int64_t>(static_cast<BobTable*>(object)->count) : 0;
}

int64_t bobTableNext(void* object, int64_t index)
{
    auto* table = static_cast<BobTable*>(object);
    if (table == nullptr) {
        return -1;
    }
    for (uint64_t i = static_cast<uint64_t>(index); i < table->capacity; ++i) {
        if (hashOf(entryAt(table, i)) > removedHash) {
            return static_cast<int64_t>(i);
        }
    }
    return -1;
}

void* bobTableKeyAt(void* object, int64_t index)
{
    return keyOf(entryAt(static_cast<BobTable*>(object), static_cast<uint64_t>(index)));
}

void* bobTableValueAt(void* object, int64_t index)
{
    auto* table = static_cast<BobTable*>(object);
    return valueOf(table, entryAt(table, static_cast<uint64_t>(index)));
}

namespace {

void* collect(void* object, bool keys)
{
    auto* table = static_cast<BobTable*>(object);
    if (table == nullptr || table->count == 0) {
        return nullptr;
    }
    const BobElementType* type = keys ? table->key : table->value;
    void* array = bobArrayNew(type, table->count);
    for (int64_t i = bobTableNext(table, 0); i >= 0; i = bobTableNext(table, i + 1)) {
        uint8_t* item = static_cast<uint8_t*>(keys ? bobTableKeyAt(table, i) : bobTableValueAt(table, i));
        if (type->retain != nullptr) {
            type->retain(item);
        }
        bobArrayPush(&array, item, type);
    }
    return array;
}

}

void* bobTableKeys(void* table)
{
    return collect(table, true);
}

void* bobTableValues(void* table)
{
    return collect(table, false);
}

}
