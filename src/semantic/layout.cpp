#include "layout.h"

#include "semanticModel.h"

#include <algorithm>
#include <cinttypes>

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

Aggregate layoutOf(const Type* type);

// `@[packed]` drops the fields' natural alignment; `@[align: n]` on a field or
// the record raises it (and applies inside a packed record too).
Aggregate recordLayout(const RecordInfo* record, size_t upTo, uint64_t* offset)
{
    Aggregate layout;
    if (record->isUnion) {
        for (const FieldInfo& field : record->fields) {
            Aggregate inner = layoutOf(field.type);
            layout.size = std::max(layout.size, inner.size);
            layout.alignment = std::max(layout.alignment, inner.alignment);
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
        Aggregate inner = layoutOf(field.type);
        uint64_t alignment = std::max(record->packed ? 1 : inner.alignment, field.align);
        layout.add(inner.size, alignment, alignment == 1, &unitOffset);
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
            Aggregate inner = layoutOf(member.payload);
            layout.size = std::max(layout.size, inner.size);
            layout.alignment = std::max(layout.alignment, inner.alignment);
        }
    }
    return layout;
}

// Size and alignment in one walk: asking for each at every level would take 2^depth steps.
Aggregate layoutOf(const Type* type)
{
    type = canonical(type);
    switch (type->kind) {
    case TypeKind::boolType:
        return {1, 1};
    case TypeKind::integer:
    case TypeKind::real:
    case TypeKind::enumType:
    case TypeKind::subrange:
    case TypeKind::character:
    case TypeKind::ioPort:
    case TypeKind::vector:
        return {type->bits / 8, type->bits / 8};
    case TypeKind::set:
        return isBitSet(type) ? Aggregate{type->bits / 8, type->bits / 8} : Aggregate{8, 8};
    case TypeKind::record: {
        Aggregate layout = recordLayout(type->record, SIZE_MAX, nullptr);
        return {layout.total(), layout.alignment};
    }
    case TypeKind::payloadEnum: {
        Aggregate payload = payloadLayout(type->enumInfo);
        Aggregate layout;
        layout.add(type->bits / 8, type->bits / 8, false);
        layout.add(payload.size, payload.alignment, false);
        return {layout.total(), layout.alignment};
    }
    case TypeKind::fixedArray: {
        Aggregate element = layoutOf(type->inner);
        return {type->count * element.size, element.alignment};
    }
    case TypeKind::optional: {
        if (isWordOptional(type)) {
            return {8, 8};
        }
        Aggregate inner = layoutOf(type->inner);
        Aggregate layout;
        layout.add(1, 1, false);
        layout.add(inner.size, inner.alignment, false);
        return {layout.total(), layout.alignment};
    }
    case TypeKind::block:
    case TypeKind::slice:
    case TypeKind::string:      // inline up to 15 bytes, or a buffer and its count (objectModel.h's BobStr)
    case TypeKind::stringView:
        return {16, 8};
    default:
        return {8, 8}; // references, pointers and containers are one pointer
    }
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
    return layoutOf(type).size;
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
    return layoutOf(type).alignment;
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

std::string fingerprintOf(const std::string& text)
{
    uint64_t value = 14695981039346656037ull;
    for (unsigned char c : text) {
        value = (value ^ c) * 1099511628211ull;
    }
    char hex[20];
    std::snprintf(hex, sizeof(hex), "%016" PRIx64, value);
    return hex;
}

namespace {

// A type as code passes and stores it: values with their size, so a changed record counts.
std::string storedAs(const Type* type)
{
    if (type == nullptr) {
        return "void";
    }
    if (type->isSelf) {
        return "Self";
    }
    type = canonical(type);
    const std::string unit = type->kind == TypeKind::classType && type->classInfo != nullptr ? type->classInfo->unitName + "." : "";
    const bool isValue = type->kind == TypeKind::record || type->kind == TypeKind::payloadEnum || type->kind == TypeKind::fixedArray || type->kind == TypeKind::optional;
    return unit + type->name + (isValue ? "/" + std::to_string(sizeOf(type)) : "");
}

}

std::string calledAs(const MessageInfo* message)
{
    if (message == nullptr) {
        return "";
    }
    std::string text = "(";
    for (const LocalInfo* param : message->params) {
        text += storedAs(param->type) + ",";
    }
    // The generated `copy` answers the class it's in.
    return text + ")" + (message->isCopy ? "Self" : storedAs(message->returnType)) + (message->slotFailureType != nullptr ? "!" : "") + (message->isAsync ? "~" : "") +
           (message->executor != nullptr ? "@" + message->executor->symbolName : "");
}

std::string fieldLayout(const ClassInfo* info)
{
    std::string text = info->isShareable ? "shareable;" : info->executor != nullptr ? "@" + info->executor->symbolName + ";" : "";
    for (const FieldInfo& field : info->fields) {
        // One whose accessor is a message isn't read directly.
        const bool isReplaced = field.isPublic && (info->lookup(field.name) != nullptr || info->lookup(field.name + ":=") != nullptr);
        text += field.name + ":" + storedAs(field.type) + "@" + std::to_string(objectFieldOffset(info, field.index)) + (field.required ? "r" : "") +
                (isReplaced ? "m" : "") + (field.isAtomic ? "a" : field.isMutex ? "l" : field.isSpinLock ? "s" : "") + std::to_string(static_cast<int>(field.ownership)) + ";";
    }
    return fingerprintOf(text);
}

std::string messageLayout(const ClassInfo* info)
{
    std::string text;
    for (const std::string& selector : info->isProtocol ? info->witnessSelectors() : info->slotSelectors) {
        text += selector + calledAs(info->lookup(selector)) + ";";
    }
    for (const std::string& selector : info->classSlots) {
        text += "class " + selector + calledAs(info->lookupClassSide(selector)) + ";";
    }
    return fingerprintOf(text);
}

}
