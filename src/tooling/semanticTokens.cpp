#include "sourceText.h"
#include "uses.h"
#include "workspaceImpl.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

// The `semanticTokens` request (docs/tooling.md): what the recorded uses say each identifier is.
namespace bob::tooling {

namespace {

bool isIdentifier(std::string_view word)
{
    const char c = word.empty() ? '+' : word.front();
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}

std::vector<SemanticToken> tokensOf(const UseIndex& index, const SourceFile& file)
{
    struct Piece {
        SourceRange range;
        SemanticToken meaning;
        bool isUse;
    };
    std::vector<Piece> pieces;
    for (const UseIndex::Use& use : index.uses) {
        if (use.implied) {
            continue;
        }
        SemanticToken meaning = index.symbols[use.symbol].meaning;
        meaning.isDeclaration = use.kind == ReferenceKind::declaration || use.kind == ReferenceKind::override || use.kind == ReferenceKind::implements;
        for (const SourceRange& part : use.parts) {
            pieces.push_back({part, meaning, true});
        }
    }
    for (const UseIndex::Name& name : index.names) {
        pieces.push_back({name.range, name.meaning, false});
    }
    // At one place a symbol goes before what has none, the longer before the shorter and a declaration before a use.
    std::stable_sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) {
        if (a.range.begin != b.range.begin) {
            return a.range.begin < b.range.begin;
        }
        if (a.isUse != b.isUse) {
            return a.isUse;
        }
        return a.range.end != b.range.end ? a.range.end > b.range.end : a.meaning.isDeclaration && !b.meaning.isDeclaration;
    });
    std::vector<SemanticToken> tokens;
    uint32_t end = 0;
    for (const Piece& piece : pieces) {
        if (piece.range.begin < end || !isIdentifier(file.text().substr(piece.range.begin, piece.range.end - piece.range.begin))) {
            continue;
        }
        end = piece.range.end;
        tokens.push_back(piece.meaning);
        tokens.back().range = rangeIn(file, piece.range);
    }
    return tokens;
}

struct Line {
    std::string_view text;
    uint32_t offset = 0;
};

std::vector<Line> linesOf(std::string_view text)
{
    std::vector<Line> lines;
    for (size_t begin = 0; begin <= text.size();) {
        const size_t end = std::min(text.find('\n', begin), text.size());
        lines.push_back({text.substr(begin, end - begin), static_cast<uint32_t>(begin)});
        begin = end + 1;
    }
    return lines;
}

constexpr size_t kNoLine = static_cast<size_t>(-1);

// For each line of `before` the same one in `after`, or kNoLine. Lines found once in both that are in the same order hold
// their place, and equal lines next to one that does belong with it.
std::vector<size_t> matchedLines(const std::vector<Line>& before, const std::vector<Line>& after)
{
    struct Places {
        size_t before = kNoLine;
        size_t after = kNoLine;
        bool once = true;
    };
    std::unordered_map<std::string_view, Places> places;
    const auto note = [&](const std::vector<Line>& lines, size_t Places::*place) {
        for (size_t i = 0; i < lines.size(); ++i) {
            Places& found = places[lines[i].text];
            found.once = found.once && found.*place == kNoLine;
            found.*place = i;
        }
    };
    note(before, &Places::before);
    note(after, &Places::after);
    std::vector<std::pair<size_t, size_t>> pairs;
    for (const auto& [text, found] : places) {
        if (found.once && found.before != kNoLine && found.after != kNoLine) {
            pairs.push_back({found.before, found.after});
        }
    }
    std::sort(pairs.begin(), pairs.end());
    // The longest run of them that rises in `after` too: `ends[n]` is the pair that ends the best one of n + 1.
    std::vector<size_t> ends;
    std::vector<size_t> previous(pairs.size(), kNoLine);
    for (size_t i = 0; i < pairs.size(); ++i) {
        const auto place = std::lower_bound(ends.begin(), ends.end(), pairs[i].second, [&](size_t end, size_t line) { return pairs[end].second < line; });
        previous[i] = place != ends.begin() ? *(place - 1) : kNoLine;
        if (place == ends.end()) {
            ends.push_back(i);
        }
        else {
            *place = i;
        }
    }
    std::vector<size_t> matched(before.size(), kNoLine);
    std::vector<bool> taken(after.size(), false);
    for (size_t i = ends.empty() ? kNoLine : ends.back(); i != kNoLine; i = previous[i]) {
        matched[pairs[i].first] = pairs[i].second;
        taken[pairs[i].second] = true;
    }
    const auto extend = [&](size_t line, size_t to) {
        if (matched[line] == kNoLine && !taken[to] && before[line].text == after[to].text) {
            matched[line] = to;
            taken[to] = true;
        }
    };
    extend(0, 0);
    for (size_t i = 1; i < before.size(); ++i) {
        if (matched[i - 1] != kNoLine && matched[i - 1] + 1 < after.size()) {
            extend(i, matched[i - 1] + 1);
        }
    }
    extend(before.size() - 1, after.size() - 1);
    for (size_t i = before.size() - 1; i > 0; --i) {
        if (matched[i] != kNoLine && matched[i] > 0) {
            extend(i - 1, matched[i] - 1);
        }
    }
    return matched;
}

// Those on lines that `text` still has, where they are there.
std::vector<SemanticToken> movedTo(std::string_view text, std::vector<SemanticToken> tokens, std::string_view from)
{
    const std::vector<Line> before = linesOf(from);
    const std::vector<Line> after = linesOf(text);
    const std::vector<size_t> matched = matchedLines(before, after);
    std::vector<SemanticToken> result;
    for (SemanticToken& token : tokens) {
        const size_t line = token.range.start.line - 1;
        const size_t to = line < matched.size() ? matched[line] : kNoLine;
        if (to == kNoLine) {
            continue;
        }
        token.range.start.line = token.range.end.line = static_cast<uint32_t>(to + 1);
        token.range.offset = token.range.offset - before[line].offset + after[to].offset;
        token.range.endOffset = token.range.endOffset - before[line].offset + after[to].offset;
        result.push_back(token);
    }
    // Extending from both sides can cross.
    std::sort(result.begin(), result.end(), [](const SemanticToken& a, const SemanticToken& b) { return a.range.offset < b.range.offset; });
    return result;
}

}

std::vector<SemanticToken> Workspace::semanticTokens(const std::string& path)
{
    Impl::Document& document = impl_->document(path);
    const query::Session& session = impl_->analyzed(document);
    if (!session.hasSyntaxError()) {
        return tokensOf(*document.uses, session.file());
    }
    const Impl::Clean* clean = impl_->cleanAnalysis(document);
    if (clean == nullptr) {
        return {};
    }
    return movedTo(document.text, tokensOf(*clean->uses, clean->session->file()), clean->text);
}

}
