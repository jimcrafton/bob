#include "layout.h"

#include "semanticModel.h"

#include <algorithm>

namespace bob::sema {

namespace {

uint64_t roundUp(uint64_t value, uint64_t alignment)
{
    return alignment <= 1 ? value : (value + alignment - 1) / alignment * alignment;
}

struct Aggregate {
    uint64_t size = 0;
    uint64_t alignment = 1;

    void add(uint64_t fieldSize, uint64_t fieldAlignment, bool packed, uint64_t* offset = nullptr)
    {
        if (!packed) {
            size = roundUp(size, fieldAlignment);
            alignment = std::max(alignment, fieldAlignment);
        }
        if (offset != nullptr) {
            *offset = size;
        }
        size += fieldSize;
    }

    uint64_t total() const { return roundUp(size, alignment); }
};

// `@[packed]` drops the fields' natural alignment; `@[align: n]` on a field or
// the record raises it (and applies inside a packed record too).
Aggregate recordLayout(const RecordInfo* record, size_t upTo, uint64_t* offset)
{
    Aggregate layout;
    if (record->isUnion) {
        for (const FieldInfo& field : record->fields) {
            layout.size = std::max(layout.size, sizeOf(field.type));
            layout.alignment = std::max(layout.alignment, alignmentOf(field.type));
        }
        layout.alignment = std::max(layout.alignment, record->align);
        if (offset != nullptr) {
            *offset = 0;
        }
        return layout;
    }
    uint64_t unitOffset = 0;
    for (size_t i = 0; i < record->fields.size(); ++i) {
        const FieldInfo& field = record->fields[i];
        // A bit-field in the previous one's unit takes no space of its own (MSVC layout).
        if (field.continuesUnit) {
            if (i == upTo && offset != nullptr) {
                *offset = unitOffset;
            }
            continue;
        }
        uint64_t natural = record->packed ? 1 : alignmentOf(field.type);
        uint64_t alignment = std::max(natural, field.align);
        layout.add(sizeOf(field.type), alignment, alignment == 1, &unitOffset);
        if (i == upTo && offset != nullptr) {
            *offset = unitOffset;
        }
    }
    layout.alignment = std::max(layout.alignment, record->align);
    return layout;
}

// The largest payload's size and the strictest alignment: every member's payload starts
// at the same offset, after the tag.
Aggregate payloadLayout(const EnumInfo* info)
{
    Aggregate layout;
    for (const EnumMemberInfo& member : info->members) {
        if (member.payload != nullptr && member.payload->kind != TypeKind::error) {
            layout.size = std::max(layout.size, sizeOf(member.payload));
            layout.alignment = std::max(layout.alignment, alignmentOf(member.payload));
        }
    }
    return layout;
}

Aggregate objectLayout(const ClassInfo* info, size_t upTo, uint64_t* offset)
{
    Aggregate layout;
    layout.add(8, 8, false);  // isa
    layout.add(4, 4, false);  // refCount
    layout.add(4, 4, false);  // flags
    if (info->isShareable) {
        layout.add(40, 8, false);  // BobTurn (design §10.4 decision 6)
    }
    for (size_t i = 0; i < info->fields.size(); ++i) {
        const Type* field = info->fields[i].type;
        if (info->fields[i].isMutex) {
            layout.add(48, 8, false);  // BobMutex (design §10.4 decision 7)
        }
        if (info->fields[i].isSpinLock) {
            layout.add(8, 8, false);  // the lock word (design §6.8 decision 8)
        }
        layout.add(sizeOf(field), alignmentOf(field), false, i == upTo ? offset : nullptr);
    }
    return layout;
}

}

uint64_t sizeOf(const Type* type)
{
    type = canonical(type);
    switch (type->kind) {
    case TypeKind::boolType:
        return 1;
    case TypeKind::integer:
    case TypeKind::real:
    case TypeKind::enumType:
    case TypeKind::subrange:
    case TypeKind::character:
    case TypeKind::ioPort:
    case TypeKind::vector:
        return type->bits / 8;
    case TypeKind::set:
        return isBitSet(type) ? type->bits / 8 : 8;
    case TypeKind::record:
        return recordLayout(type->record, SIZE_MAX, nullptr).total();
    case TypeKind::payloadEnum: {
        Aggregate payload = payloadLayout(type->enumInfo);
        Aggregate layout;
        layout.add(type->bits / 8, type->bits / 8, false);
        layout.add(payload.size, payload.alignment, false);
        return layout.total();
    }
    case TypeKind::fixedArray:
        return type->count * sizeOf(type->inner);
    case TypeKind::optional:
        if (isWordOptional(type)) {
            return 8;
        }
        {
            Aggregate layout;
            layout.add(1, 1, false);
            layout.add(sizeOf(type->inner), alignmentOf(type->inner), false);
            return layout.total();
        }
    case TypeKind::block:
    case TypeKind::slice:
    case TypeKind::string:      // inline up to 15 bytes, or a buffer and its count (objectModel.h's BobStr)
    case TypeKind::stringView:
        return 16;
    default:
        return 8; // references, pointers and containers are one pointer
    }
}

uint64_t payloadSize(const EnumInfo* info)
{
    return payloadLayout(info).size;
}

uint64_t payloadAlignment(const EnumInfo* info)
{
    return payloadLayout(info).alignment;
}

uint64_t payloadOffset(const Type* payloadEnum)
{
    return roundUp(payloadEnum->bits / 8, payloadLayout(payloadEnum->enumInfo).alignment);
}

uint64_t heapAlignmentOf(const Type* type)
{
    type = canonical(type);
    switch (type->kind) {
    case TypeKind::vector:
        return 8;
    case TypeKind::fixedArray:
        return heapAlignmentOf(type->inner);
    case TypeKind::optional:
        return isWordOptional(type) ? 8 : heapAlignmentOf(type->inner);
    case TypeKind::record: {
        if (type->record->packed) {
            return alignmentOf(type);
        }
        uint64_t alignment = std::max<uint64_t>(type->record->align, 1);
        for (const FieldInfo& field : type->record->fields) {
            alignment = std::max({alignment, field.align, heapAlignmentOf(field.type)});
        }
        return alignment;
    }
    default:
        return alignmentOf(type);
    }
}

uint64_t alignmentOf(const Type* type)
{
    type = canonical(type);
    switch (type->kind) {
    case TypeKind::boolType:
        return 1;
    case TypeKind::integer:
    case TypeKind::real:
    case TypeKind::enumType:
    case TypeKind::subrange:
    case TypeKind::character:
    case TypeKind::ioPort:
        return type->bits / 8;
    case TypeKind::set:
        return isBitSet(type) ? type->bits / 8 : 8;
    case TypeKind::vector:
        return type->bits / 8;
    case TypeKind::record:
        return recordLayout(type->record, SIZE_MAX, nullptr).alignment;
    case TypeKind::payloadEnum:
        return std::max<uint64_t>(type->bits / 8, payloadLayout(type->enumInfo).alignment);
    case TypeKind::fixedArray:
        return alignmentOf(type->inner);
    case TypeKind::optional:
        return isWordOptional(type) ? 8 : alignmentOf(type->inner);
    default:
        return 8;
    }
}

uint64_t fieldOffset(const RecordInfo* record, size_t index)
{
    uint64_t offset = 0;
    recordLayout(record, index, &offset);
    return offset;
}

uint64_t objectSize(const ClassInfo* info)
{
    return objectLayout(info, SIZE_MAX, nullptr).total();
}

uint64_t objectFieldOffset(const ClassInfo* info, size_t index)
{
    uint64_t offset = 0;
    objectLayout(info, index, &offset);
    return offset;
}

}
