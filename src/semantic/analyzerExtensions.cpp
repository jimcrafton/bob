// Extensions (design §4.8): `extends T { … }` adds messages, instance and
// class-side, to a record, enum, distinct type, bool, number, char or string, or
// to a class of another module. They add no fields, replace no message the type
// already understands, and are always called directly. A class of the same unit
// takes its extensions as its own messages instead (analyzer.cpp), so they can
// override and implement protocols.

#include "analyzerInternal.h"

#include <cctype>
#include <set>

namespace bob::sema::detail {

namespace {

const std::set<std::string> numberSelectors{
    "negated", "abs", "sqrt", "max:", "min:", "wrapAdd:", "wrapSub:", "wrapMul:", "satAdd:", "satSub:", "satMul:", "to:", "to:do:", "timesRepeat:",
    "asPointer", "asPointer:", "asPort", "asPort:", "asUIntPtr", "milliseconds", "seconds", "microseconds", "nanoseconds"};
const std::set<std::string> boolSelectors{"not", "ifTrue:", "ifFalse:", "ifTrue:ifFalse:", "ifFalse:ifTrue:"};
const std::set<std::string> stringSelectors{"bytes", "codepoints", "graphemes", "isEmpty", "toUtf8", "size", "length", "count",
                                            "startsWith:", "endsWith:", "includesSubstring:", "split:", "join:"};
const std::set<std::string> ordinalSelectors{"value", "ordinal", "succ", "pred", "name", "to:"};
const std::set<std::string> ordinalClassSelectors{"first", "last", "count", "size", "fromValue:", "do:"};

}

void Analyzer::declareExtensions()
{
    for (const PendingExtension& pending : pendingExtensions_) {
        unitModule_ = pending.module;
        unitProgram_ = unitModule_ != nullptr ? &unitModule_->program : &model_.program;
        exporting_ = pending.exporting;
        LookupScope scope(*this, Origin{pending.module, false, pending.space});
        const ExtendsDecl* decl = pending.decl;
        auto target = nodeCast<TypeName>(decl->target);
        ClassInfo* info = target != nullptr ? lookupName(target->name).classInfo : nullptr;
        if (info != nullptr && info->origin.module == unitModule_) {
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
            return "'" + type->name + "' is a protocol of module '" + type->classInfo->origin.module->name +
                   "'; a protocol's messages and defaults belong to its own module";
        }
        return "";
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
    std::string problem = extensionProblem(type);
    if (!problem.empty()) {
        error(decl->target, "sema.cannotExtend", problem);
        return;
    }
    for (const Node* protocol : decl->protocols) {
        if (isClass(type)) {
            error(protocol, "sema.cannotExtend",
                  "'" + type->name + "' is a class of module '" + type->classInfo->origin.module->name +
                      "'; only its own module can make it implement a protocol (the class's witness tables are built there)");
        }
        else {
            error(protocol, "sema.cannotExtend", "only classes implement protocols; a '" + typeName(type) + "' is a value, not an object");
        }
    }
    ExtensionInfo* extension = const_cast<ExtensionInfo*>(model_.extensionOf(type));
    if (extension == nullptr) {
        auto created = std::make_unique<ExtensionInfo>();
        created->type = type;
        extension = created.get();
        model_.extensions.push_back(std::move(created));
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
        if (!isClass(type)) {
            unsupported(decl, "a setter on a value type (its 'self' is a copy)", "@[mutating], phase 23");
            return;
        }
        if (!checkSetterDecl(decl, isStatic)) {
            return;
        }
    }
    auto& table = isStatic ? extension->classMethods : extension->methods;
    auto existing = table.find(decl->selector);
    if (existing != table.end()) {
        const ModuleInfo* module = existing->second->origin.module;
        error(decl->selectorRange, "sema.redeclared",
              "'" + typeName(type) + "' already has '" + decl->selector + "' from an extension" + (module != nullptr ? " in module '" + module->name + "'" : ""));
        return;
    }
    if (builtinUnderstands(type, decl->selector, isStatic)) {
        error(decl->selectorRange, "sema.extensionClash",
              "'" + typeName(type) + "' already understands '" + decl->selector + "'" + (isStatic ? " on its class side" : "") +
                  "; an extension adds new messages and can't replace one");
        return;
    }
    if (decl->body == nullptr && !importing()) {
        error(decl->selectorRange, "sema.missingBody", "'" + decl->selector + "' needs a body");
    }

    auto message = std::make_unique<MessageInfo>();
    message->selector = decl->selector;
    message->decl = decl;
    message->extension = extension;
    message->isInstance = !isStatic;
    message->overflow =
        overflowFrom(decl, unitOverflow_, {"overflow", "static", "keeps", "unsafe", "async", "fails", "abiFails", "contracts", "noalloc", "allocates"});
    std::string typePart = type->name;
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
    message->symbolName = "bob." + unitProgram_->name + ".ext." + typePart + (isStatic ? ".class." : ".") + selectorSymbol(decl->selector);
    message->origin = currentOrigin();
    if (message->isInstance) {
        auto self = std::make_unique<LocalInfo>();
        self->name = "self";
        self->type = type;
        self->isParameter = true;
        self->readOnly = true;
        message->self = self.get();
        message->locals.push_back(self.get());
        model_.locals.push_back(std::move(self));
    }
    declareParams(message.get(), decl);
    applyAsync(message.get(), decl);
    applyNoalloc(message.get(), decl, unitNoalloc_ && !importing());
    if (importing()) {
        applyInterfaceAttributes(message.get(), decl);
    }
    applyFailsAttribute(message.get(), decl);
    MessageInfo* raw = message.get();
    table[raw->selector] = raw;
    extension->messageList.push_back(raw);
    model_.messages.push_back(std::move(message));
}

// What the compiler already gives the type, so an extension can't silently shadow it.
bool Analyzer::builtinUnderstands(const Type* type, const std::string& selector, bool classSide) const
{
    if (selector == "meta") {
        return true;
    }
    if (isClass(type)) {
        const ClassInfo* info = type->classInfo;
        if (classSide) {
            if (info->classMethods.count(selector) != 0 || selector == "new" || selector == "class") {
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
        if (info->lookup(selector) != nullptr || selector == "class" || selector == "isOnStack" || selector == "copy") {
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
        if (isEnum(type)) {
            return type->enumInfo->member(selector) != nullptr || ordinalClassSelectors.count(selector) != 0;
        }
        if (isSubrange(type)) {
            return ordinalClassSelectors.count(selector) != 0;
        }
        if (isString(type)) {
            return selector == "fromUtf8:" || selector == "fromUtf8Lossy:";
        }
        return selector == "fromValue:" && (type->kind == TypeKind::character || type->distinctOf != nullptr || isOpaque(type));
    }
    if (isOpaque(type) && selector == "value") {
        return true;
    }
    if (selector == "printString" || selector == "address") {
        return true;
    }
    if (type->distinctOf != nullptr && (selector == "value" || selector == "asNanoseconds")) {
        return true;
    }
    switch (type->kind) {
    case TypeKind::record:
        return type->record->field(selector) != nullptr;
    case TypeKind::enumType:
    case TypeKind::subrange:
        return ordinalSelectors.count(selector) != 0 || (isSubrange(type) && isInteger(type->inner) && numberSelectors.count(selector) != 0);
    case TypeKind::payloadEnum: {
        const EnumMemberInfo* member = type->enumInfo->member(selector);
        return selector == "name" || selector == "is:" || (member != nullptr && member->payload != nullptr);
    }
    case TypeKind::boolType:
        return boolSelectors.count(selector) != 0;
    case TypeKind::character:
        return selector == "value" || selector == "asString";
    case TypeKind::string:
        return stringSelectors.count(selector) != 0;
    case TypeKind::integer:
    case TypeKind::real: {
        if (numberSelectors.count(selector) != 0) {
            return true;
        }
        // `n asInt64`, `n asUInt8`, `x asReal32`: the numeric conversions.
        if (selector.size() > 2 && selector.rfind("as", 0) == 0 && std::isupper(static_cast<unsigned char>(selector[2]))) {
            std::string targetName = selector.substr(2);
            if (targetName.rfind("UInt", 0) == 0) {
                targetName = "uint" + targetName.substr(4);
            }
            else {
                targetName[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(targetName[0])));
            }
            return isNumeric(types_.builtin(targetName));
        }
        return false;
    }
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

const Type* Analyzer::checkExtensionSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments,
                                         SourceRange selectorRange)
{
    (void)selectorRange;
    if (model_.extensions.empty()) {
        return nullptr;
    }
    const Type* type = canonical(receiver);
    auto find = [&](const std::string& wanted) -> MessageInfo* {
        if (type->kind == TypeKind::meta && type->instance != nullptr) {
            if (const ExtensionInfo* extension = model_.extensionOf(canonical(type->instance))) {
                auto it = extension->classMethods.find(wanted);
                return it != extension->classMethods.end() ? it->second : nullptr;
            }
            return nullptr;
        }
        // A subclass inherits its superclass's extension messages, and a handle its base's.
        const ClassInfo* info = isClass(type) ? type->classInfo : nullptr;
        for (const Type* candidate = type; candidate != nullptr;) {
            if (const ExtensionInfo* extension = model_.extensionOf(candidate)) {
                auto it = extension->methods.find(wanted);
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
    };
    MessageInfo* target = find(selector);
    if (target == nullptr) {
        return checkCombinedIfFailed(
            send, selector, arguments, [&](const std::string& prefix) { return find(prefix) != nullptr; },
            [&](const std::string& prefix, const std::vector<Node*>& head) {
                return checkExtensionSend(send, receiver, prefix, head, selectorRange);
            });
    }
    ensureChecked(target);
    noteCall(send, target);
    for (size_t i = 0; i < arguments.size(); ++i) {
        checkArgument(arguments[i], target->params[i]->type);
    }
    const Type* result = sentType(send, target);
    if (target->isInstance) {
        addSend(send, SendKind::extensionCall, selector, target->self->type, result);
    }
    else {
        addSend(send, SendKind::classStaticCall, selector, nullptr, result);
    }
    model_.sends[send->id].target = target;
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
