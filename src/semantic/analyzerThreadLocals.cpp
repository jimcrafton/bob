// `@[threadLocal]` variables of a unit (docs/semantics.md "Thread-local variables"). Each has a
// hidden message, its maker, whose body is the declaration itself and a `return` of the
// variable, so what holds for a local's declaration holds here. Uses are recorded as
// uses of an object's field (selfFieldRefs).
#include "analyzerInternal.h"

namespace bob::sema::detail {

using namespace ast;

void Analyzer::declareThreadLocal(const Node* declaration)
{
    std::string name;
    SourceRange nameRange;
    if (auto assignment = nodeCast<Assignment>(declaration)) {
        auto target = nodeCast<Identifier>(assignment->target);
        if (target == nullptr) {
            error(assignment, "sema.invalidThreadLocal", "a thread-local variable is declared '@[threadLocal] name: T;' or '@[threadLocal] name := value;'");
            return;
        }
        name = target->name;
        nameRange = target->range;
    }
    else {
        auto decl = static_cast<const VariableDecl*>(declaration);
        name = decl->name;
        nameRange = decl->nameRange;
    }
    if (declaredHere(name) || name == "compiler") {
        error(nameRange, "sema.redeclared", "'" + name + "' is already declared");
        return;
    }
    if (options_.freestanding) {
        error(nameRange, "sema.platformHosted", "'@[threadLocal]' needs an operating system's threads; a freestanding program has none");
    }
    if (exporting_ || importing()) {
        error(nameRange, "sema.invalidThreadLocal",
              "'" + name + "' is @[threadLocal], which stays inside its unit; declare it in 'implementation' and export messages that use it");
    }
    for (const Attribute* attribute : declaration->attributes) {
        if (attribute->name != "threadLocal") {
            error(attribute, "sema.invalidAttribute", "'@[" + attribute->name + "]' doesn't go on a @[threadLocal] variable");
        }
        else if (attribute->value != nullptr) {
            error(attribute, "sema.invalidAttribute", "'@[threadLocal]' takes no value");
        }
    }

    if (model_.threadLocalOwner == nullptr) {
        model_.threadLocalOwner = std::make_unique<ClassInfo>();
    }
    auto info = std::make_unique<ThreadLocalInfo>();
    info->name = name;
    info->decl = declaration;
    info->origin = currentOrigin();
    info->nameRange = nameRange;
    info->field.name = name;
    info->field.type = types_.error();
    info->field.owner = model_.threadLocalOwner.get();
    info->field.threadLocal = info.get();

    AstArena& arena = model_.syntheticNodes;
    auto read = arena.make<Identifier>(nameRange);
    read->name = name;
    auto result = arena.make<ReturnStmt>(nameRange);
    result->values.push_back(read);
    read->parent = result;
    auto body = arena.make<StatementGroup>(declaration->range);
    body->statements = {const_cast<Node*>(declaration), result};
    result->parent = body;
    auto decl = arena.make<MessageDecl>(declaration->range);
    decl->selector = name;
    decl->selectorRange = nameRange;
    decl->body = body;
    body->parent = decl;

    auto maker = std::make_unique<MessageInfo>();
    maker->selector = name;
    maker->origin = info->origin;
    maker->decl = decl;
    maker->overflow = unitOverflow_;
    maker->returnType = types_.error();
    maker->symbolName = "bob." + model_.program.name + ".threadLocal." + (space_.empty() ? "" : space_ + ".") + name;
    maker->threadLocal = info.get();
    info->maker = maker.get();
    model_.messages.push_back(std::move(maker));
    model_.threadLocals.push_back(std::move(info));
}

void Analyzer::checkThreadLocal(ThreadLocalInfo* info)
{
    if (checkState_[info->maker] == 1) {
        // Another message, which may not run now: with a written type that's left to run time.
        const bool byMaker = context_.message == nullptr || context_.message->threadLocal != nullptr;
        auto decl = nodeCast<VariableDecl>(info->decl);
        const Type* type = decl != nullptr && !byMaker ? resolveType(decl->type) : types_.error();
        if (type->kind != TypeKind::blockToInfer && type != types_.error()) {
            info->field.type = type;
            return;
        }
        error(info->nameRange, "sema.threadLocalCycle",
              "'" + info->name + "' is used while its own first value is being worked out" +
                  (byMaker ? "" : ", so its type isn't known yet; write it: '@[threadLocal] " + info->name + ": T := …;'"));
        return;
    }
    ensureChecked(info->maker);
}

// The declaration has been checked as the maker's first statement: what it declared is the variable's type.
void Analyzer::settleThreadLocal(MessageInfo* maker)
{
    const ThreadLocalInfo* info = maker->threadLocal;
    const LocalInfo* local = lookupLocal(info->name);
    const Type* type = local != nullptr ? local->type : types_.error();
    if (type != types_.error() && canonical(type)->pending) {
        if (isBlock(type)) {   // an empty container is reported by finalizePendingContainers
            error(info->nameRange, "sema.cannotInfer",
                  "can't infer the type of '" + info->name + "'; write it: '@[threadLocal] " + info->name + ": T := value;'");
        }
        type = types_.error();
    }
    if (type != types_.error() && !fitsHeapAlignment(info->decl, type, "a @[threadLocal] variable")) {
        type = types_.error();
    }
    // Otherwise a @[shareable] object's message could leave one of its own objects there, to be used outside its turn.
    if (const std::string why = type != types_.error() ? notShareable(type) : ""; !why.empty()) {
        error(info->nameRange, "sema.notShareable",
              "a @[threadLocal] variable holds only what tasks can share, and a '" + typeName(type) + "' isn't: " + why);
        type = types_.error();
    }
    const_cast<ThreadLocalInfo*>(info)->field.type = type;
    maker->returnType = type;
}

const Type* Analyzer::useThreadLocal(const Node* node, ThreadLocalInfo* info)
{
    if (context_.compileTime) {
        error(node, "sema.invalidThreadLocal", "'" + info->name + "' is @[threadLocal]: it exists only while the program's threads run, so compile-time code can't use it");
        return types_.error();
    }
    checkThreadLocal(info);
    model_.selfFieldRefs[node->id] = &info->field;
    if (context_.message != nullptr) {
        context_.message->calls.push_back(info->maker);
    }
    return info->field.type;
}

void Analyzer::assignThreadLocal(const Assignment* assignment, const Type* type)
{
    for (const Attribute* attribute : assignment->attributes) {
        if (isOwnershipAttribute(attribute)) {
            error(attribute, "sema.invalidOwnership", "@[" + attribute->name + "] goes on a declaration, not on an assignment");
        }
    }
    const Type* valueType = check(assignment->value, type);
    requireAssignable(assignment->value, valueType, type, "assign");
}

bool Analyzer::namesThreadLocal(const Node* node) const
{
    const auto field = model_.selfFieldRefs.find(node->id);
    return field != model_.selfFieldRefs.end() && field->second->threadLocal != nullptr;
}

}
