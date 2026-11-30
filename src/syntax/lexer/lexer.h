#pragma once

#include "diagnostics/diagnostics.h"
#include "lexer/token.h"

#include <string_view>

namespace bob::lexer {

// Converts source text to a lossless TokenStream. Never stops at an error:
// bad input becomes an `invalid` token plus a diagnostic, so tools (syntax
// highlighters, formatters) always get a complete stream.
class Lexer {
public:
    Lexer(std::string_view text, DiagnosticEngine& diagnostics);

    TokenStream tokenize();

private:
    void lexTrivia(TokenStream& stream);
    Token lexToken();
    Token makeToken(TokenKind kind, uint32_t begin);
    Token lexNumber(uint32_t begin);
    Token lexIdentifier(uint32_t begin);
    Token lexQuoted(uint32_t begin, char quote);
    Token lexStringPart(uint32_t begin, bool continuation);
    Token lexOperator(uint32_t begin);

    char peek(uint32_t ahead = 0) const;
    bool atEnd() const { return pos_ >= text_.size(); }

    std::string_view text_;
    DiagnosticEngine& diagnostics_;
    uint32_t pos_ = 0;
    // One entry per open `\(` in a string: the parentheses opened inside it so far.
    std::vector<uint32_t> interpolations_;
};

TokenStream tokenize(std::string_view text, DiagnosticEngine& diagnostics);

// Whether `word` is reserved (`return`, `if`, `fail` …): tools that write bob
// source can't use it as a name.
bool isReservedWord(std::string_view word);

}
