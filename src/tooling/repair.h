#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace bob::tooling {

// A copy of `text` that parses, for completing the word [wordBegin, wordEnd) in a statement that isn't finished. Up to
// `wordBegin` it has the text's offsets, though what is broken elsewhere is blanked out. The word itself isn't in it, so
// the copy stays the same while the word is typed. Nothing when there's no such copy, or the word is in a string or comment.
std::optional<std::string> repairedCopy(std::string_view text, uint32_t wordBegin, uint32_t wordEnd);

}
