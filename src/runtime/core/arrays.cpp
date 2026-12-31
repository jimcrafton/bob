// `array`: a growable buffer with value semantics. Variables share one buffer
// (reference counted) until one of them changes it, which copies it first.

#include "abi.h"
#include "atomics.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "runtimeInternal.h"

namespace atomic = bob::runtime::atomic;

namespace {

uint8_t* dataOf(BobArray* array)
{
    return reinterpret_cast<uint8_t*>(array) + bob::abi::arrayDataOffset;
}

void destroyArray(void* object)
{
    auto* array = static_cast<BobArray*>(object);
    const BobElementType* type = array->element;
    if (type->release != nullptr) {
        for (uint64_t i = 0; i < array->count; ++i) {
            type->release(dataOf(array) + i * type->size);
        }
    }
}

uint64_t bytesFor(const BobElementType* type, uint64_t capacity)
{
    return bob::abi::arrayDataOffset + type->size * capacity;
}

}

extern "C" {

BobClass bobArrayClass = {nullptr, nullptr, 0, destroyArray, nullptr, 0, 0, nullptr};

void* bobArrayNew(const BobElementType* element, uint64_t capacity)
{
    if (capacity < 4) {
        capacity = 4;
    }
    auto* array = static_cast<BobArray*>(bobAllocBuffer(&bobArrayClass, bytesFor(element, capacity)));
    array->capacity = capacity;
    array->element = element;
    return array;
}

uint8_t* bobArrayMakeUnique(void** slot, const BobElementType* type)
{
    auto* array = static_cast<BobArray*>(*slot);
    if (array == nullptr) {
        array = static_cast<BobArray*>(bobArrayNew(type, 4));
        *slot = array;
        return dataOf(array);
    }
    if (atomic::load(&array->header.refCount) == 1 && (atomic::load(&array->header.flags) & bobObjectImmortal) == 0) {
        return dataOf(array);
    }
    auto* copy = static_cast<BobArray*>(bobArrayNew(type, array->count));
    bob::runtime::copyBytes(dataOf(copy), dataOf(array), array->count * type->size);
    copy->count = array->count;
    if (type->retain != nullptr) {
        for (uint64_t i = 0; i < copy->count; ++i) {
            type->retain(dataOf(copy) + i * type->size);
        }
    }
    bobRelease(array);
    *slot = copy;
    return dataOf(copy);
}

void bobArrayPush(void** slot, const void* element, const BobElementType* type)
{
    auto* array = static_cast<BobArray*>(*slot);
    bool unique = array != nullptr && atomic::load(&array->header.refCount) == 1 && (atomic::load(&array->header.flags) & bobObjectImmortal) == 0;
    if (!unique) {
        bobArrayMakeUnique(slot, type);
        array = static_cast<BobArray*>(*slot);
    }
    if (array->count == array->capacity) {
        uint64_t capacity = array->capacity * 2;
        array = static_cast<BobArray*>(bobGrowBuffer(array, bytesFor(type, capacity)));
        array->capacity = capacity;
        *slot = array;
    }
    uint8_t* end = dataOf(array) + array->count * type->size;
    switch (type->size) {
    case 8:
        *reinterpret_cast<uint64_t*>(end) = *static_cast<const uint64_t*>(element);
        break;
    case 4:
        *reinterpret_cast<uint32_t*>(end) = *static_cast<const uint32_t*>(element);
        break;
    case 2:
        *reinterpret_cast<uint16_t*>(end) = *static_cast<const uint16_t*>(element);
        break;
    case 1:
        *end = *static_cast<const uint8_t*>(element);
        break;
    default:
        bob::runtime::copyBytes(end, element, type->size);
        break;
    }
    ++array->count;
}

void bobArrayRemoveLast(void** slot, void* out, const BobElementType* type)
{
    auto* array = static_cast<BobArray*>(*slot);
    if (array == nullptr || array->count == 0) {
        bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::indexOutOfRange));
    }
    uint8_t* data = bobArrayMakeUnique(slot, type);
    array = static_cast<BobArray*>(*slot);
    --array->count;
    bob::runtime::copyBytes(out, data + array->count * type->size, type->size);
    if (array->count == 0) {
        bobRelease(array);
        *slot = nullptr;
    }
}

bool bobArrayIncludes(void* object, const void* element)
{
    auto* array = static_cast<BobArray*>(object);
    if (array == nullptr) {
        return false;
    }
    for (uint64_t i = 0; i < array->count; ++i) {
        if (bob::runtime::elementsEqual(array->element, dataOf(array) + i * array->element->size, element)) {
            return true;
        }
    }
    return false;
}

}
