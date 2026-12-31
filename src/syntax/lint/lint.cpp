#include "lint/lint.h"

#include <algorithm>
#include <unordered_set>

namespace bob::lint {

using ast::Node;
using ast::NodeKind;
using lexer::Token;
using lexer::TokenKind;

namespace {

// The order the interface writer uses, extended to every attribute: what the
// declaration is, then C interop, storage and locks, layout, and last the switches
// that change how its code is checked or compiled.
constexpr std::string_view canonicalOrder[] = {
    "interface", "depends", "source", "lines", "reflector", "runs", "intrinsic", "open", "static", "override", "compiletime", "constant", "threadLocal", "executor", "mutating", "async", "runsOn", "interrupt", "deferred", "protocol", "default", "abstract", "private",
    "shareable", "extensionsInside", "opaque", "alias", "extern", "symbol", "strings", "variadic", "links", "dll", "weak", "unowned", "atomic", "mutex", "spinLock", "stack",
    "heap", "initialized", "union", "packed", "align", "bits", "volatile", "keeps", "holds", "receiver", "fails", "abiFails", "contract", "contractFrame", "unbuildable", "subclassed", "unsendable", "reflect",
    "noalloc", "allocates", "overflow", "contracts",
};

class Linter {
public:
    Linter(const parser::ParsedUnit& parsed, std::string_view text) : tokens_(parsed.tokens), text_(text) {}

    std::vector<Finding> run(const Node* unit)
    {
        visit(unit);
        std::sort(findings_.begin(), findings_.end(), [](const Finding& a, const Finding& b) { return a.range.begin < b.range.begin; });
        return std::move(findings_);
    }

private:
    void visit(const Node* node)
    {
        if (node == nullptr) {
            return;
        }
        checkAttributes(node);
        if (node->kind == NodeKind::ifStmt) {
            auto statement = static_cast<const ast::IfStmt*>(node);
            checkCondition(node, statement->thenBody, TokenKind::kwIf, "if");
        }
        else if (node->kind == NodeKind::whileStmt) {
            auto statement = static_cast<const ast::WhileStmt*>(node);
            checkCondition(node, statement->body, TokenKind::kwWhile, "while");
        }
        for (const ast::ChildRef& child : ast::childrenOf(node)) {
            visit(child.node);
        }
    }

    // Index of the token that starts at `offset`, or -1.
    long tokenAt(uint32_t offset) const
    {
        const auto& list = tokens_.tokens;
        auto it = std::lower_bound(list.begin(), list.end(), offset, [](const Token& token, uint32_t value) { return token.range.begin < value; });
        if (it == list.end() || it->range.begin != offset) {
            return -1;
        }
        return static_cast<long>(it - list.begin());
    }

    // Index of the last token that ends at or before `offset`.
    long tokenEndingAt(uint32_t offset) const
    {
        const auto& list = tokens_.tokens;
        auto it = std::lower_bound(list.begin(), list.end(), offset, [](const Token& token, uint32_t value) { return token.range.begin < value; });
        return static_cast<long>(it - list.begin()) - 1;
    }

    bool hasComment(long from, long to) const
    {
        for (long i = from; i <= to; ++i) {
            const Token& token = tokens_.tokens[static_cast<size_t>(i)];
            for (uint32_t t = 0; t < token.triviaCount; ++t) {
                lexer::TriviaKind kind = tokens_.trivia[token.triviaBegin + t].kind;
                if (kind == lexer::TriviaKind::lineComment || kind == lexer::TriviaKind::blockComment) {
                    return true;
                }
            }
        }
        return false;
    }

    std::string_view textOf(SourceRange range) const { return text_.substr(range.begin, range.end - range.begin); }

    void checkAttributes(const Node* node)
    {
        const std::vector<ast::Attribute*>& attributes = node->attributes;
        if (attributes.empty() || !seen_.insert(attributes.front()).second) {
            return;
        }
        long first = tokenAt(attributes.front()->range.begin);
        long last = tokenEndingAt(attributes.back()->range.end);
        if (first <= 0 || last < 0 || static_cast<size_t>(last + 1) >= tokens_.tokens.size()) {
            return;
        }
        long open = first - 1;
        long close = last + 1;
        const auto& list = tokens_.tokens;
        if (list[static_cast<size_t>(open)].kind != TokenKind::attributeOpen || list[static_cast<size_t>(close)].kind != TokenKind::rightBracket) {
            return;
        }
        // Only attributes and their brackets and commas may lie between: otherwise these
        // attributes didn't come from one run of groups, and rewriting would move code.
        int groups = 0;
        size_t next = 0;
        for (long i = open; i <= close; ++i) {
            const Token& token = list[static_cast<size_t>(i)];
            while (next < attributes.size() && attributes[next]->range.end <= token.range.begin) {
                ++next;
            }
            bool inside = next < attributes.size() && attributes[next]->range.begin <= token.range.begin;
            if (inside) {
                continue;
            }
            if (token.kind == TokenKind::attributeOpen) {
                ++groups;
            }
            else if (token.kind != TokenKind::rightBracket && token.kind != TokenKind::comma) {
                return;
            }
        }
        std::vector<const ast::Attribute*> sorted(attributes.begin(), attributes.end());
        std::stable_sort(sorted.begin(), sorted.end(),
                         [](const ast::Attribute* a, const ast::Attribute* b) { return attributeRank(a->name) < attributeRank(b->name); });
        bool ordered = std::equal(sorted.begin(), sorted.end(), attributes.begin());
        if (groups == 1 && ordered) {
            return;
        }
        std::string canonical = "@[";
        for (size_t i = 0; i < sorted.size(); ++i) {
            canonical += (i == 0 ? "" : ", ") + std::string(textOf(sorted[i]->range));
        }
        canonical += "]";
        SourceRange span{list[static_cast<size_t>(open)].range.begin, list[static_cast<size_t>(close)].range.end};
        Finding finding;
        finding.range = span;
        if (groups > 1) {
            finding.code = "lint.attributeGroups";
            finding.message = "write a declaration's attributes as one group, in the canonical order: '" + canonical + "'";
        }
        else {
            finding.code = "lint.attributeOrder";
            finding.message = "write the attributes in the canonical order: '" + canonical + "'";
        }
        if (!hasComment(open + 1, close)) {
            finding.edits.push_back({span, canonical});
        }
        findings_.push_back(std::move(finding));
    }

    // `if (n = 0) {` → `if n = 0 {`: only when one pair of parentheses holds the whole condition.
    void checkCondition(const Node* statement, const Node* body, TokenKind keyword, const char* word)
    {
        if (body == nullptr) {
            return;
        }
        long at = tokenAt(statement->range.begin);
        const auto& list = tokens_.tokens;
        if (at < 0 || list[static_cast<size_t>(at)].kind != keyword || static_cast<size_t>(at + 1) >= list.size() ||
            list[static_cast<size_t>(at + 1)].kind != TokenKind::leftParen) {
            return;
        }
        long open = at + 1;
        long close = -1;
        int depth = 0;
        for (long i = open; static_cast<size_t>(i) < list.size(); ++i) {
            TokenKind kind = list[static_cast<size_t>(i)].kind;
            if (kind == TokenKind::leftParen) {
                ++depth;
            }
            else if (kind == TokenKind::rightParen && --depth == 0) {
                close = i;
                break;
            }
        }
        if (close < 0 || static_cast<size_t>(close + 1) >= list.size()) {
            return;
        }
        const Token& after = list[static_cast<size_t>(close + 1)];
        if (after.kind != TokenKind::leftBrace || after.range.begin != body->range.begin) {
            return;
        }
        const Token& openToken = list[static_cast<size_t>(open)];
        const Token& closeToken = list[static_cast<size_t>(close)];
        Finding finding;
        finding.code = "lint.conditionParentheses";
        finding.range = {openToken.range.begin, closeToken.range.end};
        finding.message = std::string("an '") + word + "' condition needs no parentheses: '" + word + " " +
                          std::string(textOf({openToken.range.end, closeToken.range.begin})) + " {'";
        if (!hasComment(open, close + 1)) {
            finding.edits.push_back({openToken.range, openToken.triviaCount == 0 ? " " : ""});
            finding.edits.push_back({closeToken.range, after.triviaCount == 0 ? " " : ""});
        }
        findings_.push_back(std::move(finding));
    }

    const lexer::TokenStream& tokens_;
    std::string_view text_;
    std::vector<Finding> findings_;
    std::unordered_set<const ast::Attribute*> seen_;
};

}

int attributeRank(std::string_view name)
{
    for (size_t i = 0; i < std::size(canonicalOrder); ++i) {
        if (canonicalOrder[i] == name) {
            return static_cast<int>(i);
        }
    }
    return static_cast<int>(std::size(canonicalOrder));
}

bool isKnownAttribute(std::string_view name)
{
    return attributeRank(name) < static_cast<int>(std::size(canonicalOrder));
}

std::vector<Finding> lintUnit(const parser::ParsedUnit& parsed, std::string_view text)
{
    if (parsed.unit == nullptr) {
        return {};
    }
    return Linter(parsed, text).run(parsed.unit);
}

std::string applyEdits(std::string_view text, std::vector<Edit> edits)
{
    std::stable_sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.range.begin < b.range.begin; });
    std::string out;
    uint32_t position = 0;
    for (const Edit& edit : edits) {
        if (edit.range.begin < position || edit.range.end > text.size()) {
            continue;
        }
        out.append(text.substr(position, edit.range.begin - position));
        out += edit.text;
        position = edit.range.end;
    }
    out.append(text.substr(position));
    return out;
}

}
