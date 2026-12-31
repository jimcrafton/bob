// The types a debugger sees (`bobc -g`). Every offset and size comes from the LLVM types the code
// is generated with, or from the runtime's own structures (docs/debugging.md lists the mapping).

#include "codegenInternal.h"

#include <llvm/ADT/APSInt.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/BinaryFormat/Dwarf.h>

#include <algorithm>
#include <cstddef>

namespace bob::codegen::detail {

namespace {

// Names bob allows and a C++ expression can't use.
bool isCppKeyword(llvm::StringRef name)
{
    static const llvm::StringSet<> keywords = {
        "alignas", "alignof", "asm", "auto", "bool", "break", "case", "catch", "char", "class", "const", "constexpr", "continue", "decltype",
        "default", "delete", "do", "double", "else", "enum", "explicit", "export", "extern", "false", "float", "for", "friend", "goto", "if",
        "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "nullptr", "operator", "private", "protected", "public", "register",
        "return", "short", "signed", "sizeof", "static", "struct", "switch", "template", "this", "throw", "true", "try", "typedef", "typeid",
        "typename", "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while"};
    return keywords.contains(name);
}

// A tuple's unlabelled elements are "0", "1", …: not names a debugger's expressions can use.
std::string debugFieldName(const std::string& name)
{
    return !name.empty() && name[0] >= '0' && name[0] <= '9' ? "_" + name : name;
}

}

uint64_t Generator::debugSize(const Type* type)
{
    return module_->getDataLayout().getTypeAllocSize(llvmType(type));
}

// Debuggers look a type up by its name alone, so a module's types have the module's name in theirs, in its own frames too:
// `other.Pair`. So do a program's in a namespace: `net.Socket`. Its others, and those the compiler makes, are plain.
std::string Generator::debugQualified(const sema::Origin& origin, const ast::Node* decl, const std::string& name) const
{
    if (origin.module == nullptr && (!debugsModule_ || decl == nullptr)) {
        return origin.space.empty() ? name : origin.space + "." + name;
    }
    return debugTypeId(origin, name);
}

// A class, record or enum. `Vector of: int32`, made from a generic one, is `Vector<int32>`.
std::string Generator::debugDeclaredName(const sema::Origin& origin, const ast::Node* decl, std::string name) const
{
    if (const sema::GenericCopy* copy = origin.copy) {
        name = copy->patternName;
        for (const sema::GenericArgument& argument : copy->arguments) {
            name += (&argument == &copy->arguments.front() ? "<" : ", ") + (argument.isValue ? argument.text : debugTypeName(argument.type));
        }
        name += ">";
    }
    if (const sema::ModuleInfo* home = sema::homeOf(origin)) {
        return debugQualified(sema::Origin{home, false, origin.space}, decl, name);
    }
    return debugQualified(origin, decl, name);
}

std::string Generator::debugClassName(const sema::ClassInfo* info) const
{
    return debugDeclaredName(info->origin, info->decl, info->name);
}

// A type's name in the debugger. Natvis, and debuggers' expressions, read C++: `array of: int32` is `array<int32>`.
std::string Generator::debugTypeName(const Type* type) const
{
    type = sema::canonical(type);
    if (type == nullptr || type->kind == TypeKind::voidType) {
        return "void";
    }
    if (type->distinctOf != nullptr) {
        return type->name;
    }
    auto of = [&](const std::string& kind, const Type* inner) { return kind + "<" + debugTypeName(inner) + ">"; };
    auto pair = [&](const std::string& kind, const Type* first, const Type* second) {
        return kind + "<" + debugTypeName(first) + ", " + debugTypeName(second) + ">";
    };
    switch (type->kind) {
    case TypeKind::classType:
        return debugClassName(type->classInfo);
    case TypeKind::payloadEnum:
        // What a message with several error types fails with: `LoadError or ParseError`.
        if (type->enumInfo->isErrorUnion) {
            std::string name;
            for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
                name += (name.empty() ? "errors<" : ", ") + debugTypeName(member.payload);
            }
            return name + ">";
        }
        [[fallthrough]];
    case TypeKind::enumType:
        return debugDeclaredName(type->enumInfo->origin, type->enumInfo->decl, type->name);
    case TypeKind::record: {
        const sema::RecordInfo* record = type->record;
        if (!record->isTuple) {
            return debugDeclaredName(record->origin, record->decl, type->name);
        }
        std::string name;
        for (const sema::FieldInfo& field : record->fields) {
            name += (name.empty() ? "tuple<" : ", ") + debugTypeName(field.type) + (record->labelled ? " " + field.name : "");
        }
        return name + ">";
    }
    case TypeKind::block:
    case TypeKind::cFunction: {
        std::string params;
        for (const Type* param : type->params) {
            params += (params.empty() ? "" : ", ") + debugTypeName(param);
        }
        return std::string(type->kind == TypeKind::block ? "block" : "cFunction") + "<" + debugTypeName(type->result) + "(" + params + ")>";
    }
    case TypeKind::subrange:
        // One without a name of its own is called by its bounds.
        return type->name.find(' ') == std::string::npos ? type->name
                                                         : "subrange<" + std::to_string(type->low) + ", " + std::to_string(type->high) + ">";
    case TypeKind::pointer:
        return debugTypeName(type->inner) + "*";
    case TypeKind::fixedArray:
        return debugTypeName(type->inner) + "[" + std::to_string(type->count) + "]";
    case TypeKind::optional:
        return of("optional", type->inner);
    case TypeKind::array:
        return of("array", type->inner);
    case TypeKind::slice:
        return of("slice", type->inner);
    case TypeKind::set:
        return of("set", type->inner);
    case TypeKind::ioPort:
        return of("port", type->inner);
    case TypeKind::dictionary:
        return "dictionary<string, " + debugTypeName(type->inner) + ">";
    case TypeKind::hashtable:
        return pair("hashtable", type->key, type->inner);
    case TypeKind::task:
        if (type->key != nullptr) {
            return pair("Task", type->inner, type->key);
        }
        return type->inner->kind == TypeKind::voidType ? "Task" : of("Task", type->inner);
    case TypeKind::classObject:
        return "Class";
    case TypeKind::stringView:
        return "string";
    default:
        return type->name;
    }
}

// The C++ expression for a field of the value a Natvis entry describes, or "". A field named like a C++ keyword is reached
// by its offset, when its type has a name a cast can use.
std::string Generator::debugFieldExpression(const DebugField& field, const Type* type) const
{
    std::string name = debugFieldName(field.name);
    type = sema::canonical(type);
    while (type->distinctOf != nullptr && type->kind != TypeKind::opaque) {
        type = sema::canonical(type->distinctOf);
    }
    // Just the number: it would show as a character too.
    const char* format = type->kind == TypeKind::integer && type->bits == 8 && type->isSigned ? ",d" : "";
    if (!isCppKeyword(name)) {
        return name + format;
    }
    std::string cast;
    switch (type->kind) {
    case TypeKind::boolType:
        cast = "bool";
        break;
    case TypeKind::integer:
        cast = (type->isSigned ? "" : "unsigned ") + std::string(type->bits == 8 ? "char" : type->bits == 16 ? "short" : type->bits == 32 ? "int" : "__int64");
        break;
    case TypeKind::real:
        cast = type->bits == 32 ? "float" : "double";
        break;
    case TypeKind::string:
    case TypeKind::record:
    case TypeKind::enumType:
    case TypeKind::payloadEnum:
    case TypeKind::classType:
        cast = debugTypeName(type) + (type->kind == TypeKind::classType ? "*" : "");
        break;
    default:
        break;
    }
    if (cast.empty() || field.bits != nullptr || cast.find_first_of(".<") != std::string::npos) {
        return "";
    }
    return "*(" + cast + "*)((char*)this + " + std::to_string(field.offset) + ")" + format;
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
        std::string name = debugFieldName(field.name);
        uint32_t line = field.decl != nullptr ? debug_->line(field.decl->range) : 0;
        llvm::DIFile* file = field.decl != nullptr ? debug_->file(field.decl->range) : debug_->file();
        if (field.bits != nullptr) {
            uint64_t unit = field.offset * 8;
            members.push_back(dib.createBitFieldMemberType(type, name, file, line, field.bits->bitWidth, unit + field.bits->bitOffset, unit,
                                                           llvm::DINode::FlagZero, field.type));
            continue;
        }
        members.push_back(dib.createMemberType(type, name, file, line, field.size * 8, 0, field.offset * 8, llvm::DINode::FlagZero, field.type));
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
    llvm::DIType* storage = debugInteger(bits, isSigned);
    bool own = info->origin.module == nullptr && info->decl != nullptr;
    return dib.createEnumerationType(debug_->file(), name, debug_->file(), own ? debug_->line(info->decl->range) : 0, bits, 0,
                                     dib.getOrCreateArray(members), storage, 0, debugTypeId(info->origin, name), true);
}

// The start of every object.
llvm::DIType* Generator::debugHeader()
{
    if (debugObjectBase_ == nullptr) {
        llvm::DIType* word = debugInteger(32, false);
        llvm::DICompositeType* header = debugStruct("objectHeader", "objectHeader", abi::objectHeaderSize);
        debugObjectBase_ = header;
        setDebugFields(header, {{"isa", debugPointer(debugClassInfo()), offsetof(BobObjectHeader, isa), 8},
                                {"refs", word, offsetof(BobObjectHeader, refCount), 4},
                                {"flags", word, offsetof(BobObjectHeader, flags), 4}});
        debugObjectBase_ = header;
    }
    return debugObjectBase_;
}

// What a class is at run time, as far as a debugger needs it.
llvm::DIType* Generator::debugClassInfo()
{
    if (debugClassInfo_ == nullptr) {
        llvm::DICompositeType* info = debugStruct("classInfo", "classInfo", offsetof(BobClass, instanceSize));
        debugClassInfo_ = info;
        setDebugFields(info, {{"superclass", debugPointer(info), offsetof(BobClass, superclass), 8},
                              {"name", debugPointer(debugStringBuffer()), offsetof(BobClass, name), 8}});
        debugClassInfo_ = info;
    }
    return debugClassInfo_;
}

llvm::DIType* Generator::debugStringBuffer()
{
    if (debugStringBuffer_ == nullptr) {
        llvm::DIBuilder& dib = debug_->builder();
        llvm::DICompositeType* buffer = debugStruct("stringBuffer", "stringBuffer", sizeof(BobString));
        setDebugFields(buffer, {{"byteCount", debugCount(), abi::stringCountOffset, 8},
                                {"bytes", dib.createArrayType(8, 0, debugByte(), dib.getOrCreateArray({dib.getOrCreateSubrange(0, 1)})), abi::stringBytesOffset, 1}});
        debugStringBuffer_ = buffer;
    }
    return debugStringBuffer_;
}

// A byte of text.
llvm::DIType* Generator::debugByte()
{
    return debug_->builder().createBasicType("char", 8, llvm::dwarf::DW_ATE_signed_char);
}

// One of bob's basic types in DWARF, by C++'s: lldb calls a basic type by C++'s name whatever its own is, and gdb knows
// characters by theirs.
llvm::DIType* Generator::debugNamed(const std::string& name, const std::string& cppName, uint64_t bits, unsigned encoding)
{
    llvm::DIBuilder& dib = debug_->builder();
    return dib.createTypedef(dib.createBasicType(cppName, bits, encoding), name, debug_->file(), 0, debug_->file());
}

// In CodeView an int8 is a `char` too: the other signed byte has the same name in dbgeng, and once a session has shown one, all
// text is numbers.
llvm::DIType* Generator::debugInteger(uint32_t bits, bool isSigned)
{
    if (debug_->isDwarf()) {
        const char* base = bits == 8 ? "char" : bits == 16 ? "short" : bits == 32 ? "int" : "long";
        return debugNamed((isSigned ? "int" : "uint") + std::to_string(bits), (isSigned ? bits == 8 ? "signed " : "" : "unsigned ") + std::string(base), bits,
                          bits == 8 ? isSigned ? llvm::dwarf::DW_ATE_signed_char : llvm::dwarf::DW_ATE_unsigned_char
                          : isSigned ? llvm::dwarf::DW_ATE_signed : llvm::dwarf::DW_ATE_unsigned);
    }
    if (bits == 8 && isSigned) {
        return debugByte();
    }
    return debug_->builder().createBasicType((isSigned ? "int" : "uint") + std::to_string(bits), bits,
                                             isSigned ? llvm::dwarf::DW_ATE_signed : llvm::dwarf::DW_ATE_unsigned);
}

llvm::DIType* Generator::debugCount()
{
    return debugInteger(64, false);
}

// Its name in C++ identifiers, for the class's symbol and the struct of its fields.
std::string Generator::debugClassKey(const sema::ClassInfo* info) const
{
    std::string key = debugClassName(info);
    std::replace_if(key.begin(), key.end(), [](char c) { return llvm::StringRef(".<>()[]*, ").contains(c); }, '_');
    return key;
}

// A reference to an object: a pointer to a struct that starts with the header.
llvm::DIType* Generator::debugObject(const Type* type)
{
    const sema::ClassInfo* info = type->classInfo;
    const llvm::DataLayout& layout = module_->getDataLayout();
    uint64_t size = info->isProtocol ? abi::objectHeaderSize : static_cast<uint64_t>(layout.getTypeAllocSize(objectType(info)));
    std::string id = info->unitName + "." + info->name;
    llvm::DICompositeType* object = debugStruct(debugTypeName(type), id, size);
    llvm::DIType* reference = debugPointer(object);
    debugTypes_[type] = reference;

    Natvis::Class described{debugTypeName(type), debugClassKey(info)};
    described.isDefined = info->decl != nullptr && !info->isProtocol && info->origin.module == nullptr;
    described.isNameless = info->reflectLevel < sema::ReflectLevel::identity;
    for (const sema::ClassInfo* protocol : info->conformedProtocols()) {
        described.ancestors.push_back(debugClassKey(protocol));
    }
    std::vector<DebugField> fields;
    if (!info->isProtocol) {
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
        // Each class's own fields once more by themselves: Natvis shows an object as what its classes declare, one after another.
        for (const sema::ClassInfo* owner = debug_->isDwarf() ? nullptr : info; owner != nullptr; owner = owner->superclass) {
            std::string key = debugClassKey(owner);
            if (owner != info) {
                described.ancestors.push_back(key);
            }
            std::vector<DebugField> declared;
            for (size_t i = 0; i < fields.size(); ++i) {
                if (info->fields[i].owner == owner) {
                    declared.push_back(fields[i]);
                }
            }
            if (!declared.empty()) {
                described.fields.insert(described.fields.begin(), key);
                if (owner == info) {
                    llvm::DICompositeType* own = debugStruct(key + "__fields", id + "__fields", size);
                    setDebugFields(own, declared);
                    debug_->builder().retainType(own);
                }
                else {
                    debugType(owner->type);
                }
            }
        }
    }
    setDebugFields(object, fields, debugHeader());
    if (debug_->isDwarf()) {
        // Without Natvis, a debugger only needs the class itself, even when no variable has its type.
        debug_->builder().retainType(object);
        return reference;
    }
    llvm::DICompositeType* expanded = debugStruct(described.key + "__object", id + "__object", size);
    setDebugFields(expanded, {}, debugHeader());
    debug_->builder().retainType(expanded);
    natvis_.object(described);
    return reference;
}

// The type of a class's own data in DWARF: `classOf<Shape>`, with Shape for its argument. bobDebug.py finds an object's type
// through it, from `isa`, and dsymutil keeps only types that something it keeps refers to.
llvm::DIType* Generator::debugClassOf(const Type* type)
{
    llvm::DIBuilder& dib = debug_->builder();
    auto* object = llvm::cast<llvm::DIDerivedType>(debugType(type))->getBaseType();
    const std::string name = "classOf<" + debugTypeName(type) + ">";
    llvm::DITemplateTypeParameter* argument = dib.createTemplateTypeParameter(nullptr, "T", object, false);
    llvm::DICompositeType* made = dib.createClassType(debug_->file(), name, debug_->file(), 0, offsetof(BobClass, instanceSize) * 8, 0, 0, llvm::DINode::FlagZero,
                                                      nullptr, {}, 0, nullptr, dib.getOrCreateArray({argument}).get(), name);
    setDebugFields(made, {}, debugClassInfo());
    return made;
}

// The classes compiled here, whether or not a variable has their type: an object of one can be in a variable of another.
void Generator::describeClasses()
{
    llvm::DIBuilder& dib = debug_->builder();
    for (const auto& info : model_.classes) {
        if (info->isProtocol || info->origin.module != nullptr || info->decl == nullptr) {
            continue;
        }
        debugType(info->type);
        llvm::GlobalVariable* global = classGlobals_.at(info.get());
        // In DWARF under the class's symbol, by which gdb finds it. A linkage name would be the same.
        const bool isDwarf = debug_->isDwarf();
        const std::string name = isDwarf ? global->getName().str() : "class_" + debugClassKey(info.get());
        global->addDebugInfo(dib.createGlobalVariableExpression(debug_->file(), name, isDwarf ? "" : global->getName(), debug_->file(info->decl->range),
                                                               debug_->line(info->decl->range), isDwarf ? debugClassOf(info->type) : debugClassInfo(),
                                                               global->hasInternalLinkage()));
    }
}

// An array, dictionary, hashtable or set: one word, null when it's empty, for storage it shares until it changes.
llvm::DIType* Generator::debugContainer(const Type* type)
{
    std::string name = debugTypeName(type);
    std::string arguments = name.substr(name.find('<'));
    llvm::DICompositeType* value = debugStruct(name, name, 8);
    debugTypes_[type] = value;
    llvm::DICompositeType* storage = nullptr;
    if (type->kind == TypeKind::array) {
        storage = debugStruct("arrayStorage" + arguments, "arrayStorage" + arguments, abi::arrayDataOffset + debugSize(type->inner));
        setDebugFields(storage, {{"count", debugCount(), offsetof(BobArray, count), 8},
                                 {"capacity", debugCount(), offsetof(BobArray, capacity), 8},
                                 {"elements", debugArray(type->inner, 1), abi::arrayDataOffset, debugSize(type->inner)}},
                       debugHeader());
        natvis_.array();
    }
    else {
        // The runtime's slots: the hash, then the key and the value, each padded to a word (tables.cpp).
        bool isSet = type->kind == TypeKind::set;
        const Type* key = type->kind == TypeKind::hashtable ? type->key : isSet ? type->inner : model_.types.string();
        std::string prefix = isSet ? "set" : "table";
        std::vector<DebugField> fields{{"hash", debugCount(), 0, 8}, {"key", debugType(key), 8, debugSize(key)}};
        uint64_t size = 8 + llvm::alignTo(debugSize(key), 8);
        if (!isSet) {
            fields.push_back({"value", debugType(type->inner), size, debugSize(type->inner)});
            size += llvm::alignTo(debugSize(type->inner), 8);
            // Dictionaries and hashtables share the entry's Natvis.
            arguments = "<" + debugTypeName(key) + ", " + debugTypeName(type->inner) + ">";
        }
        llvm::DICompositeType* entry = debugStruct(prefix + "Entry" + arguments, prefix + "Entry" + arguments, size);
        setDebugFields(entry, fields);
        llvm::DIBuilder& dib = debug_->builder();
        llvm::DIType* items = dib.createArrayType(size * 8, 0, entry, dib.getOrCreateArray({dib.getOrCreateSubrange(0, 1)}));
        llvm::DICompositeType* entries = debugStruct(prefix + "Entries" + arguments, prefix + "Entries" + arguments, abi::objectHeaderSize + size);
        setDebugFields(entries, {{"items", items, abi::objectHeaderSize, size}}, debugHeader());
        storage = debugStruct(prefix + "Storage" + arguments, prefix + "Storage" + arguments, sizeof(BobTable));
        setDebugFields(storage, {{"count", debugCount(), offsetof(BobTable, count), 8},
                                 {"capacity", debugCount(), offsetof(BobTable, capacity), 8},
                                 {"entries", debugPointer(entries), offsetof(BobTable, entries), 8}},
                       debugHeader());
        natvis_.table(name.substr(0, name.find('<')), !isSet);
    }
    setDebugFields(value, {{"storage", debugPointer(storage), 0, 8}});
    return value;
}

// A set of an enum's members is an integer with a bit for each. Debuggers show it like C++ flags: `clubs | hearts`.
llvm::DIType* Generator::debugBitSet(const Type* type)
{
    llvm::DIBuilder& dib = debug_->builder();
    std::vector<llvm::Metadata*> members;
    for (const sema::EnumMemberInfo& member : type->inner->enumInfo->members) {
        members.push_back(dib.createEnumerator(member.name, llvm::APSInt(llvm::APInt(type->bits, uint64_t(1) << member.value), true)));
    }
    llvm::DIType* storage = debugInteger(type->bits, false);
    std::string name = debugTypeName(type);
    return dib.createEnumerationType(debug_->file(), name, debug_->file(), 0, type->bits, 0, dib.getOrCreateArray(members), storage, 0, name, true);
}

llvm::DIType* Generator::makeDebugType(const Type* type)
{
    llvm::DIBuilder& dib = debug_->builder();
    llvm::DIFile* file = debug_->file();
    std::string name = debugTypeName(type);
    if (type->distinctOf != nullptr && type->kind != TypeKind::opaque) {
        return dib.createTypedef(debugType(type->distinctOf), name, file, 0, file);
    }
    auto basic = [&](const std::string& basicName, uint64_t bits, unsigned encoding) { return dib.createBasicType(basicName, bits, encoding); };
    switch (type->kind) {
    case TypeKind::voidType:
        return nullptr;
    case TypeKind::boolType:
        return basic("bool", 8, llvm::dwarf::DW_ATE_boolean);
    case TypeKind::integer:
        return debugInteger(type->bits, type->isSigned);
    case TypeKind::real:
        if (debug_->isDwarf()) {
            return debugNamed(name, type->bits == 32 ? "float" : "double", type->bits, llvm::dwarf::DW_ATE_float);
        }
        return basic(name, type->bits, llvm::dwarf::DW_ATE_float);
    case TypeKind::character:
        if (debug_->isDwarf()) {
            return debugNamed(name, "char32_t", type->bits, llvm::dwarf::DW_ATE_UTF);
        }
        return basic(name, type->bits, llvm::dwarf::DW_ATE_UTF);
    case TypeKind::ioPort:
        return debugInteger(type->bits, false);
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
        llvm::DIType* byte = debugInteger(8, false);
        llvm::Metadata* inlineCount = dib.getOrCreateSubrange(0, static_cast<int64_t>(bobStringInlineCapacity));
        // One of the two forms (BobStr): `inlineBytes` when `inlineInfo` is 128 or more, else `buffer` and `info`.
        llvm::DICompositeType* value = debugStruct("string", "string", sizeof(BobStr));
        std::vector<DebugField> fields = {{"buffer", debugPointer(debugStringBuffer()), offsetof(BobStr, word), 8},
                                          {"info", debugInteger(64, false), offsetof(BobStr, info), 8}};
        if (debug_->isDwarf()) {
            // lldb's expressions place the fields after a struct wrongly when that struct's own overlap.
            setDebugFields(value, fields);
            return value;
        }
        fields.push_back({"inlineBytes", dib.createArrayType(bobStringInlineCapacity * 8, 0, debugByte(), dib.getOrCreateArray({inlineCount})), 0,
                          bobStringInlineCapacity});
        fields.push_back({"inlineInfo", byte, bobStringInlineCapacity, 1});
        setDebugFields(value, fields);
        natvis_.string();
        return value;
    }
    case TypeKind::block: {
        llvm::DICompositeType* value = debugStruct(name, name, 16);
        // A pointer to a function shows its symbol.
        llvm::DIType* code = debugPointer(dib.createSubroutineType(dib.getOrCreateTypeArray({nullptr})));
        setDebugFields(value, {{"code", code, 0, 8}, {"environment", debugPointer(nullptr), 8, 8}});
        natvis_.block();
        return value;
    }
    case TypeKind::slice: {
        llvm::DICompositeType* value = debugStruct(name, name, 16);
        debugTypes_[type] = value;
        setDebugFields(value, {{"data", debugPointer(debugType(type->inner)), 0, 8}, {"count", debugInteger(64, true), 8, 8}});
        natvis_.slice();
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
        natvis_.optional();
        return value;
    }
    case TypeKind::record: {
        const sema::RecordInfo* record = type->record;
        const llvm::StructLayout* offsets = module_->getDataLayout().getStructLayout(structType(record));
        llvm::DICompositeType* value =
            debugStruct(name, record->isTuple ? name : debugTypeId(record->origin, type->name), offsets->getSizeInBytes(), record->isUnion);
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
            std::vector<Natvis::Part> parts;
            for (size_t i = 0; i < fields.size(); ++i) {
                bool isNamed = !record->isTuple || record->labelled;
                parts.push_back({isNamed ? fields[i].name : "", debugFieldExpression(fields[i], record->fields[i].type)});
            }
            natvis_.record(name, parts);
        }
        return value;
    }
    case TypeKind::payloadEnum: {
        const llvm::StructLayout* offsets = module_->getDataLayout().getStructLayout(llvm::cast<llvm::StructType>(llvmType(type)));
        std::string id = debugTypeId(type->enumInfo->origin, type->name);
        llvm::DICompositeType* value = debugStruct(name, id, offsets->getSizeInBytes());
        debugTypes_[type] = value;
        llvm::DICompositeType* payload = debugStruct(name + ".payload", id + ".payload", offsets->getSizeInBytes() - offsets->getElementOffset(1), true);
        std::vector<DebugField> members;
        std::vector<Natvis::Case> cases;
        for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
            Natvis::Case shown{member.value, member.name, member.payload != nullptr};
            if (member.payload != nullptr) {
                members.push_back({member.name, debugType(member.payload), 0, debugSize(member.payload)});
                DebugField inValue = members.back();
                inValue.offset = offsets->getElementOffset(1);
                shown.value = (isCppKeyword(member.name) ? "" : "payload.") + debugFieldExpression(inValue, member.payload);
            }
            cases.push_back(shown);
        }
        natvis_.payloadEnum(name, cases);
        setDebugFields(payload, members);
        setDebugFields(value, {{"tag", debugEnum(type->enumInfo, name + ".tag", type->bits, false), 0, type->bits / 8},
                               {"payload", payload, offsets->getElementOffset(1), offsets->getSizeInBytes() - offsets->getElementOffset(1)}});
        return value;
    }
    case TypeKind::classType:
        return debugObject(type);
    case TypeKind::array:
    case TypeKind::dictionary:
    case TypeKind::hashtable:
        return debugContainer(type);
    case TypeKind::set:
        return sema::isBitSet(type) ? debugBitSet(type) : debugContainer(type);
    default:
        return debugWord(name);
    }
}

}
