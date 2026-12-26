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
        const Node* place = unwrapAttributes(sendReceiver(node));
        while (auto access = nodeCast<FieldAccess>(place)) {
            place = unwrapAttributes(access->receiver);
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
    HeldReads(model_).visit(unit_);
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
    return self != nullptr && !isClass(self->type) ? self : nullptr;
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

void Analyzer::checkMutatedPlace(const Node* send, const Node* receiver, const MessageInfo* target)
{
    const Type* type = model_.typeOf(receiver);
    if (type == types_.error()) {
        return;
    }
    std::string problem = placeProblem(receiver);
    if (problem.empty() && canonical(type) != canonical(target->self->type)) {
        problem = "it changes a '" + typeName(target->self->type) + "', and this holds a '" + typeName(type) + "'";
    }
    if (!problem.empty()) {
        error(receiver, "sema.notAssignable", "'" + target->selector + "' changes what it's sent to, but " + problem);
        return;
    }
    const Node* place = unwrapAttributes(receiver);
    if (inPlainContract() && (valueSelf(rootNode(place)) != nullptr || rootsAtObjectField(place) || reachesThroughPointer(place))) {
        error(send, "sema.contractChanges",
              "a 'pre' or 'post' must not change anything, since plain contracts can be compiled out; '" + target->selector +
                  "' may only change a local here");
    }
}

}
