// Extensions (design §4.8): `extends T { … }` adds messages, instance and
// class-side, to a record, enum, distinct type, bool, number, char or string, or
// to a class of another module. They add no fields, replace no message the type
// already understands, and are always called directly. A class of the same unit
// takes its extensions as its own messages instead (analyzer.cpp), so they can
// override and implement protocols.

#include "analyzerInternal.h"
#include "core.h"

#include <cctype>
#include <set>

namespace bob::sema::detail {

namespace {

// Not messages, but the analyzer answers them with what to write instead.
const std::set<std::string> explainedForNumbers{"negated", "sqrt", "to:", "asPointer", "asPointer:", "asUIntPtr"};
const std::set<std::string> explainedForBools{"not", "ifTrue:", "ifFalse:", "ifTrue:ifFalse:", "ifFalse:ifTrue:"};
const std::set<std::string> explainedForStrings{"size", "length", "count"};

}

void Analyzer::declareExtensions()
{
    for (const PendingExtension& pending : pendingExtensions_) {
        unitModule_ = pending.module;
        unitProgram_ = unitModule_ != nullptr ? &unitModule_->program : &model_.program;
        exporting_ = pending.exporting;
        LookupScope scope(*this, Origin{pending.module, false, pending.space, pending.copy});
        const ExtendsDecl* decl = pending.decl;
        auto target = nodeCast<TypeName>(decl->target);
        const Declaration declared = target != nullptr ? lookupName(target->name) : Declaration{};
        ClassInfo* info = declared.classInfo;
        if (pending.copy == nullptr && info != nullptr && info->origin.module == unitModule_) {
            model_.typeNodes[target->id] = info->type;
            noteName(target, declared);
            addProtocols(info, decl->protocols);
            declareClassMembers(info, decl->members);
            continue;
        }
        declareExtension(decl);
    }
    pendingExtensions_.clear();
}

std::string Analyzer::extensionProblem(const Type* type) const
{
    switch (type->kind) {
    case TypeKind::record:
        if (type->record->isUnion) {
            return "'" + type->name + "' is a @[union], whose fields can only be read inside unsafe code, so it takes no messages; "
                   "wrap it in a record and extend that";
        }
        return "";
    case TypeKind::boolType:
    case TypeKind::integer:
    case TypeKind::real:
    case TypeKind::character:
    case TypeKind::string:
    case TypeKind::enumType:
    case TypeKind::payloadEnum:
    case TypeKind::subrange:
    case TypeKind::opaque:
        return "";
    case TypeKind::classType:
        if (type->classInfo->isProtocol) {
            const ModuleInfo* home = homeOf(type->classInfo->origin);
            return "'" + type->name + "' is a protocol of " + (home != nullptr ? "module '" + home->name + "'" : "this unit's generic code") +
                   "; a protocol's messages and defaults belong to its own module";
        }
        return "";
    case TypeKind::array:
    case TypeKind::dictionary:
    case TypeKind::hashtable:
    case TypeKind::set:
        if (lookupCopy_ != nullptr) {
            return "";
        }
        return "a container is extended for every type it may hold, in a generic block: 'generic [T: type] { extends array of: T { … } }'";
    case TypeKind::fixedArray:
    case TypeKind::slice:
        if (lookupCopy_ != nullptr && model_.isFromCore(Origin{nullptr, false, "", lookupCopy_})) {
            return "";
        }
        [[fallthrough]];
    default:
        return "'extends' adds messages to a named type (a class, record, enum, distinct type, bool, number type, char or string); '" +
               typeName(type) + "' can't be extended";
    }
}

void Analyzer::declareExtension(const ExtendsDecl* decl)
{
    const Type* type = resolveType(decl->target);
    if (type == types_.error()) {
        return;
    }
    type = canonical(type);
    if (lookupCopy_ != nullptr) {
        model_.genericCopies[lookupCopy_->number - 1]->extended = type;
    }
    std::string problem = extensionProblem(type);
    if (!problem.empty()) {
        error(decl->target, "sema.cannotExtend", problem);
        return;
    }
    for (const Node* protocol : decl->protocols) {
        if (isClass(type)) {
            error(protocol, "sema.cannotExtend",
                  homeOf(type->classInfo->origin) == nullptr
                      ? "'" + type->name + "' is made from a generic class; say what it implements there"
                      : "'" + type->name + "' is a class of module '" + homeOf(type->classInfo->origin)->name +
                            "'; only its own module can make it implement a protocol (the class's witness tables are built there)");
        }
        else {
            error(protocol, "sema.cannotExtend", "only classes implement protocols; a '" + typeName(type) + "' is a value, not an object");
        }
    }
    const bool isFromArguments = lookupCopy_ != nullptr && lookupCopy_->isFromArguments;
    ExtensionInfo* extension = isFromArguments ? nullptr : const_cast<ExtensionInfo*>(model_.extensionOf(type));
    if (extension == nullptr) {
        auto created = std::make_unique<ExtensionInfo>();
        created->type = type;
        created->isFromArguments = isFromArguments;
        extension = created.get();
        model_.extensions.push_back(std::move(created));
    }
    if (lookupCopy_ != nullptr) {
        model_.genericCopies[lookupCopy_->number - 1]->added = extension;
    }
    for (const Node* member : decl->members) {
        if (auto message = nodeCast<MessageDecl>(member)) {
            declareExtensionMessage(extension, message);
        }
    }
}

void Analyzer::declareExtensionMessage(ExtensionInfo* extension, const MessageDecl* decl)
{
    const Type* type = extension->type;
    bool isStatic = hasAttribute(decl, "static");
    for (const char* attribute : {"extern", "interrupt", "compiletime"}) {
        if (hasAttribute(decl, attribute)) {
            error(decl->selectorRange, "sema.cannotExtend",
                  std::string("an extension message can't be @[") + attribute + "]; declare it in a class or on the program");
            return;
        }
    }
    if (decl->messageKind == MessageKind::binary) {
        error(decl->selectorRange, "sema.cannotExtend", "an extension adds unary and keyword messages; binary operators are built in");
        return;
    }
    if (decl->selector == "init" || decl->selector.rfind("init:", 0) == 0) {
        error(decl->selectorRange, "sema.cannotExtend", "an extension can't add 'init'; it runs when an object is created, so it belongs in the class");
        return;
    }
    if (decl->selector == "destroy") {
        error(decl->selectorRange, "sema.cannotExtend",
              "an extension can't add 'destroy'; it runs when an object goes away, so it belongs in the class");
        return;
    }
    if (decl->messageKind == MessageKind::setter) {
        if (!checkSetterDecl(decl, isStatic)) {
            return;
        }
    }
    refuseOverride(decl, "an extension of '" + typeName(type) + "' only adds messages, and can't replace one");
    bool mutating = hasAttribute(decl, "mutating");
    if (mutating && !checkMutatingDecl(decl, type, isStatic)) {
        return;
    }
    // A value's setter changes the value it's sent to; what else would it set?
    mutating = mutating || (decl->messageKind == MessageKind::setter && !isClass(type));
    auto& table = isStatic ? extension->classMethods : extension->methods;
    auto existing = table.find(decl->selector);
    if (existing != table.end()) {
        const ModuleInfo* module = existing->second->origin.module;
        error(decl->selectorRange, "sema.redeclared",
              "'" + typeName(type) + "' already has '" + decl->selector + "' from an extension" + (module != nullptr ? " in module '" + module->name + "'" : ""));
        return;
    }
    if (lookupCopy_ != nullptr && isClass(type)) {
        // Sent to the class above, it would go past this one.
        for (const ClassInfo* below : type->classInfo->withSubclasses()) {
            if (below != type->classInfo && (isStatic ? below->lookupClassSide(decl->selector) : below->lookup(decl->selector)) != nullptr &&
                !builtinUnderstands(type, decl->selector, isStatic)) {
                error(decl->selectorRange, "sema.extensionClash",
                      "'" + below->name + "' has a '" + decl->selector + "' of its own, and inherits '" + type->name + "'; an extension can't add one there");
                return;
            }
        }
    }
    if (builtinUnderstands(type, decl->selector, isStatic)) {
        error(decl->selectorRange, "sema.extensionClash",
              "'" + typeName(type) + "' already understands '" + decl->selector + "'" + (isStatic ? " on its class side" : "") +
                  "; an extension adds new messages and can't replace one");
        return;
    }
    const Intrinsic* intrinsic = model_.isFromCore(currentOrigin()) ? intrinsicNamed(stringAttribute(decl, "intrinsic")) : nullptr;
    if (decl->body == nullptr && !importing() && intrinsic == nullptr) {
        error(decl->selectorRange, "sema.missingBody", "'" + decl->selector + "' needs a body");
    }

    auto message = std::make_unique<MessageInfo>();
    message->selector = decl->selector;
    message->decl = decl;
    message->extension = extension;
    message->isInstance = !isStatic;
    message->isMutating = mutating;
    if (intrinsic == nullptr) {
        message->overflow =
            overflowFrom(decl, settings().overflow, {"overflow", "static", "override", "mutating", "keeps", "holds", "async", "runsOn", "fails", "abiFails", "contracts", "noalloc", "allocates"});
    }
    std::string typePart = lookupCopy_ != nullptr ? qualifiedTypeName(type, model_, false) : type->name;
    const Origin* typeOrigin = type->kind == TypeKind::classType ? &type->classInfo->origin
                               : type->kind == TypeKind::record  ? &type->record->origin
                               : type->kind == TypeKind::enumType || type->kind == TypeKind::payloadEnum ? &type->enumInfo->origin
                                                                  : nullptr;
    if (typeOrigin != nullptr && !typeOrigin->space.empty()) {
        typePart = typeOrigin->space + "." + typePart;
    }
    for (char& c : typePart) {
        if (c == ' ' || c == ':') {
            c = '_';
        }
    }
    message->symbolName = "bob." + unitProgram_->name + ".ext." + typePart + (isStatic ? ".class." : ".") + selectorSymbol(decl->selector) +
                          (extension->isFromArguments ? "#" + std::to_string(lookupCopy_->number) : "");
    message->origin = currentOrigin();
    if (message->isInstance) {
        auto self = std::make_unique<LocalInfo>();
        self->name = "self";
        self->type = type;
        self->isParameter = true;
        self->readOnly = !mutating;
        self->byAddress = mutating;
        // Whoever owns the storage may change it while a message this one sends runs.
        self->captured = mutating;
        message->self = self.get();
        message->locals.push_back(self.get());
        model_.locals.push_back(std::move(self));
    }
    declareParams(message.get(), decl);
    applyAsync(message.get(), decl);
    applyRunsOn(message.get(), decl);
    applyNoalloc(message.get(), decl, settings().noalloc && !importing());
    if (importing()) {
        applyInterfaceAttributes(message.get(), decl);
    }
    applyFailsAttribute(message.get(), decl);
    MessageInfo* raw = message.get();
    table[raw->selector] = raw;
    if (intrinsic != nullptr) {
        // Never called, so it's no message of the unit.
        raw->intrinsic = intrinsic;
        model_.core->owned.push_back(std::move(message));
        return;
    }
    extension->messageList.push_back(raw);
    model_.messages.push_back(std::move(message));
}

// What the compiler already gives the type, so an extension can't silently shadow it.
bool Analyzer::builtinUnderstands(const Type* type, const std::string& selector, bool classSide) const
{
    if (const MessageInfo* declared = model_.coreMessage(type, selector, classSide); declared != nullptr && coreResult(type, declared) != nullptr) {
        return true;
    }
    if (selector == "meta") {
        return true;
    }
    if (isClass(type)) {
        const ClassInfo* info = type->classInfo;
        if (classSide) {
            if (info->lookupClassSide(selector) != nullptr || selector == "new" || selector == "class") {
                return true;
            }
            // `Point x: 1 y: 2`: a keyword selector made of field names constructs one.
            std::vector<std::string> parts = selectorParts(selector);
            bool constructor = selector.back() == ':';
            for (const std::string& part : parts) {
                constructor = constructor && info->field(part.substr(0, part.size() - 1)) != nullptr;
            }
            return constructor;
        }
        if (info->lookup(selector) != nullptr || selector == "class" || selector == "isOnStack" || selector == "supports:" || selector == "copy" ||
            builtinMessage(type, false, selector) != nullptr) {
            return true;
        }
        return info->field(isSetterSelector(selector) ? setterField(selector) : selector) != nullptr;
    }
    if (classSide) {
        if (type->kind == TypeKind::record) {
            return selector == type->record->constructorSelector() || selector == "new";
        }
        if (isPayloadEnum(type)) {
            std::string member = selector.back() == ':' ? selector.substr(0, selector.size() - 1) : selector;
            return type->enumInfo->member(member) != nullptr || selector == "count";
        }
        if (isEnum(type) && (type->enumInfo->member(selector) != nullptr || selector == "size")) {
            return true;
        }
        return builtinMessage(type, true, selector) != nullptr;
    }
    if (selector == "address" || builtinMessage(type, false, selector) != nullptr) {
        return true;
    }
    switch (type->kind) {
    case TypeKind::record:
        return type->record->field(isSetterSelector(selector) ? setterField(selector) : selector) != nullptr;
    case TypeKind::enumType:
    case TypeKind::subrange:
        return selector == "to:" || (isSubrange(type) && isInteger(type->inner) && explainedForNumbers.count(selector) != 0);
    case TypeKind::payloadEnum: {
        const EnumMemberInfo* member = type->enumInfo->member(selector);
        return member != nullptr && member->payload != nullptr;
    }
    case TypeKind::boolType:
        return explainedForBools.count(selector) != 0;
    case TypeKind::string:
        return explainedForStrings.count(selector) != 0;
    case TypeKind::integer:
    case TypeKind::real:
        return explainedForNumbers.count(selector) != 0;
    default:
        return false;
    }
}

const FieldInfo* Analyzer::extensionSelfField(const MessageInfo* message, const std::string& name) const
{
    const Type* type = message->extension->type;
    if (!message->isInstance) {
        return nullptr;
    }
    if (type->kind == TypeKind::record) {
        return type->record->field(name);
    }
    if (isClass(type)) {
        const FieldInfo* field = type->classInfo->field(name);
        return field != nullptr && field->isPublic ? field : nullptr;
    }
    return nullptr;
}

MessageInfo* Analyzer::extensionMessage(const Type* receiver, const std::string& selector) const
{
    const Type* type = canonical(receiver);
    if (type->kind == TypeKind::meta && type->instance != nullptr) {
        if (const ExtensionInfo* extension = model_.extensionOf(canonical(type->instance))) {
            auto it = extension->classMethods.find(selector);
            return it != extension->classMethods.end() ? it->second : nullptr;
        }
        return nullptr;
    }
    // A subclass inherits its superclass's extension messages, and a handle its base's.
    const ClassInfo* info = isClass(type) ? type->classInfo : nullptr;
    for (const Type* candidate = type; candidate != nullptr;) {
        if (const ExtensionInfo* extension = model_.extensionOf(candidate)) {
            auto it = extension->methods.find(selector);
            if (it != extension->methods.end()) {
                return it->second;
            }
        }
        if (isOpaque(candidate)) {
            candidate = candidate->inner != nullptr ? canonical(candidate->inner) : nullptr;
            continue;
        }
        info = info != nullptr ? info->superclass : nullptr;
        candidate = info != nullptr ? info->type : nullptr;
    }
    return nullptr;
}

const Type* Analyzer::checkExtensionSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments,
                                         SourceRange selectorRange)
{
    const Type* type = canonical(receiver);
    SendArguments given;
    given.nodes = &arguments;
    given.types.assign(arguments.size(), nullptr);
    given.at = selectorRange;
    const FilledExtension filled = fillInExtensions(type, selector, send, &given);
    const GenericCopy* unfit = filled.unfit;
    if (model_.extensions.empty() && unfit == nullptr) {
        return nullptr;
    }
    MessageInfo* target = extensionMessage(type, selector);
    if (filled.message != nullptr) {
        if (target != nullptr) {
            error(selectorRange, "sema.redeclared", "'" + typeName(type) + "' has '" + selector + "' from two extensions, and nothing says which is meant");
        }
        target = filled.message;
    }
    if (target == nullptr && unfit != nullptr) {
        if (!unfit->unfit.empty() && (diagnostics_.isMuted() || reportedUnfit_.insert(unfit).second)) {
            error(selectorRange, "sema.genericRequirement", unfit->unfit);
        }
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (given.types[i] == nullptr && blockLiteralIn(arguments[i]) == nullptr) {   // nothing says what one takes
                check(arguments[i], nullptr);
            }
        }
        return types_.error();
    }
    if (target == nullptr) {
        return nullptr;
    }
    if (const GenericCopy* copy = target->origin.copy; copy != nullptr && isBlockCheck_) {
        if (const std::string met = privatelyMet(copy); !met.empty()) {
            reportPrivateUse(selectorRange, met.substr(1, met.size() - 2));
        }
    }
    if (type->kind == TypeKind::slice) {
        refuseContractChange(send, nullptr, selector);   // the core's: they write through it
    }
    if (target->intrinsic == nullptr) {
        ensureChecked(target);
        noteCall(send, target);
    }
    for (size_t i = 0; i < arguments.size(); ++i) {
        const Type* parameter = target->params[i]->type;
        if (given.types[i] == nullptr) {
            checkArgument(arguments[i], parameter);
        }
        else if (requireAssignable(arguments[i], given.types[i], parameter, "pass") && blockLiteralIn(arguments[i]) != nullptr && isBlock(parameter)) {
            // Written here, so it's a block of the parameter's type, labels and all.
            const_cast<BlockInfo*>(model_.blockOf(blockLiteralIn(arguments[i])))->type = parameter;
            remember(blockLiteralIn(arguments[i]), parameter);
            remember(arguments[i], parameter);
        }
    }
    if (target->intrinsic != nullptr) {
        addSend(send, target->intrinsic->kind, selector, type, target->returnType);
        if (target->isMutating) {
            checkMutatedPlace(send, sendReceiver(send), target->selector, target->self->type);
        }
        return target->returnType;
    }
    const Type* result = sentType(send, target);
    if (target->isInstance) {
        addSend(send, SendKind::extensionCall, selector, target->self->type, result);
    }
    else {
        addSend(send, SendKind::classStaticCall, selector, nullptr, result);
    }
    model_.sends[send->id].target = target;
    if (target->isMutating) {
        checkMutatedPlace(send, sendReceiver(send), target->selector, target->self->type);
    }
    // An extension that runs inside a @[shareable] object's turn: the call takes it.
    const ClassInfo* owner = isClass(type) ? type->classInfo : nullptr;
    if (target->isInstance && owner != nullptr && owner->isShareable && owner->extensionsInside) {
        const Node* receiverNode = nullptr;
        if (auto unary = nodeCast<UnarySend>(send)) {
            receiverNode = unary->receiver;
        }
        else if (auto keyword = nodeCast<KeywordSend>(send)) {
            receiverNode = keyword->receiver;
        }
        model_.sends[send->id].classInfo = owner;
        model_.sends[send->id].takesTurn = !insideShareable(receiverNode, owner);
    }
    return noteFailingSend(send, target, result);
}

}
