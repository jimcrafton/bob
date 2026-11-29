// Stage 6 of concurrency (design §10.4 decision 7): @[atomic] and @[mutex] fields,
// the classes they make shareable (every field is one or the other), and Semaphore.

#include "analyzerInternal.h"

#include <functional>

namespace bob::sema::detail {

namespace {

bool sameField(const FieldInfo* a, const FieldInfo* b)
{
    return a != nullptr && b != nullptr && a->owner == b->owner && a->index == b->index;
}

const char* const semaphoreMessages = "'use: { … }', 'acquire' and 'release'";

}

void Analyzer::applyFieldLock(const FieldDecl* decl, const ClassInfo* info, FieldInfo& field)
{
    const Attribute* atomic = nullptr;
    const Attribute* mutex = nullptr;
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "atomic") {
            atomic = attribute;
        }
        else if (attribute->name == "mutex") {
            mutex = attribute;
        }
    }
    const Attribute* lock = atomic != nullptr ? atomic : mutex;
    if (lock == nullptr) {
        return;
    }
    if (atomic != nullptr && mutex != nullptr) {
        error(mutex, "sema.invalidAttribute", "a field is either @[atomic] or @[mutex], not both");
        return;
    }
    if (lock->value != nullptr) {
        error(lock, "sema.invalidAttribute", "@[" + lock->name + "] takes no value");
        return;
    }
    if (info->isShareable) {
        error(lock, "sema.invalidAttribute",
              "'" + info->name + "' is @[shareable]: its messages already run one at a time, so a plain field is enough");
        return;
    }
    if (field.ownership != Ownership::strong) {
        error(lock, "sema.invalidAttribute", "@[" + lock->name + "] can't be combined with @[weak] or @[unowned]");
        return;
    }
    if (field.type == types_.error()) {
        return;
    }
    const Type* type = canonical(field.type);
    if (atomic != nullptr) {
        if (!isInteger(type) && type->kind != TypeKind::boolType && !isEnum(type) && !isPointer(type)) {
            error(atomic, "sema.invalidAtomic",
                  "an @[atomic] field holds an integer, a bool, an enum or a pointer, which the processor reads and writes in one step; "
                  "'" + typeName(field.type) + "' isn't one, so make it @[mutex]");
            return;
        }
        field.isAtomic = true;
        return;
    }
    std::string why = notShareable(field.type);
    if (!why.empty()) {
        error(mutex, "sema.invalidMutex",
              "a @[mutex] field holds values, so whatever leaves 'use:' is a copy; '" + field.name + "' can't be a '" + typeName(field.type) +
                  "': " + why);
        return;
    }
    field.isMutex = true;
}

void Analyzer::resolveSynchronized(ClassInfo* info)
{
    if (info->isProtocol || info->isShareable) {
        return;
    }
    bool locked = false;
    const FieldInfo* plain = nullptr;
    for (const FieldInfo& field : info->fields) {
        if (field.isAtomic || field.isMutex) {
            locked = true;
        }
        else if (plain == nullptr) {
            plain = &field;
        }
    }
    const ClassInfo* parent = info->superclass;
    if (parent != nullptr && parent->isSynchronized && plain != nullptr) {
        error(plain->decl != nullptr ? plain->decl->nameRange : info->decl->nameRange, "sema.synchronizedSubclass",
              "'" + parent->name + "' objects can be shared between tasks because every field of it is @[atomic] or @[mutex]; a subclass "
              "must keep that, so make '" + plain->name + "' @[atomic] or @[mutex]");
        return;
    }
    info->isSynchronized = locked && plain == nullptr;
}

const FieldInfo* Analyzer::referencedField(const Node* node) const
{
    if (node == nullptr) {
        return nullptr;
    }
    auto self = model_.selfFieldRefs.find(node->id);
    if (self != model_.selfFieldRefs.end()) {
        return self->second;
    }
    if (node->kind == NodeKind::fieldAccess) {
        return model_.fieldOf(node);
    }
    const SendInfo* send = model_.sendOf(node);
    if (send != nullptr && send->kind == SendKind::fieldGet) {
        return send->field;
    }
    return nullptr;
}

void Analyzer::checkMutexUse(const Node* site, const FieldInfo* field)
{
    if (field == nullptr || !field->isMutex || mutexReceivers_.count(site) != 0) {
        return;
    }
    error(site, "sema.mutexOutsideUse",
          "'" + field->name + "' is @[mutex], so it can only be reached while holding its lock: '" + field->name + " use: { [v] … }'");
}

void Analyzer::checkAtomicUpdate(const Node* value, const FieldInfo* field)
{
    if (field == nullptr || !field->isAtomic) {
        return;
    }
    bool reads = false;
    std::function<void(const Node*)> walk = [&](const Node* node) {
        if (node == nullptr || reads) {
            return;
        }
        if (sameField(referencedField(node), field)) {
            reads = true;
            return;
        }
        for (const ChildRef& child : childrenOf(node)) {
            walk(child.node);
        }
    };
    walk(value);
    if (reads) {
        error(value, "sema.atomicUpdate",
              "this reads @[atomic] '" + field->name + "' and then writes it, in two steps, so another task's change in between would be lost; "
              "use '" + field->name + " add: n' (or 'subtract:', 'exchange:', 'compare:swap:'), which is one step");
    }
}

const Type* Analyzer::checkAtomicSend(const KeywordSend* send, const FieldInfo* field)
{
    const std::string& selector = send->selector;
    const Type* type = field->type;
    if (selector == "add:" || selector == "subtract:") {
        if (!isInteger(canonical(type))) {
            for (const Node* argument : send->arguments) {
                check(argument, nullptr);
            }
            error(send->partRanges.front(), "sema.unknownMessage",
                  "'" + selector + "' works on @[atomic] integer fields; '" + field->name + "' is a '" + typeName(type) +
                      "', which understands 'exchange:' and 'compare:swap:'");
            return types_.error();
        }
        checkArgument(send->arguments[0], type);
    }
    else if (selector == "exchange:") {
        checkArgument(send->arguments[0], type);
    }
    else if (selector == "compare:swap:") {
        checkArgument(send->arguments[0], type);
        checkArgument(send->arguments[1], type);
    }
    else {
        return nullptr;
    }
    if (context_.compileTime) {
        error(send, "sema.invalidAtomic", "compile-time code runs inside the compiler, not on threads; '" + field->name + "' is @[atomic]");
    }
    const Type* result = selector == "compare:swap:" ? types_.boolType() : type;
    addSend(send, SendKind::lockOperation, "atomic " + selector, type, result);
    model_.sends[send->id].field = field;
    return result;
}

const Type* Analyzer::checkMutexSend(const KeywordSend* send, const FieldInfo* field, const Type* expected)
{
    const std::string& selector = send->selector;
    if (selector != "use:" && selector != "waitUntil:then:") {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        return types_.error();
    }
    if (context_.compileTime) {
        error(send, "sema.invalidMutex", "compile-time code runs inside the compiler, not on threads; '" + field->name + "' is @[mutex]");
    }
    // Each block literal gets one parameter, the value inside the lock.
    auto bind = [&](const Node* argument, const char* example) -> const BlockLiteral* {
        auto literal = nodeCast<BlockLiteral>(argument);
        if (literal == nullptr || literal->params.size() != 1) {
            check(argument, nullptr);
            error(argument, "sema.inlinedNeedsBlock",
                  "'" + selector + "' needs a block literal with one parameter, the value inside the lock: '" + field->name + " " + example + "'");
            return nullptr;
        }
        auto param = static_cast<const BlockParam*>(literal->params[0]);
        if (param->type != nullptr && resolveType(param->type) != field->type) {
            error(param, "sema.typeMismatch", "the parameter is the value of '" + field->name + "', a '" + typeName(field->type) + "'");
        }
        BlockInfo* info = newBlockInfo(literal, true);
        pushScope();
        LocalInfo* value = declareLocal(param->name, field->type, param, param->range);
        info->params.push_back(value);
        model_.localRefs[param->id] = value;
        return literal;
    };
    const Type* result = types_.error();
    if (selector == "use:") {
        const BlockLiteral* literal = bind(send->arguments[0], "use: { [v] … }");
        if (literal == nullptr) {
            return types_.error();
        }
        result = checkBlockValue(literal->statements, expected, false);
        popScope();
        remember(literal, result);
    }
    else {
        const BlockLiteral* condition = bind(send->arguments[0], "waitUntil: { [v] v count > 0 } then: { [v] … }");
        if (condition != nullptr) {
            const Type* test = checkBlockValue(condition->statements, types_.boolType(), true);
            popScope();
            remember(condition, test);
            if (!alwaysReturns(condition->statements)) {
                requireAssignable(condition, test, types_.boolType(), "produce");
            }
        }
        const BlockLiteral* body = bind(send->arguments[1], "waitUntil: { [v] … } then: { [v] … }");
        if (condition == nullptr || body == nullptr) {
            if (body != nullptr) {
                popScope();
            }
            return types_.error();
        }
        result = checkBlockValue(body->statements, expected, false);
        popScope();
        remember(body, result);
    }
    addSend(send, SendKind::lockOperation, "mutex " + selector, field->type, result);
    model_.sends[send->id].field = field;
    return result;
}

const Type* Analyzer::checkLockKeyword(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    const Type* type = canonical(receiver);
    const std::string& selector = send->selector;
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    auto unknown = [&](const std::string& message) {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.unknownMessage", message);
        return types_.error();
    };
    if (type->kind == TypeKind::meta && type->instance == types_.semaphore()) {
        if (selector != "count:") {
            return unknown("'Semaphore' doesn't understand '" + selector + "'; it understands 'count: n'");
        }
        checkArgument(send->arguments[0], types_.int64());
        addSend(send, SendKind::lockOperation, "semaphore count:", types_.int64(), types_.semaphore());
        return types_.semaphore();
    }
    if (isSemaphore(type)) {
        if (selector != "use:") {
            return unknown("a Semaphore doesn't understand '" + selector + "'; it understands " + semaphoreMessages);
        }
        auto literal = nodeCast<BlockLiteral>(send->arguments[0]);
        if (literal == nullptr || !literal->params.empty()) {
            check(send->arguments[0], nullptr);
            error(send->arguments[0], "sema.inlinedNeedsBlock", "'use:' needs a block literal without parameters, such as 'slots use: { … }'");
            return types_.error();
        }
        newBlockInfo(literal, true);
        pushScope();
        const Type* result = checkBlockValue(literal->statements, expected, false);
        popScope();
        remember(literal, result);
        addSend(send, SendKind::lockOperation, "semaphore use:", types_.semaphore(), result);
        return result;
    }
    const FieldInfo* field = referencedField(send->receiver);
    if (field != nullptr && field->isMutex) {
        return checkMutexSend(send, field, expected);
    }
    if (field != nullptr && field->isAtomic) {
        return checkAtomicSend(send, field);
    }
    return nullptr;
}

const Type* Analyzer::checkLockUnary(const UnarySend* send, const Type* receiver)
{
    const Type* type = canonical(receiver);
    const std::string& selector = send->selector;
    if (type->kind == TypeKind::meta && type->instance == types_.semaphore()) {
        error(send->selectorRange, "sema.unknownMessage", "'Semaphore' doesn't understand '" + selector + "'; it understands 'count: n'");
        return types_.error();
    }
    if (!isSemaphore(type)) {
        return nullptr;
    }
    if (selector != "acquire" && selector != "release") {
        error(send->selectorRange, "sema.unknownMessage",
              "a Semaphore doesn't understand '" + selector + "'; it understands " + semaphoreMessages);
        return types_.error();
    }
    addSend(send, SendKind::lockOperation, "semaphore " + selector, types_.semaphore(), types_.voidType());
    return types_.voidType();
}

}
