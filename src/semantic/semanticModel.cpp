#include "semanticModel.h"

#include "core.h"

#include <algorithm>
#include <iterator>

namespace bob::sema {

const char* reflectLevelName(ReflectLevel level)
{
    switch (level) {
    case ReflectLevel::none:
        return "none";
    case ReflectLevel::identity:
        return "identity";
    case ReflectLevel::introspect:
        return "introspect";
    case ReflectLevel::invoke:
        return "invoke";
    }
    return "introspect";
}

bool parseReflectLevel(std::string_view name, ReflectLevel& level)
{
    for (ReflectLevel candidate : {ReflectLevel::none, ReflectLevel::identity, ReflectLevel::introspect, ReflectLevel::invoke}) {
        if (name == reflectLevelName(candidate)) {
            level = candidate;
            return true;
        }
    }
    return false;
}

namespace {

// The unit's own declaration first (it shadows imports), then the first imported
// one. `module.Name` looks only in that module.
template <class T>
T* findNamed(const std::vector<std::unique_ptr<T>>& list, std::string_view name)
{
    std::string_view module;
    size_t dot = name.rfind('.');
    if (dot != std::string_view::npos) {
        module = name.substr(0, dot);
        name = name.substr(dot + 1);
    }
    T* imported = nullptr;
    for (const auto& item : list) {
        if (item->name != name) {
            continue;
        }
        const ModuleInfo* origin = item->origin.module;
        if (!module.empty()) {
            if (origin != nullptr && origin->name == module) {
                return item.get();
            }
            continue;
        }
        if (origin == nullptr) {
            return item.get();
        }
        imported = imported != nullptr ? imported : item.get();
    }
    return imported;
}

}

const FieldInfo* RecordInfo::field(std::string_view fieldName) const
{
    for (const FieldInfo& info : fields) {
        if (info.name == fieldName) {
            return &info;
        }
    }
    return nullptr;
}

std::string RecordInfo::constructorSelector() const
{
    std::string selector;
    for (const FieldInfo& info : fields) {
        selector += info.name + ":";
        if (isUnion) {
            break;
        }
    }
    return selector;
}

const FieldInfo* ClassInfo::field(std::string_view fieldName) const
{
    for (const FieldInfo& info : fields) {
        if (info.name == fieldName) {
            return &info;
        }
    }
    return nullptr;
}

const ClassInfo* ClassInfo::destroyingClass() const
{
    for (const ClassInfo* c = this; c != nullptr; c = c->superclass) {
        if (c->destroyMessage != nullptr) {
            return c;
        }
    }
    return nullptr;
}

bool ClassInfo::isKindOf(const ClassInfo* other) const
{
    for (const ClassInfo* info = this; info != nullptr; info = info->superclass) {
        if (info == other) {
            return true;
        }
        for (const ClassInfo* protocol : info->protocols) {
            if (protocol->isKindOf(other)) {
                return true;
            }
        }
    }
    return false;
}

MessageInfo* ClassInfo::lookup(const std::string& selector) const
{
    std::vector<const ClassInfo*> withProtocols;
    for (const ClassInfo* info = this; info != nullptr; info = info->superclass) {
        auto it = info->methods.find(selector);
        if (it != info->methods.end()) {
            return it->second;
        }
        if (!info->protocols.empty()) {
            withProtocols.push_back(info);
        }
    }
    // The base class's protocols before a subclass's.
    for (auto info = withProtocols.rbegin(); info != withProtocols.rend(); ++info) {
        for (const ClassInfo* protocol : (*info)->protocols) {
            if (MessageInfo* declared = protocol->lookup(selector)) {
                return declared;
            }
        }
    }
    return nullptr;
}

int ClassInfo::slotOf(const std::string& selector) const
{
    for (size_t i = 0; i < slotSelectors.size(); ++i) {
        if (slotSelectors[i] == selector) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

MessageInfo* ClassInfo::lookupClassSide(const std::string& selector) const
{
    for (const ClassInfo* info = this; info != nullptr; info = info->superclass) {
        auto it = info->classMethods.find(selector);
        if (it != info->classMethods.end() && (info == this || it->second->self != nullptr)) {
            return it->second;
        }
    }
    return nullptr;
}

// `count:=` -> `count:set`, `<=` -> `<:eq`: an `=` in a symbol would read as an alias in a linker /EXPORT.
const Type* baseNumber(const Type* type)
{
    type = canonical(type);
    while (type->distinctOf != nullptr || isSubrange(type)) {
        type = canonical(type->distinctOf != nullptr ? type->distinctOf : type->inner);
    }
    return type;
}

const Type* coreResult(const Type* type, const MessageInfo* message)
{
    type = canonical(type);
    const Type* value = type->kind == TypeKind::meta && type->instance != nullptr ? canonical(type->instance) : type;
    const Type* base = message->extension->type;
    const bool isDistinct = value->distinctOf != nullptr;
    // Seconds are counted, so neither a percentage nor a distance makes a Duration.
    const bool plainOnly = base->kind == TypeKind::boolType || message->returnType->name == "Duration";
    // A range of values has no bits of its own.
    const bool onBits = message->intrinsic != nullptr && (message->intrinsic->kind == SendKind::bitwise || message->intrinsic->kind == SendKind::shift);
    const bool takesRange = isSubrange(value) && isInteger(base) && !onBits;
    if (value != base && (plainOnly || (!isDistinct && !takesRange))) {
        return nullptr;
    }
    // Declared for the type itself, it answers a distinct type's own. A conversion answers the type it names, and `hash` a uint64.
    const bool converts = message->intrinsic != nullptr && (message->intrinsic->kind == SendKind::conversion || message->intrinsic->kind == SendKind::hashValue);
    return isDistinct && message->returnType == base && !converts ? value : message->returnType;
}

std::vector<const MessageInfo*> SemanticModel::coreMessagesOf(const Type* type, bool classSide) const
{
    std::vector<const MessageInfo*> result;
    if (core == nullptr) {
        return result;
    }
    const auto declared = core->types.find(baseNumber(type));
    if (declared == core->types.end()) {
        return result;
    }
    for (const MessageInfo* message : declared->second.messageList) {
        if (message->isInstance != classSide && coreResult(type, message) != nullptr) {
            result.push_back(message);
        }
    }
    return result;
}

std::vector<const ast::MessageDecl*> SemanticModel::coreGenericMessagesOf(const Type* type, bool classSide) const
{
    std::vector<const ast::MessageDecl*> result;
    if (core == nullptr || classSide) {
        return result;
    }
    for (const auto& [kind, message] : core->offered) {
        if (kind == canonical(type)->kind) {
            result.push_back(message);
        }
    }
    return result;
}

bool SemanticModel::isFromCore(const Origin& origin) const
{
    return core != nullptr && homeOf(origin) == &core->containers;
}

const MessageInfo* SemanticModel::coreMessage(const Type* type, const std::string& selector, bool classSide) const
{
    if (core == nullptr) {
        return nullptr;
    }
    const auto declared = core->types.find(baseNumber(type));
    if (declared == core->types.end()) {
        return nullptr;
    }
    const auto& table = classSide ? declared->second.classMethods : declared->second.methods;
    const auto found = table.find(selector);
    return found != table.end() ? found->second : nullptr;
}

std::string selectorSymbol(const std::string& selector)
{
    if (selector.empty() || selector.back() != '=') {
        return selector;
    }
    const std::string start = selector.substr(0, selector.size() - 1);
    return start.size() > 1 && start.back() == ':' ? start + "set" : start + ":eq";
}

const ClassInfo* ClassInfo::classWith(const MessageInfo* message) const
{
    const ClassInfo* info = this;
    while (info != nullptr && info->sideOf(message).count(message->selector) == 0) {
        info = info->superclass;
    }
    return info;
}

bool ClassInfo::mayChangeInDll(const MessageInfo* message) const
{
    const ClassInfo* found = classWith(message);
    for (const ClassInfo* info = this; found != nullptr && info != found->superclass; info = info->superclass) {
        if (info->origin.module != nullptr && !info->origin.module->dll.empty()) {
            return true;
        }
    }
    return false;
}

int ClassInfo::classSlotOf(const std::string& selector) const
{
    auto it = std::find(classSlots.begin(), classSlots.end(), selector);
    return it != classSlots.end() ? static_cast<int>(it - classSlots.begin()) : -1;
}

std::vector<const ClassInfo*> ClassInfo::withSubclasses() const
{
    std::vector<const ClassInfo*> classes{this};
    for (size_t i = 0; i < classes.size(); ++i) {
        const ClassInfo* info = classes[i];
        classes.insert(classes.end(), info->subclasses.begin(), info->subclasses.end());
    }
    return classes;
}

static bool isAbstractMessage(const MessageInfo* message)
{
    return message != nullptr && message->isRequired && !message->owner->isProtocol;
}

std::vector<const MessageInfo*> ClassInfo::abstractMessages() const
{
    std::vector<const MessageInfo*> messages;
    std::copy_if(vtable.begin(), vtable.end(), std::back_inserter(messages), isAbstractMessage);
    return messages;
}

bool ClassInfo::isAbstract() const
{
    return std::any_of(vtable.begin(), vtable.end(), isAbstractMessage);
}

bool ClassInfo::isReplacedElsewhere(const MessageInfo* target) const
{
    return openBelow != nullptr && (target->isOpen || (target->isInstance && target->selector == "copy"));
}

bool mayRunUnseen(const SendInfo& send)
{
    return (send.kind == SendKind::vtableCall || send.kind == SendKind::classVtableCall) && send.target != nullptr && send.classInfo != nullptr &&
           send.classInfo->isReplacedElsewhere(send.target);
}

bool mayRun(const SendInfo& send, const MessageInfo* message)
{
    const MessageInfo* target = send.target;
    // Another module's abstract message stands for the private subclasses that define it.
    const bool hasUnseen = message->imported && message->owner != nullptr && !message->owner->isProtocol;
    if (target == nullptr || (message->isRequired && !hasUnseen)) {
        return false;
    }
    if (message == target) {
        return true;
    }
    const bool table = send.kind == SendKind::vtableCall || send.kind == SendKind::dynamicSend || send.kind == SendKind::classVtableCall;
    return table && message->owner != nullptr && message->isInstance == target->isInstance && message->selector == target->selector &&
           (message->isInstance || message->self != nullptr) && message->owner->isKindOf(send.classInfo);
}

std::vector<const MessageInfo*> implementationsOf(const SemanticModel& model, const SendInfo& send)
{
    std::vector<const MessageInfo*> result;
    const MessageInfo* target = send.target;
    if (target == nullptr) {
        return result;
    }
    if (send.kind == SendKind::directMethodCall || send.kind == SendKind::superCall || send.kind == SendKind::staticCall ||
        send.kind == SendKind::classStaticCall || send.kind == SendKind::extensionCall) {
        if (!target->isRequired) {
            result.push_back(target);
        }
        return result;
    }
    // A protocol that crosses modules has implementers this one can't see, so nothing is known.
    const ClassInfo* protocol = send.kind == SendKind::dynamicSend ? target->owner : nullptr;
    if (protocol != nullptr && (protocol->origin.module != nullptr || protocol->origin.exported)) {
        return result;
    }
    if (mayRunUnseen(send)) {
        return result;
    }
    for (const auto& message : model.messages) {
        if (mayRun(send, message.get())) {
            result.push_back(message.get());
        }
    }
    return result;
}

std::vector<std::string> ClassInfo::witnessSelectors() const
{
    std::vector<std::string> slots;
    auto add = [&](const std::string& selector) {
        if (std::find(slots.begin(), slots.end(), selector) == slots.end()) {
            slots.push_back(selector);
        }
    };
    for (const ClassInfo* refined : protocols) {
        for (const std::string& selector : refined->witnessSelectors()) {
            add(selector);
        }
    }
    for (const MessageInfo* message : methodList) {
        add(message->selector);
    }
    return slots;
}

int ClassInfo::witnessSlotOf(const std::string& selector) const
{
    std::vector<std::string> slots = witnessSelectors();
    auto it = std::find(slots.begin(), slots.end(), selector);
    return it == slots.end() ? -1 : static_cast<int>(it - slots.begin());
}

std::vector<const ClassInfo*> ClassInfo::conformedProtocols() const
{
    std::vector<const ClassInfo*> result;
    std::vector<const ClassInfo*> pending;
    for (const ClassInfo* info = this; info != nullptr; info = info->superclass) {
        pending.insert(pending.end(), info->protocols.begin(), info->protocols.end());
    }
    while (!pending.empty()) {
        const ClassInfo* protocol = pending.front();
        pending.erase(pending.begin());
        if (std::find(result.begin(), result.end(), protocol) != result.end()) {
            continue;
        }
        result.push_back(protocol);
        pending.insert(pending.end(), protocol->protocols.begin(), protocol->protocols.end());
    }
    return result;
}

ClassInfo* SemanticModel::classNamed(std::string_view name) const
{
    return findNamed(classes, name);
}

ConstantInfo* SemanticModel::constantNamed(std::string_view name) const
{
    return findNamed(constants, name);
}

EnumInfo* SemanticModel::enumNamed(std::string_view name) const
{
    return findNamed(enums, name);
}

bool SemanticModel::scopeWithin(const void* scope, const void* outer) const
{
    while (scope != outer) {
        if (scope == nullptr) {
            return false;
        }
        auto found = scopeParents.find(scope);
        if (found == scopeParents.end()) {
            return false;
        }
        scope = found->second;
    }
    return true;
}

const NamedTypeInfo* SemanticModel::namedType(std::string_view name) const
{
    return findNamed(namedTypes, name);
}

const ExtensionInfo* SemanticModel::extensionOf(const Type* type) const
{
    for (const auto& extension : extensions) {
        if (extension->type == type && !extension->isFromArguments) {
            return extension.get();
        }
    }
    return nullptr;
}

const EnumMemberInfo* EnumInfo::member(std::string_view memberName) const
{
    for (const EnumMemberInfo& m : members) {
        if (m.name == memberName) {
            return &m;
        }
    }
    return nullptr;
}

const EnumMemberInfo* EnumInfo::memberWithValue(uint64_t value) const
{
    for (const EnumMemberInfo& m : members) {
        if (m.value == value) {
            return &m;
        }
    }
    return nullptr;
}

// Pending containers whose element type was inferred later read as the final type.
const Type* SemanticModel::typeOf(const ast::Node* node) const
{
    auto it = node != nullptr ? expressionTypes.find(node->id) : expressionTypes.end();
    return it == expressionTypes.end() ? nullptr : canonical(it->second);
}

const LocalInfo* SemanticModel::localOf(const ast::Node* node) const
{
    auto it = node != nullptr ? localRefs.find(node->id) : localRefs.end();
    return it == localRefs.end() ? nullptr : it->second;
}

const SendInfo* SemanticModel::sendOf(const ast::Node* node) const
{
    auto it = node != nullptr ? sends.find(node->id) : sends.end();
    return it == sends.end() ? nullptr : &it->second;
}

const SemanticModel::DecidedCondition* SemanticModel::decidedCondition(const ast::Node* condition) const
{
    auto it = decidedConditions.find(condition->id);
    return it == decidedConditions.end() ? nullptr : &it->second;
}

bool MessageInfo::declaresFailure() const
{
    return failureFixed && !imported && (owner == nullptr || !owner->isProtocol);
}

bool joinFailure(const Type*& into, const Type* other)
{
    if (other == nullptr) {
        return true;
    }
    if (into == nullptr || canonical(into) == canonical(other)) {
        into = into == nullptr ? other : into;
        return true;
    }
    if (isClass(into) && isClass(other)) {
        for (const ClassInfo* base = canonical(into)->classInfo; base != nullptr; base = base->superclass) {
            if (canonical(other)->classInfo->isKindOf(base)) {
                into = base->type;
                return true;
            }
        }
    }
    return false;
}

bool failureConforms(const Type* type, const Type* declared)
{
    if (type == nullptr) {
        return true;
    }
    if (declared == nullptr) {
        return false;
    }
    if (canonical(type) == canonical(declared)) {
        return true;
    }
    return isClass(type) && isClass(declared) && canonical(type)->classInfo->isKindOf(canonical(declared)->classInfo);
}

namespace {

bool widensTo(const Type* from, const Type* to)
{
    return !isClass(from) && !isClass(to) && commonType(from, to) == canonical(to);
}

bool joinSectionErrors(const Type*& into, const Type* other)
{
    if (joinFailure(into, other) || widensTo(other, into)) {
        return true;
    }
    if (widensTo(into, other)) {
        into = other;
        return true;
    }
    return false;
}

}

void addSectionError(std::vector<const Type*>& types, const Type* type)
{
    // A join can make two earlier types join too, so what's left doesn't depend on the order.
    types.push_back(type);
    for (size_t i = 0; i < types.size(); ++i) {
        for (size_t j = i + 1; j < types.size(); ++j) {
            if (joinSectionErrors(types[i], types[j])) {
                types.erase(types.begin() + static_cast<ptrdiff_t>(j));
                i = static_cast<size_t>(-1);
                break;
            }
        }
    }
}

const Type* failureOutside(const SemanticModel& model, const MessageInfo& message)
{
    const Type* fails = message.failureType;
    if (message.owner != nullptr && message.isInstance && !message.owner->isProtocol) {
        for (const auto& info : model.classes) {
            if (info.get() != message.owner && info->isKindOf(message.owner)) {
                auto own = info->methods.find(message.selector);
                if (own != info->methods.end()) {
                    joinFailure(fails, own->second->failureType);
                }
            }
        }
    }
    return fails;
}

bool isErrorUnion(const Type* type)
{
    return isPayloadEnum(type) && type->enumInfo->isErrorUnion;
}

const EnumMemberInfo* errorUnionMember(const Type* errorUnion, const Type* type)
{
    const EnumMemberInfo* found = nullptr;
    for (const EnumMemberInfo& member : errorUnion->enumInfo->members) {
        if (canonical(member.payload) == canonical(type)) {
            return &member;
        }
        if (found == nullptr && (failureConforms(type, member.payload) || widensTo(type, member.payload))) {
            found = &member;
        }
    }
    return found;
}

const Failure* SemanticModel::failureOf(const ast::Node* node) const
{
    auto it = node != nullptr ? failures.find(node->id) : failures.end();
    return it == failures.end() ? nullptr : &it->second;
}

const FieldInfo* SemanticModel::fieldOf(const ast::Node* node) const
{
    auto it = node != nullptr ? fieldRefs.find(node->id) : fieldRefs.end();
    return it == fieldRefs.end() ? nullptr : it->second;
}

const BlockInfo* SemanticModel::blockOf(const ast::Node* node) const
{
    auto it = node != nullptr ? blocks.find(node->id) : blocks.end();
    return it == blocks.end() ? nullptr : it->second;
}

const RecordInfo* SemanticModel::recordNamed(std::string_view name) const
{
    return findNamed(records, name);
}

ModuleInfo* SemanticModel::moduleNamed(std::string_view name) const
{
    const auto found = modulesByName.find(name);
    return found == modulesByName.end() ? nullptr : found->second;
}

const ModuleInfo* homeOf(const Origin& origin)
{
    return origin.module == nullptr && origin.copy != nullptr ? origin.copy->home : origin.module;
}

const std::string& GenericCopy::name() const
{
    return classInfo != nullptr ? classInfo->name : record != nullptr ? record->name : enumInfo != nullptr ? enumInfo->name : selector;
}

const Type* GenericCopy::type() const
{
    return classInfo != nullptr ? classInfo->type : record != nullptr ? record->type : enumInfo != nullptr ? enumInfo->type : nullptr;
}

const GenericCopy* copyOf(const Type* type)
{
    type = canonical(type);
    const Origin* origin = type == nullptr               ? nullptr
                           : type->classInfo != nullptr ? &type->classInfo->origin
                           : type->record != nullptr    ? &type->record->origin
                           : type->enumInfo != nullptr  ? &type->enumInfo->origin
                                                        : nullptr;
    const GenericCopy* copy = origin != nullptr ? origin->copy : nullptr;
    // What the compiler makes for a copy's code comes from there too, and isn't it.
    return copy != nullptr && copy->type() == type ? copy : nullptr;
}

std::set<std::string> modulesIn(const Type* type, const SemanticModel& model)
{
    std::set<std::string> names;
    std::unordered_set<const Type*> seen;
    auto from = [&](const Origin& origin) {
        const ModuleInfo* home = homeOf(origin);
        names.insert(home != nullptr ? home->name : model.program.name);
    };
    std::vector<const Type*> pending{type};
    while (!pending.empty()) {
        const Type* next = pending.back();
        pending.pop_back();
        if (next == nullptr || !seen.insert(next).second) {
            continue;
        }
        pending.insert(pending.end(), next->params.begin(), next->params.end());
        pending.insert(pending.end(), {next->inner, next->key, next->result, next->distinctOf});
        if (next->distinctOf != nullptr || isSubrange(next) || next->kind == TypeKind::opaque) {
            for (const auto& named : model.namedTypes) {
                if (named->type == next) {
                    from(named->origin);
                }
            }
        }
        if (const GenericCopy* copy = copyOf(next)) {
            for (const GenericArgument& argument : copy->arguments) {
                pending.push_back(argument.type);
            }
        }
        if (next->kind == TypeKind::classType) {
            if (next->classInfo->decl != nullptr) {
                from(next->classInfo->origin);
            }
        }
        else if (next->kind == TypeKind::record && next->record->isTuple) {
            for (const FieldInfo& field : next->record->fields) {
                pending.push_back(field.type);
            }
        }
        else if (next->kind == TypeKind::record && next->record->decl != nullptr) {
            from(next->record->origin);
        }
        else if ((next->kind == TypeKind::enumType || next->kind == TypeKind::payloadEnum) && next->enumInfo->decl != nullptr) {
            from(next->enumInfo->origin);
        }
    }
    return names;
}

SourcePlace placeOf(const SemanticModel& model, const SourceFile* unit, SourceRange range)
{
    const GenericCopy* copy = range.copy != 0 ? model.genericCopies[range.copy - 1].get() : nullptr;
    const bool isElsewhere = copy != nullptr && copy->home != nullptr;
    SourcePlace place;
    place.file = isElsewhere ? copy->home->file.get() : unit;
    if (place.file == nullptr) {
        return place;
    }
    place.at = place.file->lineColumn(range.begin);
    place.text = place.file->text().substr(range.begin, range.end - range.begin);
    if (isElsewhere) {
        place.at.line = static_cast<uint32_t>(place.at.line + copy->lineShift);
    }
    return place;
}

BlockRepresentation blockRepresentation(const SemanticModel& model, const BlockInfo* block)
{
    if (block->inlined) {
        return BlockRepresentation::inlined;
    }
    if (model.cFunctionBlocks.count(block) != 0) {
        return BlockRepresentation::cFunction;
    }
    if (block->captures.empty()) {
        return BlockRepresentation::function;
    }
    return model.stackBlocks.count(block) != 0 ? BlockRepresentation::stackFunction : BlockRepresentation::heapClosure;
}

const char* blockRepresentationName(BlockRepresentation representation)
{
    switch (representation) {
    case BlockRepresentation::inlined:
        return "inlined";
    case BlockRepresentation::function:
        return "function";
    case BlockRepresentation::stackFunction:
        return "stackFunction";
    case BlockRepresentation::heapClosure:
        return "heapClosure";
    case BlockRepresentation::cFunction:
        return "cFunction";
    }
    return "";
}

bool blockEscapes(const SemanticModel& model, const BlockInfo* block, std::string* reason)
{
    if (block->inlined || model.cFunctionBlocks.count(block) != 0 || model.stackBlocks.count(block) != 0) {
        return false;
    }
    if (reason != nullptr) {
        auto why = model.blockEscapes.find(block);
        *reason = why != model.blockEscapes.end() ? why->second : "made where escape analysis doesn't look (a field's initializer or compile-time code)";
    }
    return true;
}

CaptureHolding captureHolding(const SemanticModel& model, const BlockInfo* block, const LocalInfo* local)
{
    if (block->inlined || model.stackBlocks.count(block) != 0) {
        return CaptureHolding::reference;
    }
    // As code generation does: a started block (design §10.4) always gets copies.
    if (local->readOnly || model.startedBlocks.count(block) != 0) {
        return CaptureHolding::copy;
    }
    return CaptureHolding::box;
}

const char* captureHoldingName(CaptureHolding holding)
{
    switch (holding) {
    case CaptureHolding::reference:
        return "reference";
    case CaptureHolding::box:
        return "box";
    case CaptureHolding::copy:
        return "copy";
    }
    return "";
}

const ast::Node* sendReceiver(const ast::Node* send)
{
    if (auto unary = ast::nodeCast<ast::UnarySend>(send)) {
        return unary->receiver;
    }
    if (auto binary = ast::nodeCast<ast::BinarySend>(send)) {
        return binary->receiver;
    }
    if (auto keyword = ast::nodeCast<ast::KeywordSend>(send)) {
        return keyword->receiver;
    }
    return nullptr;
}

const ast::KeywordSend* SemanticModel::writeBackOf(const ast::Node* accessor) const
{
    auto found = writeBacks.find(accessor->id);
    return found != writeBacks.end() ? found->second : nullptr;
}

const ast::Node* SemanticModel::changedPlace(const ast::Node* place) const
{
    for (;;) {
        if (auto attributed = ast::nodeCast<ast::AttributedExpr>(place)) {
            place = attributed->expression;
            continue;
        }
        auto accessor = ast::nodeCast<ast::UnarySend>(place);
        if (accessor == nullptr || writeBacks.count(accessor->id) == 0 || isClass(typeOf(accessor->receiver))) {
            return place;
        }
        place = accessor->receiver;
    }
}

bool changesReceiver(const SendInfo& send)
{
    switch (send.kind) {
    case SendKind::containerAdd:
    case SendKind::containerAtPut:
    case SendKind::containerRemove:
    case SendKind::arrayRemoveLast:
    case SendKind::arrayDetach:
    case SendKind::arrayReattach:
    case SendKind::bitSetMutate:
    case SendKind::step:
        return true;
    case SendKind::arraySwap:
        return send.operandType == nullptr || canonical(send.operandType)->kind != TypeKind::slice;
    case SendKind::arrayElements:   // what's written through the slice
        return send.operandType != nullptr && canonical(send.operandType)->kind == TypeKind::fixedArray;
    case SendKind::extensionCall:
        return send.target != nullptr && send.target->isMutating;
    default:
        return false;
    }
}

bool isDiscard(const ast::Assignment* assignment)
{
    auto name = ast::nodeCast<ast::Identifier>(assignment->target);
    return name != nullptr && name->name == "_";
}

bool canUsePrivate(const ClassInfo* code, const ClassInfo* declaring, bool onSelf)
{
    return code != nullptr && declaring != nullptr && (code == declaring || (onSelf && code->isKindOf(declaring)));
}

bool canSendPrivate(const ClassInfo* code, const MessageInfo* target, const ClassInfo* receiver, bool onSelf)
{
    if (code == nullptr || (!onSelf && receiver->isShareable)) {
        return false;
    }
    if (canUsePrivate(code, target->owner, onSelf)) {
        return true;
    }
    // A subclass's override is still the message this class declares.
    auto declared = code->methods.find(target->selector);
    return declared != code->methods.end() && declared->second->isPrivate && receiver->isKindOf(code);
}

std::string capturedName(const LocalInfo* local)
{
    // `" context<send id>.<entry>"`, so it never clashes with a name that can be written.
    if (local->name.rfind(" context", 0) == 0) {
        size_t dot = local->name.find('.');
        return dot != std::string::npos ? local->name.substr(dot + 1) : local->name;
    }
    return local->name;
}

}
