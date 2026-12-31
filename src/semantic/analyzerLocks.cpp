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

}

void Analyzer::applyFieldLock(const FieldDecl* decl, const ClassInfo* info, FieldInfo& field)
{
    const Attribute* lock = nullptr;
    for (const Attribute* attribute : decl->attributes) {
        if (!isLockAttribute(attribute)) {
            continue;
        }
        if (lock != nullptr) {
            error(attribute, "sema.invalidAttribute", "a field is one of @[atomic], @[mutex] or @[spinLock], not two");
            return;
        }
        lock = attribute;
    }
    if (lock == nullptr) {
        return;
    }
    const Attribute* atomic = lock->name == "atomic" ? lock : nullptr;
    const Attribute* mutex = lock->name == "mutex" ? lock : nullptr;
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
    if (field.onlyReadable && atomic == nullptr) {
        error(lock, "sema.invalidAttribute",
              "'" + field.name + "' is read by taking its lock ('" + field.name + " use: { [v] … }'), which also lets the block change it, so it can't be "
              "in 'readable { }'; make it private, with a message that answers the value");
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
    if (mutex == nullptr) {
        // @[spinLock]: shared with interrupt handlers, which can't touch reference counts.
        if (!options_.freestanding) {
            error(lock, "sema.invalidSpinLock",
                  "a @[spinLock] turns interrupts off while it's held, which only a freestanding program may do; build with --profile=freestanding "
                  "or --profile=uefi, or use @[mutex]");
            return;
        }
        if (needsCleanup(type)) {
            error(lock, "sema.invalidSpinLock",
                  "a @[spinLock] field is shared with interrupt handlers, which can't touch reference counting, so it holds plain data (numbers, "
                  "records, fixed arrays); '" + field.name + "' can't be a '" + typeName(field.type) + "'");
            return;
        }
        field.isSpinLock = true;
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
        if (field.isHidden) {
            continue;
        }
        if (field.isAtomic || field.isMutex || field.isSpinLock) {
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
    if (field == nullptr || (!field->isMutex && !field->isSpinLock) || mutexReceivers_.count(site) != 0) {
        return;
    }
    error(site, "sema.mutexOutsideUse",
          "'" + field->name + "' is @[" + (field->isMutex ? "mutex" : "spinLock") + "], so it can only be reached while holding its lock: '" +
              field->name + " use: { [v] … }'");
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
    auto access = nodeCast<FieldAccess>(send->receiver);
    auto accessor = nodeCast<UnarySend>(send->receiver);
    if (!refuseReadOnlyField(send, field, access != nullptr ? access->receiver : accessor != nullptr ? accessor->receiver : nullptr)) {
        refuseContractChange(send, nullptr, selector);
    }
    const Type* result = selector == "compare:swap:" ? types_.boolType() : type;
    addSend(send, SendKind::lockOperation, "atomic " + selector, type, result);
    model_.sends[send->id].field = field;
    return result;
}

const Type* Analyzer::checkMutexSend(const KeywordSend* send, const FieldInfo* field, const Type* expected)
{
    bool used = statementExpression_ != send;
    const std::string& selector = send->selector;
    if (selector != "use:" && selector != "waitUntil:then:") {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        return types_.error();
    }
    const char* kind = field->isSpinLock ? "spinLock" : "mutex";
    // The blocks are still checked (below), so the only error is this one.
    bool spinWait = field->isSpinLock && selector == "waitUntil:then:";
    if (spinWait) {
        error(send->partRanges.front(), "sema.invalidSpinLock",
              "a @[spinLock] is held with interrupts off, so nothing else can change it while 'waitUntil:' waits; test it in 'use:' and come back "
              "later (deferred work, design §6.8), or make it @[mutex]");
    }
    if (context_.compileTime) {
        error(send, "sema.invalidMutex", "compile-time code runs inside the compiler, not on threads; '" + field->name + "' is @[" + kind + "]");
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
        pushScope(literal);
        LocalInfo* value = declareLocal(param->name, field->type, param, param->range);
        value->isLockedValue = true;
        info->params.push_back(value);
        model_.localRefs[param->id] = value;
        keyScope(&literal->statements);
        return literal;
    };
    const Type* result = types_.error();
    if (selector == "use:") {
        const BlockLiteral* literal = bind(send->arguments[0], "use: { [v] … }");
        if (literal == nullptr) {
            return types_.error();
        }
        result = checkInlinedBlock(literal, nullptr, used, expected, {literal, send, InlinedKind::other, false, false, nullptr});
        popScope();
        remember(literal, result);
    }
    else {
        const BlockLiteral* condition = bind(send->arguments[0], "waitUntil: { [v] v count > 0 } then: { [v] … }");
        if (condition != nullptr) {
            const Type* test = checkInlinedBlock(condition, types_.boolType(), true, nullptr, {condition, send, InlinedKind::other, false, false, nullptr});
            popScope();
            remember(condition, test);
        }
        const BlockLiteral* body = bind(send->arguments[1], "waitUntil: { [v] … } then: { [v] … }");
        if (condition == nullptr || body == nullptr) {
            if (body != nullptr) {
                popScope();
            }
            return types_.error();
        }
        result = checkInlinedBlock(body, nullptr, used, expected, {body, send, InlinedKind::other, false, false, nullptr});
        popScope();
        remember(body, result);
    }
    if (spinWait) {
        return types_.error();
    }
    addSend(send, SendKind::lockOperation, std::string(kind) + " " + selector, field->type, result);
    model_.sends[send->id].field = field;
    return result;
}

const Type* Analyzer::checkLockKeyword(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    const Type* type = canonical(receiver);
    bool used = statementExpression_ != send;
    const std::string& selector = send->selector;
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    auto unknown = [&](const std::string& message) {
        for (const Node* argument : send->arguments) {
            check(argument, nullptr);
        }
        error(selectorRange, "sema.unknownMessage", message);
        return types_.error();
    };
    if (type->kind == TypeKind::meta && type->instance == types_.interrupts()) {
        return unknown("'Interrupts' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
    }
    if (type->kind == TypeKind::meta && type->instance == types_.semaphore()) {
        if (selector != "count:") {
            return unknown("'Semaphore' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        }
        checkArgument(send->arguments[0], types_.int64());
        addSend(send, SendKind::lockOperation, "semaphore count:", types_.int64(), types_.semaphore());
        return types_.semaphore();
    }
    if (isSemaphore(type)) {
        if (selector != "use:") {
            return unknown("a Semaphore doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        }
        auto literal = nodeCast<BlockLiteral>(send->arguments[0]);
        if (literal == nullptr || !literal->params.empty()) {
            check(send->arguments[0], nullptr);
            error(send->arguments[0], "sema.inlinedNeedsBlock", "'use:' needs a block literal without parameters, such as 'slots use: { … }'");
            return types_.error();
        }
        newBlockInfo(literal, true);
        pushScope(&literal->statements);
        const Type* result = nullptr;
        result = checkInlinedBlock(literal, nullptr, used, expected, {literal, send, InlinedKind::other, false, false, nullptr});
        popScope();
        remember(literal, result);
        addSend(send, SendKind::lockOperation, "semaphore use:", types_.semaphore(), result);
        return result;
    }
    const FieldInfo* field = referencedField(send->receiver);
    if (field != nullptr && (field->isMutex || field->isSpinLock)) {
        return checkMutexSend(send, field, expected);
    }
    if (field != nullptr && field->isAtomic) {
        return checkAtomicSend(send, field);
    }
    return nullptr;
}

// `@[deferred] msg keysReady { … }` (design §6.8 decision 8).
void Analyzer::applyDeferred(MessageInfo* message, const MessageDecl* decl)
{
    if (!hasAttribute(decl, "deferred")) {
        return;
    }
    const char* problem = nullptr;
    if (!message->isInstance) {
        problem = "it's queued on an object, so it can't be @[static]";
    }
    else if (!message->params.empty() || message->returnType != types_.voidType()) {
        problem = "it runs later, from 'Interrupts runDeferred', so it takes no arguments and answers nothing; leave what it needs in "
                  "@[atomic] or @[spinLock] fields";
    }
    else if (message->isInterrupt || message->isAsync || message->externC || message->compileTimeOnly || message->isPrivate) {
        problem = "it can't also be an interrupt handler, @[async], a C function, compile-time code or private";
    }
    else if (!options_.freestanding) {
        problem = "deferred work runs after interrupts, which only a freestanding program takes; build with --profile=freestanding or --profile=uefi";
    }
    if (problem != nullptr) {
        error(decl->selectorRange, "sema.invalidDeferred", "'" + message->selector + "' can't be @[deferred]: " + problem);
        return;
    }
    message->isDeferred = true;
}

const Type* Analyzer::deferredWorkType()
{
    if (model_.deferredWorkRecord == nullptr) {
        auto record = std::make_unique<RecordInfo>();
        record->name = "DeferredWork";
        record->type = types_.addRecord(record.get());
        for (const char* name : {"next", "object", "run", "queued"}) {
            FieldInfo field;
            field.name = name;
            field.type = types_.integer(64, false);
            field.index = static_cast<uint32_t>(record->fields.size());
            record->fields.push_back(field);
        }
        record->resolved = true;
        model_.deferredWorkRecord = std::move(record);
    }
    return model_.deferredWorkRecord->type;
}

// Each @[deferred] message's work item lives in the object, after its own fields,
// so queuing it never allocates; an importer rebuilds the same layout from the interface.
void Analyzer::addDeferredWork(ClassInfo* info)
{
    for (const Node* member : info->decl->members) {
        auto decl = nodeCast<MessageDecl>(member);
        if (decl == nullptr || !hasAttribute(decl, "deferred") || hasAttribute(decl, "static")) {
            continue;
        }
        FieldInfo work;
        work.name = "deferred " + decl->selector;
        work.type = deferredWorkType();
        work.index = static_cast<uint32_t>(info->fields.size());
        work.owner = info;
        work.isPublic = false;
        work.isHidden = true;
        info->fields.push_back(work);
    }
}

const Type* Analyzer::checkLockUnary(const UnarySend* send, const Type* receiver)
{
    const Type* type = canonical(receiver);
    const std::string& selector = send->selector;
    if (type->kind == TypeKind::meta && type->instance == types_.interrupts()) {
        if (selector != "runDeferred") {
            error(send->selectorRange, "sema.unknownMessage", "'Interrupts' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
            return types_.error();
        }
        if (!options_.freestanding &&
            reportNotOnTarget(send->selectorRange, "sema.invalidDeferred",
                              "deferred work runs after interrupts, which only a freestanding program takes; build with --profile=freestanding or --profile=uefi")) {
            return types_.error();
        }
        addSend(send, SendKind::lockOperation, "interrupts runDeferred", types_.int64(), types_.int64());
        return types_.int64();
    }
    if (type->kind == TypeKind::meta && type->instance == types_.semaphore()) {
        error(send->selectorRange, "sema.unknownMessage", "'Semaphore' doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        return types_.error();
    }
    if (!isSemaphore(type)) {
        return nullptr;
    }
    if (selector != "acquire" && selector != "release") {
        error(send->selectorRange, "sema.unknownMessage",
              "a Semaphore doesn't understand '" + selector + "'; it understands " + understoodMessages(type));
        return types_.error();
    }
    addSend(send, SendKind::lockOperation, "semaphore " + selector, types_.semaphore(), types_.voidType());
    return types_.voidType();
}

}
