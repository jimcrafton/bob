// Conditions decided when compiling (docs/semantics.md "Conditions decided when compiling"): what an `if`, a `case`, or
// the left of an `and` or `or` is, when it's made of `Target` messages, literals, enum members and constants of those.
// It works on checked code, so names and types are already known.

#include "analyzerInternal.h"

namespace bob::sema::detail {

namespace {

constexpr int maxConstantChain = 200;

bool isDecidable(const Type* type)
{
    return type != nullptr && (isInteger(type) || isEnum(type) || type->kind == TypeKind::boolType);
}

bool compared(const std::string& op, int64_t a, int64_t b)
{
    return op == "=" ? a == b : op == "<>" ? a != b : op == "<" ? a < b : op == "<=" ? a <= b : op == ">" ? a > b : a >= b;
}

// What a comparison orders by: a member's value, not its position. An unsigned 64-bit one is shifted, to keep its order.
int64_t comparable(int64_t value, const Type* type)
{
    if (!isEnum(type)) {
        return value;
    }
    const Type* storage = type->enumInfo->storage;
    const uint64_t bits = type->enumInfo->members[static_cast<size_t>(value)].value;
    return !storage->isSigned && storage->bits == 64 ? static_cast<int64_t>(bits ^ (uint64_t(1) << 63)) : signedValue(bits, storage);
}

// Null when the type doesn't hold it: the code then traps or wraps as it runs.
std::optional<int64_t> fitted(std::optional<int64_t> value, const Type* type)
{
    if (!value) {
        return std::nullopt;
    }
    const uint64_t magnitude = *value < 0 ? ~static_cast<uint64_t>(*value) + 1 : static_cast<uint64_t>(*value);
    return integerFits(magnitude, *value < 0, type) ? value : std::nullopt;
}

}

std::optional<Analyzer::Decided> Analyzer::decidedValue(const Node* node)
{
    const Type* type = decay(model_.typeOf(node));
    if (!isDecidable(type)) {
        return std::nullopt;
    }
    if (auto constant = model_.constantRefs.find(node->id); constant != model_.constantRefs.end()) {
        return decidedConstant(constant->second);
    }
    if (auto literal = nodeCast<IntegerLiteral>(node)) {
        if (literal->value > static_cast<uint64_t>(INT64_MAX)) {
            return std::nullopt;
        }
        const auto value = static_cast<int64_t>(literal->value);
        return Decided{literal->negative ? -value : value};
    }
    if (auto literal = nodeCast<BoolLiteral>(node)) {
        return Decided{literal->value ? 1 : 0};
    }
    const SendInfo* send = model_.sendOf(node);
    if (send == nullptr) {
        return std::nullopt;
    }
    if (send->kind == SendKind::constant) {
        if (isEnum(type)) {
            const EnumMemberInfo* member = type->enumInfo->memberWithValue(send->constant);
            return member != nullptr ? std::optional(Decided{member->ordinal}) : std::nullopt;
        }
        const bool isTarget = send->operandType != nullptr && send->operandType->kind == TypeKind::meta && send->operandType->instance == types_.target();
        return isTarget ? std::optional(Decided{static_cast<int64_t>(send->constant)}) : std::nullopt;
    }
    const bool isNot = send->kind == SendKind::coreCall && send->core != nullptr && send->core->selector == "isFalse";
    if (auto unary = nodeCast<UnarySend>(node); unary != nullptr && (isNot || send->kind == SendKind::negate)) {
        std::optional<Decided> value = decidedValue(unary->receiver);
        if (value && isNot) {
            value->value = value->value == 0 ? 1 : 0;
            return value;
        }
        const std::optional<int64_t> negated = value ? fitted(foldArithmetic('-', 0, value->value), type) : std::nullopt;
        return negated ? std::optional(Decided{*negated}) : std::nullopt;
    }
    auto binary = nodeCast<BinarySend>(node);
    if (binary == nullptr) {
        return std::nullopt;
    }
    const bool isLogical = send->kind == SendKind::logicalAnd || send->kind == SendKind::logicalOr;
    if (!isLogical && send->kind != SendKind::comparison && send->kind != SendKind::arithmetic) {
        return std::nullopt;
    }
    const std::optional<Decided> left = decidedValue(binary->receiver);
    if (isLogical) {
        const int64_t settling = send->kind == SendKind::logicalOr ? 1 : 0;
        if (left && left->value == settling) {
            return left;
        }
        std::optional<Decided> right = decidedValue(binary->argument);
        if (right && (left || right->value == settling)) {
            // An undecided left side still runs.
            right->isConstant = right->isConstant && left && left->isConstant;
            return right;
        }
        return std::nullopt;
    }
    const std::optional<Decided> right = left ? decidedValue(binary->argument) : std::nullopt;
    if (!right) {
        return std::nullopt;
    }
    const bool isConstant = left->isConstant && right->isConstant;
    if (send->kind == SendKind::comparison) {
        const Type* operands = decay(model_.typeOf(binary->receiver));
        return Decided{compared(send->op, comparable(left->value, operands), comparable(right->value, operands)) ? 1 : 0, isConstant};
    }
    const char op = send->op[0];
    if ((op == '/' || op == '%') && right->value == 0) {
        return std::nullopt;
    }
    const std::optional<int64_t> value = fitted(foldArithmetic(op, left->value, right->value), type);
    return value ? std::optional(Decided{*value, isConstant}) : std::nullopt;
}

std::optional<Analyzer::Decided> Analyzer::decidedConstant(const ConstantInfo* constant)
{
    if (constant->value == nullptr || valueOfBlank(constant) != nullptr) {
        return std::nullopt;
    }
    if (auto known = decidedConstants_.find(constant); known != decidedConstants_.end()) {
        return known->second;
    }
    if (constantChain_ == maxConstantChain) {
        return std::nullopt;
    }
    decidedConstants_[constant] = std::nullopt;   // for one that needs itself, which is reported
    ++constantChain_;
    std::optional<Decided> value = decidedValue(constant->value);
    --constantChain_;
    if (value) {
        value->isConstant = true;   // its own code ran in the compiler
    }
    decidedConstants_[constant] = value;
    return value;
}

std::optional<bool> Analyzer::decideCondition(const Node* condition)
{
    if (model_.typeOf(condition) != types_.boolType()) {
        return std::nullopt;
    }
    const std::optional<Decided> decided = decidedValue(condition);
    if (!decided) {
        return std::nullopt;
    }
    model_.decidedConditions[condition->id] = {decided->value != 0, decided->isConstant};
    return decided->value != 0;
}

Analyzer::UnusedSide::UnusedSide(Analyzer& analyzer, const Node* side, bool isUnused, const Node* decidedBy)
    : analyzer_(analyzer), wasUnused_(analyzer.context_.isUnused), copy_(analyzer.context_.unusedCopy)
{
    if (!isUnused) {
        return;
    }
    const std::optional<Decided> decided = analyzer.decidedValue(decidedBy);
    const Type* type = decay(analyzer.model_.typeOf(decidedBy));
    const int64_t value = decided ? decided->value : 0;
    const std::string text = isEnum(type)                           ? type->enumInfo->name + " " + type->enumInfo->members[static_cast<size_t>(value)].name
                             : type->kind == TypeKind::boolType ? (value != 0 ? "true" : "false")
                                                                  : std::to_string(value);
    analyzer.model_.unusedSides[side->id] = {side, "'" + constantText(decidedBy) + "' is " + text};
    analyzer.context_.isUnused = true;
    analyzer.context_.unusedCopy = analyzer.lookupCopy_;
}

Analyzer::UnusedSide::~UnusedSide()
{
    analyzer_.context_.isUnused = wasUnused_;
    analyzer_.context_.unusedCopy = copy_;
}

// A generic class filled in there is made once for the whole unit, so its own code isn't part of the side.
bool Analyzer::inUnusedSide() const
{
    return context_.isUnused && context_.unusedCopy == lookupCopy_;
}

bool Analyzer::reportNotOnTarget(SourceRange range, const char* code, const std::string& message)
{
    if (inUnusedSide()) {
        return false;
    }
    error(range, code, message);
    return true;
}

bool Analyzer::requireSystem(SourceRange range, const std::string& what, const char* needs)
{
    return options_.freestanding && reportNotOnTarget(range, "sema.platformHosted", what + " needs an operating system" + needs + "; a freestanding program has none");
}

// The built-in types that need an operating system, reported where kept code first names each.
void Analyzer::noteSystemType(const Node* name, const Declaration& declared)
{
    if (declared.classInfo != nullptr && declared.classInfo == model_.libraryClass) {
        model_.loadsLibraries = model_.loadsLibraries || !inUnusedSide();
        return;
    }
    if (!options_.freestanding) {
        return;
    }
    const bool isFile = declared.classInfo != nullptr && declared.classInfo == model_.fileClass;
    const bool isThreads = (declared.classInfo != nullptr && (declared.classInfo == model_.threadOptionsClass || declared.classInfo == model_.nativeThreadClass)) ||
                           (declared.enumInfo != nullptr && (declared.enumInfo == model_.threadPriorityEnum || declared.enumInfo == model_.comApartmentEnum));
    if (!isFile && !isThreads) {
        return;
    }
    const std::string& text = declared.classInfo != nullptr ? declared.classInfo->name : declared.enumInfo->name;
    if (refusedTypes_.count(text) == 0 && requireSystem(name->range, "'" + text + "'", isFile ? "" : "'s threads")) {
        refusedTypes_.insert(text);
    }
}

void Analyzer::refuseWindowsOnly(SourceRange range, const FieldInfo* field)
{
    const TargetSystem target = options_.target.value_or(TargetSystem::windows);
    if (target != TargetSystem::windows && field->owner != nullptr && field->owner == model_.threadOptionsClass && field->name == "apartment") {
        reportNotOnTarget(range, "sema.notOnTarget", std::string("'ThreadOptions apartment:' is for COM, which only windows has, and this program is for ") + targetName(target));
    }
}

}
