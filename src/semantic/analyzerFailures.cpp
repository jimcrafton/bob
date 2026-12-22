// Error handling (design §5.6 item 4): `fail`, inferred failure, the `error { }`
// section and `ifFailed { }` on any failing send.

#include "analyzerInternal.h"

#include "types.h"

namespace bob::sema::detail {

namespace {

std::string messageName(const MessageInfo* message)
{
    if (message->owner != nullptr) {
        return message->owner->name + " " + message->selector;
    }
    return message->selector;
}

std::string baseName(const std::string& path)
{
    size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

}

void Analyzer::noteTraceSite(const Node* node, abi::TraceKind kind)
{
    if (!options_.errorTraces || options_.source == nullptr || context_.message == nullptr) {
        return;
    }
    LineColumn where = options_.source->lineColumn(node->range.begin);
    TraceSite site;
    site.kind = static_cast<int32_t>(kind);
    site.file = baseName(options_.source->path());
    site.line = static_cast<int32_t>(where.line);
    site.column = static_cast<int32_t>(where.column);
    const MessageInfo* message = context_.message;
    site.message = message->owner == nullptr && message->extension == nullptr ? model_.program.name + " " + message->selector : messageName(message);
    model_.traceSites[node->id] = std::move(site);
}

const Type* Analyzer::traceStepType()
{
    if (model_.traceStepRecord == nullptr) {
        model_.traceKindEnum = builtinEnum("TraceKind", abi::traceKindNames, std::size(abi::traceKindNames));
        auto record = std::make_unique<RecordInfo>();
        record->name = "TraceStep";
        record->type = types_.addRecord(record.get());
        // In the runtime's TraceSite order: the trace's constants are read as these records.
        const std::pair<const char*, const Type*> fields[] = {{"kind", model_.traceKindEnum->type}, {"line", types_.int32()},
                                                              {"column", types_.int32()},          {"file", types_.string()},
                                                              {"message", types_.string()}};
        for (const auto& [name, type] : fields) {
            FieldInfo field;
            field.name = name;
            field.type = type;
            field.index = static_cast<uint32_t>(record->fields.size());
            record->fields.push_back(field);
        }
        record->resolved = true;
        model_.traceStepRecord = std::move(record);
    }
    return model_.traceStepRecord->type;
}

bool Analyzer::mergeFailure(const Type*& accumulated, const ast::Node*& accumulatedSite, const Type* type, const Node* site,
                            const std::string& what)
{
    if (accumulated == nullptr) {
        accumulatedSite = site;
    }
    // Object errors may share a base class, which is then what fails.
    if (joinFailure(accumulated, type)) {
        return true;
    }
    error(site, "sema.mixedFailure",
          "this fails with '" + typeName(type) + "', but " + what + " already fails with '" + typeName(accumulated) +
              "'; one message fails with one type, so convert this one with 'ifFailed { [e] fail … }'");
    return false;
}

void Analyzer::checkFail(const FailStmt* statement)
{
    MessageInfo* message = context_.message;
    if (context_.block != nullptr && model_.forDoBlocks.count(context_.block) != 0) {
        check(statement->value, nullptr);
        error(statement, "sema.failInBlock",
              "this 'for' runs its body through the collection's 'do:', so 'fail' can't leave the message from it yet; set a variable and "
              "'break', then fail after the loop");
        return;
    }
    if (innermostInlined() != nullptr) {
        check(statement->value, nullptr);
        error(statement, "sema.failInBlock",
              "a block runs as its own function, so 'fail' can't leave the message from it; set a variable and fail after the send, or "
              "handle the failure inside the block");
        return;
    }
    if (context_.block != nullptr || message == nullptr) {
        check(statement->value, nullptr);
        error(statement, "sema.failInBlock",
              "a block that isn't inlined runs as its own function, so 'fail' can't leave the message from it; answer a value the "
              "code around it can test, or handle the failure inside the block");
        return;
    }
    if (context_.inDefer > 0) {
        check(statement->value, nullptr);
        error(statement, "sema.deferLeaves", "a 'defer' body runs as its scope ends, so it can't 'fail'");
        return;
    }
    if (inPlainContract()) {
        check(statement->value, nullptr);
        error(statement, "sema.failInContract",
              "a plain 'pre' or 'post' only checks; to fail when a check is false, add an 'error { [e] … }' block to it (a guard)");
        return;
    }
    // A guard's `fail` leaves the message directly, not through the body's error section.
    bool toSection = message->errorSection != nullptr && !context_.inErrorSection && context_.contractPart == 0;
    // In a handler, `fail` carries on the trace of the failure being handled.
    bool passesOn = context_.inErrorSection || context_.inFailureHandler > 0;
    if (context_.contractPart != 0) {
        message->contractFails = true;
    }
    const Type*& accumulated = toSection ? message->sectionErrorType : message->failureType;
    const ast::Node*& site = toSection ? message->sectionErrorSite : message->failureSite;
    bool objectError = accumulated != nullptr && isClass(accumulated);
    const Type* type = check(statement->value, accumulated);
    if (type == types_.error()) {
        return;
    }
    if (!isErrorType(type)) {
        error(statement->value, "sema.invalidFailure",
              "a '" + typeName(type) + "' can't be an error; fail with an integer, an enum, a record, a string or an object");
        return;
    }
    // A narrower number widens to what the message already fails with.
    if (accumulated != nullptr && !objectError && !isClass(type) && commonType(type, accumulated) == canonical(accumulated)) {
        type = accumulated;
    }
    if (!toSection && message->failureFixed) {
        if (!failureConforms(type, message->failureType)) {
            error(statement->value, "sema.protocolFailure",
                  "'" + messageName(message) + "' is declared " +
                      (message->failureType == nullptr ? std::string("without '@[fails: T]', so it can't fail")
                                                       : "'@[fails: " + typeName(message->failureType) + "]', so it fails with a '" +
                                                             typeName(message->failureType) + "', not a '" + typeName(type) + "'"));
            return;
        }
        model_.failures[statement->id] = Failure{message->failureType, nullptr, nullptr, false};
        noteTraceSite(statement, passesOn ? abi::TraceKind::passesOn : abi::TraceKind::fails);
        return;
    }
    std::string what = toSection ? "the body of '" + messageName(message) + "'" : "'" + messageName(message) + "'";
    if (!mergeFailure(accumulated, site, type, statement->value, what)) {
        return;
    }
    model_.failures[statement->id] = Failure{type, nullptr, nullptr, toSection};
    noteTraceSite(statement, passesOn ? abi::TraceKind::passesOn : abi::TraceKind::fails);
}

bool Analyzer::isErrorType(const Type* type) const
{
    if (isTuple(type)) {
        return false;
    }
    switch (canonical(type)->kind) {
    case TypeKind::integer:
    case TypeKind::enumType:
    case TypeKind::payloadEnum:
    case TypeKind::subrange:
    case TypeKind::character:
    case TypeKind::boolType:
    case TypeKind::record:
    case TypeKind::string:
    case TypeKind::classType:
        return true;
    default:
        return false;
    }
}

const Type* Analyzer::failsAttributeType(const Attribute* attribute)
{
    std::string name;
    const Node* value = attribute->value;
    while (auto access = nodeCast<FieldAccess>(value)) {
        name = "." + access->field + name;
        value = access->receiver;
    }
    auto identifier = nodeCast<Identifier>(value);
    if (identifier == nullptr) {
        error(attribute, "sema.invalidAttribute", "'@[" + attribute->name + ": T]' names the error type, such as '@[fails: SinkError]'");
        return nullptr;
    }
    TypeName typeName;
    typeName.name = identifier->name + name;
    typeName.range = attribute->value->range;
    const Type* type = resolveType(&typeName);
    if (type == types_.error()) {
        return nullptr;
    }
    if (!isErrorType(type)) {
        error(attribute->value, "sema.invalidFailure",
              "a '" + sema::typeName(type) + "' can't be an error; fail with an integer, an enum, a record, a string or an object");
        return nullptr;
    }
    return type;
}

void Analyzer::applyFailsAttribute(MessageInfo* message, const MessageDecl* decl)
{
    bool isProtocol = message->owner != nullptr && message->owner->isProtocol;
    message->failureFixed = isProtocol || importing();
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "fails") {
            if (!message->failureFixed) {
                error(attribute, "sema.invalidAttribute",
                      "only protocol messages declare '@[fails: T]', since their implementations may live in modules that don't exist "
                      "yet; this message's failure is inferred from its 'fail' statements");
                continue;
            }
            message->failureType = failsAttributeType(attribute);
            message->failureSite = attribute;
        }
        else if (attribute->name == "abiFails") {
            if (!importing()) {
                error(attribute, "sema.invalidAttribute", "'@[abiFails:]' is written by the compiler in interfaces");
                continue;
            }
            message->slotFailureType = failsAttributeType(attribute);
        }
    }
    if (importing() && message->slotFailureType == nullptr) {
        message->slotFailureType = message->failureType;
    }
}

const Type* Analyzer::sendFailure(const Node* send, const MessageInfo* target)
{
    std::vector<MessageInfo*> implementations{const_cast<MessageInfo*>(target)};
    const SendInfo& info = model_.sends[send->id];
    if (info.kind == SendKind::vtableCall && info.classInfo != nullptr) {
        std::vector<ClassInfo*> pending(info.classInfo->subclasses.begin(), info.classInfo->subclasses.end());
        while (!pending.empty()) {
            ClassInfo* subclass = pending.back();
            pending.pop_back();
            pending.insert(pending.end(), subclass->subclasses.begin(), subclass->subclasses.end());
            auto own = subclass->methods.find(target->selector);
            if (own != subclass->methods.end()) {
                implementations.push_back(own->second);
            }
        }
    }
    const Type* failure = nullptr;
    for (MessageInfo* implementation : implementations) {
        if (implementation != target) {
            ensureChecked(implementation);
        }
        auto state = checkState_.find(implementation);
        if (implementation->failureType == nullptr && !implementation->failureFixed && state != checkState_.end() && state->second == 1) {
            recursiveSends_.push_back({send, implementation});
        }
        // A mismatch is reported once, on the override (resolveFailureSlots).
        joinFailure(failure, implementation->failureType);
    }
    return failure;
}

const Type* Analyzer::noteFailingSend(const Node* send, const MessageInfo* target, const Type* result)
{
    const Type* failure = sendFailure(send, target);
    if (failure == nullptr) {
        return result;
    }
    if (target->isAsync && isTask(result)) {
        const Type* task = types_.taskOf(canonical(result)->inner, canonical(failure));
        model_.sends[send->id].resultType = task;
        return task;
    }
    noteFailure(send, target->selector, failure);
    return result;
}

void Analyzer::noteFailure(const Node* send, const std::string& selector, const Type* failure)
{
    if (send == handledSend_) {
        handledFailure_ = failure;
        return;
    }
    MessageInfo* message = context_.message;
    bool toSection = message != nullptr && context_.block == nullptr && message->errorSection != nullptr && !context_.inErrorSection &&
                     context_.contractPart == 0;
    if (!toSection && !unhandledReported_.insert(send->id).second) {
        return;
    }
    std::string sent = "'" + selector + "' can fail with '" + typeName(failure) + "'";
    if (context_.inDefer > 0) {
        error(send, "sema.unhandledFailure", sent + ", and a 'defer' body can't leave its scope, so handle it here with 'ifFailed { [e] … }'");
        return;
    }
    if (context_.block != nullptr && model_.forDoBlocks.count(context_.block) != 0) {
        error(send, "sema.unhandledFailure",
              sent + ", and this 'for' runs its body through the collection's 'do:', so the failure can't reach the message's 'error' "
                     "section yet; handle it here with 'ifFailed { [e] … }'");
        return;
    }
    if (context_.block != nullptr || message == nullptr) {
        error(send, "sema.unhandledFailure",
              sent + ", and this block runs as its own function, so the failure can't reach the message's 'error' section; handle it here "
                     "with 'ifFailed { [e] … }'");
        return;
    }
    if (message->errorSection != nullptr && !context_.inErrorSection && context_.contractPart == 0) {
        if (mergeFailure(message->sectionErrorType, message->sectionErrorSite, failure, send, "the body of '" + messageName(message) + "'")) {
            model_.failures[send->id] = Failure{failure, nullptr, nullptr, true};
            noteTraceSite(send, abi::TraceKind::caught);
        }
        return;
    }
    if (context_.inErrorSection) {
        error(send, "sema.unhandledFailure",
              sent + ", and nothing handles it here: the 'error' section's own failures aren't caught, so add 'ifFailed { [e] … }' to the send");
        return;
    }
    error(send, "sema.unhandledFailure",
          sent + ", and nothing handles it: add 'ifFailed { [e] … }' to the send, or an 'error { [e] … }' section to '" +
              messageName(message) + "' (it can pass the failure on with 'fail e')");
}

// `send ifFailed { [e] … }`: the receiver is the failing send, checked with its
// failure going to the handler instead of the message (design §5.6 item 4).
const Type* Analyzer::checkFailureClause(const KeywordSend* clause)
{
    bool discarded = statementExpression_ == clause;
    const Node* inner = clause->receiver;
    while (auto attributed = nodeCast<AttributedExpr>(inner)) {
        inner = attributed->expression;
    }
    const Node* handler = clause->arguments[0];
    if (inner->kind != NodeKind::unarySend && inner->kind != NodeKind::binarySend && inner->kind != NodeKind::keywordSend) {
        check(clause->receiver, nullptr);
        error(clause->partRanges[0], "sema.cannotFail", "only a send can fail, so 'ifFailed { [e] … }' goes after one");
        return types_.error();
    }
    const Node* savedSend = handledSend_;
    const Type* savedFailure = handledFailure_;
    handledSend_ = inner;
    handledFailure_ = nullptr;
    const Type* result = check(clause->receiver, nullptr);
    const Type* failure = handledFailure_;
    handledSend_ = savedSend;
    handledFailure_ = savedFailure;
    if (result == types_.error()) {
        return result;
    }
    if (failure == nullptr) {
        auto innerSend = model_.sendOf(inner);
        std::string sent = innerSend != nullptr && innerSend->target != nullptr ? "'" + innerSend->target->selector + "'" : "this send";
        error(clause->partRanges[0], "sema.cannotFail", sent + " can't fail, so it takes no 'ifFailed { }'");
        return types_.error();
    }
    // A thrown-away value needs no stand-in: the handler is statements that may carry on.
    bool discardsValue = discarded && result != types_.voidType();
    checkFailureHandler(inner, handler, failure, discardsValue ? types_.voidType() : result);
    if (auto found = model_.failures.find(inner->id); discardsValue && found != model_.failures.end()) {
        found->second.discardsValue = true;
    }
    addSend(clause, SendKind::failureHandler, clause->selector, nullptr, result);
    return result;
}

void Analyzer::checkFailureHandler(const Node* failingSend, const Node* argument, const Type* failure, const Type* result)
{
    auto literal = nodeCast<BlockLiteral>(argument);
    if (literal == nullptr) {
        return;
    }
    if (literal->params.size() > 1) {
        error(literal->params[1], "sema.inlinedNeedsBlock", "'ifFailed { }' has at most one parameter, the error: '{ [e] … }'");
        return;
    }
    BlockInfo* info = newBlockInfo(literal, true);
    pushScope(&literal->statements);
    LocalInfo* bound = nullptr;
    if (!literal->params.empty()) {
        auto param = static_cast<const BlockParam*>(literal->params[0]);
        if (param->type != nullptr) {
            const Type* declared = resolveType(param->type);
            if (declared != types_.error() && canonical(declared) != canonical(failure)) {
                error(param, "sema.typeMismatch", "the block's parameter is the error, a '" + typeName(failure) + "'");
            }
        }
        bound = declareLocal(param->name, failure, param, param->range);
        bound->readOnly = true;
        info->params.push_back(bound);
        model_.localRefs[param->id] = bound;
    }
    ++context_.inFailureHandler;
    if (result == types_.voidType()) {
        checkStatements(literal->statements);
        remember(literal, types_.voidType());
    }
    else {
        if (literal->statements.size() > 1 && nodeCast<ExpressionStmt>(literal->statements.back()) != nullptr &&
            oldValueReported_.insert(literal->statements.back()).second) {
            error(literal->statements.back(), "sema.clauseValueAfterStatements",
                  "an 'ifFailed { }' clause is either a value, '{ [e] 0 }', or statements that leave with 'return' or 'fail'; "
                  "compute the value before the send instead");
        }
        const Type* value = checkBlockValue(literal->statements, result, false);
        remember(literal, value);
        if (!alwaysReturns(literal->statements, true)) {
            requireAssignable(argument, value, result, "produce");
        }
    }
    --context_.inFailureHandler;
    popScope();
    model_.failures[failingSend->id] = Failure{failure, literal, bound, false};
    noteTraceSite(failingSend, abi::TraceKind::caught);
}

// `defer { … }` / `defer ifFailed { [e] … }` (design §5.6 item 4.6).
void Analyzer::checkDefer(const DeferStmt* statement)
{
    auto literal = nodeCast<BlockLiteral>(statement->block);
    if (literal == nullptr) {
        return;
    }
    if (context_.contractPart != 0) {
        error(statement, "sema.contractChanges", "a contract only checks; a 'defer' in it would change something when it ends");
        return;
    }
    if (statement->onFailure && (context_.block != nullptr || context_.message == nullptr)) {
        diagnostics_.warning(statement->range, "sema.deferNeverFails",
                             "a block that isn't inlined can't fail, so this 'defer ifFailed' never runs");
    }
    else if (statement->onFailure && !literal->params.empty()) {
        pendingDefers_.push_back({statement, scopes_, scopeOwners_, context_, overflow_, unsafeDepth_});
        return;
    }
    checkDeferBody(statement, types_.error());
}

void Analyzer::checkDeferBody(const DeferStmt* statement, const Type* errorType)
{
    auto literal = static_cast<const BlockLiteral*>(statement->block);
    BlockInfo* info = newBlockInfo(literal, true);
    int savedLoops = context_.loopDepth;
    context_.loopDepth = 0;
    ++context_.inDefer;
    pushScope(&literal->statements);
    if (!literal->params.empty()) {
        auto param = static_cast<const BlockParam*>(literal->params[0]);
        if (param->type != nullptr) {
            const Type* declared = resolveType(param->type);
            if (declared != types_.error() && errorType != types_.error() && canonical(declared) != canonical(errorType)) {
                error(param, "sema.typeMismatch", "the parameter is the error leaving the scope, a '" + typeName(errorType) + "'");
            }
        }
        LocalInfo* bound = declareLocal(param->name, errorType, param, param->range);
        bound->readOnly = true;
        info->params.push_back(bound);
        model_.localRefs[param->id] = bound;
    }
    checkStatements(literal->statements);
    popScope();
    --context_.inDefer;
    context_.loopDepth = savedLoops;
    remember(literal, types_.voidType());
}

// A body's failures go to its section when there is one; the section's (and a body's
// without one) leave the message.
void Analyzer::resolvePendingDefers(const MessageInfo* message, bool inSection)
{
    std::vector<PendingDefer> ready;
    for (auto it = pendingDefers_.begin(); it != pendingDefers_.end();) {
        if (message == nullptr || (it->context.message == message && it->context.inErrorSection == inSection)) {
            ready.push_back(std::move(*it));
            it = pendingDefers_.erase(it);
        }
        else {
            ++it;
        }
    }
    if (ready.empty()) {
        return;
    }
    const Type* type = message == nullptr                                  ? nullptr
                       : !inSection && message->errorSection != nullptr ? message->sectionErrorType
                                                                         : message->failureType;
    auto savedScopes = std::move(scopes_);
    auto savedOwners = std::move(scopeOwners_);
    FunctionContext savedContext = context_;
    auto savedOverflow = std::move(overflow_);
    int savedUnsafe = unsafeDepth_;
    for (PendingDefer& pending : ready) {
        scopes_ = std::move(pending.scopes);
        scopeOwners_ = std::move(pending.owners);
        context_ = pending.context;
        overflow_ = std::move(pending.overflow);
        unsafeDepth_ = pending.unsafeDepth;
        if (type == nullptr) {
            diagnostics_.warning(pending.defer->range, "sema.deferNeverFails",
                                 "nothing leaves this scope by failing, so this 'defer ifFailed' never runs");
        }
        checkDeferBody(pending.defer, type != nullptr ? type : types_.error());
    }
    scopes_ = std::move(savedScopes);
    scopeOwners_ = std::move(savedOwners);
    context_ = savedContext;
    overflow_ = std::move(savedOverflow);
    unsafeDepth_ = savedUnsafe;
}

void Analyzer::checkErrorSection(MessageInfo* message)
{
    const ErrorSection* section = message->errorSection;
    auto literal = nodeCast<BlockLiteral>(section->block);
    if (literal == nullptr) {
        return;
    }
    BlockInfo* info = newBlockInfo(literal, true);
    const Type* type = message->sectionErrorType;
    if (type == nullptr) {
        diagnostics_.warning(section->range, "sema.nothingFails",
                             "nothing in the body of '" + messageName(message) + "' can fail, so its 'error' section never runs");
        type = types_.error();
    }
    context_.inErrorSection = true;
    pushScope(&literal->statements);
    std::string name = " error";
    const Node* declaration = section;
    SourceRange nameRange = section->range;
    if (!literal->params.empty()) {
        auto param = static_cast<const BlockParam*>(literal->params[0]);
        if (param->type != nullptr) {
            const Type* declared = resolveType(param->type);
            if (declared != types_.error() && type != types_.error() && canonical(declared) != canonical(type)) {
                error(param, "sema.typeMismatch", "what reaches the 'error' section is a '" + typeName(type) + "'");
            }
        }
        name = param->name;
        declaration = param;
        nameRange = param->range;
    }
    LocalInfo* local = declareLocal(name, type, declaration, nameRange);
    local->readOnly = true;
    if (!literal->params.empty()) {
        model_.localRefs[literal->params[0]->id] = local;
    }
    info->params.push_back(local);
    message->errorLocal = local;
    checkStatements(literal->statements);
    popScope();
    context_.inErrorSection = false;
    if (message->returnType != types_.voidType() && message->returnType != types_.error() && !alwaysReturns(literal->statements)) {
        error(section->range, "sema.missingReturn",
              "the 'error' section of '" + message->selector + "' must return a value or fail on every path");
    }
}

void Analyzer::checkFailingMessages()
{
    for (const RecursiveSend& recursive : recursiveSends_) {
        if (recursive.target->failureType != nullptr) {
            error(recursive.send, "sema.failureCycle",
                  "'" + recursive.target->selector + "' fails with '" + typeName(recursive.target->failureType) +
                      "', which isn't known yet at this send because the messages call each other; put a 'fail' of '" +
                      recursive.target->selector + "' before its first send in the cycle");
        }
    }
    auto entry = [&](const MessageInfo* message, const std::string& what) {
        error(message->failureSite != nullptr ? message->failureSite->range : message->decl->selectorRange, "sema.entryCantFail",
              "'" + messageName(message) + "' " + what + ", so it can't fail; handle the failure in its 'error' section instead of passing it on");
    };
    for (const MessageInfo* message : model_.platform.messages) {
        if (message->failureType != nullptr) {
            entry(message, "is a Platform hook, called by the runtime");
        }
    }
    resolveFailureSlots();
    for (const auto& owned : model_.messages) {
        const MessageInfo* message = owned.get();
        if (message->decl == nullptr || message->imported) {
            continue;
        }
        // Run by the runtime with the plain calling convention.
        if (message->failureType == nullptr && message->slotFailureType != nullptr && message->isDeferred) {
            error(message->decl->selectorRange, "sema.entryCantFail",
                  "'" + messageName(message) +
                      "' is @[deferred], so it can't be in a family of messages that fail; an override or protocol message with its selector "
                      "fails with '" + typeName(message->slotFailureType) + "'");
            continue;
        }
        if (message->failureType != nullptr) {
            if (message->isMain) {
                entry(message, "is the program's entry point");
                continue;
            }
            if (message->isInterrupt) {
                entry(message, "is an interrupt handler, entered by the CPU");
                continue;
            }
            if (message->externC) {
                entry(message, "is exported to C");
                continue;
            }
            if (message->isDeferred) {
                entry(message, "is @[deferred], run later by 'Interrupts runDeferred'");
                continue;
            }
            if (message->isDestroy) {
                entry(message, "runs by itself when the object goes away");
                continue;
            }
            if (message->isInit) {
                entry(message, "runs automatically after construction");
                continue;
            }
            // The error crosses from the task's thread to every thread that waits.
            std::string why = message->isAsync ? notShareable(message->failureType) : std::string();
            if (!why.empty()) {
                error(message->failureSite != nullptr ? message->failureSite->range : message->decl->selectorRange, "sema.notShareable",
                      "@[async] '" + messageName(message) + "' runs on another task, so its error can't be a '" +
                          typeName(message->failureType) + "': " + why);
                continue;
            }
        }
    }
}

void Analyzer::resolveFailureSlots()
{
    // Families: a message, what it overrides, and the protocol messages it implements.
    std::unordered_map<const MessageInfo*, MessageInfo*> parent;
    std::vector<MessageInfo*> members;
    for (const auto& owned : model_.messages) {
        MessageInfo* message = owned.get();
        if (message->owner != nullptr && message->isInstance && !message->isGenerated() && !message->isInit && !message->isDestroy) {
            parent[message] = message;
            members.push_back(message);
        }
        else if (!message->imported) {
            message->slotFailureType = message->failureType;
        }
    }
    std::function<MessageInfo*(MessageInfo*)> find = [&](MessageInfo* message) -> MessageInfo* {
        MessageInfo* root = parent.at(message);
        if (root == message) {
            return root;
        }
        root = find(root);
        parent[message] = root;
        return root;
    };
    auto unite = [&](MessageInfo* a, MessageInfo* b) {
        if (b != nullptr && parent.count(b) != 0) {
            MessageInfo* ra = find(a);
            MessageInfo* rb = find(b);
            if (ra != rb) {
                parent[rb] = ra;
            }
        }
    };
    for (MessageInfo* message : members) {
        const ClassInfo* owner = message->owner;
        if (owner->superclass != nullptr) {
            unite(message, owner->superclass->lookup(message->selector));
        }
        std::vector<const ClassInfo*> protocols =
            owner->isProtocol ? std::vector<const ClassInfo*>(owner->protocols.begin(), owner->protocols.end()) : owner->conformedProtocols();
        for (const ClassInfo* protocol : protocols) {
            unite(message, protocol->lookup(message->selector));
        }
    }
    std::unordered_map<const MessageInfo*, std::vector<MessageInfo*>> families;
    std::vector<const MessageInfo*> roots;
    for (MessageInfo* message : members) {
        MessageInfo* root = find(message);
        if (families.count(root) == 0) {
            roots.push_back(root);
        }
        families[root].push_back(message);
    }
    auto site = [](const MessageInfo* message) {
        return message->failureSite != nullptr ? message->failureSite->range
                                               : (message->decl != nullptr ? message->decl->selectorRange : SourceRange{});
    };
    for (const MessageInfo* root : roots) {
        const std::vector<MessageInfo*>& family = families[root];
        const MessageInfo* declared = nullptr;
        for (const MessageInfo* member : family) {
            if (!member->failureFixed) {
                continue;
            }
            if (declared == nullptr) {
                declared = member;
                continue;
            }
            const Type* a = declared->failureType != nullptr ? canonical(declared->failureType) : nullptr;
            const Type* b = member->failureType != nullptr ? canonical(member->failureType) : nullptr;
            if (a != b && member->origin.module == nullptr) {
                error(site(member), "sema.protocolFailure",
                      "'" + messageName(member) + "' and '" + messageName(declared) +
                          "' are the same message, so they must declare the same '@[fails: T]' (or none)");
            }
        }
        const Type* slot = nullptr;
        if (declared != nullptr) {
            slot = declared->failureType;
            for (const MessageInfo* member : family) {
                if (member->failureFixed || failureConforms(member->failureType, slot)) {
                    continue;
                }
                std::string what = declared->owner->isProtocol ? "the protocol message it implements, '" + messageName(declared) + "'"
                                                                : "'" + messageName(declared) + "', which it overrides";
                if (slot == nullptr) {
                    error(site(member), "sema.protocolFailure",
                          "'" + messageName(member) + "' fails with '" + typeName(member->failureType) + "', but " + what +
                              ", can't fail" + (declared->owner->isProtocol && declared->origin.module == nullptr
                                                    ? "; declare '@[fails: " + typeName(member->failureType) + "]' on it"
                                                    : std::string()));
                }
                else {
                    error(site(member), "sema.protocolFailure",
                          "'" + messageName(member) + "' fails with '" + typeName(member->failureType) + "', but " + what + " fails with '" +
                              typeName(slot) + "'; fail with a '" + typeName(slot) + "' (or a subclass of it)");
                }
            }
        }
        else {
            const MessageInfo* first = nullptr;
            for (const MessageInfo* member : family) {
                if (member->failureType == nullptr) {
                    continue;
                }
                if (first == nullptr) {
                    first = member;
                }
                if (!joinFailure(slot, member->failureType)) {
                    error(site(member), "sema.overrideFailure",
                          "'" + messageName(member) + "' fails with '" + typeName(member->failureType) + "', but '" + messageName(first) +
                              "' fails with '" + typeName(first->failureType) + "'; a message and its overrides fail with one type, or not at all");
                }
            }
        }
        for (MessageInfo* member : family) {
            if (!member->imported) {
                member->slotFailureType = slot;
            }
        }
    }
}

}
