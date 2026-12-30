#include "repair.h"

#include "ast/ast.h"
#include "diagnostics/diagnostics.h"
#include "lexer/lexer.h"
#include "parser/parser.h"

#include <algorithm>
#include <vector>

namespace bob::tooling {

using namespace bob::ast;
using lexer::Token;
using lexer::TokenKind;

namespace {

const char* const missingName = "bobMissingName";
constexpr int kMaxRounds = 16;

struct Open {
    TokenKind kind = TokenKind::invalid;
    bool inExpression = false;   // a `{` that starts a block literal: its statement goes on after the `}`
};

bool wantsOperand(TokenKind kind)
{
    switch (kind) {
    case TokenKind::keywordSelector:
    case TokenKind::binaryOperator:
    case TokenKind::assign:
    case TokenKind::colon:
    case TokenKind::comma:
    case TokenKind::dot:
    case TokenKind::leftParen:
    case TokenKind::arrow:
    case TokenKind::stringHead:
    case TokenKind::stringMiddle:
    case TokenKind::kwAnd:
    case TokenKind::kwOr:
    case TokenKind::kwShl:
    case TokenKind::kwShr:
    case TokenKind::kwXor:
    case TokenKind::kwIf:
    case TokenKind::kwWhile:
    case TokenKind::kwIn:
    case TokenKind::kwCase:
    case TokenKind::kwFail:
    case TokenKind::kwDefer:
        return true;
    default:
        return false;
    }
}

bool opensBlockLiteral(const std::vector<Token>& tokens, size_t brace)
{
    if (brace == 0) {
        return false;
    }
    const Token& before = tokens[brace - 1];
    switch (before.kind) {
    case TokenKind::kwReturn:
    case TokenKind::leftBracket:
        return true;
    case TokenKind::identifier:
        return before.text == "ifFailed";
    case TokenKind::arrow:
        return false;
    default:
        return wantsOperand(before.kind);
    }
}

// What the tokens before the word leave open.
struct Unfinished {
    std::vector<Open> open;
    bool statement = false;    // a statement has begun and hasn't ended
    TokenKind control = TokenKind::invalid;   // its `if`, `while`, `for` or `case`, still without a body
    bool controlIsValue = false;
    bool operand = false;      // an expression has to come next
};

Unfinished unfinishedIn(const std::vector<Token>& tokens)
{
    Unfinished result;
    std::vector<Unfinished> outer;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const Token& token = tokens[i];
        switch (token.kind) {
        case TokenKind::endOfFile:
            continue;
        case TokenKind::leftBrace: {
            const bool literal = opensBlockLiteral(tokens, i);
            result.statement = result.statement && literal;
            result.control = literal ? result.control : TokenKind::invalid;
            outer.push_back(result);
            result.open.push_back({token.kind, literal});
            result.statement = false;
            result.control = TokenKind::invalid;
            continue;
        }
        case TokenKind::rightBrace:
            while (!result.open.empty() && result.open.back().kind != TokenKind::leftBrace) {
                result.open.pop_back();
            }
            if (!outer.empty()) {
                result = outer.back();
                outer.pop_back();
            }
            continue;
        case TokenKind::semicolon:
            while (!result.open.empty() && result.open.back().kind != TokenKind::leftBrace) {
                result.open.pop_back();   // left open by an earlier statement, which is blanked out
            }
            result.statement = false;
            result.control = TokenKind::invalid;
            continue;
        case TokenKind::leftParen:
        case TokenKind::leftBracket:
        case TokenKind::attributeOpen:
        case TokenKind::stringHead:
            result.open.push_back({token.kind, false});
            break;
        case TokenKind::rightParen:
        case TokenKind::rightBracket:
        case TokenKind::stringTail:
            if (!result.open.empty() && result.open.back().kind != TokenKind::leftBrace) {
                result.open.pop_back();
            }
            break;
        case TokenKind::kwIf:
        case TokenKind::kwWhile:
        case TokenKind::kwFor:
        case TokenKind::kwCase:
            result.control = token.kind;
            result.controlIsValue = result.statement && tokens[i - 1].kind != TokenKind::kwElse;
            break;
        default:
            break;
        }
        result.statement = true;
    }
    const size_t last = tokens.size() > 1 ? tokens.size() - 2 : 0;
    result.operand = tokens.size() > 1 && wantsOperand(tokens[last].kind);
    return result;
}

// Closes `open` down to its innermost brace.
std::string closeBrackets(std::vector<Open>& open)
{
    std::string result;
    while (!open.empty() && open.back().kind != TokenKind::leftBrace) {
        const TokenKind kind = open.back().kind;
        result += kind == TokenKind::leftParen ? ")" : kind == TokenKind::stringHead ? ")\"" : "]";
        open.pop_back();
    }
    return result;
}

std::string finish(const Unfinished& unfinished, std::vector<Open>& open)
{
    std::string result = unfinished.operand ? missingName : "";
    result += closeBrackets(open);
    if (unfinished.control != TokenKind::invalid) {
        const std::string arm = std::string(" { ") + missingName + " }";
        result += unfinished.controlIsValue ? arm + " else" + arm + ";" : " {}";
    }
    else if (unfinished.statement) {
        result += ";";
    }
    return result;
}

// Closes the innermost `count` braces, and the statements they are in.
std::string closeBraces(std::vector<Open>& open, size_t count)
{
    std::string result;
    for (size_t i = 0; i < count && !open.empty(); ++i) {
        const bool inExpression = open.back().inExpression;
        open.pop_back();
        result += " }";
        if (inExpression) {
            result += closeBrackets(open) + ";";
        }
    }
    return result;
}

// Where the statement's own text ends after the word: its `;`, the `}` around it or the end of the line, whichever comes
// first. A bracket or block opened on the line is skipped whole.
uint32_t endOfStatement(std::string_view text, uint32_t from)
{
    DiagnosticEngine ignored;
    const std::string rest(text.substr(from));
    const lexer::TokenStream stream = lexer::tokenize(rest, ignored);
    int depth = 0;
    uint32_t end = 0;
    for (const Token& token : stream.tokens) {
        if (token.kind == TokenKind::endOfFile) {
            break;
        }
        if (depth == 0 && rest.substr(end, token.range.begin - end).find('\n') != std::string::npos) {
            break;
        }
        if (token.kind == TokenKind::leftBrace || token.kind == TokenKind::leftParen || token.kind == TokenKind::leftBracket ||
            token.kind == TokenKind::attributeOpen) {
            ++depth;
        }
        else if (token.kind == TokenKind::rightBrace && depth == 0) {
            break;
        }
        else if (token.kind == TokenKind::rightBrace || token.kind == TokenKind::rightParen || token.kind == TokenKind::rightBracket) {
            depth = std::max(0, depth - 1);
        }
        end = token.range.end;
        if (token.kind == TokenKind::semicolon && depth == 0) {
            break;
        }
    }
    return from + end;
}

size_t unclosedBraces(const std::string& text)
{
    DiagnosticEngine ignored;
    const lexer::TokenStream stream = lexer::tokenize(text, ignored);
    size_t open = 0;
    for (const Token& token : stream.tokens) {
        if (token.kind == TokenKind::leftBrace) {
            ++open;
        }
        else if (token.kind == TokenKind::rightBrace && open > 0) {
            --open;
        }
    }
    return open;
}

bool blank(std::string& text, SourceRange range)
{
    bool changed = false;
    for (uint32_t i = range.begin; i < range.end && i < text.size(); ++i) {
        if (text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') {
            text[i] = ' ';
            changed = true;
        }
    }
    return changed;
}

bool isListItem(const Node* node)
{
    switch (node->kind) {
    case NodeKind::expressionStmt:
    case NodeKind::assignment:
    case NodeKind::variableDecl:
    case NodeKind::returnStmt:
    case NodeKind::error:
    case NodeKind::fieldDecl:
    case NodeKind::messageDecl:
    case NodeKind::classDecl:
    case NodeKind::recordDecl:
    case NodeKind::enumDecl:
    case NodeKind::typeAliasDecl:
    case NodeKind::extendsDecl:
        return true;
    default:
        return false;
    }
}

void collectErrors(const Node* root, std::vector<SourceRange>& out)
{
    std::vector<const Node*> pending{root};
    while (!pending.empty()) {
        const Node* node = pending.back();
        pending.pop_back();
        if (node->kind == NodeKind::error) {
            out.push_back(node->range);
            continue;
        }
        for (const ChildRef& child : childrenOf(node)) {
            pending.push_back(child.node);
        }
    }
}

// Blanks out what doesn't parse, statement by statement or member by member, but never the one at [keepBegin, keepEnd).
bool blankErrors(std::string& text, uint32_t keepBegin, uint32_t keepEnd)
{
    const auto isKept = [&](SourceRange range) { return range.begin < keepEnd && keepBegin < range.end; };
    for (int round = 0; round < kMaxRounds; ++round) {
        DiagnosticEngine diagnostics;
        const parser::ParsedUnit parsed = parser::parseSource(text, diagnostics);
        if (diagnostics.errorCount() == 0) {
            return true;
        }
        if (parsed.unit == nullptr) {
            return false;
        }
        std::vector<SourceRange> broken;
        collectErrors(parsed.unit, broken);
        bool changed = false;
        for (const Diagnostic& diagnostic : diagnostics.diagnostics()) {
            if (diagnostic.severity != Severity::error) {
                continue;
            }
            const uint32_t at = diagnostic.range.begin;
            if (diagnostic.code == "parse.expectedSemicolon" && at < text.size() && (text[at] == ' ' || text[at] == '\r' || text[at] == '\n')) {
                text[at] = ';';   // the statement is whole without it
                changed = true;
                continue;
            }
            const bool covered = std::any_of(broken.begin(), broken.end(), [at](SourceRange r) { return r.begin <= at && at <= r.end; });
            if (covered) {
                continue;
            }
            const Node* node = findInnermostNode(parsed.unit, at);
            while (node != nullptr && !isListItem(node)) {
                node = node->parent;
            }
            if (node != nullptr) {
                broken.push_back(node->range);
            }
        }
        for (const SourceRange range : broken) {
            if (isKept(range)) {
                return false;
            }
            changed = blank(text, range) || changed;
        }
        if (!changed) {
            return false;
        }
    }
    return false;
}

bool parses(const std::string& text)
{
    DiagnosticEngine diagnostics;
    parser::parseSource(text, diagnostics);
    return diagnostics.errorCount() == 0;
}

// The word can't start in a string or a comment.
bool isInCode(const std::string& before, const lexer::TokenStream& stream)
{
    const auto lineEnds = [&](uint32_t from) { return before.find('\n', from) != std::string::npos; };
    if (!stream.trivia.empty()) {
        const lexer::Trivia& last = stream.trivia.back();
        const bool atEnd = last.range.end == before.size();
        if (atEnd && last.kind == lexer::TriviaKind::lineComment && !lineEnds(last.range.begin)) {
            return false;
        }
        if (atEnd && last.kind == lexer::TriviaKind::blockComment && before.substr(before.size() - 2) != "}#") {
            return false;
        }
    }
    for (const Token& token : stream.tokens) {
        if (token.kind == TokenKind::invalid && !token.text.empty() && (token.text[0] == '"' || token.text[0] == '\'' || token.text[0] == ')') &&
            token.range.end == before.size()) {
            return false;
        }
    }
    return true;
}

}

std::optional<std::string> repairedCopy(std::string_view text, uint32_t wordBegin, uint32_t wordEnd)
{
    const std::string before(text.substr(0, wordBegin));
    DiagnosticEngine ignored;
    const lexer::TokenStream stream = lexer::tokenize(before, ignored);
    if (!isInCode(before, stream)) {
        return std::nullopt;
    }
    const Unfinished unfinished = unfinishedIn(stream.tokens);

    // Only the word is missing (`x := |;`).
    std::string copy = before + (unfinished.operand ? missingName : "") + std::string(text.substr(wordEnd));
    if (parses(copy)) {
        return copy;
    }

    // The statement isn't finished: finish it here, and drop what's left of it on the line.
    std::vector<Open> open = unfinished.open;
    copy = before + finish(unfinished, open);
    const std::string after(text.substr(endOfStatement(text, wordEnd)));
    copy += closeBraces(open, unclosedBraces(copy + after));
    uint32_t kept = static_cast<uint32_t>(copy.size());
    const uint32_t statement = wordBegin > 0 ? wordBegin - 1 : 0;
    copy += after;
    if (blankErrors(copy, statement, kept)) {
        return copy;
    }

    // What follows can't be made to parse around it: do without.
    open = unfinished.open;
    copy = before + finish(unfinished, open);
    copy += closeBraces(open, open.size());
    kept = static_cast<uint32_t>(copy.size());
    if (blankErrors(copy, statement, kept)) {
        return copy;
    }
    return std::nullopt;
}

}
