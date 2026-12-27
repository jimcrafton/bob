// Flow narrowing of optional locals (docs/semantics.md "Optionals", design §4.5a).
// After `x <> nil` (or an exit on `x = nil`), a read of the local `x` has the value's
// type. The state is the set of narrowed locals at the point being checked; it only
// ever loses entries to assignments and closures, and gains them from conditions and
// assignments of values, so a construct whose parts may or may not run ends with what
// holds on every way through it.

#include "analyzerInternal.h"

namespace bob::sema::detail {

namespace {

using NarrowSet = std::unordered_set<const LocalInfo*>;

void collectAssignedNames(const Node* node, std::unordered_set<std::string>& names)
{
    if (node == nullptr) {
        return;
    }
    if (auto assignment = nodeCast<Assignment>(node)) {
        if (auto target = nodeCast<Identifier>(assignment->target)) {
            names.insert(target->name);
        }
    }
    for (const ChildRef& child : childrenOf(node)) {
        collectAssignedNames(child.node, names);
    }
}

void collectAddressedNames(const Node* node, std::unordered_set<std::string>& names)
{
    if (node == nullptr) {
        return;
    }
    if (auto send = nodeCast<UnarySend>(node); send != nullptr && send->selector == "address") {
        if (auto target = nodeCast<Identifier>(send->receiver)) {
            names.insert(target->name);
        }
    }
    for (const ChildRef& child : childrenOf(node)) {
        collectAddressedNames(child.node, names);
    }
}

NarrowSet intersect(const NarrowSet& a, const NarrowSet& b)
{
    NarrowSet out;
    for (const LocalInfo* local : a) {
        if (b.count(local) != 0) {
            out.insert(local);
        }
    }
    return out;
}

void eraseNames(NarrowSet& set, const std::unordered_set<std::string>& names)
{
    for (auto it = set.begin(); it != set.end();) {
        if (names.count((*it)->name) != 0) {
            it = set.erase(it);
        }
        else {
            ++it;
        }
    }
}

const Node* unwrapAttributes(const Node* node)
{
    while (auto attributed = nodeCast<AttributedExpr>(node)) {
        node = attributed->expression;
    }
    return node;
}

}

bool Analyzer::narrowable(const LocalInfo* local) const
{
    return local != nullptr && isOptional(local->type) && local->ownership == Ownership::strong &&
           context_.neverNarrow.count(local->name) == 0;
}

void Analyzer::beginNarrowingMessage(const Node* body)
{
    context_.narrowed.clear();
    context_.branchStarts.clear();
    collectAddressedNames(body, context_.neverNarrow);
}

void Analyzer::addFacts(const std::vector<const LocalInfo*>& facts)
{
    for (const LocalInfo* local : facts) {
        if (narrowable(local)) {
            context_.narrowed.insert(local);
        }
    }
}

void Analyzer::killAssignedIn(const Node* node)
{
    std::unordered_set<std::string> names;
    collectAssignedNames(node, names);
    eraseNames(context_.narrowed, names);
}

// Each inlined block of a send starts from the state before the send, so what one
// branch learns never reaches its sibling (`ifTrue:ifFalse:`, `ifNil:ifNotNil:`, case
// entries). That state already lacks every local assigned anywhere in the send.
void Analyzer::beginBranch()
{
    if (!context_.branchStarts.empty()) {
        context_.narrowed = context_.branchStarts.back();
    }
}

void Analyzer::noteAssignment(const LocalInfo* local, const Type* valueType)
{
    bool value = valueType != nullptr && valueType != types_.error() && valueType->kind != TypeKind::nilType && !isOptional(valueType);
    if (value && narrowable(local)) {
        context_.narrowed.insert(local);
    }
    else {
        context_.narrowed.erase(local);
    }
}

NarrowFacts Analyzer::narrowFacts(const Node* condition) const
{
    NarrowFacts facts;
    condition = unwrapAttributes(condition);
    if (auto send = nodeCast<UnarySend>(condition)) {
        const SendInfo* info = model_.sendOf(send);
        if ((send->selector == "isFalse" || send->selector == "not") && model_.typeOf(send->receiver) == types_.boolType() && info != nullptr) {
            NarrowFacts inner = narrowFacts(send->receiver);
            facts.whenTrue = std::move(inner.whenFalse);
            facts.whenFalse = std::move(inner.whenTrue);
        }
        return facts;
    }
    auto send = nodeCast<BinarySend>(condition);
    if (send == nullptr) {
        return facts;
    }
    const SendInfo* info = model_.sendOf(send);
    if (info == nullptr) {
        return facts;
    }
    if (info->kind == SendKind::logicalAnd || info->kind == SendKind::logicalOr) {
        NarrowFacts left = narrowFacts(send->receiver);
        NarrowFacts right = narrowFacts(send->argument);
        auto& joined = info->kind == SendKind::logicalAnd ? facts.whenTrue : facts.whenFalse;
        auto& leftSide = info->kind == SendKind::logicalAnd ? left.whenTrue : left.whenFalse;
        auto& rightSide = info->kind == SendKind::logicalAnd ? right.whenTrue : right.whenFalse;
        joined = std::move(leftSide);
        joined.insert(joined.end(), rightSide.begin(), rightSide.end());
        return facts;
    }
    if ((send->selector != "=" && send->selector != "<>") ||
        (info->kind != SendKind::referenceCompare && info->kind != SendKind::optionalCompare)) {
        return facts;
    }
    const Node* left = unwrapAttributes(send->receiver);
    const Node* right = unwrapAttributes(send->argument);
    const Node* operand = left->kind == NodeKind::nilLiteral ? right : right->kind == NodeKind::nilLiteral ? left : nullptr;
    if (operand == nullptr || operand->kind != NodeKind::identifier) {
        return facts;
    }
    const LocalInfo* local = model_.localOf(operand);
    if (local == nullptr) {
        return facts;
    }
    (send->selector == "<>" ? facts.whenTrue : facts.whenFalse).push_back(local);
    return facts;
}

bool Analyzer::leavesPath(const std::vector<Node*>& statements) const
{
    for (const Node* statement : statements) {
        if (leavesPath(statement)) {
            return true;
        }
    }
    return false;
}

bool Analyzer::leavesPath(const Node* statement) const
{
    if (statement == nullptr) {
        return false;
    }
    switch (statement->kind) {
    case NodeKind::breakStmt:
    case NodeKind::continueStmt:
        return true;
    case NodeKind::statementGroup:
        return leavesPath(static_cast<const StatementGroup*>(statement)->statements);
    case NodeKind::ifStmt: {
        auto ifStmt = static_cast<const IfStmt*>(statement);
        return ifStmt->elseBody != nullptr && leavesPath(ifStmt->thenBody) && leavesPath(ifStmt->elseBody);
    }
    default:
        return alwaysReturns(statement);
    }
}

void Analyzer::checkIfStatement(const IfStmt* statement)
{
    checkCondition(statement->condition, "if");
    NarrowFacts facts = narrowFacts(statement->condition);
    NarrowSet before = context_.narrowed;

    addFacts(facts.whenTrue);
    checkGroup(statement->thenBody);
    NarrowSet afterThen = std::move(context_.narrowed);
    bool thenLeaves = leavesPath(statement->thenBody);

    context_.narrowed = before;
    addFacts(facts.whenFalse);
    bool elseLeaves = false;
    if (statement->elseBody != nullptr && statement->elseBody->kind == NodeKind::ifStmt) {
        checkStatement(statement->elseBody);
        elseLeaves = leavesPath(statement->elseBody);
    }
    else if (statement->elseBody != nullptr) {
        checkGroup(statement->elseBody);
        elseLeaves = leavesPath(statement->elseBody);
    }
    NarrowSet afterElse = std::move(context_.narrowed);

    if (thenLeaves && elseLeaves) {
        context_.narrowed = intersect(before, intersect(afterThen, afterElse));
    }
    else if (thenLeaves) {
        context_.narrowed = std::move(afterElse);
    }
    else if (elseLeaves) {
        context_.narrowed = std::move(afterThen);
    }
    else {
        context_.narrowed = intersect(afterThen, afterElse);
    }
}

// `if c { a } else { b }` as a value (D17): the condition narrows into each arm, as for the
// statement; the arms give one type together.
const Type* Analyzer::checkIfExpression(const IfExpr* expression, const Type* expected)
{
    killAssignedIn(expression);
    checkCondition(expression->condition, "if");
    NarrowFacts facts = narrowFacts(expression->condition);
    NarrowSet before = context_.narrowed;
    addFacts(facts.whenTrue);
    const Type* thenType = checkValueArm(expression->thenValue, expected);
    context_.narrowed = before;
    addFacts(facts.whenFalse);
    const Type* elseType = checkValueArm(expression->elseValue, expected);
    context_.narrowed = before;
    return armsType(expression, {{expression->thenValue, thenType}, {expression->elseValue, elseType}}, expected, "if");
}

// `case s of { … } else { … }` as a value (D17): checked by the case statement's rules, with
// each entry's body (and the else) taken as one arm's value.
const Type* Analyzer::checkCaseExpression(const CaseExpr* expression, const Type* expected)
{
    CaseValue value;
    value.statement = expression->cases;
    value.expected = expected;
    CaseValue* saved = caseValue_;
    caseValue_ = &value;
    killAssignedIn(expression);
    NarrowSet entry = context_.narrowed;
    context_.branchStarts.push_back(entry);
    checkCase(expression->cases);
    context_.branchStarts.pop_back();
    context_.narrowed = entry;
    caseValue_ = saved;
    return armsType(expression, value.arms, expected, "case");
}

void Analyzer::checkCaseBody(const CaseStmt* statement, const std::vector<Node*>& statements)
{
    if (caseValue_ == nullptr || caseValue_->statement != statement) {
        checkStatements(statements);
        return;
    }
    CaseValue* value = caseValue_;
    caseValue_ = nullptr;
    value->arms.push_back({statements.front(), checkValueArm(statements.front(), value->expected)});
    caseValue_ = value;
}

void Analyzer::checkCaseElse(const CaseStmt* statement)
{
    if (caseValue_ == nullptr || caseValue_->statement != statement) {
        checkGroup(statement->elseBody);
        return;
    }
    CaseValue* value = caseValue_;
    caseValue_ = nullptr;
    value->arms.push_back({statement->elseBody, checkValueArm(statement->elseBody, value->expected)});
    caseValue_ = value;
}

const Type* Analyzer::checkValueArm(const Node* arm, const Type* expected)
{
    if (arm->kind == NodeKind::failStmt) {
        checkStatement(arm);
        return nullptr;
    }
    return check(arm, expected);
}

const Type* Analyzer::armsType(const Node* at, const std::vector<std::pair<const Node*, const Type*>>& arms, const Type* expected,
                               const char* what)
{
    std::vector<std::pair<const Node*, const Type*>> giving;
    for (const auto& arm : arms) {
        if (arm.second == types_.error()) {
            return types_.error();
        }
        if (arm.second == nullptr) {
            continue;
        }
        if (arm.second->kind != TypeKind::nilType && (!isValueType(arm.second) || arm.second->kind == TypeKind::voidType)) {
            error(arm.first, "sema.armValue",
                  std::string("this arm gives no value ('") + typeName(arm.second) + "'); every arm of an '" + what + "' expression gives one");
            return types_.error();
        }
        giving.push_back(arm);
    }
    if (giving.empty()) {
        error(at, "sema.armValue", std::string("every arm fails, so this '") + what + "' never gives a value; write the 'fail' as a statement");
        return types_.error();
    }
    // Given a type to produce, the arms only have to fit it (`x: Node? := if c { nil } else { n }`).
    if (expected != nullptr && isValueType(expected) && !expected->pending) {
        const bool isSelf = isSelfType(expected);
        bool fit = true;
        for (const auto& arm : giving) {
            fit = fit && canWiden(arm.second, expected) && (!isSelf || isSelfType(arm.second) || arm.second->kind == TypeKind::nilType);
        }
        if (fit) {
            return isSelf ? expected : canonical(expected);
        }
    }
    const Type* result = giving.front().second;
    for (size_t i = 1; i < giving.size() && result != nullptr; ++i) {
        const Type* next = giving[i].second;
        const Type* common = commonType(result, next);
        if (common == nullptr && result->kind == TypeKind::nilType && isReference(canonical(next))) {
            common = types_.optionalOf(next);
        }
        else if (common == nullptr && next->kind == TypeKind::nilType && isReference(canonical(result))) {
            common = types_.optionalOf(result);
        }
        if (common == nullptr) {
            error(giving[i].first, "sema.typeMismatch",
                  std::string("the arms of this '") + what + "' give a '" + typeName(result) + "' and a '" + typeName(next) +
                      "', which have no common type");
            return types_.error();
        }
        result = common;
    }
    if (result->kind == TypeKind::nilType) {
        error(at, "sema.cannotInfer", std::string("every arm of this '") + what + "' is 'nil', which alone has no type; give it a typed value");
        return types_.error();
    }
    return result;
}

// A loop's body may run again after any of its statements, so nothing assigned anywhere
// in the loop stays narrowed inside it; the body starts from that state each time.
void Analyzer::checkLoopStatement(const Node* statement)
{
    killAssignedIn(statement);
    NarrowSet entry = context_.narrowed;
    if (auto whileStmt = nodeCast<WhileStmt>(statement)) {
        checkCondition(whileStmt->condition, "while");
        NarrowFacts facts = narrowFacts(whileStmt->condition);
        addFacts(facts.whenTrue);
        ++context_.loopDepth;
        checkGroup(whileStmt->body);
        --context_.loopDepth;
        context_.narrowed = entry;
        if (!breaksOut(whileStmt->body, 0)) {
            addFacts(facts.whenFalse);
        }
        return;
    }
    if (auto forStmt = nodeCast<ForStmt>(statement)) {
        checkFor(forStmt);
    }
    else if (auto loopStmt = nodeCast<LoopStmt>(statement)) {
        ++context_.loopDepth;
        checkGroup(loopStmt->body);
        --context_.loopDepth;
    }
    context_.narrowed = entry;
}

// `a and b` checks b knowing a is true; `a or b`, knowing a is false.
const Type* Analyzer::checkLogical(const BinarySend* send, const std::string& op)
{
    NarrowFacts facts = narrowFacts(send->receiver);
    NarrowSet before = context_.narrowed;
    addFacts(op == "and" ? facts.whenTrue : op == "or" ? facts.whenFalse : std::vector<const LocalInfo*>{});
    const Type* right = check(send->argument, types_.boolType());
    context_.narrowed = intersect(before, context_.narrowed);
    return right;
}

// A block that runs as its own function may run at any later time, so it only sees
// narrowed parameters (they're read-only), and a local it assigns is never narrowed
// again in this message: any send from here on could run the block.
void Analyzer::closeClosure(const BlockLiteral* block)
{
    std::unordered_set<std::string> names;
    collectAssignedNames(block, names);
    eraseNames(context_.narrowed, names);
    for (auto& start : context_.branchStarts) {
        eraseNames(start, names);
    }
    context_.neverNarrow.insert(names.begin(), names.end());
}

const Type* Analyzer::checkKeyword(const KeywordSend* send, const Type* expected)
{
    bool blocks = false;
    for (const Node* argument : send->arguments) {
        blocks = blocks || argument->kind == NodeKind::blockLiteral;
    }
    const std::string& selector = send->selector;
    bool nilForm = selector == "ifNil:" || selector == "ifNotNil:" || selector == "ifNil:ifNotNil:" || selector == "ifNotNil:ifNil:";
    const Node* savedRead = unnarrowedRead_;
    if (nilForm) {
        unnarrowedRead_ = unwrapAttributes(send->receiver);
    }
    if (!blocks) {
        const Type* result = checkKeywordSend(send, expected);
        unnarrowedRead_ = savedRead;
        return result;
    }
    killAssignedIn(send);
    NarrowSet entry = context_.narrowed;
    context_.branchStarts.push_back(entry);
    const Type* result = checkKeywordSend(send, expected);
    context_.branchStarts.pop_back();
    context_.narrowed = intersect(entry, context_.narrowed);
    unnarrowedRead_ = savedRead;
    return result;
}

}
