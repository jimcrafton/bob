#pragma once

#include "ast/ast.h"

namespace bob::ast {

// A deep copy of `node` whose nodes are made in `arena`, so each has an id of its own. Ranges are
// the original's, parents are linked inside the copy, and the copy's own parent is the original's.
// `node` comes straight from the parser: what the analyzer adds (`lowered`) isn't copied.
Node* cloneTree(AstArena& arena, const Node* node, uint32_t copy = 0);

}
