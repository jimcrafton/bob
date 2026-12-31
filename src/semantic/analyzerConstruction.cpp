// Creating objects (design §4.3a): `x: C;`, constructor messages built from
// public fields, the automatic per-class `init`, and the generated `copy`.

#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

// `msg init { ... }`: no parameters, no result, instance side. It isn't a
// message anyone can send; construction runs each class's own `init`,
// superclass first.
MessageInfo* Analyzer::declareInit(ClassInfo* info, const MessageDecl* decl, bool isStatic)
{
    if (info->isProtocol) {
        error(decl->selectorRange, "sema.invalidInit", "protocols are never constructed, so they can't declare 'init'");
        return nullptr;
    }
    if (isStatic || !decl->params.empty() || decl->returnType != nullptr) {
        error(decl->selectorRange, "sema.invalidInit",
              "'init' takes no arguments and returns nothing; it runs automatically after the fields are set. "
              "Pass values as fields ('" + info->name + " field: value'), or write a @[static] factory message");
        return nullptr;
    }
    if (info->initMessage != nullptr) {
        error(decl->selectorRange, "sema.redeclared", "'" + info->name + "' already declares 'init'");
        return nullptr;
    }
    if (decl->body == nullptr && !importing()) {
        error(decl->selectorRange, "sema.missingBody", "'init' needs a body");
    }
    auto message = std::make_unique<MessageInfo>();
    message->selector = "init";
    message->decl = decl;
    message->owner = info;
    message->isInstance = true;
    message->isInit = true;
    message->executor = info->executor;
    message->overflow = overflowFrom(decl, settings().overflow, {"overflow", "open", "override", "keeps", "holds", "noalloc", "allocates"});
    message->symbolName = "bob." + info->unitName + "." + info->name + ".init";
    message->origin = info->origin;
    applyNoalloc(message.get(), decl, info->noalloc);
    auto self = std::make_unique<LocalInfo>();
    self->name = "self";
    self->type = info->type;
    self->isParameter = true;
    self->readOnly = true;
    message->self = self.get();
    message->locals.push_back(self.get());
    model_.locals.push_back(std::move(self));
    message->returnType = types_.voidType();
    info->initMessage = message.get();
    if (importing()) {
        applyInterfaceAttributes(message.get(), decl);
    }
    MessageInfo* raw = message.get();
    model_.messages.push_back(std::move(message));
    return raw;
}

// `msg destroy { ... }` (proposals-classes §1.5): no parameters, no result, instance side.
// The generated destroy function runs it (subclass first) when the last strong
// reference goes, before the fields are released; nobody can send it.
MessageInfo* Analyzer::declareDestroy(ClassInfo* info, const MessageDecl* decl, bool isStatic)
{
    if (info->isProtocol) {
        error(decl->selectorRange, "sema.invalidDestroy", "a protocol can't declare 'destroy'; declare it in the class that holds what it releases");
        return nullptr;
    }
    if (isStatic || hasAttribute(decl, "async") || !decl->params.empty() || decl->returnType != nullptr) {
        error(decl->selectorRange, "sema.invalidDestroy",
              "'destroy' takes no arguments, returns nothing and isn't @[static] or @[async]; it runs by itself when the last "
              "owner of the object lets go");
        return nullptr;
    }
    if (info->destroyMessage != nullptr) {
        error(decl->selectorRange, "sema.redeclared", "'" + info->name + "' already declares 'destroy'");
        return nullptr;
    }
    if (decl->body == nullptr && !importing()) {
        error(decl->selectorRange, "sema.missingBody", "'destroy' needs a body");
    }
    auto message = std::make_unique<MessageInfo>();
    message->selector = "destroy";
    message->decl = decl;
    message->owner = info;
    message->isInstance = true;
    message->isDestroy = true;
    message->executor = info->executor;
    message->overflow = overflowFrom(decl, settings().overflow, {"overflow", "open", "override", "noalloc", "allocates"});
    message->symbolName = "bob." + info->unitName + "." + info->name + ".destroyBody";
    message->origin = info->origin;
    applyNoalloc(message.get(), decl, info->noalloc);
    auto self = std::make_unique<LocalInfo>();
    self->name = "self";
    self->type = info->type;
    self->isParameter = true;
    self->readOnly = true;
    message->self = self.get();
    message->locals.push_back(self.get());
    model_.locals.push_back(std::move(self));
    message->returnType = types_.voidType();
    info->destroyMessage = message.get();
    if (importing()) {
        applyInterfaceAttributes(message.get(), decl);
    }
    MessageInfo* raw = message.get();
    model_.messages.push_back(std::move(message));
    return raw;
}

// Every concrete class gets `copy` (unless it declares one): an instance
// message with its own vtable slot, so `a copy` copies the dynamic class.
void Analyzer::addCopyMessage(ClassInfo* info)
{
    if (info->methods.count("copy") != 0) {
        return;
    }
    auto message = std::make_unique<MessageInfo>();
    message->selector = "copy";
    message->owner = info;
    message->isInstance = true;
    message->isCopy = true;
    message->returnType = info->type;
    message->overflow = settings().overflow;
    message->symbolName = "bob." + info->unitName + "." + info->name + ".copy";
    message->origin = info->origin;
    message->imported = info->origin.module != nullptr;
    auto self = std::make_unique<LocalInfo>();
    self->name = "self";
    self->type = info->type;
    self->isParameter = true;
    self->readOnly = true;
    message->self = self.get();
    message->locals.push_back(self.get());
    model_.locals.push_back(std::move(self));
    MessageInfo* raw = message.get();
    info->methods["copy"] = raw;
    info->methodList.push_back(raw);
    checkState_[raw] = 2;
    model_.messages.push_back(std::move(message));
}

bool Analyzer::isOverriddenBelow(const ClassInfo* info, const MessageInfo* target) const
{
    if ((target->isInstance ? info->hidden.messages : info->hidden.classMessages).count(target->selector) != 0) {
        return true;
    }
    if (info->isReplacedElsewhere(target)) {
        return true;
    }
    // An abstract message has no function to call directly.
    if (target->isRequired && !target->owner->isProtocol) {
        return true;
    }
    std::vector<const ClassInfo*> pending(info->subclasses.begin(), info->subclasses.end());
    while (!pending.empty()) {
        const ClassInfo* subclass = pending.back();
        pending.pop_back();
        pending.insert(pending.end(), subclass->subclasses.begin(), subclass->subclasses.end());
        auto own = subclass->sideOf(target).find(target->selector);
        if (own != subclass->sideOf(target).end() && own->second != target) {
            return true;
        }
    }
    return false;
}

void Analyzer::applyOpen(ClassInfo* info, const Attribute* attribute)
{
    if (attribute->value != nullptr) {
        error(attribute, "sema.invalidAttribute", "'@[open]' takes no value");
        return;
    }
    if (hasAttribute(info->decl, "protocol")) {
        error(attribute, "sema.invalidOpen", "'" + info->name + "' is a protocol, which any module can implement; leave '@[open]' out");
        return;
    }
    if (info->origin.copy != nullptr) {
        error(attribute, "sema.invalidOpen", "a class in a 'generic' block can't be '@[open]': modules can't inherit one another's generic classes yet; leave it out");
        return;
    }
    if (!importing() && !info->origin.exported) {
        error(attribute, "sema.invalidOpen",
              "'@[open]' lets other modules inherit '" + info->name + "', which they can't see; it's for classes in a module's 'interface' section");
        return;
    }
    info->isOpen = true;
}

void Analyzer::applyOpen(MessageInfo* message, const MessageDecl* decl)
{
    auto found = std::find_if(decl->attributes.begin(), decl->attributes.end(), [](const Attribute* each) { return each->name == "open"; });
    if (found == decl->attributes.end() || (message->isInstance && message->selector == "copy")) {
        return;
    }
    const std::string name = "'" + message->selector + "'";
    if ((*found)->value != nullptr) {
        error(*found, "sema.invalidAttribute", "'@[open]' takes no value");
        return;
    }
    const ClassInfo* info = message->owner;
    if (info->isProtocol) {
        error(*found, "sema.invalidOpen", name + " is a protocol's message, which any module can implement; leave '@[open]' out");
        return;
    }
    if (!info->isOpen) {
        // A misplaced @[open] on the class has its own error.
        if (!hasAttribute(info->decl, "open")) {
            error(*found, "sema.invalidOpen", name + " can be overridden in other modules only if they can inherit '" + info->name + "'; mark the class '@[open]' too");
        }
        return;
    }
    const char* const what = message->externC           ? "a C function"
                             : message->isInterrupt     ? "an interrupt handler"
                             : message->compileTimeOnly ? "a @[compiletime] message"
                             : message->isDeferred      ? "a @[deferred] message"
                                                        : nullptr;
    if (what != nullptr) {
        error(*found, "sema.invalidOpen", name + " can't be @[open]: " + what + " can't be overridden in another module");
        return;
    }
    message->isOpen = true;
}

void Analyzer::settleOpen(ClassInfo* info)
{
    if (!info->isOpen) {
        return;
    }
    for (ClassInfo* above = info; above != nullptr; above = above->superclass) {
        if (above->openBelow == nullptr) {
            above->openBelow = info;
        }
    }
    std::vector<MessageInfo*> messages = info->methodList;
    messages.insert(messages.end(), info->classMethodList.begin(), info->classMethodList.end());
    for (MessageInfo* message : messages) {
        for (const ClassInfo* above = info->superclass; above != nullptr && message->owner == info && !message->isGenerated(); above = above->superclass) {
            const auto& own = above->sideOf(message);
            auto replaced = own.find(message->selector);
            message->isOpen = message->isOpen || (message->self != nullptr && replaced != own.end() && replaced->second->isOpen);
        }
    }
    for (const MessageInfo* message : info->abstractMessages()) {
        const_cast<MessageInfo*>(message)->isOpen = true;
        messages.push_back(const_cast<MessageInfo*>(message));
    }
    // An override nobody here sees can fail only with what's declared, so nothing is inferred.
    for (MessageInfo* message : messages) {
        message->failureFixed = message->failureFixed || message->isOpen;
        for (const ClassInfo* above = message->owner; above != nullptr && message->isOpen; above = above->superclass) {
            if (auto own = above->sideOf(message).find(message->selector); own != above->sideOf(message).end()) {
                own->second->contractElsewhere = true;
            }
        }
    }
}

bool Analyzer::refusesOverride(const ClassInfo* info, const MessageInfo* message)
{
    if (info->origin.module != nullptr || info->superclass == nullptr || message->owner != info || message->decl == nullptr ||
        (message->isInstance && message->selector == "copy")) {
        return false;
    }
    const std::string name = "'" + message->selector + "'";
    const ClassInfo* above = info->superclass;
    while (above != nullptr && above->sideOf(message).count(message->selector) == 0) {
        above = above->superclass;
    }
    const MessageInfo* inherited = above != nullptr ? above->sideOf(message).at(message->selector) : nullptr;
    const FieldInfo* field = inherited == nullptr && message->isInstance ? accessorFieldOf(info->superclass, message->selector)
                             : inherited != nullptr                     ? inherited->accessorField
                                                                         : nullptr;
    const ClassInfo* declaring = field != nullptr ? field->owner : above;
    if (declaring == nullptr || declaring->origin.module == nullptr) {
        return false;
    }
    const std::string where = "'" + declaring->name + "' of module '" + declaring->origin.module->name + "'";
    if (field != nullptr) {
        error(message->decl->selectorRange, "sema.closedMessage",
              name + " would replace the accessor of the public field '" + field->name + "' of " + where + ", which only that module can do; give it another name");
        return true;
    }
    if (inherited->self == nullptr) {
        return false;
    }
    if (!inherited->isOpen) {
        error(message->decl->selectorRange, "sema.closedMessage",
              name + " is " + (inherited->isPrivate ? "a private message" : "a message") + " of " + where + " that isn't '@[open]', so only that module can override it; give this one another name");
        return true;
    }
    if (!message->isInstance && !sameSignature(message, inherited)) {
        error(message->decl->selectorRange, "sema.overrideMismatch",
              name + " overrides the one " + where + " has, which can be sent to a '" + typeName(declaring->classValue) + "', so it must have the same parameter and return types");
        return true;
    }
    return false;
}

// Before protocol defaults are adopted, so only messages written in the subclasses count.
void Analyzer::addOverriddenAccessors(ClassInfo* info)
{
    if (info->isProtocol || !info->hasSubclasses()) {
        return;
    }
    for (const FieldInfo& field : info->fields) {
        if (field.owner != info) {
            continue;
        }
        for (const std::string& selector : {field.name, field.name + ":="}) {
            if (info->lookup(selector) != nullptr || accessorFieldOf(info, selector) != &field) {
                continue;
            }
            std::vector<const ClassInfo*> pending(info->subclasses.begin(), info->subclasses.end());
            bool isReplaced = info->hidden.messages.count(selector) != 0;
            while (!pending.empty() && !isReplaced) {
                const ClassInfo* subclass = pending.back();
                pending.pop_back();
                pending.insert(pending.end(), subclass->subclasses.begin(), subclass->subclasses.end());
                // One in another module can't replace it, and mustn't change this class's vtable.
                isReplaced = subclass->origin.module == info->origin.module && subclass->methods.count(selector) != 0;
            }
            if (isReplaced) {
                addFieldAccessor(info, selector, &field);
            }
        }
    }
}

// A public field defines an abstract message above it, as it does a protocol's required one.
void Analyzer::answerWithAccessors(ClassInfo* info)
{
    if (info->superclass == nullptr) {
        return;
    }
    for (const FieldInfo& field : info->fields) {
        if (field.owner != info) {
            continue;
        }
        for (const std::string& selector : {field.name, field.name + ":="}) {
            const MessageInfo* inherited = info->superclass->lookup(selector);
            auto own = info->methods.find(selector);
            const bool isWritten = own != info->methods.end() && own->second->accessorField == nullptr;
            if (inherited == nullptr || !inherited->isRequired || inherited->owner->isProtocol || isWritten || accessorFieldOf(info, selector) != &field) {
                continue;
            }
            if (inherited->isPrivate || inherited->isAsync || accessorFieldFor(info, inherited) == nullptr) {
                error(field.decl != nullptr ? field.decl->nameRange : info->decl->nameRange, "sema.overrideMismatch",
                      "the accessor of the public field '" + field.name + "' can't be the '" + selector + "' that '" + inherited->owner->name +
                          "' declares, which " + (inherited->isPrivate ? "is private" : inherited->isAsync ? "is @[async]" : "has another type, a contract or can fail") +
                          "; define '" + selector + "' in '" + info->name + "' or give the field another name");
            }
            else if (own == info->methods.end()) {
                addFieldAccessor(info, selector, &field);
            }
        }
    }
}

// The public field whose accessor `selector` is. A readable one has only the getter.
const FieldInfo* Analyzer::accessorFieldOf(const ClassInfo* info, const std::string& selector) const
{
    const FieldInfo* field = info->field(isSetterSelector(selector) ? setterField(selector) : selector);
    const bool isUsable = field != nullptr && field->isPublic && !(field->onlyReadable && isSetterSelector(selector)) && !field->isMutex && !field->isSpinLock && !field->isHidden;
    return isUsable ? field : nullptr;
}

// A public field satisfies a protocol's required getter `x -> T` or setter `x := v:T`
// when its type is T, and the requirement has no contract and can't fail. It comes before a default too.
const FieldInfo* Analyzer::accessorFieldFor(const ClassInfo* info, const MessageInfo* required) const
{
    bool setter = isSetterSelector(required->selector);
    const ast::MessageDecl* decl = required->decl;
    const bool hasContract = required->contractOnly || (decl != nullptr && (ast::contractSectionOf(decl, false) != nullptr ||
                                                                            ast::contractSectionOf(decl, true) != nullptr || hasAttribute(decl, "contract")));
    if (hasContract || required->failureType != nullptr || (setter ? required->params.size() != 1 : !required->params.empty())) {
        return nullptr;
    }
    const FieldInfo* field = accessorFieldOf(info, required->selector);
    if (field == nullptr) {
        return nullptr;
    }
    const Type* wanted = setter ? required->params[0]->type : required->returnType;
    return sameType(canonical(wanted), canonical(field->type)) ? field : nullptr;
}

void Analyzer::addFieldAccessor(ClassInfo* info, const std::string& selector, const FieldInfo* field)
{
    auto message = std::make_unique<MessageInfo>();
    message->selector = selector;
    message->owner = info;
    message->isInstance = true;
    message->accessorField = field;
    message->overflow = settings().overflow;
    message->symbolName = "bob." + info->unitName + "." + info->name + "." + selectorSymbol(selector);
    message->origin = info->origin;
    message->imported = info->origin.module != nullptr;
    auto self = std::make_unique<LocalInfo>();
    self->name = "self";
    self->type = info->type;
    self->isParameter = true;
    self->readOnly = true;
    message->self = self.get();
    message->locals.push_back(self.get());
    model_.locals.push_back(std::move(self));
    if (isSetterSelector(selector)) {
        auto value = std::make_unique<LocalInfo>();
        value->name = "value";
        value->type = field->type;
        value->isParameter = true;
        value->readOnly = true;
        value->index = 1;
        message->params.push_back(value.get());
        message->locals.push_back(value.get());
        model_.locals.push_back(std::move(value));
        message->returnType = types_.voidType();
    }
    else {
        message->returnType = field->type;
    }
    MessageInfo* raw = message.get();
    info->methods[raw->selector] = raw;
    info->methodList.push_back(raw);
    checkState_[raw] = 2;
    model_.messages.push_back(std::move(message));
}

// A class can be default-constructed when every field has an initializer, a
// plain default (numbers, optionals, strings, containers ...), or is a class
// that can itself be default-constructed. A field that can't be defaulted is
// required: public ones must be passed to the constructor message, private
// ones are an error (nothing outside could ever set them).
bool Analyzer::resolveDefaultable(ClassInfo* info)
{
    if (info->defaultState == 2) {
        return info->defaultable;
    }
    if (info->defaultState == 1) {
        return false; // a cycle of non-optional fields: it can't bottom out
    }
    DepthScope depth(*this, info->decl != nullptr ? info->decl->nameRange : SourceRange{});
    if (!depth) {
        return false;
    }
    info->defaultState = 1;
    LookupScope scope(*this, info->origin);
    bool defaultable = !info->isProtocol;
    if (info->superclass != nullptr) {
        defaultable = resolveDefaultable(info->superclass) && defaultable;
    }
    for (FieldInfo& field : info->fields) {
        if (field.owner != info) {
            // Inherited fields are copies made before this analysis: take the superclass's result.
            const FieldInfo& inherited = info->superclass->fields[field.index];
            field.required = inherited.required;
            field.constructsDefault = inherited.constructsDefault;
            continue;
        }
        bool classObject = canonical(field.type)->kind == TypeKind::classObject;
        bool pointer = isNonNullWord(field.type);
        if (field.initializer == nullptr && needsFirstValue(field.type)) {
            field.required = true;
            defaultable = false;
            if (!field.isPublic) {
                error(field.decl->nameRange, "sema.missingInitializer",
                      "private field '" + field.name + "' needs an initializer, since only public fields can be passed when constructing: " +
                          noDefaultReason(field.type));
            }
            continue;
        }
        const Type* const blank = field.initializer != nullptr ? nullptr : isBlankClass(field.type) ? field.type : blankWithoutDefault(field.type);
        if (blank != nullptr) {
            field.required = true;
            defaultable = false;
            if (!field.isPublic) {
                error(field.decl->nameRange, "sema.missingInitializer",
                      "private field '" + field.name + "' needs an initializer, since only public fields can be passed when constructing: " +
                          blankHasNoDefault(blank));
            }
            continue;
        }
        if (field.initializer == nullptr && (isBlock(canonical(field.type)) || classObject || pointer)) {
            // There's no default block, Class or pointer: it must be passed, or the field made optional.
            field.required = true;
            defaultable = false;
            if (!field.isPublic) {
                error(field.decl->nameRange, "sema.uninitializedReference",
                      "private field '" + field.name + "' needs an initializer: a " + (classObject ? "Class" : pointer ? nonNullWordName(field.type) : "block") +
                          " has no default, and only public fields can be passed when constructing; make it optional ('" + groupedTypeName(field.type) +
                          "?') or give it ':= …'");
            }
            continue;
        }
        if (field.initializer != nullptr || !isClass(field.type)) {
            continue;
        }
        ClassInfo* fieldClass = field.type->classInfo;
        if (field.ownership == Ownership::unowned) {
            // A default-constructed object would have no owner and be destroyed at once.
            field.required = true;
            defaultable = false;
            if (!field.isPublic) {
                error(field.decl->nameRange, "sema.uninitializedReference",
                      "private field '" + field.name + "' is @[unowned] and needs a value; only public fields can be passed when constructing");
            }
            continue;
        }
        const bool isAbstract = fieldClass->isAbstract();
        if (resolveDefaultable(fieldClass) && !isAbstract) {
            field.constructsDefault = true;
            continue;
        }
        field.required = true;
        defaultable = false;
        if (!field.isPublic) {
            std::string why = fieldClass->isProtocol ? "'" + fieldClass->name + "' is a protocol"
                              : isAbstract          ? abstractText(fieldClass)
                              : fieldClass == info  ? "'" + info->name + "' would contain itself"
                                                    : "'" + fieldClass->name + "' can't be built with default fields";
            error(field.decl->nameRange, "sema.uninitializedReference",
                  "private field '" + field.name + "' needs an initializer: " + why +
                      ", and only public fields can be passed when constructing; make it optional ('" + fieldClass->name + "?') or give it ':= …'");
        }
    }
    info->defaultState = 2;
    info->defaultable = defaultable;
    return defaultable;
}

// `Point x: 4 y: 7`: any of the class's public fields, in declaration order.
// Returns null when the selector isn't a constructor, so the caller reports
// an unknown message.
const Type* Analyzer::checkConstructor(const Node* send, ClassInfo* info, const std::string& selector, const std::vector<Node*>& arguments,
                                       SourceRange selectorRange, bool toSelf, bool varies)
{
    if (selector == "new") {
        error(selectorRange, "sema.unknownMessage",
              "there's no 'new'; declare 'x: " + info->name + ";' to construct one with default fields, or pass public fields: '" + info->name +
                  " field: value …'");
        return types_.error();
    }
    std::vector<std::string> parts = selectorParts(selector);
    if (parts.empty() || parts.size() != arguments.size() || parts.back().back() != ':') {
        return nullptr;
    }
    std::vector<const FieldInfo*> fields;
    for (const std::string& part : parts) {
        const FieldInfo* field = info->field(part.substr(0, part.size() - 1));
        if (field == nullptr || !field->isPublic) {
            return nullptr;
        }
        fields.push_back(field);
    }
    if (info->isProtocol) {
        error(selectorRange, "sema.newProtocol", "'" + info->name + "' is a protocol and can't be constructed");
        return types_.error();
    }
    if (info->isAbstract() && !toSelf && !isClassValue(model_.typeOf(sendReceiver(send)))) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.abstractClass", abstractText(info) + ", so it can't be constructed; construct one of its subclasses");
        return types_.error();
    }
    for (size_t i = 1; i < fields.size(); ++i) {
        if (fields[i]->index <= fields[i - 1]->index) {
            for (const Node* argument : arguments) {
                check(argument, nullptr);
            }
            error(selectorRange, "sema.constructorOrder",
                  "pass fields in declaration order: '" + fields[i]->name + ":' is declared before '" + fields[i - 1]->name + ":'");
            return types_.error();
        }
    }
    const std::vector<const ClassInfo*> classes = varies ? info->withSubclasses() : std::vector<const ClassInfo*>{info};
    if (std::any_of(classes.begin(), classes.end(), [](const ClassInfo* each) { return each->fields.size() > kMaxConstructorFields; })) {
        unsupported(send, "constructing a class with more than 64 fields", "a later phase");
        return types_.error();
    }
    auto keyword = nodeCast<KeywordSend>(send);
    for (size_t i = 0; i < arguments.size(); ++i) {
        checkArgument(arguments[i], fields[i]->type);
        refuseWindowsOnly(keyword != nullptr && i < keyword->partRanges.size() ? keyword->partRanges[i] : selectorRange, fields[i]);
    }
    std::string missing;
    for (const FieldInfo& field : info->fields) {
        if (field.required && std::find(fields.begin(), fields.end(), &field) == fields.end()) {
            missing += (missing.empty() ? "" : ", ") + field.name + ":";
        }
    }
    if (!missing.empty()) {
        error(selectorRange, "sema.missingConstructorArgument",
              "constructing a '" + info->name + "' needs " + missing + " (no default can be built for it)");
        return types_.error();
    }
    for (const ClassInfo* each : classes) {
        noteConstruct(each);
    }
    if (toSelf) {
        context_.message->selfBuilds.push_back(fields);
    }
    addSend(send, SendKind::constructObject, selector, nullptr, info->type);
    model_.sends[send->id].classInfo = info;
    model_.sends[send->id].fields = fields;
    model_.sends[send->id].ofReceivingClass = varies;
    return info->type;
}

std::string Analyzer::abstractText(const ClassInfo* info) const
{
    const std::vector<const MessageInfo*> messages = info->abstractMessages();
    std::string names;
    for (size_t i = 0; i < messages.size() && i < 4; ++i) {
        const ClassInfo* owner = messages[i]->owner;
        names += (names.empty() ? "'" : ", '") + messages[i]->selector + "'" + (owner == info ? "" : " of '" + owner->name + "'");
    }
    names += messages.size() > 4 ? ", …" : "";
    return "'" + info->name + "' is abstract: " + names + (messages.size() == 1 ? " has" : " have") + " no body";
}

std::string Analyzer::missingConstructorFields(const ClassInfo* info, const std::vector<const FieldInfo*>& given) const
{
    std::string missing;
    for (const FieldInfo& field : info->fields) {
        const bool isGiven = std::any_of(given.begin(), given.end(), [&](const FieldInfo* each) { return each->index == field.index; });
        if (field.required && !isGiven) {
            missing += (missing.empty() ? "" : ", ") + field.name;
        }
    }
    return missing;
}

// The required fields of `info` that `target`, sent to it, would construct one without. With `needsClass`
// it only finds out whether `target` constructs one, or uses the class as a value.
std::string Analyzer::missingFields(const ClassInfo* info, const MessageInfo* target, bool* needsClass) const
{
    std::vector<const MessageInfo*> pending{target};
    std::unordered_set<const MessageInfo*> seen;
    std::vector<bool> isMissing(info->fields.size(), false);
    while (!pending.empty()) {
        const MessageInfo* message = pending.back();
        pending.pop_back();
        if (message == nullptr || !seen.insert(message).second) {
            continue;
        }
        if (needsClass != nullptr) {
            *needsClass = *needsClass || message->selfAsValue || !message->selfBuilds.empty();
        }
        for (const std::vector<const FieldInfo*>& given : message->selfBuilds) {
            for (const FieldInfo& field : info->fields) {
                const bool isGiven = std::any_of(given.begin(), given.end(), [&](const FieldInfo* each) { return each->index == field.index; });
                if (field.required && !isGiven) {
                    isMissing[field.index] = true;
                }
            }
        }
        for (const std::string& selector : message->selfSends) {
            pending.push_back(info->lookupClassSide(selector));
        }
        pending.insert(pending.end(), message->superSends.begin(), message->superSends.end());
        pending.insert(pending.end(), message->inheritedContracts.begin(), message->inheritedContracts.end());
    }
    std::string missing;
    for (const FieldInfo& field : info->fields) {
        if (isMissing[field.index]) {
            missing += (missing.empty() ? "" : ", ") + field.name;
        }
    }
    return missing;
}

void Analyzer::checkUnbuildable()
{
    for (const auto& info : model_.classes) {
        if (info->isProtocol || info->origin.module != nullptr) {
            continue;
        }
        for (const ClassInfo* level = info.get(); level != nullptr; level = level->superclass) {
            for (const MessageInfo* message : level->classMethodList) {
                if (message->self == nullptr || info->lookupClassSide(message->selector) != message) {
                    continue;
                }
                if (info->isAbstract()) {
                    bool needsClass = false;
                    missingFields(info.get(), message, &needsClass);
                    if (needsClass) {
                        info->unbuildable[message->selector] = "";
                    }
                }
                else if (std::string missing = missingFields(info.get(), message); !missing.empty()) {
                    info->unbuildable[message->selector] = missing;
                }
            }
        }
    }
    for (const auto& info : model_.classes) {
        checkBuildsForSuperclass(info.get());
    }
    for (const ClassSend& send : classSends_) {
        const std::string& selector = send.target->selector;
        if (send.toValue) {
            HiddenSubclasses::Refusal refusal;
            for (const ClassInfo* below : send.info->withSubclasses()) {
                if (below->isAbstract()) {
                    continue;
                }
                if (auto found = below->unbuildable.find(selector); refusal.className.empty() && found != below->unbuildable.end()) {
                    refusal = {below->name, found->second};
                }
            }
            if (auto hidden = send.info->hidden.refused.find(selector); refusal.className.empty() && hidden != send.info->hidden.refused.end()) {
                refusal = hidden->second;
            }
            if (!refusal.className.empty()) {
                reportUnbuildableValue(send.selectorRange, send.info, selector, refusal);
            }
            continue;
        }
        auto found = send.info->unbuildable.find(selector);
        if (found == send.info->unbuildable.end()) {
            continue;
        }
        const std::string& name = send.info->name;
        if (send.info->isAbstract()) {
            error(send.selectorRange, "sema.abstractClass",
                  abstractText(send.info) + ", and '" + selector + "' constructs one or uses the class as a value; send it to one of the subclasses");
            continue;
        }
        error(send.selectorRange, "sema.missingConstructorArgument",
              "'" + name + " " + selector + "' can't build a '" + name + "': '" + selector + "' comes from '" + send.target->owner->name +
                  "' and doesn't give '" + found->second + "', which has no default; give it one, make it optional, or define '" + selector + "' in '" +
                  name + "'");
    }
}

void Analyzer::checkBuildsForSuperclass(const ClassInfo* info)
{
    const ClassInfo* above = info->superclass;
    while (above != nullptr && above->origin.module == nullptr) {
        above = above->superclass;
    }
    if (above == nullptr || info->origin.module != nullptr || info->isAbstract()) {
        return;
    }
    for (const auto& [selector, missing] : info->unbuildable) {
        const MessageInfo* declared = above->lookupClassSide(selector);
        if (declared == nullptr || declared->self == nullptr || declared->isPrivate) {
            continue;
        }
        error(info->decl->nameRange, "sema.missingConstructorArgument",
              "'" + selector + "', which '" + info->name + "' has from '" + declared->owner->name + "' of module '" + declared->owner->origin.module->name +
                  "', can't build a '" + info->name + "': it doesn't give '" + missing + "', which has no default. That module can send it to a '" +
                  typeName(above->classValue) + "'; give '" + missing + "' a default or make it optional" +
                  (declared->isOpen ? ", or override '" + selector + "'" : ""));
        return;
    }
}

void Analyzer::checkDefaultObject(const VariableDecl* decl, const Type* type)
{
    ClassInfo* info = type->classInfo;
    if (info->isProtocol) {
        error(decl->nameRange, "sema.newProtocol",
              "'" + decl->name + "' is a '" + info->name + "', a protocol, which can't be constructed; give it a value or declare it '" +
                  info->name + "?'");
        return;
    }
    if (info->isAbstract()) {
        error(decl->nameRange, "sema.abstractClass",
              abstractText(info) + ", so '" + decl->name + "' can't be built; give it a value or declare it '" + info->name + "?'");
        return;
    }
    if (!resolveDefaultable(info)) {
        std::string missing;
        for (const FieldInfo& field : info->fields) {
            if (field.required) {
                missing += (missing.empty() ? "" : " ") + field.name + ": …";
            }
        }
        error(decl->nameRange, "sema.uninitializedReference",
              "'" + info->name + "' can't be built with default fields; pass them: '" + decl->name + " := " + info->name + " " + missing + ";'");
        return;
    }
    model_.defaultObjects[decl->id] = info;
    noteConstruct(info);
}

}

namespace bob::sema::detail {

void Analyzer::checkPlacementAttributes(const Node* statement)
{
    const Attribute* placement = nullptr;
    for (const Attribute* attribute : statement->attributes) {
        if (attribute->name != "stack" && attribute->name != "heap") {
            continue;
        }
        if (placement != nullptr) {
            error(attribute, "sema.invalidAttribute", "a declaration is either @[stack] or @[heap], not both");
            return;
        }
        placement = attribute;
    }
    if (placement == nullptr) {
        return;
    }
    const Node* value = nullptr;
    if (auto decl = nodeCast<VariableDecl>(statement)) {
        if (model_.defaultObjects.count(decl->id) != 0) {
            return;
        }
        value = decl->initializer;
    }
    else if (auto assignment = nodeCast<Assignment>(statement)) {
        value = assignment->value;
    }
    while (auto attributed = nodeCast<AttributedExpr>(value)) {
        value = attributed->expression;
    }
    const SendInfo* send = model_.sendOf(value);
    if (send != nullptr && send->kind == SendKind::constructObject) {
        if (send->ofReceivingClass && placement->name == "stack") {
            error(placement, "sema.invalidAttribute",
                  "'@[stack]' needs the object's class to be known here, and " +
                      std::string(isClassValue(model_.typeOf(sendReceiver(value))) ? "the class it's sent to" : "'self'") + " may be a subclass of '" +
                      send->classInfo->name + "'");
        }
        return;
    }
    const Type* type = value != nullptr ? model_.typeOf(value) : model_.typeOf(statement);
    if (auto decl = nodeCast<VariableDecl>(statement); decl != nullptr && type == nullptr) {
        const LocalInfo* local = model_.localOf(decl);
        type = local != nullptr ? local->type : nullptr;
    }
    bool isValue = type != nullptr && !isReference(canonical(type));
    error(placement, "sema.invalidAttribute",
          "'@[" + placement->name + "]' applies to a declaration that creates an object ('x: C;' or 'x := C field: …')" +
              std::string(isValue ? "; records and other values already live in the variable itself" : ""));
}

}
