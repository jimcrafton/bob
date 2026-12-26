#include "ranges.h"

#include <algorithm>
#include <limits>

namespace bob::sema {

namespace {

using ast::Node;
using ast::NodeKind;

constexpr int64_t lowest = std::numeric_limits<int64_t>::min();
constexpr int64_t highest = std::numeric_limits<int64_t>::max();
// Deep expressions just stop narrowing; the answer stays sound (the type's range).
constexpr int maxDepth = 24;

bool add(int64_t a, int64_t b, int64_t& out)
{
    if ((b > 0 && a > highest - b) || (b < 0 && a < lowest - b)) {
        return false;
    }
    out = a + b;
    return true;
}

bool subtract(int64_t a, int64_t b, int64_t& out)
{
    if ((b < 0 && a > highest + b) || (b > 0 && a < lowest + b)) {
        return false;
    }
    out = a - b;
    return true;
}

bool multiply(int64_t a, int64_t b, int64_t& out)
{
    if (a == 0 || b == 0) {
        out = 0;
        return true;
    }
    if ((a == -1 && b == lowest) || (b == -1 && a == lowest)) {
        return false;
    }
    int64_t product = static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
    if (product / b != a) {
        return false;
    }
    out = product;
    return true;
}

std::optional<IntegerRange> intersect(std::optional<IntegerRange> a, std::optional<IntegerRange> b)
{
    if (!a) {
        return b;
    }
    if (!b) {
        return a;
    }
    IntegerRange both{std::max(a->low, b->low), std::min(a->high, b->high)};
    // Disjoint only on a path that can't run; any answer is sound there.
    if (both.low > both.high) {
        return a;
    }
    return both;
}

std::optional<IntegerRange> rangeOf(const Node* node, const SemanticModel& model, int depth);

// The interval of `a op b` before it meets the result type; nullopt if unknown or past int64.
std::optional<IntegerRange> combine(char op, const Node* lhs, const Node* rhs, const SemanticModel& model, int depth)
{
    std::optional<IntegerRange> a = rangeOf(lhs, model, depth + 1);
    std::optional<IntegerRange> b = rangeOf(rhs, model, depth + 1);
    if (!a || !b) {
        return std::nullopt;
    }
    IntegerRange result;
    if (op == '+') {
        if (!add(a->low, b->low, result.low) || !add(a->high, b->high, result.high)) {
            return std::nullopt;
        }
        return result;
    }
    if (op == '-') {
        if (!subtract(a->low, b->high, result.low) || !subtract(a->high, b->low, result.high)) {
            return std::nullopt;
        }
        return result;
    }
    int64_t corners[4];
    if (!multiply(a->low, b->low, corners[0]) || !multiply(a->low, b->high, corners[1]) || !multiply(a->high, b->low, corners[2]) ||
        !multiply(a->high, b->high, corners[3])) {
        return std::nullopt;
    }
    result.low = std::min({corners[0], corners[1], corners[2], corners[3]});
    result.high = std::max({corners[0], corners[1], corners[2], corners[3]});
    return result;
}

const SendInfo* integerArithmetic(const Node* node, const SemanticModel& model)
{
    auto binary = ast::nodeCast<ast::BinarySend>(node);
    if (binary == nullptr) {
        return nullptr;
    }
    const SendInfo* send = model.sendOf(node);
    if (send == nullptr || send->kind != SendKind::arithmetic || !isInteger(decay(send->operandType))) {
        return nullptr;
    }
    if (send->op != "+" && send->op != "-" && send->op != "*") {
        return nullptr;
    }
    return send;
}

std::optional<IntegerRange> literalRange(const ast::IntegerLiteral* literal)
{
    if (literal->negative) {
        if (literal->value > static_cast<uint64_t>(highest) + 1) {
            return std::nullopt;
        }
        int64_t value = literal->value == static_cast<uint64_t>(highest) + 1 ? lowest : -static_cast<int64_t>(literal->value);
        return IntegerRange{value, value};
    }
    if (literal->value > static_cast<uint64_t>(highest)) {
        return std::nullopt;
    }
    return IntegerRange{static_cast<int64_t>(literal->value), static_cast<int64_t>(literal->value)};
}

// A `for x in a to: b` variable: from the least `a` can be to the most `b` can be. It's
// read-only, and the bounds are evaluated once, before the first pass.
std::optional<IntegerRange> loopVariableRange(const LocalInfo* local, const SemanticModel& model, int depth)
{
    if (local == nullptr || !local->readOnly || local->decl == nullptr || local->decl->kind != NodeKind::forStmt) {
        return std::nullopt;
    }
    auto loop = static_cast<const ast::ForStmt*>(local->decl);
    auto interval = ast::nodeCast<ast::KeywordSend>(loop->iterable);
    const SendInfo* send = interval != nullptr ? model.sendOf(interval) : nullptr;
    if (send == nullptr || send->kind != SendKind::interval) {
        return std::nullopt;
    }
    std::optional<IntegerRange> first = rangeOf(interval->receiver, model, depth + 1);
    std::optional<IntegerRange> last = rangeOf(interval->arguments[0], model, depth + 1);
    if (!first || !last) {
        return std::nullopt;
    }
    return IntegerRange{first->low, last->high};
}

std::optional<IntegerRange> rangeOf(const Node* node, const SemanticModel& model, int depth)
{
    if (node == nullptr) {
        return std::nullopt;
    }
    if (auto literal = ast::nodeCast<ast::IntegerLiteral>(node)) {
        return intersect(literalRange(literal), typeRange(model.typeOf(node)));
    }
    std::optional<IntegerRange> ofType = typeRange(model.typeOf(node));
    if (!ofType || depth > maxDepth) {
        return ofType;
    }
    if (node->kind == NodeKind::identifier) {
        auto constant = model.constantRefs.find(node->id);
        if (constant != model.constantRefs.end() && constant->second->value != nullptr) {
            if (auto literal = ast::nodeCast<ast::IntegerLiteral>(constant->second->value)) {
                return intersect(literalRange(literal), ofType);
            }
        }
        return intersect(loopVariableRange(model.localOf(node), model, depth), ofType);
    }
    if (const SendInfo* send = integerArithmetic(node, model)) {
        auto binary = static_cast<const ast::BinarySend*>(node);
        std::optional<IntegerRange> result = combine(send->op[0], binary->receiver, binary->argument, model, depth);
        // A checked operation traps instead of producing a value past its type; one that
        // wraps or saturates can give any value of it.
        if (send->overflow != OverflowMode::trap && result && !result->within(ofType->low, ofType->high)) {
            return ofType;
        }
        return intersect(result, ofType);
    }
    return ofType;
}

}

std::optional<IntegerRange> typeRange(const Type* type)
{
    type = canonical(type);
    if (type == nullptr) {
        return std::nullopt;
    }
    if (isSubrange(type)) {
        // A uint64 subrange past int64 has bounds this can't hold.
        if (!isInteger(type->inner) || type->low > type->high) {
            return std::nullopt;
        }
        return IntegerRange{type->low, type->high};
    }
    if (!isInteger(type)) {
        return std::nullopt;
    }
    if (type->isSigned) {
        if (type->bits == 64) {
            return IntegerRange{lowest, highest};
        }
        int64_t half = int64_t(1) << (type->bits - 1);
        return IntegerRange{-half, half - 1};
    }
    if (type->bits == 64) {
        return std::nullopt;
    }
    return IntegerRange{0, (int64_t(1) << type->bits) - 1};
}

std::optional<IntegerRange> integerRange(const ast::Node* node, const SemanticModel& model)
{
    return rangeOf(node, model, 0);
}

bool cannotOverflow(const ast::Node* node, const SemanticModel& model)
{
    if (const SendInfo* step = model.sendOf(node); step != nullptr && step->kind == SendKind::step) {
        // Computed in the base of a subrange, whose own bounds are tested after.
        auto keyword = ast::nodeCast<ast::KeywordSend>(node);
        std::optional<IntegerRange> from = typeRange(step->operandType);
        std::optional<IntegerRange> by = keyword != nullptr ? rangeOf(keyword->arguments[0], model, 1) : IntegerRange{1, 1};
        std::optional<IntegerRange> base = typeRange(decay(step->operandType));
        IntegerRange to;
        return from && by && base &&
               (step->op == "+" ? add(from->low, by->low, to.low) && add(from->high, by->high, to.high)
                                : subtract(from->low, by->high, to.low) && subtract(from->high, by->low, to.high)) &&
               to.within(base->low, base->high);
    }
    const SendInfo* send = integerArithmetic(node, model);
    if (send == nullptr) {
        return false;
    }
    auto binary = static_cast<const ast::BinarySend*>(node);
    std::optional<IntegerRange> result = combine(send->op[0], binary->receiver, binary->argument, model, 0);
    std::optional<IntegerRange> ofType = typeRange(decay(send->operandType));
    return result && ofType && result->within(ofType->low, ofType->high);
}

}
