#pragma once

#include "ast/ast.h"
#include "bob/tooling/types.h"
#include "source/sourceFile.h"

#include <optional>
#include <string>
#include <string_view>

// Positions and text of syntax nodes, shared by the answers (workspace.cpp, classes.cpp).
namespace bob::tooling {

Range rangeIn(const SourceFile& file, SourceRange range);
// Null when there is no such line.
std::optional<uint32_t> offsetOf(const SourceFile& file, Position position);
std::string textOf(std::string_view text, const ast::Node* node);
bool hasAttribute(const ast::Node* node, std::string_view name);

}
