// Constants inside types: the bounds of a subrange (`[0 to: SIZE - 1]`) and what fills in a generic
// class's value parameters (`RingBuffer of: [Packet, 64]`). Types are worked out before any code
// runs, so these are folded here, from literals, enum members, `Target` messages, constants and `+ - * / %`.

#include "analyzerInternal.h"

#include <algorithm>

namespace bob::sema::detail {

namespace {

constexpr int64_t kLowest = INT64_MIN;
constexpr int64_t kHighest = INT64_MAX;

bool isArithmetic(const std::string& selector)
{
    return selector.size() == 1 && std::string_view("+-*/%").find(selector) != std::string_view::npos;
}

}

std::optional<int64_t> Analyzer::foldArithmetic(char op, int64_t a, int64_t b)
{
    switch (op) {
    case '+':
        return (b > 0 && a > kHighest - b) || (b < 0 && a < kLowest - b) ? std::nullopt : std::optional(a + b);
    case '-':
        return (b < 0 && a > kHighest + b) || (b > 0 && a < kLowest + b) ? std::nullopt : std::optional(a - b);
    case '*': {
        if (a == 0 || b == 0) {
            return 0;
        }
        if ((a == -1 && b == kLowest) || (b == -1 && a == kLowest)) {
            return std::nullopt;
        }
        const bool fits = a > 0 ? (b > 0 ? a <= kHighest / b : b >= kLowest / a) : (b > 0 ? a >= kLowest / b : b >= kHighest / a);
        return fits ? std::optional(a * b) : std::nullopt;
    }
    case '/':
        return a == kLowest && b == -1 ? std::nullopt : std::optional(a / b);
    default:
        return b == -1 ? 0 : a % b;
    }
}

std::string Analyzer::constantName(const Node* node)
{
    auto type = nodeCast<TypeName>(node);
    return type != nullptr ? type->name : dottedName(node);
}

// The constant as written: `size * 2 - 1`.
std::string Analyzer::constantText(const Node* node)
{
    std::string text = "…";
    if (auto literal = nodeCast<IntegerLiteral>(node)) {
        text = literal->text;
    }
    else if (auto boolean = nodeCast<BoolLiteral>(node)) {
        text = boolean->value ? "true" : "false";
    }
    else if (auto send = nodeCast<UnarySend>(node)) {
        text = constantText(send->receiver) + " " + send->selector;
    }
    else if (auto binary = nodeCast<BinarySend>(node)) {
        text = constantText(binary->receiver) + " " + binary->selector + " " + constantText(binary->argument);
    }
    else if (const std::string name = constantName(node); !name.empty()) {
        text = name;
    }
    return node->kind == NodeKind::binarySend && static_cast<const BinarySend*>(node)->parenthesized ? "(" + text + ")" : text;
}

const GenericArgument* Analyzer::valueOfBlank(const ConstantInfo* constant) const
{
    if (lookupCopy_ != nullptr) {
        for (const GenericArgument& argument : lookupCopy_->arguments) {
            if (argument.constant == constant) {
                return &argument;
            }
        }
    }
    return nullptr;
}

std::optional<Analyzer::TypeConstant> Analyzer::typeConstant(const Node* node)
{
    std::string why;
    const Node* at = node;
    std::optional<TypeConstant> found = foldConstant(node, at, why);
    if (!found && !why.empty()) {
        error(at, "sema.invalidTypeConstant", why);
    }
    return found;
}

// Null with an empty `why` when nothing more needs saying.
std::optional<Analyzer::TypeConstant> Analyzer::foldConstant(const Node* node, const Node*& at, std::string& why)
{
    DepthScope depth(*this, node->range);
    if (!depth) {
        return std::nullopt;
    }
    auto refuse = [&](const Node* where, const std::string& reason) {
        at = where;
        why = reason;
        return std::nullopt;
    };
    const std::string notWhole = "only whole numbers can be calculated with in a type";
    if (auto literal = nodeCast<IntegerLiteral>(node)) {
        if (literal->value > static_cast<uint64_t>(kHighest)) {
            return refuse(node, "a constant in a type has to fit in an int64");
        }
        const auto value = static_cast<int64_t>(literal->value);
        return TypeConstant{types_.int64(), literal->negative ? -value : value};
    }
    if (auto literal = nodeCast<BoolLiteral>(node)) {
        return TypeConstant{types_.boolType(), literal->value ? 1 : 0};
    }
    if (auto binary = nodeCast<BinarySend>(node); binary != nullptr && isArithmetic(binary->selector)) {
        // The constant's own code wraps, so it may not be worth what this works out.
        if (!foldedConstants_.empty() && unitOverflow_ != OverflowMode::trap) {
            return refuse(node, "its value is calculated in a unit whose arithmetic doesn't trap, and a type needs it before code runs; write the number");
        }
        const auto left = foldConstant(binary->receiver, at, why);
        const auto right = left ? foldConstant(binary->argument, at, why) : std::nullopt;
        if (!left || !right) {
            return std::nullopt;
        }
        if (left->type != types_.int64() || right->type != types_.int64()) {
            return refuse(node, notWhole);
        }
        if (!left->isKnown || !right->isKnown) {
            return TypeConstant{types_.int64(), 0, false};
        }
        const char op = binary->selector[0];
        if ((op == '/' || op == '%') && right->value == 0) {
            return refuse(node, "this divides by zero");
        }
        const std::optional<int64_t> value = foldArithmetic(op, left->value, right->value);
        if (!value) {
            return refuse(node, "this works out to more than an int64 holds");
        }
        return TypeConstant{types_.int64(), *value};
    }
    if (auto send = nodeCast<UnarySend>(node)) {
        const std::string receiverName = dottedName(send->receiver);
        const Declaration declared = !receiverName.empty() ? lookupName(receiverName) : Declaration{};
        if (EnumInfo* info = declared.enumInfo) {
            lookupName(receiverName, send->receiver->range);   // reports a name that two imports declare
            noteName(send->receiver, declared);
            resolveEnum(info);
            if (info->hasPayloads) {
                error(send, "sema.notOrdinal", notOrdinalReason(info, "subranges"));
                return std::nullopt;
            }
            const EnumMemberInfo* member = info->member(send->selector);
            if (member == nullptr) {
                error(send->selectorRange, "sema.unknownMember", "'" + info->name + "' has no member '" + send->selector + "'");
                return std::nullopt;
            }
            return TypeConstant{info->type, member->ordinal};
        }
        if (receiverName == "Target" && !declared) {
            const std::optional<TypeConstant> answer = targetAnswer(send->selector);
            if (!answer) {
                reportUnknownTargetMessage(send->selector, send->selectorRange);
            }
            return answer;
        }
        if (send->selector == "negated") {
            std::optional<TypeConstant> value = foldConstant(send->receiver, at, why);
            if (value && value->type != types_.int64()) {
                return refuse(node, notWhole);
            }
            if (value) {
                value->value = -value->value;
            }
            return value;
        }
    }
    const std::string name = constantName(node);
    const Declaration declared = !name.empty() ? lookupName(name, node->range) : Declaration{};
    if (const ConstantInfo* constant = declared.constant) {
        noteName(node, declared);
        if (const GenericArgument* blank = valueOfBlank(constant)) {
            const bool isWhole = blank->type->kind != TypeKind::boolType && !isEnum(blank->type);
            return TypeConstant{isWhole ? types_.int64() : canonical(blank->type), blank->value, blank->isKnown};
        }
        // Without a value, an interface read by a tool; in a cycle, reported where it's declared.
        if (constant->value == nullptr || std::count(foldedConstants_.begin(), foldedConstants_.end(), constant) != 0) {
            return std::nullopt;
        }
        foldedConstants_.push_back(constant);
        std::optional<TypeConstant> value;
        {
            LookupScope scope(*this, constant->origin);
            value = foldConstant(constant->value, at, why);
        }
        foldedConstants_.pop_back();
        if (!value && !why.empty() && foldedConstants_.empty()) {
            return refuse(node, "the value of '" + name + "' can't be used in a type: " + why);
        }
        return value;
    }
    if (node->kind == NodeKind::stringLiteral || node->kind == NodeKind::realLiteral || node->kind == NodeKind::charLiteral) {
        return refuse(node, "only whole numbers, enum members, 'true' and 'false' can be used in one");
    }
    if (!foldedConstants_.empty()) {
        return refuse(node, "it's worked out by running code, and a type is needed before that");
    }
    return refuse(node, name.empty() ? "a constant in a type is a literal, an enum member or a constant's name, or '+', '-', '*', '/' or '%' of those, as in '0 to: SIZE - 1'"
                                     : "'" + name + "' isn't a constant; a type can use literals, enum members, constants, and '+', '-', '*', '/' and '%' of those");
}

}
