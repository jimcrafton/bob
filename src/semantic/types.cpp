#include "types.h"

#include "semanticModel.h"

#include <algorithm>

namespace bob::sema {

TypeTable::TypeTable()
{
    error_ = own({TypeKind::error, "<error>"});
    nil_ = own({TypeKind::nilType, "nil"});
    void_ = own({TypeKind::voidType, "void"});
    bool_ = own({TypeKind::boolType, "bool"});

    const uint32_t widths[] = {8, 16, 32, 64};
    for (uint32_t bits : widths) {
        builtins_["int" + std::to_string(bits)] = own({TypeKind::integer, "int" + std::to_string(bits), bits, true});
        builtins_["uint" + std::to_string(bits)] = own({TypeKind::integer, "uint" + std::to_string(bits), bits, false});
    }
    builtins_["real32"] = own({TypeKind::real, "real32", 32});
    builtins_["real64"] = own({TypeKind::real, "real64", 64});
    const std::pair<uint32_t, uint64_t> vectors[] = {{64, 2}, {64, 4}, {32, 4}, {32, 8}};
    for (auto [bits, lanes] : vectors) {
        std::string name = "real" + std::to_string(bits) + "x" + std::to_string(lanes);
        Type* type = own({TypeKind::vector, name, static_cast<uint32_t>(bits * lanes)});
        type->inner = builtins_["real" + std::to_string(bits)];
        type->count = lanes;
        builtins_[name] = type;
    }
    builtins_["bool"] = bool_;
    builtins_["byte"] = builtins_["uint8"];
    builtins_["intptr"] = builtins_["int64"];
    builtins_["uintptr"] = builtins_["uint64"];
    string_ = own({TypeKind::string, "string"});
    builtins_["string"] = string_;
    // A Unicode scalar value, stored as uint32.
    character_ = own({TypeKind::character, "char", 32, false});
    builtins_["char"] = character_;

    // The bare container names: the element type is inferred (pending containers).
    builtins_["array"] = own({TypeKind::array, "array"});
    builtins_["dictionary"] = own({TypeKind::dictionary, "dictionary"});
    builtins_["hashtable"] = own({TypeKind::hashtable, "hashtable"});
    builtins_["set"] = own({TypeKind::set, "set"});

    // `pointer`, `volatilePointer` and `slice` are only complete with a type message (`pointer to: T`).
    const char* placeholders[] = {"slice", "pointer", "volatilePointer", "port", "int128", "uint128"};
    for (const char* name : placeholders) {
        builtins_[name] = own({TypeKind::placeholder, name});
    }
    builtins_["block"] = own({TypeKind::blockToInfer, "block"});

    compiler_ = own({TypeKind::compilerObject, "compiler"});
    classObject_ = own({TypeKind::classObject, "Class"});
    builtins_["Class"] = classObject_;
    reflector_ = own({TypeKind::reflector, "Reflector"});
    builtins_["Reflector"] = reflector_;
    cpu_ = own({TypeKind::cpu, "Cpu"});
    builtins_["Cpu"] = cpu_;
    target_ = own({TypeKind::target, "Target"});
    interrupts_ = own({TypeKind::interrupts, "Interrupts"});
    builtins_["Interrupts"] = interrupts_;
    console_ = own({TypeKind::console, "Console"});
    builtins_["Console"] = console_;
    clock_ = own({TypeKind::clock, "Clock"});
    builtins_["Clock"] = clock_;
    thread_ = own({TypeKind::thread, "Thread"});
    builtins_["Thread"] = thread_;
    executor_ = own({TypeKind::executor, "executor"});
    threadId_ = distinct(integer(64, false), "ThreadId");
    builtins_["ThreadId"] = threadId_;
    duration_ = distinct(integer(64, true), "Duration");
    builtins_["Duration"] = duration_;
    taskGroup_ = own({TypeKind::taskGroup, "Tasks"});
    builtins_["Tasks"] = taskGroup_;
    taskPool_ = own({TypeKind::taskPool, "TaskPool"});
    builtins_["TaskPool"] = taskPool_;
    semaphore_ = own({TypeKind::semaphore, "Semaphore"});
    builtins_["Semaphore"] = semaphore_;

    const char* viewNames[] = {"string bytes", "string codepoints", "string graphemes"};
    const Type* viewElements[] = {integer(8, false), character_, string_};
    for (int i = 0; i < 3; ++i) {
        Type* view = own({TypeKind::stringView, viewNames[i]});
        view->count = static_cast<uint64_t>(i);
        view->inner = viewElements[i];
        views_[i] = view;
    }
}

Type* TypeTable::addClass(ClassInfo* info)
{
    Type* type = own({TypeKind::classType, info->name});
    type->classInfo = info;
    Type* value = own({TypeKind::classObject, "Class of: " + info->name});
    value->inner = type;
    value->key = classObject_;
    info->classValue = value;
    return type;
}

const Type* TypeTable::addBlank(const std::string& name, uint64_t number, bool isKey)
{
    Type* type = own({TypeKind::blank, name});
    type->count = number;
    type->isKey = isKey;
    return type;
}

const Type* TypeTable::classOf(const Type* classType) const
{
    return canonical(classType)->classInfo->classValue;
}

const Type* TypeTable::optionalOf(const Type* inner)
{
    auto it = optionals_.find(inner);
    if (it != optionals_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::optional, groupedTypeName(inner) + "?"});
    type->inner = inner;
    type->classInfo = inner->classInfo;
    optionals_[inner] = type;
    return type;
}

Type* TypeTable::addEnum(EnumInfo* info, const Type* storage)
{
    Type* type = own({TypeKind::enumType, info->name, storage->bits, storage->isSigned});
    type->enumInfo = info;
    return type;
}

Type* TypeTable::addPayloadEnum(EnumInfo* info, const Type* tagStorage)
{
    Type* type = own({TypeKind::payloadEnum, info->name, tagStorage->bits, false});
    type->enumInfo = info;
    return type;
}

const Type* TypeTable::subrange(const Type* base, int64_t low, int64_t high, const std::string& name, bool inlineForm)
{
    auto key = std::make_tuple(base, low, high);
    if (inlineForm) {
        auto it = inlineSubranges_.find(key);
        if (it != inlineSubranges_.end()) {
            return it->second;
        }
    }
    Type* type = own({TypeKind::subrange, name, base->bits, base->isSigned});
    type->inner = base;
    type->low = low;
    type->high = high;
    type->enumInfo = base->enumInfo;
    if (inlineForm) {
        inlineSubranges_[key] = type;
    }
    return type;
}

const Type* TypeTable::distinct(const Type* base, const std::string& name)
{
    Type copy = *base;
    copy.name = name;
    copy.distinctOf = base;
    copy.resolved = nullptr;
    return own(std::move(copy));
}

const Type* TypeTable::opaque(const std::string& name, const Type* base)
{
    Type type{TypeKind::opaque, name, 64, false};
    type.inner = base;
    return own(std::move(type));
}

std::string groupedTypeName(const Type* type)
{
    const Type* plain = canonical(type);
    const bool isEnclosed = isTuple(plain) || plain->kind == TypeKind::block || plain->kind == TypeKind::cFunction || plain->kind == TypeKind::optional;
    return type->name.find(' ') != std::string::npos && !isEnclosed ? "[" + type->name + "]" : type->name;
}

// Blocks match by shape, but containers are keyed by their element type's
// identity, so a block element is replaced by the one type that stands for its shape.
const Type* TypeTable::blockShape(const Type* type)
{
    type = canonical(type);
    if (type == nullptr || type->kind != TypeKind::block || type->pending) {
        return type;
    }
    std::vector<const Type*> parts;
    for (const Type* param : type->params) {
        parts.push_back(blockShape(param));
    }
    parts.push_back(blockShape(type->result));
    if (type->noalloc) {
        parts.push_back(nullptr);
    }
    auto key = std::make_pair(std::move(parts), type->labels);
    auto it = blockShapes_.find(key);
    if (it != blockShapes_.end()) {
        return it->second;
    }
    blockShapes_[key] = type;
    return type;
}

const Type* TypeTable::pointerTo(const Type* pointee, bool isVolatile)
{
    int kind = static_cast<int>(TypeKind::pointer) * 2 + (isVolatile ? 1 : 0);
    auto key = std::make_pair(kind, std::make_pair(pointee, static_cast<const Type*>(nullptr)));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::pointer, std::string(isVolatile ? "volatilePointer" : "pointer") + " to: " + groupedTypeName(pointee)});
    type->inner = pointee;
    type->isVolatile = isVolatile;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::sliceOf(const Type* element)
{
    auto key = std::make_pair(static_cast<int>(TypeKind::slice) * 2, std::make_pair(element, static_cast<const Type*>(nullptr)));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::slice, "slice of: " + groupedTypeName(element)});
    type->inner = element;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::portOf(const Type* data)
{
    auto key = std::make_pair(static_cast<int>(TypeKind::ioPort) * 2, std::make_pair(data, static_cast<const Type*>(nullptr)));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::ioPort, "port of: " + groupedTypeName(data), 16, false});
    type->inner = data;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::taskOf(const Type* result, const Type* failure)
{
    auto key = std::make_pair(static_cast<int>(TypeKind::task) * 2, std::make_pair(result, failure));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    std::string name = result->kind == TypeKind::voidType ? std::string("Task") : "Task of: " + groupedTypeName(result);
    if (failure != nullptr) {
        name += " fails: " + groupedTypeName(failure);
    }
    Type* type = own({TypeKind::task, name});
    type->inner = result;
    type->key = failure;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::cFunction(std::vector<const Type*> params, const Type* result)
{
    std::vector<const Type*> key = params;
    key.push_back(result);
    auto it = cFunctions_.find(key);
    if (it != cFunctions_.end()) {
        return it->second;
    }
    Type type{TypeKind::cFunction, ""};
    type.params = std::move(params);
    type.result = result;
    type.arityKnown = true;
    type.name = "cFunction" + blockTypeName(&type).substr(std::string("block").size());
    const Type* made = own(std::move(type));
    cFunctions_[key] = made;
    return made;
}

const Type* TypeTable::arrayOf(const Type* element)
{
    element = blockShape(element);
    auto key = std::make_pair(static_cast<int>(TypeKind::array), std::make_pair(element, static_cast<const Type*>(nullptr)));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::array, "array of: " + groupedTypeName(element)});
    type->inner = element;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::dictionaryOf(const Type* value)
{
    value = blockShape(value);
    auto key = std::make_pair(static_cast<int>(TypeKind::dictionary), std::make_pair(value, static_cast<const Type*>(nullptr)));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::dictionary, "dictionary of: " + groupedTypeName(value)});
    type->inner = value;
    type->key = string_;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::hashtableOf(const Type* keyType, const Type* value)
{
    value = blockShape(value);
    auto key = std::make_pair(static_cast<int>(TypeKind::hashtable), std::make_pair(value, keyType));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::hashtable, "hashtable keys: " + groupedTypeName(keyType) + " values: " + groupedTypeName(value)});
    type->inner = value;
    type->key = keyType;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::setOf(const Type* element)
{
    auto key = std::make_pair(static_cast<int>(TypeKind::set), std::make_pair(element, static_cast<const Type*>(nullptr)));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::set, "set of: " + groupedTypeName(element)});
    type->inner = element;
    if (isEnum(element)) {
        // Bit n is the member whose value is n: the smallest of 8/16/32/64 bits that
        // holds the largest value, or the enum's storage if that's wider.
        uint64_t largest = 0;
        for (const EnumMemberInfo& member : element->enumInfo->members) {
            largest = std::max(largest, member.value);
        }
        uint32_t bits = 8;
        while (bits < 64 && largest >= bits) {
            bits *= 2;
        }
        type->bits = std::max(bits, element->bits);
    }
    containers_[key] = type;
    return type;
}

const Type* TypeTable::fixedArrayOf(const Type* element, const Type* index, uint64_t count)
{
    auto key = std::make_pair(static_cast<int>(TypeKind::fixedArray), std::make_pair(element, index));
    auto it = containers_.find(key);
    if (it != containers_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::fixedArray, "array of: " + groupedTypeName(element) + " by: " + groupedTypeName(index)});
    type->inner = element;
    type->key = index;
    type->count = count;
    containers_[key] = type;
    return type;
}

const Type* TypeTable::metaInfoOf(const Type* subject)
{
    auto it = metaInfos_.find(subject);
    if (it != metaInfos_.end()) {
        return it->second;
    }
    Type* type = own({TypeKind::metaInfo, typeName(subject) + " meta"});
    type->inner = subject;
    metaInfos_[subject] = type;
    return type;
}

const Type* TypeTable::stringView(int view)
{
    return views_[view];
}

Type* TypeTable::pendingContainer(TypeKind kind)
{
    Type type{kind, builtins_.at(kind == TypeKind::array        ? "array"
                                 : kind == TypeKind::dictionary ? "dictionary"
                                 : kind == TypeKind::hashtable  ? "hashtable"
                                                                : "set")
                        ->name};
    type.pending = true;
    if (kind == TypeKind::dictionary) {
        type.key = string_;
    }
    return own(std::move(type));
}

const Type* TypeTable::block(std::vector<const Type*> params, const Type* result, bool noalloc, std::vector<std::string> labels)
{
    Type type{TypeKind::block, ""};
    type.params = std::move(params);
    type.result = result;
    type.arityKnown = true;
    type.noalloc = noalloc;
    type.labels = std::move(labels);
    type.name = blockTypeName(&type);
    return own(std::move(type));
}

const Type* TypeTable::noallocBlock(const Type* type)
{
    type = canonical(type);
    if (type->noalloc) {
        return type;
    }
    return block(type->params, type->result, true, type->labels);
}

const Type* TypeTable::labelledBlock(const Type* type, const std::vector<std::string>& labels)
{
    type = canonical(type);
    if (type->labels == labels) {
        return type;
    }
    return block(type->params, type->result, type->noalloc, labels);
}

Type* TypeTable::pendingBlock()
{
    Type type{TypeKind::block, "block"};
    type.pending = true;
    return own(std::move(type));
}

Type* TypeTable::own(Type type)
{
    owned_.push_back(std::make_unique<Type>(std::move(type)));
    return owned_.back().get();
}

const Type* TypeTable::integer(uint32_t bits, bool isSigned) const
{
    return builtins_.at((isSigned ? "int" : "uint") + std::to_string(bits));
}

const Type* TypeTable::real(uint32_t bits) const
{
    return builtins_.at("real" + std::to_string(bits));
}

const Type* TypeTable::builtin(std::string_view name) const
{
    auto it = builtins_.find(std::string(name));
    return it == builtins_.end() ? nullptr : it->second;
}

Type* TypeTable::addRecord(RecordInfo* record)
{
    Type* type = own({TypeKind::record, record->name});
    type->record = record;
    return type;
}

TypeTable::~TypeTable() = default;

const Type* TypeTable::tupleOf(const std::vector<TupleElement>& elements)
{
    std::vector<std::pair<std::string, const Type*>> key;
    for (const TupleElement& element : elements) {
        key.emplace_back(element.label, canonical(element.type));
    }
    auto it = tuples_.find(key);
    if (it != tuples_.end()) {
        return it->second;
    }
    auto record = std::make_unique<RecordInfo>();
    record->isTuple = true;
    record->labelled = !elements.empty() && !elements.front().label.empty();
    record->resolved = true;
    std::string name = "tuple [";
    for (size_t i = 0; i < key.size(); ++i) {
        FieldInfo field;
        field.name = key[i].first.empty() ? std::to_string(i) : key[i].first;
        field.type = key[i].second;
        field.index = static_cast<uint32_t>(i);
        record->fields.push_back(field);
        name += (i == 0 ? "" : ", ") + (key[i].first.empty() ? "" : key[i].first + ": ") + key[i].second->name;
    }
    record->name = name + "]";
    Type* type = addRecord(record.get());
    record->type = type;
    tupleRecords_.push_back(std::move(record));
    tuples_[key] = type;
    return type;
}

const Type* TypeTable::unlabelled(const Type* tuple)
{
    std::vector<TupleElement> elements = tupleElements(tuple);
    for (TupleElement& element : elements) {
        element.label.clear();
    }
    return tupleOf(elements);
}

bool isTuple(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::record && type->record->isTuple;
}

std::vector<TupleElement> tupleElements(const Type* tuple)
{
    std::vector<TupleElement> elements;
    const RecordInfo* record = canonical(tuple)->record;
    for (const FieldInfo& field : record->fields) {
        elements.push_back({record->labelled ? field.name : std::string(), field.type});
    }
    return elements;
}

const Type* TypeTable::metaOf(const Type* instance)
{
    auto it = metas_.find(instance);
    if (it != metas_.end()) {
        return it->second;
    }
    Type* meta = own({TypeKind::meta, instance == executor_ ? instance->name : instance->name + " class"});
    meta->instance = instance;
    metas_[instance] = meta;
    return meta;
}

Type* TypeTable::addProgram(ProgramInfo* program)
{
    Type* type = own({TypeKind::meta, program->name});
    type->program = program;
    return type;
}

const Type* TypeTable::selfOf(const Type* classType)
{
    const Type*& known = selves_[classType];
    if (known == nullptr) {
        Type* type = own({TypeKind::classType, "Self"});
        type->classInfo = classType->classInfo;
        type->isSelf = true;
        type->resolved = classType;
        known = type;
    }
    return known;
}

bool isSelfType(const Type* type)
{
    return type != nullptr && (type->isSelf || (type->kind == TypeKind::optional && type->inner->isSelf));
}

const Type* canonical(const Type* type)
{
    while (type != nullptr && type->resolved != nullptr) {
        type = type->resolved;
    }
    return type;
}

bool isInteger(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::integer;
}

bool isReal(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::real;
}

bool isNumeric(const Type* type)
{
    return isInteger(type) || isReal(type);
}

bool isVector(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::vector;
}

bool isFloating(const Type* type)
{
    return isReal(type) || isVector(type);
}

const Type* TypeTable::vector(uint32_t bits, uint64_t lanes) const
{
    return builtin("real" + std::to_string(bits) + "x" + std::to_string(lanes));
}

bool isBlock(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::block;
}

bool isClass(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::classType;
}

bool isBlank(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::blank;
}

bool isBlankClass(const Type* type)
{
    return isClass(type) && type->classInfo->blankNumber != 0;
}

bool isOptional(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::optional;
}

bool isEnum(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::enumType;
}

bool isPayloadEnum(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::payloadEnum;
}

bool isSubrange(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::subrange;
}

bool isString(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::string;
}


bool isStringView(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::stringView;
}

bool isBitSet(const Type* type)
{
    return type != nullptr && type->kind == TypeKind::set && isEnum(type->inner);
}

bool isDynamicContainer(const Type* type)
{
    if (type == nullptr) {
        return false;
    }
    switch (type->kind) {
    case TypeKind::array:
    case TypeKind::dictionary:
    case TypeKind::hashtable:
        return true;
    case TypeKind::set:
        return !isBitSet(canonical(type));
    default:
        return false;
    }
}

bool isOrdinal(const Type* type)
{
    return isEnum(type) || (isSubrange(type) && isEnum(type->inner));
}

bool isReference(const Type* type)
{
    return isClass(type) || (isOptional(type) && isClass(type->inner));
}

bool isManaged(const Type* type)
{
    if (type == nullptr) {
        return false;
    }
    if (isOptional(type)) {
        return isClass(type->inner) || isTask(type->inner) || isRuntimeHandle(type->inner);
    }
    return isClass(type) || isString(type) || isStringView(type) || isDynamicContainer(type) || isTask(type) || isRuntimeHandle(type);
}

bool needsCleanup(const Type* type)
{
    type = canonical(type);
    if (isManaged(type) || isBlock(type)) {
        return true;
    }
    if (isOptional(type)) {
        return needsCleanup(type->inner);
    }
    if (type != nullptr && type->kind == TypeKind::fixedArray) {
        return needsCleanup(type->inner);
    }
    if (isTuple(type)) {
        for (const FieldInfo& field : type->record->fields) {
            if (needsCleanup(field.type)) {
                return true;
            }
        }
        return false;
    }
    return managedPayload(type) != nullptr;
}

const EnumMemberInfo* managedPayload(const Type* type)
{
    type = canonical(type);
    if (type == nullptr || type->kind != TypeKind::payloadEnum) {
        return nullptr;
    }
    for (const EnumMemberInfo& member : type->enumInfo->members) {
        if (member.payload != nullptr && needsCleanup(member.payload)) {
            return &member;
        }
    }
    return nullptr;
}

bool payloadComparable(const Type* type)
{
    type = decay(canonical(type));
    if (isOptional(type)) {
        return payloadComparable(type->inner);
    }
    if (isPayloadEnum(type)) {
        return uncomparablePayload(type) == nullptr;
    }
    if (isTuple(type)) {
        return uncomparableElement(type) == nullptr;
    }
    return isNumeric(type) || isEnum(type) || isBitSet(type) || isString(type) || type->kind == TypeKind::boolType ||
           type->kind == TypeKind::character || isReference(type) || isNonNullWord(type) || isOpaque(type) || type->isKey;
}

bool canBeKey(const Type* type)
{
    type = decay(canonical(type));
    return isInteger(type) || isEnum(type) || isString(type) || type->kind == TypeKind::boolType || type->kind == TypeKind::character || type->isKey ||
           ((isPayloadEnum(type) || isTuple(type)) && payloadComparable(type));
}

const EnumMemberInfo* uncomparablePayload(const Type* type)
{
    for (const EnumMemberInfo& member : canonical(type)->enumInfo->members) {
        if (member.payload != nullptr && !payloadComparable(member.payload)) {
            return &member;
        }
    }
    return nullptr;
}

bool isPrintable(const Type* type)
{
    type = decay(canonical(type));
    if (isPayloadEnum(type)) {
        return unprintablePayload(type) == nullptr;
    }
    if (isTuple(type)) {
        return unprintableElement(type) == nullptr;
    }
    return isNumeric(type) || isEnum(type) || isString(type) || type->kind == TypeKind::boolType || type->kind == TypeKind::character;
}

const EnumMemberInfo* unprintablePayload(const Type* type)
{
    for (const EnumMemberInfo& member : canonical(type)->enumInfo->members) {
        if (member.payload != nullptr && !isPrintable(member.payload)) {
            return &member;
        }
    }
    return nullptr;
}

const FieldInfo* uncomparableElement(const Type* tuple)
{
    for (const FieldInfo& field : canonical(tuple)->record->fields) {
        if (!payloadComparable(field.type)) {
            return &field;
        }
    }
    return nullptr;
}

const FieldInfo* unprintableElement(const Type* tuple)
{
    for (const FieldInfo& field : canonical(tuple)->record->fields) {
        if (!isPrintable(field.type)) {
            return &field;
        }
    }
    return nullptr;
}

bool hasZeroValue(const Type* type)
{
    type = canonical(type);
    if (type == nullptr) {
        return true;
    }
    switch (type->kind) {
    case TypeKind::classType:
    case TypeKind::block:
    case TypeKind::blockToInfer:
    case TypeKind::classObject:
    case TypeKind::task:
    case TypeKind::taskPool:
    case TypeKind::semaphore:
    case TypeKind::pointer:
    case TypeKind::cFunction:
    case TypeKind::opaque:
    case TypeKind::blank:
        return false;
    case TypeKind::fixedArray:
        return hasZeroValue(type->inner);
    case TypeKind::record:
        for (const FieldInfo& field : type->record->fields) {
            // Only a tuple may hold what can't be zeros: in a record's field that's an error.
            if (type->record->isTuple && !hasZeroValue(field.type)) {
                return false;
            }
        }
        return true;
    case TypeKind::payloadEnum: {
        const EnumMemberInfo& first = type->enumInfo->members.front();
        return first.payload == nullptr || hasZeroValue(first.payload);
    }
    default:
        return true;
    }
}

bool isValueOptional(const Type* type)
{
    return isOptional(type) && !isClass(type->inner) && !isNonNullWord(type->inner) && !isTask(type->inner) && !isRuntimeHandle(type->inner);
}

bool isTask(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::task;
}

bool isTaskPool(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::taskPool;
}

bool isSemaphore(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::semaphore;
}

bool isRuntimeHandle(const Type* type)
{
    return isTaskPool(type) || isSemaphore(type);
}

bool isCFunction(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::cFunction;
}

bool isClassValue(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::classObject && type->inner != nullptr;
}

bool isOpaque(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::opaque;
}

bool isNonNullWord(const Type* type)
{
    return isPointer(type) || isCFunction(type) || isOpaque(type);
}

const char* nonNullWordName(const Type* type)
{
    return isPointer(type) ? "pointer" : isOpaque(type) ? "handle" : "C function";
}

bool isCType(const Type* type)
{
    type = canonical(type);
    if (type == nullptr) {
        return false;
    }
    switch (type->kind) {
    case TypeKind::boolType:
    case TypeKind::integer:
    case TypeKind::real:
    case TypeKind::character:
    case TypeKind::enumType:
    case TypeKind::pointer:
    case TypeKind::cFunction:
    case TypeKind::opaque:
    case TypeKind::ioPort:
        return true;
    case TypeKind::record:
        return !type->record->isTuple && isPointee(type);
    case TypeKind::payloadEnum:
        return isPointee(type);
    case TypeKind::optional:
        return isNonNullWord(type->inner);
    default:
        return false;
    }
}

int cTextUnits(const Type* type)
{
    type = canonical(type);
    if (isOptional(type)) {
        type = canonical(type->inner);
    }
    if (!isPointer(type) || type->isVolatile) {
        return 0;
    }
    const Type* unit = canonical(type->inner);
    if (unit->kind != TypeKind::integer || unit->isSigned || unit->distinctOf != nullptr) {
        return 0;
    }
    return unit->bits == 16 || unit->bits == 8 ? static_cast<int>(unit->bits) : 0;
}

bool isPointer(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::pointer;
}

bool isPort(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::ioPort;
}

bool isSlice(const Type* type)
{
    type = canonical(type);
    return type != nullptr && type->kind == TypeKind::slice;
}

bool isWordOptional(const Type* type)
{
    type = canonical(type);
    return isOptional(type) && (isClass(type->inner) || isTask(type->inner) || isRuntimeHandle(type->inner) || isNonNullWord(type->inner));
}

bool isPointee(const Type* type)
{
    type = canonical(type);
    if (type == nullptr) {
        return false;
    }
    switch (type->kind) {
    case TypeKind::boolType:
    case TypeKind::integer:
    case TypeKind::real:
    case TypeKind::character:
    case TypeKind::enumType:
    case TypeKind::subrange:
    case TypeKind::pointer:
    case TypeKind::cFunction:
    case TypeKind::opaque:
    case TypeKind::ioPort:
    case TypeKind::vector:
        return true;
    case TypeKind::record:
        return !type->record->isTuple;
    case TypeKind::fixedArray:
        return isPointee(type->inner);
    case TypeKind::optional:
        return isNonNullWord(type->inner);
    case TypeKind::set:
        return isBitSet(type);
    case TypeKind::payloadEnum:
        for (const EnumMemberInfo& member : type->enumInfo->members) {
            if (member.payload != nullptr && !isPointee(member.payload)) {
                return false;
            }
        }
        return true;
    default:
        return false;
    }
}

bool isValueType(const Type* type)
{
    if (type == nullptr) {
        return false;
    }
    switch (type->kind) {
    case TypeKind::boolType:
    case TypeKind::integer:
    case TypeKind::real:
    case TypeKind::record:
    case TypeKind::block:
    case TypeKind::classType:
    case TypeKind::optional:
    case TypeKind::enumType:
    case TypeKind::subrange:
    case TypeKind::string:
    case TypeKind::character:
    case TypeKind::array:
    case TypeKind::dictionary:
    case TypeKind::hashtable:
    case TypeKind::set:
    case TypeKind::fixedArray:
    case TypeKind::stringView:
    case TypeKind::classObject:
    case TypeKind::reflector:
    case TypeKind::pointer:
    case TypeKind::slice:
    case TypeKind::cFunction:
    case TypeKind::opaque:
    case TypeKind::ioPort:
    case TypeKind::task:
    case TypeKind::taskPool:
    case TypeKind::semaphore:
    case TypeKind::vector:
    case TypeKind::payloadEnum:
    case TypeKind::blank:
        return true;
    default:
        return false;
    }
}

const Type* decay(const Type* type)
{
    return isSubrange(type) ? type->inner : type;
}

bool sameBlockShape(const Type* a, const Type* b)
{
    if (!isBlock(a) || !isBlock(b) || a->params.size() != b->params.size() || a->result != b->result) {
        return false;
    }
    for (size_t i = 0; i < a->params.size(); ++i) {
        if (a->params[i] != b->params[i]) {
            return false;
        }
    }
    return true;
}

std::string blockTypeName(const Type* type)
{
    if (type->pending && !type->arityKnown && type->result == nullptr) {
        return "block";
    }
    std::string name = type->noalloc ? "@[noalloc] block {" : "block {";
    for (size_t i = 0; i < type->params.size(); ++i) {
        std::string label = i < type->labels.size() ? type->labels[i] + ": " : "";
        name += (i == 0 ? " " : ", ") + label + (type->params[i] != nullptr ? type->params[i]->name : std::string("?"));
    }
    if (type->result != nullptr && type->result->kind != TypeKind::voidType) {
        name += " -> " + type->result->name;
    }
    return name + " }";
}

bool canWiden(const Type* from, const Type* to)
{
    from = canonical(from);
    to = canonical(to);
    if (from == to) {
        return true;
    }
    if (from == nullptr || to == nullptr) {
        return false;
    }
    if (isBlock(from) && isBlock(to)) {
        // Labels follow D1: a labelled block converts to the unlabelled shape, never back.
        bool labelsFit = to->labels.empty() || from->labels == to->labels;
        return sameBlockShape(from, to) && (from->noalloc || !to->noalloc) && labelsFit;
    }
    if (from->kind == TypeKind::nilType) {
        return isOptional(to);
    }
    // A named tuple converts to the unnamed one with the same elements (D1), never back.
    if (isTuple(from) && isTuple(to)) {
        if (!from->record->labelled || to->record->labelled || from->record->fields.size() != to->record->fields.size()) {
            return false;
        }
        for (size_t i = 0; i < from->record->fields.size(); ++i) {
            if (canonical(from->record->fields[i].type) != canonical(to->record->fields[i].type)) {
                return false;
            }
        }
        return true;
    }
    if (isClass(from) && isClass(to)) {
        return from->classInfo->isKindOf(to->classInfo);
    }
    if (from->kind == TypeKind::classObject && to->kind == TypeKind::classObject) {
        return to->inner == nullptr || (from->inner != nullptr && canWiden(from->inner, to->inner));
    }
    // A handle converts to the handles it inherits (`HBRUSH` is an `HGDIOBJ`).
    if (isOpaque(from) && isOpaque(to)) {
        for (const Type* base = from->inner; base != nullptr; base = base->inner) {
            if (canonical(base) == to) {
                return true;
            }
        }
        return false;
    }
    if (isOptional(to)) {
        if (isOptional(from)) {
            const bool classes = canonical(from->inner)->kind == TypeKind::classObject && canonical(to->inner)->kind == TypeKind::classObject;
            bool covariant = (isReference(from) && isReference(to)) || (isOpaque(from->inner) && isOpaque(to->inner)) || classes;
            return covariant ? canWiden(from->inner, to->inner) : canonical(from->inner) == canonical(to->inner);
        }
        return canWiden(from, to->inner);
    }
    // A subrange converts implicitly out to its base (always valid).
    if (isSubrange(from) && !isSubrange(to)) {
        return canWiden(from->inner, to);
    }
    // Distinct named types mix only with themselves.
    if (from->distinctOf != nullptr || to->distinctOf != nullptr) {
        return false;
    }
    if (isInteger(from) && isInteger(to)) {
        if (from->isSigned == to->isSigned) {
            return to->bits > from->bits;
        }
        return !from->isSigned && to->isSigned && to->bits > from->bits;
    }
    if (isReal(from) && isReal(to)) {
        return to->bits > from->bits;
    }
    return false;
}

const Type* commonType(const Type* a, const Type* b)
{
    if (a == b && isSelfType(a)) {
        return a;
    }
    if (canWiden(a, b)) {
        return canonical(b);
    }
    if (canWiden(b, a)) {
        return canonical(a);
    }
    if (isClassValue(a) && isClassValue(b)) {
        const ClassInfo* other = canonical(canonical(b)->inner)->classInfo;
        for (const ClassInfo* each = canonical(canonical(a)->inner)->classInfo; each != nullptr; each = each->superclass) {
            if (other->isKindOf(each)) {
                return each->classValue;
            }
        }
        return canonical(a)->key;
    }
    return nullptr;
}

bool integerFits(uint64_t magnitude, bool negative, const Type* type)
{
    if (isSubrange(type) && isInteger(type->inner)) {
        if (type->isSigned) {
            if (!negative && magnitude > static_cast<uint64_t>(INT64_MAX)) {
                return false;
            }
            int64_t value = negative ? static_cast<int64_t>(~magnitude + 1) : static_cast<int64_t>(magnitude);
            return value >= type->low && value <= type->high;
        }
        return (!negative || magnitude == 0) && magnitude >= static_cast<uint64_t>(type->low) && magnitude <= static_cast<uint64_t>(type->high);
    }
    if (!isInteger(type)) {
        return false;
    }
    if (!type->isSigned) {
        if (negative && magnitude != 0) {
            return false;
        }
        return type->bits == 64 || magnitude <= ((uint64_t(1) << type->bits) - 1);
    }
    uint64_t limit = uint64_t(1) << (type->bits - 1);
    return negative ? magnitude <= limit : magnitude < limit;
}

std::string typeName(const Type* type)
{
    return type == nullptr ? "<none>" : type->isSelf ? type->name : canonical(type)->name;
}

}
