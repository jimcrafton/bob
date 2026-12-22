#pragma once

// Style checks on a parsed unit (docs/tooling.md "Lint"). Pure syntax, like the rest of
// bobSyntax, so editors and scripts can run them without the compiler. Each finding
// carries the edits that fix it.

#include "parser/parser.h"
#include "source/sourceFile.h"

#include <string>
#include <string_view>
#include <vector>

namespace bob::lint {

// Replace `range` of the source with `text`.
struct Edit {
    SourceRange range;
    std::string text;
};

struct Finding {
    std::string code;
    SourceRange range;
    std::string message;
    // Empty when the finding can't be fixed mechanically (a comment inside the span).
    std::vector<Edit> edits;
};

std::vector<Finding> lintUnit(const parser::ParsedUnit& parsed, std::string_view text);

// Applies non-overlapping edits; overlapping ones after the first are skipped.
std::string applyEdits(std::string_view text, std::vector<Edit> edits);

// Where an attribute goes in the canonical order (lower first); unknown names rank last.
int attributeRank(std::string_view name);

// Whether bob reads an attribute of this name anywhere (the canonical order lists them all).
bool isKnownAttribute(std::string_view name);

}
