// Error handling (design §5.6 item 4): `fail`, inferred failure, the `error { }`
// section and `ifFailed { }` on any failing send.

#include "analyzerInternal.h"

#include "layout.h"
#include "types.h"

#include <algorithm>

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
    const SourcePlace place = placeOf(model_, options_.source, node->range);
    const LineColumn where = place.at;
    TraceSite site;
    site.kind = static_cast<int32_t>(kind);
    site.file = baseName(place.file->path());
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
              "'; one message fails with one type, so convert this one to a '" + typeName(accumulated) + "'");
    return false;
}

bool Analyzer::passOnCaught(const FailStmt* statement)
{
    if (context_.caught == nullptr || context_.inFailureHandler > 0) {
        error(statement, "sema.failValue",
              context_.caught != nullptr
                  ? "a bare 'fail;' passes on the failure an 'error { }' section is handling; in 'ifFailed { [e] … }' say which: 'fail e;'"
                  : "'fail' needs the error value, as in 'fail ParseError empty;' (only in an 'error { }' section does a bare 'fail;' pass on the "
                    "failure being handled)");
        return false;
    }
    if (isErrorUnion(context_.caught->type)) {
        error(statement, "sema.errorTypes",
              "the failure being handled can be " + errorTypeList(context_.caught->type) +
                  " here, and one message fails with one type; tell them apart with 'error { [e] case e of { … } }' and fail with one");
        return false;
    }
    auto read = model_.syntheticNodes.make<Identifier>(statement->range);
    read->name = context_.caught->name;
    read->parent = const_cast<FailStmt*>(statement);
    model_.localRefs[read->id] = context_.caught;
    remember(read, context_.caught->type);
    const_cast<FailStmt*>(statement)->lowered = read;
    return true;
}

void Analyzer::checkFail(const FailStmt* statement)
{
    if (statement->value == nullptr && !passOnCaught(statement)) {
        return;
    }
    const Node* value = statement->error();
    auto checkValue = [&](const Type* expected) { return statement->value != nullptr ? check(value, expected) : model_.typeOf(value); };
    MessageInfo* message = context_.message;
    if (context_.block != nullptr && model_.forDoBlocks.count(context_.block) != 0) {
        checkValue(nullptr);
        error(statement, "sema.failInBlock",
              "this 'for' runs its body through the collection's 'do:', so 'fail' can't leave the message from it yet; set a variable and "
              "'break', then fail after the loop");
        return;
    }
    if (innermostInlined() != nullptr) {
        checkValue(nullptr);
        error(statement, "sema.failInBlock",
              "a block runs as its own function, so 'fail' can't leave the message from it; set a variable and fail after the send, or "
              "handle the failure inside the block");
        return;
    }
    if (context_.block != nullptr || message == nullptr) {
        checkValue(nullptr);
        error(statement, "sema.failInBlock",
              "a block that isn't inlined runs as its own function, so 'fail' can't leave the message from it; answer a value the "
              "code around it can test, or handle the failure inside the block");
        return;
    }
    if (context_.inDefer > 0) {
        checkValue(nullptr);
        error(statement, "sema.deferLeaves", "a 'defer' body runs as its scope ends, so it can't 'fail'");
        return;
    }
    if (inPlainContract()) {
        checkValue(nullptr);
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
    const Type* accumulated = message->failureType;
    if (toSection) {
        // An untyped literal takes the number type already in use.
        const std::vector<const Type*>& types = message->sectionErrors;
        auto number = std::find_if(types.begin(), types.end(), [](const Type* each) { return isInteger(each); });
        accumulated = types.size() == 1 ? types.front() : (number != types.end() ? *number : nullptr);
    }
    bool objectError = accumulated != nullptr && isClass(accumulated);
    const Type* type = checkValue(accumulated);
    if (type == types_.error()) {
        return;
    }
    if (!isErrorType(type)) {
        error(value, "sema.invalidFailure",
              "a '" + typeName(type) + "' can't be an error; fail with an integer, an enum, a record, a string or an object");
        return;
    }
    if (toSection) {
        addSectionError(message->sectionErrors, type);
        model_.failures[statement->id] = Failure{type, nullptr, nullptr, true};
        noteTraceSite(statement, passesOn ? abi::TraceKind::passesOn : abi::TraceKind::fails);
        return;
    }
    // A narrower number widens to what the message already fails with.
    if (accumulated != nullptr && !objectError && !isClass(type) && commonType(type, accumulated) == canonical(accumulated)) {
        type = accumulated;
    }
    if (message->failureFixed) {
        if (!failureConforms(type, message->failureType)) {
            error(value, message->declaresFailure() ? "sema.declaredFailure" : "sema.protocolFailure",
                  "'" + messageName(message) + "' is " + (message->isOpen ? "@[open] and " : "") + "declared " +
                      (message->failureType == nullptr ? "without '@[fails: T]', so it can't fail" +
                                                             (message->isOpen ? "; declare '@[fails: " + typeName(type) + "]' on it" : std::string())
                                                       : "'@[fails: " + typeName(message->failureType) + "]', so it fails with a '" +
                                                             typeName(message->failureType) + "', not a '" + typeName(type) + "'"));
            return;
        }
        model_.failures[statement->id] = Failure{message->failureType, nullptr, nullptr, false};
        noteTraceSite(statement, passesOn ? abi::TraceKind::passesOn : abi::TraceKind::fails);
        return;
    }
    if (!mergeFailure(message->failureType, message->failureSite, type, value, "'" + messageName(message) + "'")) {
        return;
    }
    model_.failures[statement->id] = Failure{type, nullptr, nullptr, false};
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
    noteName(attribute->value, lookupName(typeName.name));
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
            message->failureType = failsAttributeType(attribute);
            message->failureSite = attribute;
            // A bad type was reported; what the body fails with is then inferred as usual.
            message->failureFixed = message->failureFixed || message->failureType != nullptr;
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

std::string Analyzer::declaredFailure(const MessageInfo* message) const
{
    return message->failureType != nullptr ? "declared '@[fails: " + typeName(message->failureType) + "]'" : std::string("@[open] and declared without '@[fails: T]'");
}

const Type* Analyzer::sendFailure(const Node* send, const MessageInfo* target)
{
    std::vector<MessageInfo*> implementations{const_cast<MessageInfo*>(target)};
    const SendInfo& info = model_.sends[send->id];
    if ((info.kind == SendKind::vtableCall || info.kind == SendKind::classVtableCall) && info.classInfo != nullptr) {
        std::vector<ClassInfo*> pending(info.classInfo->subclasses.begin(), info.classInfo->subclasses.end());
        while (!pending.empty()) {
            ClassInfo* subclass = pending.back();
            pending.pop_back();
            pending.insert(pending.end(), subclass->subclasses.begin(), subclass->subclasses.end());
            auto own = subclass->sideOf(target).find(target->selector);
            if (own != subclass->sideOf(target).end()) {
                implementations.push_back(own->second);
            }
        }
    }
    const Type* failure = nullptr;
    // The family's calling convention carries what a private subclass's override fails with.
    if (info.kind == SendKind::classVtableCall && info.classInfo->hidden.classMessages.count(target->selector) != 0) {
        joinFailure(failure, target->slotFailureType);
    }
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
        addSectionError(message->sectionErrors, failure);
        model_.failures[send->id] = Failure{failure, nullptr, nullptr, true};
        noteTraceSite(send, abi::TraceKind::caught);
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
    }
    else {
        checkDeferBody(statement, types_.error());
    }
    closeClosure(literal);
}

void Analyzer::checkDeferBody(const DeferStmt* statement, const Type* errorType)
{
    auto literal = static_cast<const BlockLiteral*>(statement->block);
    // The body runs at the end of the scope: it knows what holds there, and proves nothing here.
    NarrowSet before = context_.narrowed;
    context_.branchStarts.push_back(factsAtScopeEnd(statement));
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
        bound->isCaughtError = true;
        info->params.push_back(bound);
        model_.localRefs[param->id] = bound;
    }
    checkStatements(literal->statements);
    popScope();
    --context_.inDefer;
    context_.loopDepth = savedLoops;
    context_.branchStarts.pop_back();
    context_.narrowed = std::move(before);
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

void Analyzer::settleSectionErrors(MessageInfo* message)
{
    const std::vector<const Type*>& types = message->sectionErrors;
    if (types.size() < 2) {
        message->sectionErrorType = types.empty() ? nullptr : types.front();
        return;
    }
    auto info = std::make_unique<EnumInfo>();
    info->hasPayloads = true;
    info->isErrorUnion = true;
    for (const Type* type : types) {
        if (alignmentOf(type) > 16) {
            unsupported(message->errorSection, "an 'error' section that several types reach, one of them ('" + typeName(type) +
                                                   "') aligned to more than 16 bytes", "a later phase");
            message->sectionErrorType = types_.error();
            return;
        }
        EnumMemberInfo member;
        member.name = typeName(type);
        member.ordinal = static_cast<uint32_t>(info->members.size());
        member.value = member.ordinal;
        member.payload = type;
        info->name += (info->members.empty() ? "" : " or ") + member.name;
        info->members.push_back(member);
    }
    info->storage = types_.integer(info->members.size() <= 256 ? 8 : 16, false);
    info->type = types_.addPayloadEnum(info.get(), info->storage);
    message->sectionErrorType = info->type;
    model_.errorUnions.push_back(std::move(info));
}

std::string Analyzer::errorTypeList(const Type* errorUnion)
{
    const std::vector<EnumMemberInfo>& members = errorUnion->enumInfo->members;
    std::string list;
    for (const EnumMemberInfo& member : members) {
        const char* before = member.ordinal == 0 ? "a '" : (member.ordinal + 1 == members.size() ? " or a '" : ", a '");
        list += before + member.name + "'";
    }
    return list;
}

// The caught error a `case` tells the types of apart, or null for an ordinary `case`.
const LocalInfo* Analyzer::caughtErrorCase(const CaseStmt* statement)
{
    auto subject = nodeCast<Identifier>(statement->subject);
    const LocalInfo* local = subject != nullptr ? lookupLocal(subject->name) : nullptr;
    if (local == nullptr || !local->isCaughtError || local->type == types_.error()) {
        return nullptr;
    }
    if (isErrorUnion(local->type)) {
        return local;
    }
    for (const Node* node : statement->entries) {
        if (auto entry = nodeCast<CaseEntry>(node)) {
            for (const Node* label : entry->labels) {
                std::string name = dottedName(label);
                if (!name.empty() && isTypeName(name)) {
                    return local;
                }
            }
        }
    }
    return nullptr;
}

void Analyzer::checkErrorTypeCase(const CaseStmt* statement, const LocalInfo* caught)
{
    const Node* savedSubject = errorCaseSubject_;
    errorCaseSubject_ = statement->subject;
    check(statement->subject, nullptr);
    errorCaseSubject_ = savedSubject;

    const bool several = isErrorUnion(caught->type);
    if (!several && isClass(caught->type)) {
        checkClassCase(statement, caught->type, caught);
        return;
    }
    std::vector<const Type*> types;
    if (several) {
        for (const EnumMemberInfo& member : caught->type->enumInfo->members) {
            types.push_back(member.payload);
        }
    }
    else {
        types.push_back(caught->type);
        model_.singleErrorCases.insert(statement->id);
    }
    const LocalInfo* savedCaught = context_.caught;
    std::string choices = several ? errorTypeList(caught->type) : "a '" + typeName(caught->type) + "'";
    std::vector<bool> covered(types.size(), false);
    // Of the types that are classes, the subclasses the entries took.
    std::vector<ClassCoverage> classes;
    for (const Type* type : types) {
        classes.emplace_back(model_, isClass(type) ? std::vector<const Type*>{type} : std::vector<const Type*>{});
    }
    for (const Node* node : statement->entries) {
        auto entry = nodeCast<CaseEntry>(node);
        if (entry == nullptr) {
            continue;
        }
        std::vector<CaseRange> ranges;
        const Type* named = nullptr;
        for (const Node* label : entry->labels) {
            const Type* labelled = caseLabelType(label);
            if (labelled == types_.error()) {
                continue;
            }
            if (labelled == nullptr) {
                error(label, "sema.caseLabelNotType",
                      "'" + caught->name + "' can be " + choices + ", so each entry of this 'case' names a type; look at its value in a 'case' inside the entry");
                continue;
            }
            bool taken = false;
            const ClassCoverage* takenClass = nullptr;
            bool found = false;
            for (size_t i = 0; i < types.size(); ++i) {
                if (!isClass(types[i]) || !isClass(labelled)) {
                    const bool same = canonical(types[i]) == labelled;
                    taken = taken || (same && covered[i]);
                    if (same && !covered[i]) {
                        covered[i] = true;
                        found = true;
                        ranges.push_back({i, i});
                    }
                    continue;
                }
                const ClassInfo* info = labelled->classInfo;
                const ClassCoverage::Reach reach = classes[i].reach(info);
                takenClass = reach == ClassCoverage::Reach::taken ? &classes[i] : takenClass;
                if (reach == ClassCoverage::Reach::some) {
                    classes[i].take(info);
                    covered[i] = classes[i].describeMissing().empty();
                    found = true;
                    ranges.push_back({i, i, canonical(types[i])->classInfo->isKindOf(info) ? nullptr : info});
                }
            }
            if (found) {
                named = labelled;
            }
            else if (takenClass != nullptr) {
                reportTakenLabel(label, labelled->classInfo, *takenClass);
            }
            else if (taken) {
                error(label, "sema.overlappingCaseLabels", "this case label overlaps an earlier one");
            }
            else {
                error(label, "sema.neverFailsWith", "'" + caught->name + "' is never a '" + typeName(labelled) + "' here; it can be " + choices);
            }
        }
        model_.caseRanges[entry->id] = ranges;
        auto body = nodeCast<BlockLiteral>(entry->body);
        if (body == nullptr) {
            continue;
        }
        beginBranch();
        pushScope(&body->statements);
        if (!body->params.empty() && entry->labels.size() > 1) {
            error(body->params.front(), "sema.invalidCaseBinding", "an entry that names several types binds nothing; give each its own entry");
        }
        if (entry->labels.size() == 1 && (several || !body->params.empty())) {
            // The error as what the entry names: its own `e`, and the entry's binding.
            std::vector<const Type*> known;
            if (ranges.size() == 1 && isClass(named)) {
                known.push_back(types[static_cast<size_t>(ranges.front().low)]);
            }
            BlockInfo* block = newBlockInfo(body, true);
            if (several) {
                const Type* type = named == nullptr ? types_.error() : isClass(named) && named->classInfo->isProtocol && !known.empty() ? known.front() : named;
                LocalInfo* narrowed = declareLocal(caught->name, type, entry->labels.front(), entry->labels.front()->range);
                narrowed->readOnly = true;
                narrowed->nameRange = caught->nameRange;   // written once, as the section's
                block->params.push_back(narrowed);
                if (type != named && named != nullptr) {
                    addFacts({{narrowed, named}});
                }
                context_.caught = context_.caught == caught ? narrowed : context_.caught;
            }
            if (!body->params.empty()) {
                block->params.push_back(bindCaseObject(body, named != nullptr ? named : types_.error(), known));
            }
        }
        checkCaseBody(statement, body->statements);
        context_.caught = savedCaught;
        popScope();
    }

    std::string missing;
    for (size_t i = 0; i < types.size(); ++i) {
        if (!covered[i]) {
            missing += (missing.empty() ? "" : ", ") + (isClass(types[i]) ? classes[i].describeMissing() : typeName(types[i]));
        }
    }
    if (missing.empty()) {
        model_.exhaustiveCases.insert(statement->id);
    }
    if (statement->elseBody != nullptr) {
        beginBranch();
        checkCaseElse(statement);
    }
    else if (!missing.empty()) {
        error(statement, "sema.caseNotExhaustive",
              "this 'case' doesn't cover every type '" + caught->name + "' can be (missing: " + missing + "); add the missing entries or an 'else'");
    }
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
    local->isCaughtError = true;
    if (!literal->params.empty()) {
        model_.localRefs[literal->params[0]->id] = local;
    }
    info->params.push_back(local);
    message->errorLocal = local;
    context_.caught = local;
    checkStatements(literal->statements);
    popScope();
    context_.caught = nullptr;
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
                      recursive.target->selector + "' before its first send in the cycle, or declare '@[fails: " + typeName(recursive.target->failureType) + "]' on it");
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
        if (message->decl == nullptr || message->imported || !isChecked(message->origin)) {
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
            if (message->threadLocal != nullptr) {
                error(message->failureSite != nullptr ? message->failureSite->range : message->decl->selectorRange, "sema.entryCantFail",
                      "@[threadLocal] '" + message->selector + "' gets its first value wherever a thread first uses it, so working it out can't fail; "
                      "handle the failure here, as with 'ifFailed { … }'");
                continue;
            }
            if (message->isMain) {
                entry(message, "is the program's entry point");
                continue;
            }
            if (message->isInterrupt) {
                entry(message, "is an interrupt handler, entered by the CPU");
                continue;
            }
            if (message->externC) {
                entry(message, message->decl->body != nullptr ? "is exported to C" : "is a C function");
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
    // A family stays among classes related by superclasses and protocols. Where all of those are imported, it was
    // settled when their modules were compiled.
    std::unordered_map<const ClassInfo*, const ClassInfo*> related;
    auto relation = [&](const ClassInfo* info) {
        for (auto next = related.find(info); next != related.end() && next->second != info; next = related.find(info)) {
            info = next->second;
        }
        return info;
    };
    for (const auto& info : model_.classes) {
        auto relate = [&](const ClassInfo* other) {
            const ClassInfo* a = relation(info.get());
            const ClassInfo* b = relation(other);
            if (a != b) {
                related[a] = b;
            }
        };
        if (info->superclass != nullptr) {
            relate(info->superclass);
        }
        for (const ClassInfo* protocol : info->protocols) {
            relate(protocol);
        }
    }
    std::unordered_set<const ClassInfo*> own;
    for (const auto& message : model_.messages) {
        if (!message->imported && message->owner != nullptr && !message->isGenerated() && message.get() != message->owner->initializer) {
            own.insert(relation(message->owner));
        }
    }
    for (const auto& owned : model_.messages) {
        MessageInfo* message = owned.get();
        if (message->imported && (message->owner == nullptr || own.count(relation(message->owner)) == 0)) {
            continue;
        }
        const bool isInherited = message->isInstance || message->self != nullptr;
        if (message->owner != nullptr && isInherited && !message->isGenerated() && !message->isInit && !message->isDestroy) {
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
        if (!message->isInstance) {
            unite(message, const_cast<MessageInfo*>(message->overridden));
            continue;
        }
        for (const ClassInfo* base = owner->superclass; base != nullptr && message->failureType != nullptr; base = base->superclass) {
            auto replaced = base->methods.find(message->selector);
            if (replaced != base->methods.end() && replaced->second->accessorField != nullptr) {
                error(message->failureSite != nullptr ? message->failureSite->range : message->decl->selectorRange, "sema.overrideMismatch",
                      "'" + message->selector + "' overrides the accessor of '" + replaced->second->accessorField->owner->name + "'s public field '" +
                          replaced->second->accessorField->name + "', whose senders expect it not to fail; handle the failure here");
                break;
            }
        }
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
            if (!member->failureFixed || member->declaresFailure()) {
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
        // `@[fails: T]` on an ordinary message binds its overrides too.
        const auto binds = [](const MessageInfo* message) { return message->declaresFailure() || (message->imported && message->isOpen); };
        std::unordered_set<const MessageInfo*> violating;
        for (const MessageInfo* member : family) {
            const MessageInfo* declaring = nullptr;
            for (const MessageInfo* each = member->overridden; each != nullptr && declaring == nullptr; each = each->overridden) {
                declaring = binds(each) ? each : nullptr;
            }
            for (const ClassInfo* base = member->owner->superclass; member->isInstance && base != nullptr && declaring == nullptr; base = base->superclass) {
                auto own = base->methods.find(member->selector);
                declaring = own != base->methods.end() && binds(own->second) ? own->second : nullptr;
            }
            if (declaring != nullptr && !failureConforms(member->failureType, declaring->failureType)) {
                violating.insert(member);
                error(site(member), "sema.declaredFailure",
                      "'" + messageName(member) + "' fails with '" + typeName(member->failureType) + "', but '" + messageName(declaring) +
                          "', which it overrides, is " + declaredFailure(declaring));
            }
        }
        const Type* slot = nullptr;
        if (declared != nullptr) {
            slot = declared->failureType;
            for (const MessageInfo* member : family) {
                if (violating.count(member) != 0 || (member->failureFixed && !member->declaresFailure()) || failureConforms(member->failureType, slot)) {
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
                if (member->failureType == nullptr || violating.count(member) != 0) {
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
        // Another module's messages were compiled already, with a slot or without.
        for (const MessageInfo* member : family) {
            if (member->imported && member->slotFailureType != nullptr) {
                slot = member->slotFailureType;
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
