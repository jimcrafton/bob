// Values changed where they are stored: @[mutating] messages, whose `self` is the
// caller's variable or field (docs/semantics.md "Messages that change a value").

#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

const Node* unwrapAttributes(const Node* node)
{
    while (auto attributed = nodeCast<AttributedExpr>(node)) {
        node = attributed->expression;
    }
    return node;
}

using Changed = std::vector<const LocalInfo*>;

void merge(Changed& into, Changed from)
{
    if (into.size() < from.size()) {
        std::swap(into, from);
    }
    into.insert(into.end(), from.begin(), from.end());
}

bool contains(const Changed& changed, const LocalInfo* local)
{
    return std::find(changed.begin(), changed.end(), local) != changed.end();
}

class HeldReads {
public:
    explicit HeldReads(SemanticModel& model) : model_(model) {}

    // Answers the variables the node changes.
    Changed visit(const Node* node)
    {
        std::vector<ChildRef> children = childrenOf(node);
        std::vector<Changed> changes;
        for (const ChildRef& child : children) {
            changes.push_back(child.node != nullptr ? visit(child.node) : Changed{});
        }
        // From the last part back, so `changed` is what the parts after this one change.
        Changed changed;
        if (const LocalInfo* local = changedDuring(node)) {
            changed.push_back(local);
        }
        for (size_t i = children.size(); i-- > 0;) {
            const Node* part = unwrapAttributes(children[i].node);
            if (part != nullptr && part->kind == NodeKind::identifier && !changed.empty()) {
                hold(part, changed);
            }
            merge(changed, std::move(changes[i]));
        }
        noteAssigned(node, changed);
        return changed;
    }

private:
    void hold(const Node* read, const Changed& changed)
    {
        const LocalInfo* local = model_.selfFieldRefs.count(read->id) == 0 ? model_.localOf(read) : nullptr;
        if (local != nullptr && needsCleanup(local->type) && model_.stackOnlyLocals.count(local) == 0 && contains(changed, local)) {
            model_.heldReads.insert(read->id);
        }
    }

    const LocalInfo* changedDuring(const Node* node) const
    {
        const SendInfo* send = model_.sendOf(node);
        if (send == nullptr || !changesReceiver(*send)) {
            return nullptr;
        }
        const Node* place = model_.changedPlace(sendReceiver(node));
        while (auto access = nodeCast<FieldAccess>(place)) {
            place = model_.changedPlace(access->receiver);
        }
        return place->kind == NodeKind::identifier && model_.selfFieldRefs.count(place->id) == 0 ? model_.localOf(place) : nullptr;
    }

    void noteAssigned(const Node* node, Changed& changed) const
    {
        const Node* target = nullptr;
        if (auto assignment = nodeCast<Assignment>(node)) {
            target = assignment->target;
        }
        else if (node->kind == NodeKind::patternElement) {
            target = node;
        }
        const LocalInfo* local = target != nullptr ? model_.localOf(target) : nullptr;
        if (local != nullptr) {
            changed.push_back(local);
        }
    }

    SemanticModel& model_;
};

}

void Analyzer::findHeldReads()
{
    HeldReads reads(model_);
    reads.visit(unit_);
    for (const auto& copy : model_.genericCopies) {
        reads.visit(copy->tree);
    }
}

const LocalInfo* Analyzer::valueSelf(const Node* node) const
{
    const LocalInfo* self = nullptr;
    if (node->kind == NodeKind::selfExpr) {
        self = model_.localOf(node);
    }
    else if (auto field = model_.selfFieldRefs.find(node->id); field != model_.selfFieldRefs.end() && field->second->owner == nullptr) {
        self = context_.message != nullptr ? context_.message->self : nullptr;
    }
    return self != nullptr && !isClass(self->type) && self->type->kind != TypeKind::classObject ? self : nullptr;
}

void Analyzer::refuseMutating(const MessageDecl* decl)
{
    if (hasAttribute(decl, "mutating")) {
        error(decl->selectorRange, "sema.invalidMutating",
              "'" + decl->selector + "' can't be @[mutating]: that's for messages an extension adds to a value (a record, number or enum); "
              "any message of an object can change the object");
    }
}

bool Analyzer::checkMutatingDecl(const MessageDecl* decl, const Type* type, bool isStatic)
{
    if (isClass(type)) {
        refuseMutating(decl);
        return false;
    }
    const char* problem = nullptr;
    if (isStatic) {
        problem = "a class-side message isn't sent to a value, so there's nothing for it to change";
    }
    else if (hasAttribute(decl, "async")) {
        problem = "an @[async] message runs later, on another thread, when the variable it was sent to may be gone";
    }
    else if (hasAttribute(decl, "deferred")) {
        problem = "a @[deferred] message runs later, when the variable it was sent to may be gone";
    }
    if (problem != nullptr) {
        error(decl->selectorRange, "sema.invalidMutating", "'" + decl->selector + "' can't be @[mutating]: " + problem);
        return false;
    }
    return true;
}

void Analyzer::checkSelfAssignment(const Assignment* assignment)
{
    const Type* type = check(assignment->target, nullptr);
    const LocalInfo* self = valueSelf(assignment->target);
    if (self == nullptr || self->readOnly) {
        if (type != types_.error()) {
            error(assignment->target, "sema.assignToReadOnly",
                  self != nullptr ? "'self' is a copy here, so assigning it would change nothing; make the message @[mutating] to change the receiver"
                                  : "'self' can't be assigned: it isn't a variable but what the message was sent to");
        }
        check(assignment->value, nullptr);
        return;
    }
    for (const Attribute* attribute : assignment->attributes) {
        if (isOwnershipAttribute(attribute)) {
            error(attribute, "sema.invalidOwnership", "@[" + attribute->name + "] goes on a declaration, not on an assignment");
        }
    }
    const Type* valueType = check(assignment->value, self->type);
    requireAssignable(assignment->value, valueType, self->type, "assign");
}

std::string Analyzer::placeProblem(const Node* node) const
{
    node = unwrapAttributes(node);
    if (namesThreadLocal(node)) {
        return "";
    }
    if (const LocalInfo* self = valueSelf(node)) {
        return self->readOnly ? "'self' is a copy here; make this message @[mutating] too" : "";
    }
    if (auto identifier = nodeCast<Identifier>(node)) {
        if (auto field = model_.selfFieldRefs.find(identifier->id); field != model_.selfFieldRefs.end()) {
            return field->second->isAtomic ? "'" + identifier->name + "' is @[atomic], and this would read it and write it in two steps" : "";
        }
        if (model_.constantRefs.count(identifier->id) != 0) {
            return "'" + identifier->name + "' is a constant";
        }
        const LocalInfo* local = model_.localOf(identifier);
        if (local == nullptr) {
            return "'" + identifier->name + "' isn't a variable";
        }
        if (local->readOnly) {
            const char* what = local->decl != nullptr && local->decl->kind == NodeKind::blockParam ? "a block parameter"
                               : local->decl != nullptr && local->decl->kind == NodeKind::forStmt  ? "a loop variable"
                               : local->isParameter                                               ? "a parameter"
                                                                                                  : "read-only";
            return "'" + identifier->name + "' is " + what + "; copy it into a variable first";
        }
        return "";
    }
    if (auto access = nodeCast<FieldAccess>(node)) {
        const Type* holder = model_.typeOf(access->receiver);
        if (isClass(holder)) {
            const FieldInfo* field = model_.fieldOf(access);
            return field != nullptr && field->isAtomic ? "'" + access->field + "' is @[atomic], and this would read it and write it in two steps" : "";
        }
        return isPointer(holder) ? "" : placeProblem(access->receiver);
    }
    if (auto keyword = nodeCast<KeywordSend>(node); keyword != nullptr && keyword->selector == "at:") {
        const Type* type = canonical(model_.typeOf(keyword->receiver));
        if (type != nullptr && type->kind == TypeKind::fixedArray) {
            return placeProblem(keyword->receiver);
        }
        return "'at:' answers a copy; change it in a variable and store it with 'at:put:'";
    }
    if (auto unary = nodeCast<UnarySend>(node)) {
        return "'" + unary->selector + "' answers a copy; change it in a variable and store that";
    }
    return "this is a value that isn't stored anywhere";
}

std::string Analyzer::prepareWriteBack(const UnarySend* accessor)
{
    const std::string name = "'" + accessor->selector + "'";
    const std::string setter = accessor->selector + ":=";
    const Node* holder = accessor->receiver;
    const Type* type = canonical(model_.typeOf(holder));
    const SendInfo* found = model_.sendOf(accessor);
    if (type == types_.error() || found == nullptr) {
        return "";
    }
    const SendInfo getter = *found;
    ClassInfo* info = isClass(type) ? type->classInfo : nullptr;
    fillInExtensions(type, setter, accessor);
    const MessageInfo* target = extensionMessage(type, setter);
    if (target == nullptr && info != nullptr) {
        target = info->lookup(setter);
        if (target != nullptr && target->accessorField != nullptr && !isOverriddenBelow(info, target)) {
            target = nullptr;
        }
    }
    const FieldInfo* field = target == nullptr && info != nullptr && !info->isProtocol ? info->field(accessor->selector) : nullptr;
    if (field != nullptr && !canSetField(field, holder)) {
        if (field->onlyReadable) {
            return onlyReadableText(field);
        }
        field = nullptr;
    }
    if (target == nullptr && field == nullptr) {
        std::string why = name + " answers a copy";
        if (type->kind != TypeKind::meta) {
            why += ", and '" + typeName(type) + "' has no setter '" + accessor->selector + " :=' to store it with";
        }
        return why + "; change it in a variable";
    }
    if (info != nullptr && info->isShareable && !insideShareable(holder, info)) {
        return "'" + info->name + "' is @[shareable], and from outside the read and the write would be two turns, with another task's change "
               "lost in between; do it in a message of '" + info->name + "'";
    }
    if ((field != nullptr && field->isAtomic) || (getter.field != nullptr && getter.field->isAtomic)) {
        return name + " is @[atomic], and this would read it and write it in two steps";
    }
    if (getter.target != nullptr && getter.target->isMutating) {
        return name + " itself changes what it's sent to; send them one at a time";
    }
    if (getter.target != nullptr && sendFailure(accessor, getter.target) != nullptr) {
        return name + " can fail; read it into a variable first";
    }
    const Type* taken = field != nullptr ? field->type : target->params.front()->type;
    const Type* answered = model_.typeOf(accessor);
    if (canonical(taken) != canonical(answered) && !canWiden(answered, taken)) {
        return name + " answers a '" + typeName(answered) + "', and its setter takes a '" + typeName(taken) + "'";
    }
    if (info != nullptr && inPlainContract()) {
        error(accessor, "sema.contractChanges",
              "a 'pre' or 'post' must not change anything, since plain contracts can be compiled out; this changes " + name + " of an object");
        return "";
    }
    if (field != nullptr && getter.kind == SendKind::fieldGet && getter.field == field) {
        model_.writeBacks[accessor->id] = nullptr;
        return "";
    }

    ast::AstArena& arena = model_.syntheticNodes;
    auto value = arena.make<Identifier>(accessor->selectorRange);
    value->name = accessor->selector;
    auto send = arena.make<KeywordSend>(accessor->selectorRange);
    send->receiver = const_cast<Node*>(holder);
    send->selector = setter;
    send->partRanges.push_back(accessor->selectorRange);
    send->arguments.push_back(value);
    send->parent = accessor->parent;
    value->parent = send;
    changedValues_.insert(value->id);
    remember(value, answered);

    const Node* savedSend = handledSend_;
    const Type* savedFailure = handledFailure_;
    handledSend_ = send;
    handledFailure_ = nullptr;
    if (checkExtensionSend(send, type, setter, send->arguments, accessor->selectorRange) == nullptr) {
        checkInstanceSend(send, holder, type, setter, send->arguments, accessor->selectorRange);
    }
    const Type* failure = handledFailure_;
    handledSend_ = savedSend;
    handledFailure_ = savedFailure;
    if (failure != nullptr) {
        return "its setter '" + accessor->selector + " :=' can fail; change it in a variable and set that";
    }
    model_.writeBacks[accessor->id] = send;
    return "";
}

void Analyzer::checkChangedContainer(const Node* receiver, const std::string& selector, const char* what)
{
    auto accessor = nodeCast<UnarySend>(unwrapAttributes(receiver));
    if (accessor == nullptr) {
        if (!isAssignableTarget(receiver)) {
            error(receiver, "sema.notAssignable", "'" + selector + "' changes the " + what + ", so its receiver must be a variable or field");
            return;
        }
        checkChange(receiver, receiver, selector);
        return;
    }
    std::string problem = prepareWriteBack(accessor);
    if (!problem.empty()) {
        error(receiver, "sema.notAssignable", "'" + selector + "' changes the " + what + ", but " + problem);
    }
}

void Analyzer::checkMutatedPlace(const Node* send, const Node* receiver, const std::string& selector, const Type* changes)
{
    const Type* type = model_.typeOf(receiver);
    if (type == types_.error()) {
        return;
    }
    auto accessor = nodeCast<UnarySend>(unwrapAttributes(receiver));
    std::string problem = accessor != nullptr ? prepareWriteBack(accessor) : placeProblem(receiver);
    if (problem.empty() && canonical(type) != canonical(changes)) {
        problem = "it changes a '" + typeName(changes) + "', and this holds a '" + typeName(type) + "'";
    }
    if (!problem.empty()) {
        error(receiver, "sema.notAssignable", "'" + selector + "' changes what it's sent to, but " + problem);
        return;
    }
    checkChange(send, model_.changedPlace(receiver), selector);
}

void Analyzer::checkChange(const Node* at, const Node* place, const std::string& selector)
{
    // `.` has its own rule, so only a bare name can reach a field this code may just read.
    auto field = model_.selfFieldRefs.find(rootNode(place)->id);
    if (field == model_.selfFieldRefs.end() || !refuseReadOnlyField(at, field->second, nullptr)) {
        refuseContractChange(at, place, selector);
    }
}

void Analyzer::refuseContractChange(const Node* at, const Node* place, const std::string& selector)
{
    if (!inPlainContract()) {
        return;
    }
    if (place != nullptr) {
        const LocalInfo* root = rootLocal(place);
        const bool locked = root != nullptr && root->isLockedValue;
        if (!locked && valueSelf(rootNode(place)) == nullptr && !rootsAtObjectField(place) && !reachesThroughPointer(place)) {
            return;
        }
    }
    error(at, "sema.contractChanges",
          "a 'pre' or 'post' must not change anything, since plain contracts can be compiled out; '" + selector +
              "' may only change a local here");
}

const Type* Analyzer::checkStep(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments)
{
    const bool up = selector == "incr" || selector == "incr:";
    if (!up && selector != "decr" && selector != "decr:") {
        return nullptr;
    }
    const Type* type = canonical(receiver);
    const bool isEnumStep = isOrdinal(type);
    const bool isNumber = isNumeric(type) || (isSubrange(type) && isInteger(type->inner));
    if (!isEnumStep && !isNumber) {
        return nullptr;
    }
    const Node* place = sendReceiver(send);
    if (isEnumStep && !arguments.empty()) {
        check(arguments[0], nullptr);
        error(send, "sema.unknownMessage",
              "'" + selector + "' is for numbers; an enum goes one member at a time, with '" + selector.substr(0, selector.size() - 1) + "'");
        return types_.error();
    }
    if (!arguments.empty()) {
        checkArgument(arguments[0], isSubrange(type) ? type->inner : receiver);
    }
    if (const FieldInfo* field = referencedField(place); field != nullptr && field->isAtomic && isInteger(type)) {
        if (context_.compileTime) {
            error(send, "sema.invalidAtomic", "compile-time code runs inside the compiler, not on threads; '" + field->name + "' is @[atomic]");
        }
        auto accessor = nodeCast<UnarySend>(unwrapAttributes(place));
        if (!refuseReadOnlyField(send, field, accessor != nullptr ? accessor->receiver : nullptr)) {
            refuseContractChange(send, nullptr, selector);
        }
        addSend(send, SendKind::lockOperation, up ? "atomic add:" : "atomic subtract:", field->type, field->type);
        model_.sends[send->id].field = field;
        return field->type;
    }
    checkMutatedPlace(send, place, selector, receiver);
    if (!isEnumStep) {
        return checkCoreSend(send, receiver, selector);
    }
    addSend(send, SendKind::step, up ? "+" : "-", receiver, types_.voidType());
    model_.sends[send->id].enumInfo = type->enumInfo;
    return types_.voidType();
}

}
