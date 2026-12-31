// `sema.alwaysTraps`: constant expressions that can only trap (docs/semantics.md "Constant expressions that must trap").
// Runs when the unit has no errors.

#include "analyzerInternal.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace bob::sema::detail {

namespace {

// A whole number of up to 64 bits and a sign; `isHuge` when it takes more, and then only the sign means anything.
struct Whole {
    bool isNegative = false;
    uint64_t magnitude = 0;
    bool isHuge = false;
};

Whole whole(bool isNegative, uint64_t magnitude, bool isHuge = false)
{
    return {isNegative && (magnitude != 0 || isHuge), magnitude, isHuge};
}

uint64_t bitsOf(const Whole& value) { return value.isNegative ? ~value.magnitude + 1 : value.magnitude; }

Whole fromBits(uint64_t bits, const Type* type)
{
    if (type->bits < 64) {
        bits &= (uint64_t{1} << type->bits) - 1;
    }
    if (type->isSigned && (bits >> (type->bits - 1)) != 0) {
        if (type->bits < 64) {
            bits |= ~((uint64_t{1} << type->bits) - 1);
        }
        return whole(true, ~bits + 1);
    }
    return whole(false, bits);
}

Whole negated(const Whole& value) { return whole(!value.isNegative, value.magnitude); }

Whole added(const Whole& a, const Whole& b)
{
    if (a.isNegative == b.isNegative) {
        const uint64_t sum = a.magnitude + b.magnitude;
        return whole(a.isNegative, sum, sum < a.magnitude);
    }
    return a.magnitude >= b.magnitude ? whole(a.isNegative, a.magnitude - b.magnitude) : whole(b.isNegative, b.magnitude - a.magnitude);
}

Whole multiplied(const Whole& a, const Whole& b)
{
    const bool isHuge = a.magnitude != 0 && b.magnitude > UINT64_MAX / a.magnitude;
    return whole(a.isNegative != b.isNegative, a.magnitude * b.magnitude, isHuge);
}

int compared(const Whole& a, const Whole& b)
{
    if (a.isNegative != b.isNegative) {
        return a.isNegative ? -1 : 1;
    }
    const int size = a.magnitude < b.magnitude ? -1 : a.magnitude > b.magnitude ? 1 : 0;
    return a.isNegative ? -size : size;
}

bool isInside(const Whole& value, int64_t low, int64_t high)
{
    const auto signedWhole = [](int64_t n) { return n < 0 ? whole(true, ~static_cast<uint64_t>(n) + 1) : whole(false, static_cast<uint64_t>(n)); };
    return compared(value, signedWhole(low)) >= 0 && compared(value, signedWhole(high)) <= 0;
}

struct Value {
    enum class Kind : uint8_t {
        running,    // known only when the program runs
        hidden,     // constant, but not worked out here
        integer,
        real,
        boolean,
        member,     // of an enum: `integer` is its ordinal
        other,      // a literal of another type
    } kind = Kind::running;
    Whole integer;
    double real = 0.0;
    bool boolean = false;
    std::string problem;    // why working it out traps; its kind is `hidden` then

    bool isKnown() const { return kind != Kind::running && kind != Kind::hidden; }
    bool isWhole() const { return kind == Kind::integer; }
};

Value hiddenValue() { return {Value::Kind::hidden}; }
Value booleanValue(bool value) { return {Value::Kind::boolean, {}, 0.0, value}; }
Value realValue(double value) { return {Value::Kind::real, {}, value}; }
Value trapping(std::string why) { return {Value::Kind::hidden, {}, 0.0, false, std::move(why)}; }

std::string textOf(const Whole& value) { return (value.isNegative ? "-" : "") + std::to_string(value.magnitude); }

template <typename T>
bool ordered(const std::string& op, const T& a, const T& b)
{
    return op == "=" ? a == b : op == "<>" ? a != b : op == "<" ? a < b : op == "<=" ? a <= b : op == ">" ? a > b : a >= b;
}

class ConstantTraps {
public:
    ConstantTraps(const SemanticModel& model, const std::unordered_map<const Node*, const Type*>& conversions,
                  const std::unordered_map<const Node*, const FieldInfo*>& bitFields, std::function<bool(const ConstantInfo*)> isBlank,
                  std::function<void(const Node*, const std::string&)> report)
        : model_(model), conversions_(conversions), bitFields_(bitFields), isBlank_(std::move(isBlank)), report_(std::move(report))
    {
    }

    // Whether the code after `node` may be out of reach because of what a constant is.
    bool visit(const Node* node)
    {
        if (node == nullptr) {
            return false;
        }
        switch (node->kind) {
        case NodeKind::genericDecl:   // looked at once, with its own blanks (Analyzer::finishBlockCheck)
            return false;
        case NodeKind::returnStmt:
        case NodeKind::failStmt:
        case NodeKind::breakStmt:
        case NodeKind::continueStmt:
            visitChildren(node);
            return true;
        case NodeKind::statementGroup:
            return visitStatements(static_cast<const StatementGroup*>(node)->statements);
        case NodeKind::blockLiteral:
            visitStatements(static_cast<const BlockLiteral*>(node)->statements);
            return false;
        case NodeKind::ifStmt: {
            auto statement = static_cast<const IfStmt*>(node);
            return visitChoice(statement->condition, statement->thenBody, statement->elseBody);
        }
        case NodeKind::ifExpr: {
            auto expression = static_cast<const IfExpr*>(node);
            visitChoice(expression->condition, expression->thenValue, expression->elseValue);
            break;
        }
        case NodeKind::whileStmt: {
            auto statement = static_cast<const WhileStmt*>(node);
            visit(statement->condition);
            if (mayBe(statement->condition, true)) {
                visit(statement->body);
            }
            return false;
        }
        case NodeKind::forStmt: {
            auto statement = static_cast<const ForStmt*>(node);
            visit(statement->iterable);
            auto interval = nodeCast<KeywordSend>(statement->iterable);
            const SendInfo* send = interval != nullptr ? model_.sendOf(interval) : nullptr;
            if (send == nullptr || send->kind != SendKind::interval || mayRepeat(interval->receiver, interval->arguments[0])) {
                visit(statement->body);
            }
            return false;
        }
        case NodeKind::caseStmt: {
            auto statement = static_cast<const CaseStmt*>(node);
            visit(statement->subject);
            if (auto decided = model_.decidedCases.find(statement->id); decided != model_.decidedCases.end()) {
                visit(decided->second != nullptr ? decided->second->body : statement->elseBody);
                return false;
            }
            if (evaluate(statement->subject).kind == Value::Kind::running) {
                for (const Node* entry : statement->entries) {
                    visit(static_cast<const CaseEntry*>(entry)->body);
                }
                visit(statement->elseBody);
            }
            return false;
        }
        case NodeKind::unarySend:
        case NodeKind::binarySend:
        case NodeKind::keywordSend:
            visitSend(node);
            break;
        default:
            visitChildren(node);
            break;
        }
        checkStored(node);
        return false;
    }

private:
    void visitChildren(const Node* node)
    {
        for (const ChildRef& child : childrenOf(node)) {
            visit(child.node);
        }
    }

    bool visitStatements(const std::vector<Node*>& statements)
    {
        for (const Node* statement : statements) {
            if (visit(statement)) {
                return true;
            }
        }
        return false;
    }

    bool visitChoice(const Node* condition, const Node* whenTrue, const Node* whenFalse)
    {
        visit(condition);
        if (const SemanticModel::DecidedCondition* decided = model_.decidedCondition(condition)) {
            return visit(decided->value ? whenTrue : whenFalse);
        }
        const Value value = evaluate(condition);
        if (value.kind == Value::Kind::boolean) {
            return visit(value.boolean ? whenTrue : whenFalse);
        }
        if (value.kind == Value::Kind::hidden) {
            return mayLeave(whenTrue) || mayLeave(whenFalse);
        }
        const bool trueLeaves = visit(whenTrue);
        const bool falseLeaves = visit(whenFalse);
        return trueLeaves && falseLeaves;
    }

    bool mayLeave(const Node* node) const
    {
        if (node == nullptr || node->kind == NodeKind::blockLiteral) {
            return false;
        }
        if (node->kind == NodeKind::returnStmt || node->kind == NodeKind::failStmt || node->kind == NodeKind::breakStmt || node->kind == NodeKind::continueStmt) {
            return true;
        }
        for (const ChildRef& child : childrenOf(node)) {
            if (mayLeave(child.node)) {
                return true;
            }
        }
        return false;
    }

    // Whether a condition can be `wanted` as far as its constants say.
    bool mayBe(const Node* condition, bool wanted)
    {
        if (const SemanticModel::DecidedCondition* decided = model_.decidedCondition(condition)) {
            return decided->value == wanted;
        }
        const Value value = evaluate(condition);
        return value.kind == Value::Kind::running || (value.kind == Value::Kind::boolean && value.boolean == wanted);
    }

    bool mayRepeat(const Node* first, const Node* last)
    {
        const Value from = evaluate(first);
        const Value to = evaluate(last);
        if (from.kind == Value::Kind::hidden || to.kind == Value::Kind::hidden) {
            return false;
        }
        return !from.isKnown() || from.kind != to.kind || compared(from.integer, to.integer) <= 0;
    }

    void visitSend(const Node* node)
    {
        const SendInfo* send = model_.sendOf(node);
        auto keyword = nodeCast<KeywordSend>(node);
        if (send != nullptr && (send->kind == SendKind::logicalAnd || send->kind == SendKind::logicalOr)) {
            auto binary = static_cast<const BinarySend*>(node);
            visit(binary->receiver);
            if (mayBe(binary->receiver, send->kind == SendKind::logicalAnd)) {
                visit(binary->argument);
            }
            return;
        }
        if (send != nullptr && keyword != nullptr && send->kind == SendKind::inlineToDo && keyword->arguments.size() == 2) {
            visit(keyword->receiver);
            visit(keyword->arguments[0]);
            if (mayRepeat(keyword->receiver, keyword->arguments[0])) {
                visit(keyword->arguments[1]);
            }
            return;
        }
        if (send != nullptr && keyword != nullptr && send->kind == SendKind::inlineTimesRepeat) {
            visit(keyword->receiver);
            const Value count = evaluate(keyword->receiver);
            if (count.kind == Value::Kind::running || (count.isWhole() && !count.integer.isNegative && count.integer.magnitude != 0)) {
                visit(keyword->arguments[0]);
            }
            return;
        }
        visitChildren(node);
        const Value value = evaluate(node);
        if (!value.problem.empty()) {
            report_(node, value.problem + ", so it always traps");
        }
        else if (send != nullptr) {
            checkIndex(*send, keyword);
        }
    }

    // An index no array has. One that's too large for a fixed array is checked as it's converted (checkStored).
    void checkIndex(const SendInfo& send, const KeywordSend* keyword)
    {
        if (keyword == nullptr) {
            return;
        }
        const Type* type = canonical(send.operandType);
        const bool isSequence = type != nullptr && (type->kind == TypeKind::array || type->kind == TypeKind::slice);
        size_t indexes = 0;
        if (send.kind == SendKind::containerAt || send.kind == SendKind::containerAtPut || send.kind == SendKind::sliceAt || send.kind == SendKind::sliceAtPut) {
            indexes = isSequence ? 1 : 0;
        }
        else if (send.kind == SendKind::arraySwap) {
            indexes = 2;
        }
        else if (send.kind == SendKind::stringByteAt) {
            indexes = 1;
        }
        for (size_t i = 0; i < indexes && i < keyword->arguments.size(); ++i) {
            const Value index = evaluate(keyword->arguments[i]);
            if (index.isWhole() && index.integer.isNegative) {
                report_(keyword->arguments[i], "no element has the index " + textOf(index.integer) + ", so '" + keyword->selector + "' always traps");
            }
        }
        if (send.kind == SendKind::vectorOperation && send.op == "at:" && isVector(type)) {
            const Value index = evaluate(keyword->arguments[0]);
            if (index.isWhole() && !isInside(index.integer, 0, static_cast<int64_t>(type->count) - 1)) {
                report_(keyword->arguments[0], "'" + typeName(type) + "' has lanes 0 to " + std::to_string(type->count - 1) + ", not " + textOf(index.integer) + ", so it always traps");
            }
        }
    }

    // What the value is stored in may hold less than its type.
    void checkStored(const Node* node)
    {
        if (auto found = conversions_.find(node); found != conversions_.end()) {
            const Type* type = canonical(found->second);
            const Value value = evaluate(node);
            const bool isOrdinal = value.isWhole() || value.kind == Value::Kind::member;
            if (isOrdinal && type->low <= type->high && !isInside(value.integer, type->low, type->high)) {
                report_(node, value.isWhole() ? "this is " + textOf(value.integer) + ", which isn't in '" + typeName(found->second) + "', so it always traps"
                                                : "this member isn't in '" + typeName(found->second) + "', so it always traps");
            }
        }
        if (auto found = bitFields_.find(node); found != bitFields_.end()) {
            const Value value = evaluate(node);
            const uint32_t width = found->second->bitWidth;
            const bool isSigned = canonical(found->second->type)->isSigned;
            if (!value.isWhole() || width >= 64) {
                return;
            }
            const int64_t end = int64_t{1} << (isSigned ? width - 1 : width);
            if (!isInside(value.integer, isSigned ? -end : 0, end - 1)) {
                report_(node, "this is " + textOf(value.integer) + ", which doesn't fit in the " + std::to_string(width) + " bits of '" + found->second->name + "', so it always traps");
            }
        }
    }

    Value evaluate(const Node* node)
    {
        if (node == nullptr) {
            return {};
        }
        const bool isLeaf = node->kind == NodeKind::identifier || node->kind == NodeKind::integerLiteral || node->kind == NodeKind::realLiteral ||
                            node->kind == NodeKind::boolLiteral || node->kind == NodeKind::stringLiteral || node->kind == NodeKind::selfExpr;
        if (isLeaf) {
            return work(node);
        }
        if (auto known = values_.find(node); known != values_.end()) {
            return known->second;
        }
        // An expression is at most a few hundred deep, but a unit may chain thousands of constants, each made from the one before.
        if (depth_ == maxDepth) {
            return hiddenValue();
        }
        ++depth_;
        const Value value = work(node);
        --depth_;
        values_[node] = value;
        return value;
    }

    Value work(const Node* node)
    {
        const Type* type = canonical(model_.typeOf(node));
        if (auto literal = nodeCast<IntegerLiteral>(node)) {
            if (isReal(type)) {
                const auto magnitude = static_cast<double>(literal->value);
                return realValue(literal->negative ? -magnitude : magnitude);
            }
            Value value{Value::Kind::integer};
            value.integer = whole(literal->negative, literal->value);
            return value;
        }
        if (auto literal = nodeCast<RealLiteral>(node)) {
            return isReal(type) && type->bits == 32 ? realValue(static_cast<float>(literal->value)) : realValue(literal->value);
        }
        if (auto literal = nodeCast<BoolLiteral>(node)) {
            return booleanValue(literal->value);
        }
        if (auto constant = model_.constantRefs.find(node->id); constant != model_.constantRefs.end()) {
            if (isBlank_(constant->second)) {
                return hiddenValue();
            }
            Value value = evaluate(constant->second->value);
            if (!value.isKnown()) {
                return hiddenValue();
            }
            if (isReal(type) && value.isWhole()) {
                const auto magnitude = static_cast<double>(value.integer.magnitude);
                return realValue(value.integer.isNegative ? -magnitude : magnitude);
            }
            return value;
        }
        if (node->kind == NodeKind::identifier || node->kind == NodeKind::selfExpr) {
            return {};
        }
        if (auto attributed = nodeCast<AttributedExpr>(node)) {
            return attributed->async ? Value{} : withoutProblem(evaluate(attributed->expression));
        }
        if (node->kind == NodeKind::stringLiteral || node->kind == NodeKind::charLiteral || node->kind == NodeKind::nilLiteral) {
            return {Value::Kind::other};
        }
        if (auto choice = nodeCast<IfExpr>(node)) {
            const Value condition = evaluate(choice->condition);
            return condition.kind == Value::Kind::boolean ? withoutProblem(evaluate(condition.boolean ? choice->thenValue : choice->elseValue))
                   : condition.kind == Value::Kind::running ? Value{} : hiddenValue();
        }
        if (auto choice = nodeCast<CaseExpr>(node)) {
            return evaluate(choice->cases->subject).kind == Value::Kind::running ? Value{} : hiddenValue();
        }
        std::vector<Value> parts;
        for (const ChildRef& child : childrenOf(node)) {
            if (child.node != nullptr && child.node->kind != NodeKind::blockLiteral) {
                parts.push_back(evaluate(child.node));
            }
        }
        const SendInfo* send = model_.sendOf(node);
        return send != nullptr ? workSend(*send, parts) : unworked(parts);
    }

    // Made of constants only, or of one that isn't worked out.
    static Value unworked(const std::vector<Value>& parts)
    {
        const bool anyHidden = std::any_of(parts.begin(), parts.end(), [](const Value& part) { return part.kind == Value::Kind::hidden; });
        const bool allKnown = !parts.empty() && std::all_of(parts.begin(), parts.end(), [](const Value& part) { return part.isKnown(); });
        return anyHidden || allKnown ? hiddenValue() : Value{};
    }

    static Value withoutProblem(Value value)
    {
        value.problem.clear();
        return value;
    }

    Value workSend(const SendInfo& send, const std::vector<Value>& parts)
    {
        const bool allKnown = !parts.empty() && std::all_of(parts.begin(), parts.end(), [](const Value& part) { return part.isKnown(); });
        const Type* type = decay(send.operandType);
        const Value other = unworked(parts);
        switch (send.kind) {
        case SendKind::constant:
            if (const Type* result = canonical(send.resultType); isEnum(result)) {
                for (const EnumMemberInfo& member : result->enumInfo->members) {
                    if (member.value == send.constant) {
                        Value value{Value::Kind::member};
                        value.integer = whole(false, member.ordinal);
                        return value;
                    }
                }
            }
            return hiddenValue();
        case SendKind::constantValue:
        case SendKind::metaInfo:
        case SendKind::metaFields:
            return hiddenValue();
        case SendKind::logicalAnd:
        case SendKind::logicalOr: {
            const bool settles = send.kind == SendKind::logicalOr;
            for (const Value& part : parts) {
                if (part.kind == Value::Kind::boolean && part.boolean == settles) {
                    return booleanValue(settles);
                }
            }
            return allKnown ? booleanValue(!settles) : other;
        }
        case SendKind::arithmetic:
        case SendKind::shift:
            if (parts.size() == 2 && isInteger(type) && parts[1].isWhole()) {
                return send.kind == SendKind::shift ? shifted(send, type, parts[0], parts[1].integer) : calculated(send, type, parts[0], parts[1].integer);
            }
            if (allKnown && parts.size() == 2 && isReal(type) && parts[0].kind == Value::Kind::real && parts[1].kind == Value::Kind::real) {
                return rounded(calculatedReal(send.op[0], parts[0].real, parts[1].real), type);
            }
            return allKnown ? hiddenValue() : other;
        case SendKind::bitwise:
            return allKnown && parts.size() == 2 ? combined(send.op, type, parts[0], parts[1]) : other;
        case SendKind::comparison:
            return allKnown && parts.size() == 2 ? comparedValues(send.op, parts[0], parts[1]) : other;
        case SendKind::negate:
        case SendKind::absolute:
            if (!allKnown) {
                return other;
            }
            if (parts[0].isWhole() && isInteger(type)) {
                const Whole& value = parts[0].integer;
                return fitted(send, type, send.kind == SendKind::negate || value.isNegative ? negated(value) : value);
            }
            if (parts[0].kind == Value::Kind::real) {
                return realValue(send.kind == SendKind::negate ? -parts[0].real : std::fabs(parts[0].real));
            }
            return hiddenValue();
        case SendKind::boolNot:
            return allKnown && parts[0].kind == Value::Kind::boolean ? booleanValue(!parts[0].boolean) : other;
        case SendKind::conversion:
            return allKnown ? converted(parts[0], decay(send.resultType)) : other;
        case SendKind::enumSucc:
        case SendKind::enumPred:
            return allKnown && parts[0].kind == Value::Kind::member ? neighbour(send, parts[0]) : allKnown ? hiddenValue() : other;
        case SendKind::portFromInteger:
            if (allKnown && parts[0].isWhole() && !isInside(parts[0].integer, 0, 65535)) {
                return trapping("a port number is 0 to 65535, not " + textOf(parts[0].integer));
            }
            return allKnown ? hiddenValue() : other;
        default:
            return allKnown ? hiddenValue() : other;
        }
    }

    Value neighbour(const SendInfo& send, const Value& from)
    {
        const Type* type = canonical(send.operandType);
        const bool isNext = send.kind == SendKind::enumSucc;
        const int64_t low = isSubrange(type) ? type->low : 0;
        const int64_t high = isSubrange(type) ? type->high : static_cast<int64_t>(send.enumInfo->members.size()) - 1;
        const auto ordinal = static_cast<int64_t>(from.integer.magnitude);
        if (ordinal == (isNext ? high : low)) {
            return trapping("'" + send.enumInfo->members[from.integer.magnitude].name + "' is the " + (isNext ? "last" : "first") + " member of '" + typeName(type) + "'");
        }
        Value value{Value::Kind::member};
        value.integer = whole(false, static_cast<uint64_t>(isNext ? ordinal + 1 : ordinal - 1));
        return value;
    }

    static double calculatedReal(char op, double a, double b) { return op == '+' ? a + b : op == '-' ? a - b : op == '*' ? a * b : a / b; }

    static Value rounded(double value, const Type* type) { return realValue(type->bits == 32 ? static_cast<float>(value) : value); }

    static Value comparedValues(const std::string& op, const Value& a, const Value& b)
    {
        if (a.kind != b.kind) {
            return hiddenValue();
        }
        switch (a.kind) {
        case Value::Kind::integer:
        case Value::Kind::member:
            return booleanValue(ordered(op, compared(a.integer, b.integer), 0));
        case Value::Kind::real:
            return booleanValue(ordered(op, a.real, b.real));
        case Value::Kind::boolean:
            return booleanValue(ordered(op, a.boolean, b.boolean));
        default:
            return hiddenValue();
        }
    }

    static Value combined(const std::string& op, const Type* type, const Value& a, const Value& b)
    {
        const auto apply = [&](uint64_t x, uint64_t y) { return op == "and" ? x & y : op == "or" ? x | y : x ^ y; };
        if (a.kind == Value::Kind::boolean && b.kind == Value::Kind::boolean) {
            return booleanValue(apply(a.boolean, b.boolean) != 0);
        }
        if (!a.isWhole() || !b.isWhole() || !isInteger(type)) {
            return hiddenValue();
        }
        Value value{Value::Kind::integer};
        value.integer = fromBits(apply(bitsOf(a.integer), bitsOf(b.integer)), type);
        return value;
    }

    // A result as its type holds it: in range, or what the overflow mode makes of it.
    Value fitted(const SendInfo& send, const Type* type, const Whole& result)
    {
        Value value{Value::Kind::integer};
        value.integer = result;
        if (!result.isHuge && integerFits(result.magnitude, result.isNegative, type)) {
            return value;
        }
        if (send.overflow == OverflowMode::wrap) {
            value.integer = fromBits(bitsOf(result), type);
            return value;
        }
        if (send.overflow == OverflowMode::saturate) {
            const uint64_t half = uint64_t{1} << (type->bits - 1);
            value.integer = !type->isSigned ? whole(false, result.isNegative ? 0 : half - 1 + half) : result.isNegative ? whole(true, half) : whole(false, half - 1);
            return value;
        }
        return trapping((result.isHuge ? "this takes more than 64 bits, and it" : "this is " + textOf(result) + ", which") + " doesn't fit in '" + typeName(type) + "'");
    }

    Value calculated(const SendInfo& send, const Type* type, const Value& left, const Whole& right)
    {
        const char op = send.op[0];
        const bool divides = op == '/' || op == '%';
        if (divides && right.magnitude == 0) {
            return trapping("this divides by zero");
        }
        if (!left.isWhole()) {
            return left.isKnown() || left.kind == Value::Kind::hidden ? hiddenValue() : Value{};
        }
        const Whole& a = left.integer;
        if (divides) {
            const Whole quotient = whole(a.isNegative != right.isNegative, a.magnitude / right.magnitude);
            if (op == '/') {
                return fitted(send, type, quotient);
            }
            if (send.overflow == OverflowMode::trap && !integerFits(quotient.magnitude, quotient.isNegative, type)) {
                return hiddenValue();
            }
            Value value{Value::Kind::integer};
            value.integer = whole(a.isNegative, a.magnitude % right.magnitude);
            return value;
        }
        return fitted(send, type, op == '*' ? multiplied(a, right) : added(a, op == '-' ? negated(right) : right));
    }

    Value shifted(const SendInfo& send, const Type* type, const Value& left, const Whole& amount)
    {
        if (!isInside(amount, 0, static_cast<int64_t>(type->bits) - 1)) {
            return trapping("'" + typeName(type) + "' has " + std::to_string(type->bits) + " bits, and this shifts it by " + textOf(amount));
        }
        if (!left.isWhole()) {
            return left.isKnown() || left.kind == Value::Kind::hidden ? hiddenValue() : Value{};
        }
        const Whole& a = left.integer;
        if (send.op == "shl") {
            return fitted(send, type, multiplied(a, whole(false, uint64_t{1} << amount.magnitude)));
        }
        Value value{Value::Kind::integer};
        // Rounds down, as shifting the bits of a negative number does.
        const uint64_t rest = a.isNegative && (a.magnitude & ((uint64_t{1} << amount.magnitude) - 1)) != 0 ? 1 : 0;
        value.integer = whole(a.isNegative, (a.magnitude >> amount.magnitude) + rest);
        return value;
    }

    // `asX`.
    Value converted(const Value& from, const Type* to)
    {
        if (isReal(to)) {
            if (from.isWhole()) {
                const auto magnitude = static_cast<double>(from.integer.magnitude);
                return rounded(from.integer.isNegative ? -magnitude : magnitude, to);
            }
            return from.kind == Value::Kind::real ? rounded(from.real, to) : hiddenValue();
        }
        if (!isInteger(to)) {
            return hiddenValue();
        }
        if (from.isWhole()) {
            return integerFits(from.integer.magnitude, from.integer.isNegative, to)
                       ? from
                       : trapping("this is " + textOf(from.integer) + ", which doesn't fit in '" + typeName(to) + "'");
        }
        if (from.kind != Value::Kind::real) {
            return hiddenValue();
        }
        const double cut = std::trunc(from.real);
        const double end = std::ldexp(1.0, static_cast<int>(to->isSigned ? to->bits - 1 : to->bits));
        if (!(cut >= (to->isSigned ? -end : 0.0) && cut < end)) {
            return trapping("this real number doesn't fit in '" + typeName(to) + "'");
        }
        Value value{Value::Kind::integer};
        value.integer = whole(cut < 0, static_cast<uint64_t>(std::fabs(cut)));
        return value;
    }

    static constexpr int maxDepth = 512;

    const SemanticModel& model_;
    int depth_ = 0;
    const std::unordered_map<const Node*, const Type*>& conversions_;
    const std::unordered_map<const Node*, const FieldInfo*>& bitFields_;
    std::function<bool(const ConstantInfo*)> isBlank_;
    std::function<void(const Node*, const std::string&)> report_;
    std::unordered_map<const Node*, Value> values_;
};

}

void Analyzer::checkConstantTraps()
{
    ConstantTraps traps(model_, subrangeConversions_, bitFieldValues_, [&](const ConstantInfo* constant) { return valueOfBlank(constant) != nullptr; },
                        [&](const Node* node, const std::string& message) { error(node, "sema.alwaysTraps", message); });
    if (!isBlockCheck_) {
        traps.visit(unit_);
        return;
    }
    for (const auto& copy : model_.genericCopies) {
        if (copy->isOwn) {
            traps.visit(copy->tree);
        }
    }
}

}
