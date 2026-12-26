// The types a debugger sees (`bobc -g`). Every offset and size comes from the LLVM types the code
// is generated with, or from the runtime's own structures (docs/debugging.md lists the mapping).

#include "codegenInternal.h"

#include <llvm/ADT/APSInt.h>
#include <llvm/BinaryFormat/Dwarf.h>

#include <cstddef>

namespace bob::codegen::detail {

uint64_t Generator::debugSize(const Type* type)
{
    return module_->getDataLayout().getTypeAllocSize(llvmType(type));
}

// Tells types of the same name in different modules apart.
std::string Generator::debugTypeId(const sema::Origin& origin, const std::string& name) const
{
    std::string unit = origin.module != nullptr ? origin.module->name : model_.program.name;
    return unit + "." + (origin.space.empty() ? "" : origin.space + ".") + name;
}

llvm::DIType* Generator::debugType(const Type* type)
{
    if (type == nullptr) {
        return nullptr;
    }
    type = sema::canonical(type);
    auto it = debugTypes_.find(type);
    if (it != debugTypes_.end()) {
        return it->second;
    }
    // A type that can contain itself is in the table before its fields are described.
    llvm::DIType* made = makeDebugType(type);
    debugTypes_[type] = made;
    return made;
}

llvm::DIType* Generator::debugPointer(llvm::DIType* pointee)
{
    return debug_->builder().createPointerType(pointee, 64);
}

// A word the program only passes around.
llvm::DIType* Generator::debugWord(const std::string& name)
{
    return debug_->builder().createTypedef(debugPointer(nullptr), name, debug_->file(), 0, debug_->file());
}

llvm::DICompositeType* Generator::debugStruct(const std::string& name, const std::string& id, uint64_t size, bool isUnion)
{
    llvm::DIBuilder& dib = debug_->builder();
    if (isUnion) {
        return dib.createUnionType(debug_->file(), name, debug_->file(), 0, size * 8, 0, llvm::DINode::FlagZero, {}, 0, id);
    }
    return dib.createStructType(debug_->file(), name, debug_->file(), 0, size * 8, 0, llvm::DINode::FlagZero, nullptr, {}, 0, nullptr, id);
}

void Generator::setDebugFields(llvm::DICompositeType*& type, const std::vector<DebugField>& fields, llvm::DIType* base)
{
    llvm::DIBuilder& dib = debug_->builder();
    std::vector<llvm::Metadata*> members;
    if (base != nullptr) {
        members.push_back(dib.createInheritance(type, base, 0, 0, llvm::DINode::FlagPublic));
    }
    for (const DebugField& field : fields) {
        // A tuple's unlabelled elements are "0", "1", …: not names a debugger's expressions can use.
        std::string name = !field.name.empty() && field.name[0] >= '0' && field.name[0] <= '9' ? "_" + field.name : field.name;
        uint32_t line = field.decl != nullptr ? debug_->line(field.decl->range.begin) : 0;
        if (field.bits != nullptr) {
            uint64_t unit = field.offset * 8;
            members.push_back(dib.createBitFieldMemberType(type, name, debug_->file(), line, field.bits->bitWidth, unit + field.bits->bitOffset, unit,
                                                           llvm::DINode::FlagZero, field.type));
            continue;
        }
        members.push_back(dib.createMemberType(type, name, debug_->file(), line, field.size * 8, 0, field.offset * 8, llvm::DINode::FlagZero, field.type));
    }
    dib.replaceArrays(type, dib.getOrCreateArray(members));
}

llvm::DIType* Generator::debugArray(const Type* element, uint64_t count)
{
    llvm::DIBuilder& dib = debug_->builder();
    llvm::Metadata* range = dib.getOrCreateSubrange(0, static_cast<int64_t>(count));
    return dib.createArrayType(count * debugSize(element) * 8, 0, debugType(element), dib.getOrCreateArray({range}));
}

llvm::DIType* Generator::debugEnum(const sema::EnumInfo* info, const std::string& name, uint32_t bits, bool isSigned)
{
    llvm::DIBuilder& dib = debug_->builder();
    std::vector<llvm::Metadata*> members;
    for (const sema::EnumMemberInfo& member : info->members) {
        members.push_back(dib.createEnumerator(member.name, llvm::APSInt(llvm::APInt(bits, member.value, false, true), !isSigned)));
    }
    llvm::DIType* storage = dib.createBasicType((isSigned ? "int" : "uint") + std::to_string(bits), bits,
                                                isSigned ? llvm::dwarf::DW_ATE_signed : llvm::dwarf::DW_ATE_unsigned);
    bool own = info->origin.module == nullptr && info->decl != nullptr;
    return dib.createEnumerationType(debug_->file(), name, debug_->file(), own ? debug_->line(info->decl->range.begin) : 0, bits, 0,
                                     dib.getOrCreateArray(members), storage, 0, debugTypeId(info->origin, name), true);
}

// A reference: a pointer to a struct that starts with the object header.
llvm::DIType* Generator::debugObject(const Type* type, const std::string& name, const std::string& id, uint64_t size)
{
    if (debugObjectBase_ == nullptr) {
        debugObjectBase_ = debugStruct("objectHeader", "objectHeader", abi::objectHeaderSize);
    }
    llvm::DICompositeType* object = debugStruct(name, id, size);
    llvm::DIType* reference = debugPointer(object);
    debugTypes_[type] = reference;

    llvm::DIBuilder& dib = debug_->builder();
    llvm::DIType* count = dib.createBasicType("uint64", 64, llvm::dwarf::DW_ATE_unsigned);
    std::vector<DebugField> fields;
    const sema::ClassInfo* info = type->kind == TypeKind::classType ? type->classInfo : nullptr;
    if (info != nullptr && !info->isProtocol) {
        const llvm::DataLayout& layout = module_->getDataLayout();
        const llvm::StructLayout* offsets = layout.getStructLayout(objectType(info));
        unsigned first = info->isShareable ? 4 : 3;
        for (size_t i = 0; i < info->fields.size(); ++i) {
            const sema::FieldInfo& field = info->fields[i];
            uint64_t offset = offsets->getElementOffset(static_cast<unsigned>(i) + first);
            // A lock comes before the value it guards.
            if (field.isMutex || field.isSpinLock) {
                offset += layout.getStructLayout(llvm::cast<llvm::StructType>(fieldStorageType(field)))->getElementOffset(1);
            }
            bool own = field.owner != nullptr && field.owner->origin.module == nullptr;
            fields.push_back({field.name, debugType(field.type), offset, debugSize(field.type), own ? field.decl : nullptr});
        }
    }
    else if (type->kind == TypeKind::array) {
        fields = {{"count", count, offsetof(BobArray, count), 8},
                  {"capacity", count, offsetof(BobArray, capacity), 8},
                  {"elements", debugArray(type->inner, 1), abi::arrayDataOffset, debugSize(type->inner)}};
    }
    else if (type->kind == TypeKind::dictionary || type->kind == TypeKind::hashtable || type->kind == TypeKind::set) {
        fields = {{"count", count, offsetof(BobTable, count), 8},
                  {"capacity", count, offsetof(BobTable, capacity), 8},
                  {"entries", debugPointer(nullptr), offsetof(BobTable, entries), 8}};
    }
    setDebugFields(object, fields, debugObjectBase_);
    return reference;
}

llvm::DIType* Generator::makeDebugType(const Type* type)
{
    llvm::DIBuilder& dib = debug_->builder();
    llvm::DIFile* file = debug_->file();
    const std::string& name = type->name;
    if (type->distinctOf != nullptr && type->kind != TypeKind::opaque) {
        return dib.createTypedef(debugType(type->distinctOf), name, file, 0, file);
    }
    auto basic = [&](const std::string& basicName, uint64_t bits, unsigned encoding) { return dib.createBasicType(basicName, bits, encoding); };
    auto integer = [&](uint32_t bits, bool isSigned) {
        return basic((isSigned ? "int" : "uint") + std::to_string(bits), bits, isSigned ? llvm::dwarf::DW_ATE_signed : llvm::dwarf::DW_ATE_unsigned);
    };
    switch (type->kind) {
    case TypeKind::voidType:
        return nullptr;
    case TypeKind::boolType:
        return basic("bool", 8, llvm::dwarf::DW_ATE_boolean);
    case TypeKind::integer:
        return integer(type->bits, type->isSigned);
    case TypeKind::real:
        return basic(name, type->bits, llvm::dwarf::DW_ATE_float);
    case TypeKind::character:
        return basic(name, type->bits, llvm::dwarf::DW_ATE_UTF);
    case TypeKind::ioPort:
        return integer(type->bits, false);
    case TypeKind::subrange:
        return dib.createTypedef(debugType(type->inner), name, file, 0, file);
    case TypeKind::enumType:
        return debugEnum(type->enumInfo, name, type->bits, type->isSigned);
    case TypeKind::fixedArray:
    case TypeKind::vector:
        return debugArray(type->inner, type->count);
    case TypeKind::pointer: {
        llvm::DIType* pointee = debugType(type->inner);
        if (type->isVolatile) {
            pointee = dib.createQualifiedType(llvm::dwarf::DW_TAG_volatile_type, pointee);
        }
        return debugPointer(pointee);
    }
    case TypeKind::string:
    case TypeKind::stringView: {
        llvm::DIType* byte = integer(8, false);
        llvm::DIType* text = basic("char", 8, llvm::dwarf::DW_ATE_signed_char);
        llvm::Metadata* one = dib.getOrCreateSubrange(0, 1);
        llvm::Metadata* inlineCount = dib.getOrCreateSubrange(0, static_cast<int64_t>(bobStringInlineCapacity));
        llvm::DICompositeType* buffer = debugStruct("stringBuffer", "stringBuffer", sizeof(BobString));
        setDebugFields(buffer, {{"byteCount", integer(64, false), abi::stringCountOffset, 8},
                                {"bytes", dib.createArrayType(8, 0, text, dib.getOrCreateArray({one})), abi::stringBytesOffset, 1}});
        // One of the two forms (BobStr): `inlineBytes` when `inlineInfo` is 128 or more, else `buffer` and `info`.
        llvm::DICompositeType* value = debugStruct("string", "string", sizeof(BobStr));
        setDebugFields(value, {{"buffer", debugPointer(buffer), offsetof(BobStr, word), 8},
                               {"info", integer(64, false), offsetof(BobStr, info), 8},
                               {"inlineBytes", dib.createArrayType(bobStringInlineCapacity * 8, 0, text, dib.getOrCreateArray({inlineCount})), 0,
                                bobStringInlineCapacity},
                               {"inlineInfo", byte, bobStringInlineCapacity, 1}});
        return value;
    }
    case TypeKind::block: {
        llvm::DICompositeType* value = debugStruct(name, name, 16);
        setDebugFields(value, {{"code", debugPointer(nullptr), 0, 8}, {"environment", debugPointer(nullptr), 8, 8}});
        return value;
    }
    case TypeKind::slice: {
        llvm::DICompositeType* value = debugStruct(name, name, 16);
        debugTypes_[type] = value;
        setDebugFields(value, {{"data", debugPointer(debugType(type->inner)), 0, 8}, {"count", integer(64, true), 8, 8}});
        return value;
    }
    case TypeKind::optional: {
        if (!sema::isValueOptional(type)) {
            return debugType(type->inner);
        }
        const llvm::StructLayout* offsets = module_->getDataLayout().getStructLayout(llvm::cast<llvm::StructType>(llvmType(type)));
        llvm::DICompositeType* value = debugStruct(name, name, offsets->getSizeInBytes());
        debugTypes_[type] = value;
        setDebugFields(value, {{"hasValue", basic("bool", 8, llvm::dwarf::DW_ATE_boolean), 0, 1},
                               {"value", debugType(type->inner), offsets->getElementOffset(1), debugSize(type->inner)}});
        return value;
    }
    case TypeKind::record: {
        const sema::RecordInfo* record = type->record;
        const llvm::StructLayout* offsets = module_->getDataLayout().getStructLayout(structType(record));
        llvm::DICompositeType* value =
            debugStruct(name, record->isTuple ? name : debugTypeId(record->origin, name), offsets->getSizeInBytes(), record->isUnion);
        debugTypes_[type] = value;
        std::vector<DebugField> fields;
        for (size_t i = 0; i < record->fields.size(); ++i) {
            const sema::FieldInfo& field = record->fields[i];
            uint64_t offset = record->isUnion ? uint64_t(0) : offsets->getElementOffset(recordSlot(record, i));
            fields.push_back({field.name, debugType(field.type), offset, debugSize(field.type), record->origin.module == nullptr ? field.decl : nullptr,
                              field.bitWidth != 0 ? &field : nullptr});
        }
        setDebugFields(value, fields);
        // A union doesn't say which of its fields is the one in use.
        if (!record->isUnion) {
            std::vector<std::string> names;
            for (const DebugField& field : fields) {
                names.push_back(field.name);
            }
            natvis_.record(name, names);
        }
        return value;
    }
    case TypeKind::payloadEnum: {
        const llvm::StructLayout* offsets = module_->getDataLayout().getStructLayout(llvm::cast<llvm::StructType>(llvmType(type)));
        std::string id = debugTypeId(type->enumInfo->origin, name);
        llvm::DICompositeType* value = debugStruct(name, id, offsets->getSizeInBytes());
        debugTypes_[type] = value;
        llvm::DICompositeType* payload = debugStruct(name + ".payload", id + ".payload", offsets->getSizeInBytes() - offsets->getElementOffset(1), true);
        std::vector<DebugField> members;
        for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
            if (member.payload != nullptr) {
                members.push_back({member.name, debugType(member.payload), 0, debugSize(member.payload)});
            }
        }
        setDebugFields(payload, members);
        setDebugFields(value, {{"tag", debugEnum(type->enumInfo, name + ".tag", type->bits, false), 0, type->bits / 8},
                               {"payload", payload, offsets->getElementOffset(1), offsets->getSizeInBytes() - offsets->getElementOffset(1)}});
        return value;
    }
    case TypeKind::classType: {
        const sema::ClassInfo* info = type->classInfo;
        natvis_.object(info->name);
        uint64_t size = info->isProtocol ? abi::objectHeaderSize : static_cast<uint64_t>(module_->getDataLayout().getTypeAllocSize(objectType(info)));
        return debugObject(type, info->name, info->unitName + "." + info->name, size);
    }
    case TypeKind::array:
        return debugObject(type, name, name, abi::arrayDataOffset + debugSize(type->inner));
    case TypeKind::dictionary:
    case TypeKind::hashtable:
        return debugObject(type, name, name, sizeof(BobTable));
    case TypeKind::set:
        return sema::isBitSet(type) ? static_cast<llvm::DIType*>(integer(type->bits, false)) : debugObject(type, name, name, sizeof(BobTable));
    default:
        return debugWord(name);
    }
}

}
