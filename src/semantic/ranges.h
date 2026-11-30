#pragma once

#include "semanticModel.h"

#include <cstdint>
#include <optional>

// Proven integer ranges (docs/semantics.md "Proven ranges"): the values an expression
// can have, so code generation can drop checks that can never fail.
namespace bob::sema {

struct IntegerRange {
    int64_t low = 0;
    int64_t high = 0;

    bool within(int64_t lowest, int64_t highest) const { return low >= lowest && high <= highest; }
};

// The values of an integer type (a subrange: its bounds); nullopt for uint64 and
// anything that isn't an integer.
std::optional<IntegerRange> typeRange(const Type* type);

// What an integer expression can evaluate to: from literals and literal constants,
// values of subrange types, `for` variables over `a to: b`, and `+ - *` interval by
// interval. Never wider than its type; nullopt when that isn't known either.
std::optional<IntegerRange> integerRange(const ast::Node* node, const SemanticModel& model);

// An integer `+ - *` send whose result always fits its operand type, so it can't overflow.
bool cannotOverflow(const ast::Node* send, const SemanticModel& model);

}
