#pragma once

#include "ast/ast.h"
#include "semanticModel.h"
#include "source/sourceFile.h"

#include <string>

namespace bob::sema {

// One line per send and per non-inlined block, in source order, saying how it
// is implemented: tier 0 intrinsic/inlined, tier 1 direct call, block call, or
// a block function with its captures. Backs `bobc --explain-dispatch`.
std::string explainDispatch(const SemanticModel& model, const ast::AstArena& arena, const SourceFile& file);

// One line per message of the unit, in source order, with its allocation effect (proposals
// §1, `@[noalloc]`): proven noalloc (declared or inferred), noalloc given blocks that are,
// or may allocate and why. Backs `bobc --explain-effects`.
std::string explainEffects(const SemanticModel& model, const SourceFile& file);

// How one send is implemented ("tier 1, direct call of …"), or empty for sends the
// report leaves out; the same text as a line of explainDispatch.
std::string describeDispatch(const SendInfo& send, const SemanticModel& model);

}
