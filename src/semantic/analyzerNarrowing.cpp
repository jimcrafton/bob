// Flow narrowing of locals (docs/semantics.md "Flow narrowing", design §4.5a).
// After `x <> nil` (or an exit on `x = nil`), a read of the local `x` has the value's
// type; after `x supports: Barker`, it can be used as a Barker too. The state is the set of narrowed locals at the point being checked; it only
// ever loses entries to assignments and closures, and gains them from conditions and
// assignments of values, so a construct whose parts may or may not run ends with what
// holds on every way through it.

#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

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

bool isImplied(const Type* type, const std::vector<const Type*>& by)
{
    return std::any_of(by.begin(), by.end(), [&](const Type* each) { return canWiden(each, type); });
}

void addImplied(std::vector<const Type*>& out, const std::vector<const Type*>& types, const std::vector<const Type*>& by)
{
    for (const Type* type : types) {
        if (isImplied(type, by) && std::find(out.begin(), out.end(), type) == out.end()) {
            out.push_back(type);
        }
    }
}

// Everything the object is known to be, without what another entry says already: its class first,
// then the protocols.
std::vector<const Type*> knownTypes(const Type* type, const std::vector<const Type*>& supports)
{
    std::vector<const Type*> known{type};
    for (const Type* each : supports) {
        if (isImplied(each, known)) {
            continue;
        }
        known.erase(std::remove_if(known.begin(), known.end(), [&](const Type* old) { return canWiden(each, old); }), known.end());
        known.push_back(each);
    }
    std::stable_partition(known.begin(), known.end(), [](const Type* each) { return !canonical(each)->classInfo->isProtocol; });
    return known;
}

NarrowSet intersect(const NarrowSet& a, const NarrowSet& b)
{
    NarrowSet out;
    for (const auto& [local, supports] : a) {
        auto other = b.find(local);
        if (other == b.end()) {
            continue;
        }
        std::vector<const Type*> both;
        addImplied(both, supports, other->second);
        addImplied(both, other->second, supports);
        if (!both.empty() || isOptional(local->type)) {
            out.emplace(local, std::move(both));
        }
    }
    return out;
}

void eraseNames(NarrowSet& set, const std::unordered_set<std::string>& names)
{
    for (auto it = set.begin(); it != set.end();) {
        if (names.count(it->first->name) != 0) {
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
    return local != nullptr && (isOptional(local->type) || isClass(local->type)) && local->ownership == Ownership::strong &&
           context_.neverNarrow.count(local->name) == 0;
}

void Analyzer::beginNarrowingMessage(const Node* body)
{
    context_.narrowed.clear();
    context_.branchStarts.clear();
    collectAddressedNames(body, context_.neverNarrow);
}

void Analyzer::addFacts(const std::vector<NarrowFact>& facts)
{
    for (const NarrowFact& fact : facts) {
        if (!narrowable(fact.local)) {
            continue;
        }
        std::vector<const Type*>& supports = context_.narrowed[fact.local];
        if (fact.supports != nullptr && !isImplied(fact.supports, supports)) {
            supports.push_back(fact.supports);
        }
    }
}

const Type* Analyzer::readLocal(const Node* read, const LocalInfo* local, const Type* expected)
{
    model_.narrowedReads.erase(read->id);
    model_.supportedReads.erase(read->id);
    auto narrowed = context_.narrowed.find(local);
    if (read == unnarrowedRead_ || narrowed == context_.narrowed.end()) {
        return local->type;
    }
    const Type* type = local->type;
    if (isOptional(type)) {
        model_.narrowedReads.insert(read->id);
        type = canonical(type)->inner;
    }
    if (narrowed->second.empty() || !isClass(type)) {
        return type;
    }
    const std::vector<const Type*> known = knownTypes(type, narrowed->second);
    model_.supportedReads[read->id] = known;
    if (read == readReceiver_) {
        auto found = std::find_if(known.begin(), known.end(), [&](const Type* each) { return understands(each, *readSelector_); });
        return found != known.end() ? *found : known.front();
    }
    auto fitting = expected != nullptr ? std::find_if(known.begin(), known.end(), [&](const Type* each) { return canWiden(each, expected); }) : known.end();
    return fitting != known.end() ? *fitting : known.front();
}

bool Analyzer::understands(const Type* type, const std::string& selector) const
{
    const ClassInfo* info = canonical(type)->classInfo;
    if (info->lookup(selector) != nullptr || extensionMessage(type, selector) != nullptr) {
        return true;
    }
    if (const auto blank = blankMessages_.find(canonical(type)); blank != blankMessages_.end()) {
        const auto isAsked = [&](const RequiredMessage& required) { return required.decl->selector == selector; };
        if (std::any_of(blank->second.begin(), blank->second.end(), isAsked)) {
            return true;
        }
    }
    const FieldInfo* field = info->isProtocol ? nullptr : info->field(isSetterSelector(selector) ? setterField(selector) : selector);
    return field != nullptr && (isSetterSelector(selector) ? canSetField(field, readReceiver_) : field->isPublic || canAccessField(field, readReceiver_));
}

// `supports:` is a keyword message, so an `and` or `or` beside it belongs to its receiver or its argument.
bool Analyzer::reportLooseSupports(const KeywordSend* send)
{
    const auto loose = [](const Node* node) {
        auto binary = nodeCast<BinarySend>(node);
        const bool joins = binary != nullptr && (binary->selector == "and" || binary->selector == "or" || binary->selector == "xor");
        return joins && !binary->parenthesized ? binary : nullptr;
    };
    const BinarySend* before = loose(send->receiver);
    const BinarySend* after = loose(send->arguments.front());
    const Node* first = send->arguments.front();
    while (auto binary = loose(first)) {
        first = binary->receiver;
    }
    const std::string name = isTypeMessage(first) ? "…" : dottedName(first);
    if ((before == nullptr && after == nullptr) || !namesType(first)) {
        return false;
    }
    const uint32_t begin = before != nullptr ? before->argument->range.begin : send->range.begin;
    const std::string joining = before != nullptr ? before->selector : after->selector;
    const uint32_t firstEnd = first->range.end + (isTypeMessage(first) ? 1 : 0);   // its own ')'
    diagnostics_.error(send->range, "sema.supportsNeedsParentheses",
                       "'" + joining + "' binds tighter than a keyword message, so the test needs parentheses: '" +
                           (before != nullptr ? "… " + joining + " (x supports: " + name + ")" : "(x supports: " + name + ") " + joining + " …") + "'",
                       {FixIt{{begin, begin}, "("}, FixIt{{firstEnd, firstEnd}, ")"}});
    return true;
}

const Type* Analyzer::checkSupports(const KeywordSend* send, const Type* receiver)
{
    const Node* label = send->arguments.front();
    const bool isObject = isClass(receiver);
    const bool isClassItself = canonical(receiver)->kind == TypeKind::classObject || (receiver->kind == TypeKind::meta && isClass(receiver->instance));
    const bool isOptionalObject = isOptional(receiver) && isClass(canonical(receiver)->inner);
    if (!isObject && !isClassItself && !isOptionalObject) {
        return nullptr;
    }
    const std::string name = dottedName(label);
    typeNames_.insert(label);
    const Type* meta = check(label, nullptr);
    if (meta == types_.error()) {
        return types_.error();
    }
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    if (isClassItself) {
        error(selectorRange, "sema.unknownMessage", "'supports:' asks an object; for a class, use 'isKindOf:'");
        return types_.error();
    }
    if (isOptionalObject) {
        const std::string subject = dottedName(send->receiver).empty() ? "x" : dottedName(send->receiver);
        error(selectorRange, "sema.optionalReceiver",
              "the receiver is a '" + receiver->name + "' and may be nil; check that first: '" + subject + " <> nil and (" + subject + " supports: " +
                  (name.empty() ? "…" : name) + ")'");
        return types_.error();
    }
    if (meta->kind != TypeKind::meta || !isClass(meta->instance)) {
        error(label, "sema.supportsType", "'supports:' takes the name of a class or a protocol");
        return types_.error();
    }
    const Type* wanted = canonical(meta->instance);
    std::vector<const Type*> known{receiver};
    if (auto reads = model_.supportedReads.find(send->receiver->id); reads != model_.supportedReads.end()) {
        known = reads->second;
    }
    if (isImplied(wanted, known) && !isInFilledCopy()) {
        const Type* because = *std::find_if(known.begin(), known.end(), [&](const Type* each) { return canWiden(each, wanted); });
        error(send, "sema.alwaysSupports",
              because == wanted ? "this is always true: it's known to be a '" + typeName(wanted) + "' here"
                                : "this is always true: every '" + typeName(because) + "' is a '" + typeName(wanted) + "'");
        return types_.error();
    }
    const ClassCoverage coverage(model_, known);
    if (coverage.reach(wanted->classInfo) == ClassCoverage::Reach::never && !isInFilledCopy()) {
        error(send, "sema.neverSupports", "this is always false: no " + coverage.describeKnown() + " is a '" + typeName(wanted) + "'" +
              (wanted->classInfo->isAbstract() ? "; " + abstractText(wanted->classInfo) + ", and no class below it can be constructed" : ""));
        return types_.error();
    }
    addSend(send, SendKind::objectSupports, send->selector, receiver, types_.boolType());
    model_.sends[send->id].classInfo = wanted->classInfo;
    return types_.boolType();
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

// What a `defer` body may rely on: the facts where it's written, except about locals that a
// later statement of its scope (another `defer` included) assigns.
NarrowSet Analyzer::factsAtScopeEnd(const DeferStmt* statement) const
{
    NarrowSet facts = context_.narrowed;
    if (facts.empty()) {
        return facts;
    }
    const std::vector<Node*>* statements = context_.statements;
    if (statements == nullptr) {
        return {};
    }
    auto later = std::find(statements->begin(), statements->end(), statement);
    if (later == statements->end()) {
        return {};
    }
    std::unordered_set<std::string> names;
    for (++later; later != statements->end(); ++later) {
        collectAssignedNames(*later, names);
    }
    eraseNames(facts, names);
    return facts;
}

void Analyzer::noteAssignment(const LocalInfo* local, const Type* valueType, const Node* value)
{
    std::vector<const Type*> supports;
    const Node* source = value != nullptr ? unwrapAttributes(value) : nullptr;
    if (auto reads = source != nullptr ? model_.supportedReads.find(source->id) : model_.supportedReads.end(); reads != model_.supportedReads.end()) {
        supports = reads->second;
    }
    const bool holdsValue = valueType != nullptr && valueType != types_.error() && valueType->kind != TypeKind::nilType && !isOptional(valueType);
    context_.narrowed.erase(local);
    if (holdsValue && narrowable(local) && (isOptional(local->type) || !supports.empty())) {
        context_.narrowed.emplace(local, std::move(supports));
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
    if (auto test = nodeCast<KeywordSend>(condition)) {
        const SendInfo* info = model_.sendOf(test);
        const Node* tested = unwrapAttributes(test->receiver);
        if (info != nullptr && info->kind == SendKind::objectSupports && (tested->kind == NodeKind::identifier || tested->kind == NodeKind::selfExpr)) {
            if (const LocalInfo* local = model_.localOf(tested)) {
                facts.whenTrue.push_back({local, info->classInfo->type});
            }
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
    (send->selector == "<>" ? facts.whenTrue : facts.whenFalse).push_back({local, nullptr});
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
    const std::optional<bool> decided = decideCondition(statement->condition);
    NarrowFacts facts = narrowFacts(statement->condition);
    NarrowSet before = context_.narrowed;

    addFacts(facts.whenTrue);
    {
        UnusedSide side(*this, statement->thenBody, decided == false, statement->condition);
        checkGroup(statement->thenBody);
    }
    NarrowSet afterThen = std::move(context_.narrowed);
    bool thenLeaves = leavesPath(statement->thenBody);

    context_.narrowed = before;
    addFacts(facts.whenFalse);
    bool elseLeaves = false;
    if (statement->elseBody != nullptr) {
        UnusedSide side(*this, statement->elseBody, decided == true, statement->condition);
        if (statement->elseBody->kind == NodeKind::ifStmt) {
            checkStatement(statement->elseBody);
        }
        else {
            checkGroup(statement->elseBody);
        }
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
    const std::optional<bool> decided = decideCondition(expression->condition);
    NarrowFacts facts = narrowFacts(expression->condition);
    NarrowSet before = context_.narrowed;
    const auto arm = [&](const Node* value, bool isUnused) {
        UnusedSide side(*this, value, isUnused, expression->condition);
        return checkValueArm(value, expected);
    };
    addFacts(facts.whenTrue);
    const Type* thenType = arm(expression->thenValue, decided == false);
    context_.narrowed = before;
    addFacts(facts.whenFalse);
    const Type* elseType = arm(expression->elseValue, decided == true);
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
            for (const auto& arm : giving) {
                noteExecutorLoss(arm.first, arm.second, expected);
            }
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
    for (const auto& arm : giving) {
        noteExecutorLoss(arm.first, arm.second, result);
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
    addFacts(op == "and" ? facts.whenTrue : op == "or" ? facts.whenFalse : std::vector<NarrowFact>{});
    const std::optional<bool> decided = op == "xor" ? std::nullopt : decideCondition(send->receiver);
    UnusedSide side(*this, send->argument, decided && *decided == (op == "or"), send->receiver);
    const Type* right = check(send->argument, types_.boolType());
    context_.narrowed = intersect(before, context_.narrowed);
    return right;
}

// A block that runs as its own function may run at any later time, so it only sees
// narrowed parameters (they're read-only), and a local it assigns is never narrowed
// again in this message: any send from here on could run the block. The same goes for what a
// `defer` body assigns, which happens when its scope ends.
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
