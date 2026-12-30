// `sema.unusedLocal`: variables that nothing reads (docs/semantics.md "Variables nobody reads").
// Runs when the unit has no errors, so what would have read a variable is all there.

#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

// Whether letting go of a value may do something: it runs a `destroy` or closes a file.
class Release {
public:
    explicit Release(const SemanticModel& model) : model_(model) {}

    bool doesSomething(const Type* type)
    {
        type = canonical(type);
        if (type == nullptr || !visitedTypes_.insert(type).second) {   // an enum may hold an array of itself
            return false;
        }
        switch (type->kind) {
        case TypeKind::blank:
            return true;
        case TypeKind::optional:
        case TypeKind::array:
        case TypeKind::fixedArray:
        case TypeKind::dictionary:
        case TypeKind::hashtable:
        case TypeKind::set:
        case TypeKind::task:
            return doesSomething(type->inner) || doesSomething(type->key);
        case TypeKind::record:
            return type->record != nullptr && fieldsDo(type->record->fields);
        case TypeKind::payloadEnum:
            return std::any_of(type->enumInfo->members.begin(), type->enumInfo->members.end(),
                               [&](const EnumMemberInfo& member) { return doesSomething(member.payload); });
        case TypeKind::classType:
            return type->classInfo != nullptr && classDoes(type->classInfo);
        default:
            return false;
        }
    }

private:
    bool fieldsDo(const std::vector<FieldInfo>& fields)
    {
        return std::any_of(fields.begin(), fields.end(), [&](const FieldInfo& field) { return field.ownership == Ownership::strong && doesSomething(field.type); });
    }

    // The object may be of any class below.
    bool classDoes(const ClassInfo* info)
    {
        if (!visited_.insert(info).second) {
            return false;
        }
        if (info == model_.fileClass || info == model_.libraryClass || info->destroyMessage != nullptr || fieldsDo(info->fields)) {
            return true;
        }
        if (info->isProtocol) {
            return std::any_of(model_.classes.begin(), model_.classes.end(),
                               [&](const auto& each) { return !each->isProtocol && each->isKindOf(info) && classDoes(each.get()); });
        }
        return (info->superclass != nullptr && ownDoes(info->superclass)) ||
               std::any_of(info->subclasses.begin(), info->subclasses.end(), [&](const ClassInfo* each) { return classDoes(each); });
    }

    // What a class inherits, without the other classes below that one.
    bool ownDoes(const ClassInfo* info)
    {
        return info->destroyMessage != nullptr || fieldsDo(info->fields) || (info->superclass != nullptr && ownDoes(info->superclass));
    }

    const SemanticModel& model_;
    std::unordered_set<const Type*> visitedTypes_;
    std::unordered_set<const ClassInfo*> visited_;
};

// The message a node is in; outside one, the declaration or compile-time block.
const Node* codeAround(const Node* node)
{
    while (node->kind != NodeKind::messageDecl && node->parent != nullptr && node->parent->kind != NodeKind::unit && node->parent->kind != NodeKind::classDecl) {
        node = node->parent;
    }
    return node;
}

}

void Analyzer::checkUnusedLocals()
{
    std::unordered_map<const Node*, std::vector<const LocalInfo*>> byCode;
    std::vector<const Node*> order;
    for (const auto& local : model_.locals) {
        const Node* decl = local->decl;
        const bool isVariable = decl != nullptr && (decl->kind == NodeKind::variableDecl || decl->kind == NodeKind::assignment ||
                                                    (decl->kind == NodeKind::patternElement && decl->parent != nullptr && decl->parent->kind == NodeKind::destructuring));
        // A generic block's code is looked at once, with its own blanks, not in each class made from it.
        if (!isVariable || (decl->range.copy != 0) != isBlockCheck_ || local->nameRange.begin == local->nameRange.end) {
            continue;
        }
        if (isBlockCheck_ && !model_.genericCopies[decl->range.copy - 1]->isOwn) {
            continue;
        }
        const Node* root = decl;
        while (root->parent != nullptr) {
            root = root->parent;
        }
        const bool isThreadLocal = std::any_of(model_.threadLocals.begin(), model_.threadLocals.end(), [&](const auto& variable) { return variable->decl == decl; });
        if ((!isBlockCheck_ && root != unit_) || isThreadLocal) {
            continue;
        }
        const Node* code = codeAround(decl);
        std::vector<const LocalInfo*>& locals = byCode[code];
        if (locals.empty()) {
            order.push_back(code);
        }
        locals.push_back(local.get());
    }

    for (const Node* code : order) {
        std::unordered_set<const LocalInfo*> read;
        // Names in code that isn't analyzed, such as the branch of a compile-time `if` that isn't taken.
        std::unordered_set<std::string> named;
        std::vector<const Node*> pending{code};
        while (!pending.empty()) {
            const Node* node = pending.back();
            pending.pop_back();
            for (const ChildRef& child : childrenOf(node)) {
                pending.push_back(child.node);
            }
            auto identifier = nodeCast<Identifier>(node);
            if (identifier == nullptr) {
                continue;
            }
            const auto found = model_.localRefs.find(node->id);
            if (found == model_.localRefs.end()) {
                named.insert(identifier->name);
                continue;
            }
            auto assignment = nodeCast<Assignment>(node->parent);
            // `xs add: 1;` changes `xs`, and what it answers isn't used.
            const SendInfo* send = node->parent != nullptr && sendReceiver(node->parent) == node && nodeCast<ExpressionStmt>(node->parent->parent) != nullptr
                                       ? model_.sendOf(node->parent) : nullptr;
            const bool isWritten = (assignment != nullptr && assignment->target == node) || (send != nullptr && changesReceiver(*send));
            if (!isWritten) {
                read.insert(found->second);
            }
        }
        for (const LocalInfo* local : byCode[code]) {
            if (read.count(local) != 0 || named.count(local->name) != 0 || Release(model_).doesSomething(local->type)) {
                continue;
            }
            const Type* type = canonical(local->type);
            const bool isFailingTask = isTask(type) && type->key != nullptr;   // `_ := async …` is sema.droppedFailure for these
            diagnostics_.warning(local->nameRange, "sema.unusedLocal", "'" + local->name + (isFailingTask
                ? "' is never read, so its task's failure is never handled; 'wait' for the task"
                : "' is never read; if its value isn't needed, write '_ := …'"));
        }
    }
}

}
