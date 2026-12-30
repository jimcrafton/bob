#include "parser/parser.h"

#include "lexer/lexer.h"
#include "lexer/literals.h"

#include <algorithm>
#include <unordered_set>

namespace bob::parser {

using lexer::Token;
using lexer::TokenKind;
using namespace ast;

namespace {

template <class T>
class ValueRestorer {
public:
    ValueRestorer(T& ref, T value) : ref_(ref), saved_(ref)
    {
        ref_ = value;
    }
    ~ValueRestorer()
    {
        ref_ = saved_;
    }
    ValueRestorer(const ValueRestorer&) = delete;
    ValueRestorer& operator=(const ValueRestorer&) = delete;

private:
    T& ref_;
    T saved_;
};

std::string stripColon(std::string_view keyword)
{
    if (!keyword.empty() && keyword.back() == ':') {
        keyword.remove_suffix(1);
    }
    return std::string(keyword);
}

}

int binaryPrecedence(std::string_view op)
{
    if (op == "or" || op == "xor") {
        return 1;
    }
    if (op == "and") {
        return 2;
    }
    if (op == "=" || op == "<>" || op == "<" || op == "<=" || op == ">" || op == ">=") {
        return 3;
    }
    if (op == "*" || op == "/" || op == "%" || op == "shl" || op == "shr") {
        return 5;
    }
    return 4;
}

ParsedUnit parseSource(std::string_view text, DiagnosticEngine& diagnostics, ast::NodeId firstId)
{
    ParsedUnit result;
    result.tokens = lexer::tokenize(text, diagnostics);
    result.arena = std::make_unique<AstArena>(firstId);
    Parser parser(text, result.tokens, *result.arena, diagnostics);
    result.unit = parser.parseUnit();
    return result;
}

Parser::Parser(std::string_view text, const lexer::TokenStream& stream, AstArena& arena, DiagnosticEngine& diagnostics)
    : text_(text), stream_(stream), arena_(arena), diagnostics_(diagnostics)
{
    for (const Token& token : stream.tokens) {
        if (token.kind != TokenKind::invalid) {
            tokens_.push_back(token);
        }
    }
    if (tokens_.empty() || tokens_.back().kind != TokenKind::endOfFile) {
        Token eof;
        eof.kind = TokenKind::endOfFile;
        tokens_.push_back(eof);
    }
}

// ---------------------------------------------------------------------------
// token helpers

const Token& Parser::peek(size_t ahead) const
{
    size_t index = std::min(pos_ + ahead, tokens_.size() - 1);
    return tokens_[index];
}

bool Parser::at(TokenKind kind, size_t ahead) const
{
    return peek(ahead).kind == kind;
}

bool Parser::atWord(std::string_view word, size_t ahead) const
{
    const Token& token = peek(ahead);
    return token.kind == TokenKind::identifier && token.text == word;
}

bool Parser::atOperator(std::string_view op, size_t ahead) const
{
    const Token& token = peek(ahead);
    return token.kind == TokenKind::binaryOperator && token.text == op;
}

bool Parser::atArithmetic(size_t ahead) const
{
    const Token& token = peek(ahead);
    return token.kind == TokenKind::binaryOperator && token.text.size() == 1 && std::string_view("+-*/%").find(token.text) != std::string_view::npos;
}

bool Parser::atConstantGroup() const
{
    int open = 0;
    for (size_t i = 0; at(TokenKind::leftParen, i) || open > 0; ++i) {
        if (atArithmetic(i)) {
            return true;
        }
        if (at(TokenKind::endOfFile, i) || at(TokenKind::semicolon, i) || at(TokenKind::leftBrace, i)) {
            return false;
        }
        open += at(TokenKind::leftParen, i) ? 1 : at(TokenKind::rightParen, i) ? -1 : 0;
    }
    return false;
}

bool Parser::atKeywordPart(size_t ahead) const
{
    return at(TokenKind::keywordSelector, ahead) || (at(TokenKind::identifier, ahead) && at(TokenKind::colon, ahead + 1));
}

const Token& Parser::advance()
{
    const Token& token = tokens_[pos_];
    if (token.kind != TokenKind::endOfFile) {
        ++pos_;
        lastEnd_ = token.range.end;
    }
    return token;
}

bool Parser::accept(TokenKind kind)
{
    if (at(kind)) {
        advance();
        return true;
    }
    return false;
}

const Token& Parser::expect(TokenKind kind, const char* what)
{
    if (!at(kind)) {
        failExpected(what);
    }
    return advance();
}

void Parser::fail(SourceRange range, const char* code, const std::string& message)
{
    diagnostics_.error(range, code, message);
    throw ParseAbort{};
}

void Parser::failExpected(const char* what)
{
    fail(current().range, "parse.expected", std::string("expected ") + what + ", found " + lexer::describeToken(current()));
}

void Parser::expectTerminator()
{
    if (accept(TokenKind::semicolon) || at(TokenKind::rightBrace)) {
        return;
    }
    diagnostics_.error({lastEnd_, lastEnd_}, "parse.expectedSemicolon",
                       "expected ';' after the statement, found " + lexer::describeToken(current()));
}

SourceRange Parser::rangeFrom(uint32_t begin) const
{
    return {begin, std::max(begin, lastEnd_)};
}

std::string Parser::takeKeywordPart(SourceRange* range)
{
    if (at(TokenKind::keywordSelector)) {
        const Token& token = advance();
        if (range != nullptr) {
            *range = {token.range.begin, token.range.end - 1};
        }
        return stripColon(token.text);
    }
    const Token& name = expect(TokenKind::identifier, "a name");
    expect(TokenKind::colon, "':'");
    if (range != nullptr) {
        *range = name.range;
    }
    return std::string(name.text);
}

// ---------------------------------------------------------------------------
// error recovery

void Parser::synchronize()
{
    int depth = 0;
    while (!at(TokenKind::endOfFile)) {
        TokenKind kind = current().kind;
        if (kind == TokenKind::leftBrace || kind == TokenKind::leftParen || kind == TokenKind::leftBracket ||
            kind == TokenKind::attributeOpen) {
            ++depth;
            advance();
            continue;
        }
        if (kind == TokenKind::rightBrace) {
            if (depth == 0) {
                return;
            }
            --depth;
            advance();
            if (depth == 0) {
                accept(TokenKind::semicolon);
                return;
            }
            continue;
        }
        if (kind == TokenKind::rightParen || kind == TokenKind::rightBracket) {
            depth = std::max(0, depth - 1);
            advance();
            continue;
        }
        if (kind == TokenKind::semicolon && depth == 0) {
            advance();
            return;
        }
        advance();
    }
}

void Parser::reportTooDeep(SourceRange range, const std::string& message)
{
    if (!tooDeepReported_) {
        tooDeepReported_ = true;
        diagnostics_.error(range, "parse.tooDeep", message);
    }
}

void Parser::skipGroup()
{
    int depth = 0;
    while (!at(TokenKind::endOfFile)) {
        switch (advance().kind) {
        case TokenKind::leftBrace:
        case TokenKind::leftParen:
        case TokenKind::leftBracket:
        case TokenKind::attributeOpen:
        case TokenKind::stringHead:
            ++depth;
            break;
        case TokenKind::rightBrace:
        case TokenKind::rightParen:
        case TokenKind::rightBracket:
        case TokenKind::stringTail:
            --depth;
            if (depth <= 0) {
                return;
            }
            break;
        default:
            break;
        }
    }
}

Node* Parser::skipNested()
{
    const SourceRange at = current().range;
    reportTooDeep(at, "nested more than " + std::to_string(kMaxNesting) + " levels deep");
    skipGroup();
    ErrorNode* node = make<ErrorNode>(at.begin);
    node->range = rangeFrom(at.begin);
    return node;
}

Node* Parser::skipNestedElseIfs()
{
    Node* skipped = skipNested();   // `if c { … }`, up to the first group's end
    while (at(TokenKind::kwElse) || at(TokenKind::leftBrace)) {
        skipGroup();
    }
    skipped->range = rangeFrom(skipped->range.begin);
    return skipped;
}

int Parser::measure(Node* node)
{
    const auto heightOf = [this](const Node* of) -> int& { return heights_[of->id - arena_.firstId()]; };
    heights_.resize(arena_.size(), 0);
    if (heightOf(node) != 0) {
        return heightOf(node);
    }
    visits_.push_back(Visit{node, childrenOf(node)});
    while (!visits_.empty()) {
        Visit& visit = visits_.back();
        if (visit.next == visit.children.size()) {
            const int height = visit.below + 1;
            heightOf(visit.node) = height;
            visits_.pop_back();
            if (!visits_.empty()) {
                visits_.back().below = std::max(visits_.back().below, height);
            }
            continue;
        }
        Node* child = visit.children[visit.next].node;
        ++visit.next;
        child->parent = visit.node;
        if (heightOf(child) != 0) {
            visit.below = std::max(visit.below, heightOf(child));
        }
        else if (ChildList children = childrenOf(child); children.size() == 0) {
            heightOf(child) = 1;
            visit.below = std::max(visit.below, 1);
        }
        else {
            visits_.push_back(Visit{child, std::move(children)});
        }
    }
    return heightOf(node);
}

Node* Parser::recover(uint32_t begin)
{
    synchronize();
    ErrorNode* node = make<ErrorNode>(begin);
    node->range = rangeFrom(begin);
    return node;
}

template <class ParseOne>
void Parser::parseList(std::vector<Node*>& out, ParseOne parseOne)
{
    while (!at(TokenKind::rightBrace) && !at(TokenKind::endOfFile)) {
        size_t startPos = pos_;
        uint32_t begin = current().range.begin;
        bool savedCaseMode = caseLabelMode_;
        try {
            Node* parsed = parseOne();
            if (measure(parsed) > kMaxTreeHeight) {
                reportTooDeep(parsed->range, "more than " + std::to_string(kMaxTreeHeight) +
                                                 " operations deep; split it up, with a variable for a part of a long expression");
                ErrorNode* error = make<ErrorNode>(parsed->range.begin);
                error->range = parsed->range;
                measure(error);
                parsed = error;
            }
            out.push_back(parsed);
        }
        catch (const ParseAbort&) {
            pendingPrimary_ = nullptr;
            caseLabelMode_ = savedCaseMode;
            caseLabelEnded_ = false;
            out.push_back(recover(begin));
        }
        if (pos_ == startPos && !at(TokenKind::rightBrace) && !at(TokenKind::endOfFile)) {
            advance();
        }
    }
}

// ---------------------------------------------------------------------------
// attributes, names, unit

std::vector<Attribute*> Parser::parseAttributes()
{
    std::vector<Attribute*> out;
    while (at(TokenKind::attributeOpen)) {
        uint32_t groupBegin = advance().range.begin;
        size_t groupFirst = out.size();
        std::vector<SourceRange> commas;
        if (!at(TokenKind::rightBracket)) {
            do {
                if (out.size() > groupFirst) {
                    commas.push_back(tokens_[pos_ - 1].range);
                }
                uint32_t begin = current().range.begin;
                Attribute* attribute = make<Attribute>(begin);
                while (true) {
                    if (at(TokenKind::keywordSelector)) {
                        attribute->name += stripColon(advance().text);
                        attribute->value = parseAttributeValue();
                        break;
                    }
                    attribute->name += expect(TokenKind::identifier, "an attribute name").text;
                    if (at(TokenKind::dot) && (at(TokenKind::identifier, 1) || at(TokenKind::keywordSelector, 1))) {
                        advance();
                        attribute->name += '.';
                        continue;
                    }
                    if (accept(TokenKind::colon)) {
                        attribute->value = parseAttributeValue();
                    }
                    break;
                }
                attribute->range = rangeFrom(begin);
                out.push_back(attribute);
            } while (accept(TokenKind::comma));
        }
        const Token& close = expect(TokenKind::rightBracket, "']' to close the attribute list");
        for (size_t i = groupFirst; i < out.size(); ++i) {
            size_t index = i - groupFirst;
            AttributeRemoval removal;
            if (out.size() - groupFirst == 1) {
                removal.removal = {groupBegin, close.range.end};
                removal.wholeGroup = true;
            }
            else if (index > 0) {
                removal.removal = {commas[index - 1].begin, out[i]->range.end};
            }
            else {
                removal.removal = {out[i]->range.begin, out[i + 1]->range.begin};
            }
            attributeRemovals_[out[i]] = removal;
        }
    }
    return out;
}

// `@[unsafe]` became the keyword `unsafe` (design §6.4 item 6, D5): report it with the
// fix-it, drop it from `attributes`, and tell the caller to treat the construct as unsafe.
bool Parser::takeOldUnsafe(std::vector<Attribute*>& attributes)
{
    bool found = false;
    for (auto it = attributes.begin(); it != attributes.end();) {
        auto old = attributeRemovals_.find(*it);
        if ((*it)->name != "unsafe" || (*it)->value != nullptr || old == attributeRemovals_.end()) {
            ++it;
            continue;
        }
        found = true;
        const Token& construct = current();
        bool placeable = construct.kind == TokenKind::leftBrace || construct.kind == TokenKind::leftParen || atWord("msg");
        std::vector<FixIt> fixIts;
        if (placeable && old->second.wholeGroup && old->second.removal.end == lastEnd_) {
            fixIts.push_back({old->second.removal, "unsafe"});
        }
        else if (placeable) {
            SourceRange removal = old->second.removal;
            while (removal.end < text_.size() && (text_[removal.end] == ' ' || text_[removal.end] == '\t')) {
                ++removal.end;
            }
            fixIts.push_back({removal, ""});
            fixIts.push_back({{construct.range.begin, construct.range.begin}, "unsafe "});
        }
        diagnostics_.error((*it)->range, "parse.unsafeAttribute",
                           "'@[unsafe]' is now the keyword 'unsafe', written just before what it marks: 'unsafe { … }', 'unsafe ( … )' or 'unsafe msg …'",
                           std::move(fixIts));
        attributeRemovals_.erase(old);
        it = attributes.erase(it);
    }
    return found;
}

// A unit's own messages are class-side by nature (design §3.6, D6), so `@[static]` on one
// is a migration error; the fix-it removes it, and the line it stood on if it stood alone.
void Parser::takeOldStatic(std::vector<Attribute*>& attributes)
{
    for (auto it = attributes.begin(); it != attributes.end();) {
        auto old = attributeRemovals_.find(*it);
        if ((*it)->name != "static" || (*it)->value != nullptr || old == attributeRemovals_.end()) {
            ++it;
            continue;
        }
        SourceRange removal = old->second.removal;
        if (old->second.wholeGroup) {
            while (removal.end < text_.size() &&
                   (text_[removal.end] == ' ' || text_[removal.end] == '\t' || text_[removal.end] == '\r' || text_[removal.end] == '\n')) {
                ++removal.end;
            }
        }
        diagnostics_.error((*it)->range, "parse.unitMessageStatic",
                           "a unit's own messages are class-side already: drop '@[static]' and write 'msg …' at unit level",
                           {FixIt{removal, ""}});
        attributeRemovals_.erase(old);
        it = attributes.erase(it);
    }
}

// `range` widened to its whole lines when nothing else stands on them.
SourceRange Parser::lineRemoval(SourceRange range) const
{
    uint32_t begin = range.begin;
    while (begin > 0 && (text_[begin - 1] == ' ' || text_[begin - 1] == '\t')) {
        --begin;
    }
    uint32_t end = range.end;
    while (end < text_.size() && (text_[end] == ' ' || text_[end] == '\t')) {
        ++end;
    }
    bool lineStart = begin == 0 || text_[begin - 1] == '\n';
    bool lineEnd = end == text_.size() || text_[end] == '\r' || text_[end] == '\n';
    if (!lineStart || !lineEnd) {
        return {range.begin, end};
    }
    if (end < text_.size() && text_[end] == '\r') {
        ++end;
    }
    if (end < text_.size() && text_[end] == '\n') {
        ++end;
    }
    return {begin, end};
}

// `extends <unit> { … }` is gone (D6): the fix-it removes the wrapper's first and last
// lines and moves the lines between out by the wrapper's indentation.
void Parser::reportUnitExtends(const ExtendsDecl* decl, uint32_t headerEnd, uint32_t closeBegin)
{
    std::vector<FixIt> fixIts;
    SourceRange header = lineRemoval({decl->range.begin, headerEnd});
    SourceRange footer = lineRemoval({closeBegin, closeBegin + 1});
    fixIts.push_back({header, ""});
    fixIts.push_back({footer, ""});
    auto indentAt = [this](uint32_t position) {
        uint32_t lineBegin = position;
        while (lineBegin > 0 && text_[lineBegin - 1] != '\n') {
            --lineBegin;
        }
        uint32_t end = lineBegin;
        while (end < text_.size() && (text_[end] == ' ' || text_[end] == '\t')) {
            ++end;
        }
        return end - lineBegin;
    };
    uint32_t inner = 0;
    if (!decl->members.empty()) {
        uint32_t outer = indentAt(decl->range.begin);
        uint32_t first = indentAt(decl->members.front()->range.begin);
        inner = first > outer ? first - outer : 0;
    }
    std::vector<SourceRange> multiLine;
    for (const Token& token : tokens_) {
        if (token.range.begin >= header.end && token.range.end <= footer.begin &&
            std::string_view(text_).substr(token.range.begin, token.range.end - token.range.begin).find('\n') != std::string_view::npos) {
            multiLine.push_back(token.range);
        }
    }
    bool headerAlone = header.end > 0 && text_[header.end - 1] == '\n';
    for (uint32_t line = header.end; inner > 0 && headerAlone && line < footer.begin;) {
        bool insideToken = false;
        for (SourceRange range : multiLine) {
            if (range.begin < line && line < range.end) {
                insideToken = true;
                break;
            }
        }
        uint32_t spaces = 0;
        while (spaces < inner && line + spaces < footer.begin && text_[line + spaces] == ' ') {
            ++spaces;
        }
        if (!insideToken && spaces > 0) {
            fixIts.push_back({{line, line + spaces}, ""});
        }
        while (line < footer.begin && text_[line] != '\n') {
            ++line;
        }
        ++line;
    }
    diagnostics_.error(decl->target->range, "parse.unitExtends",
                       "a unit's own messages are written at unit level now: drop 'extends " + unitName_ + " { … }' and write 'msg …' directly in the unit",
                       std::move(fixIts));
}

Node* Parser::parseAttributeValue()
{
    ValueRestorer<bool> caseMode(caseLabelMode_, false);
    return parseBinaryExpression(1);
}

std::string Parser::parseQualifiedName(SourceRange* range)
{
    const Token& first = expect(TokenKind::identifier, "a name");
    std::string name(first.text);
    while (at(TokenKind::dot) && at(TokenKind::identifier, 1)) {
        advance();
        name += '.';
        name += advance().text;
    }
    if (range != nullptr) {
        *range = rangeFrom(first.range.begin);
    }
    return name;
}

std::string Parser::parseVersion()
{
    if (at(TokenKind::versionLiteral) || at(TokenKind::realLiteral) || at(TokenKind::integerLiteral)) {
        return std::string(advance().text);
    }
    failExpected("a version such as 1.0.0");
}

Import* Parser::parseImport()
{
    uint32_t begin = advance().range.begin;
    Import* import = make<Import>(begin);
    import->name = parseQualifiedName(&import->nameRange);
    if (accept(TokenKind::comma)) {
        import->version = parseVersion();
    }
    expectTerminator();
    import->range = rangeFrom(begin);
    return import;
}

// `use a.b;`, `use a.b { X, Y };` or `use name := a.b;` (design §11.5a).
Use* Parser::parseUse()
{
    uint32_t begin = advance().range.begin;
    Use* use = make<Use>(begin);
    if (at(TokenKind::identifier) && at(TokenKind::assign, 1)) {
        const Token& alias = advance();
        use->alias = std::string(alias.text);
        use->aliasRange = alias.range;
        advance();
    }
    use->path = parseQualifiedName(&use->pathRange);
    if (use->alias.empty() && accept(TokenKind::leftBrace)) {
        use->selective = true;
        do {
            const Token& name = expect(TokenKind::identifier, "a name to use");
            use->names.push_back(std::string(name.text));
            use->nameRanges.push_back(name.range);
        } while (accept(TokenKind::comma));
        expect(TokenKind::rightBrace, "'}' to close the list of names");
    }
    expectTerminator();
    use->range = rangeFrom(begin);
    return use;
}

Unit* Parser::parseUnit()
{
    Unit* unit = make<Unit>(0);
    try {
        if (at(TokenKind::attributeOpen)) {
            unit->attributes = parseAttributes();
        }
        if ((atWord("program") || atWord("lib") || atWord("module")) && at(TokenKind::identifier, 1)) {
            std::string_view word = advance().text;
            unit->unitKind = word == "program" ? UnitKind::program : word == "lib" ? UnitKind::library : UnitKind::module;
            unit->name = parseQualifiedName(&unit->nameRange);
            unitName_ = unit->name;
            if (accept(TokenKind::comma)) {
                unit->version = parseVersion();
            }
            while (atWord("import") || (atWord("use") && at(TokenKind::identifier, 1))) {
                try {
                    if (atWord("import")) {
                        unit->imports.push_back(parseImport());
                    }
                    else {
                        unit->uses.push_back(parseUse());
                    }
                }
                catch (const ParseAbort&) {
                    synchronize();
                }
            }
        }
        expect(TokenKind::leftBrace, "'{' to open the unit body");
        parseList(unit->items, [this]() { return parseUnitItem(); });
        expect(TokenKind::rightBrace, "'}' to close the unit body");
        if (!at(TokenKind::endOfFile)) {
            diagnostics_.error(current().range, "parse.trailingTokens",
                               "unexpected " + lexer::describeToken(current()) + " after the end of the unit body");
        }
    }
    catch (const ParseAbort&) {
    }
    unit->range = {0, tokens_.back().range.end};
    measure(unit);   // links the parents
    return unit;
}

// ---------------------------------------------------------------------------
// declarations

Node* Parser::parseUnitItem()
{
    uint32_t begin = current().range.begin;
    std::vector<Attribute*> attributes;
    if (at(TokenKind::attributeOpen)) {
        attributes = parseAttributes();
    }

    Node* item = nullptr;
    bool oldUnsafe = (atWord("msg") || atUnsafeMessage()) && takeOldUnsafe(attributes);
    if ((atWord("interface") || atWord("implementation")) && at(TokenKind::leftBrace, 1)) {
        item = parseUnitSection();
    }
    else if (atWord("namespace") && at(TokenKind::identifier, 1)) {
        item = parseNamespace();
    }
    else if (atWord("class") && at(TokenKind::identifier, 1)) {
        item = parseClass();
    }
    else if (atWord("record") && at(TokenKind::identifier, 1)) {
        item = parseRecord();
    }
    else if (atWord("enum") && (at(TokenKind::identifier, 1) || at(TokenKind::keywordSelector, 1))) {
        item = parseEnum();
    }
    else if (atWord("type") && (at(TokenKind::keywordSelector, 1) ||
                                (at(TokenKind::identifier, 1) && (at(TokenKind::assign, 2) || at(TokenKind::colon, 2))))) {
        item = parseTypeAlias();
    }
    else if (atWord("extends") && at(TokenKind::identifier, 1)) {
        item = parseExtends();
    }
    else if (atWord("generic") && at(TokenKind::leftBracket, 1)) {
        item = parseGeneric();
    }
    else if (atUnsafeMessage() ||
             (atWord("msg") && (at(TokenKind::identifier, 1) || at(TokenKind::keywordSelector, 1) || at(TokenKind::binaryOperator, 1)))) {
        if (!unitName_.empty()) {
            takeOldStatic(attributes);
        }
        item = parseMessage(oldUnsafe);
        if (unitName_.empty()) {
            diagnostics_.error(static_cast<MessageDecl*>(item)->selectorRange, "parse.messageOutsideClass",
                               "a message belongs to a class, an 'extends' block or a 'program'/'module' unit, and this source has no unit header");
        }
    }
    else {
        return parseStatement(std::move(attributes));
    }
    item->attributes = std::move(attributes);
    item->range.begin = begin;
    return item;
}

// `interface { items }` or `implementation { items }` (Pascal unit sections).
Node* Parser::parseUnitSection()
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        return skipNested();
    }
    const Token& word = advance();
    UnitSection* section = make<UnitSection>(word.range.begin);
    section->isInterface = word.text == "interface";
    expect(TokenKind::leftBrace, "'{' to open the section");
    parseList(section->items, [this]() { return parseUnitItem(); });
    expect(TokenKind::rightBrace, "'}' to close the section");
    section->range = rangeFrom(word.range.begin);
    return section;
}

Node* Parser::parseNamespace()
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        return skipNested();
    }
    uint32_t begin = advance().range.begin;
    NamespaceDecl* decl = make<NamespaceDecl>(begin);
    decl->name = parseQualifiedName(&decl->nameRange);
    expect(TokenKind::leftBrace, "'{' to open the namespace");
    parseList(decl->items, [this]() { return parseUnitItem(); });
    expect(TokenKind::rightBrace, "'}' to close the namespace");
    decl->range = rangeFrom(begin);
    return decl;
}

Node* Parser::parseTypeNameNode()
{
    uint32_t begin = current().range.begin;
    TypeName* type = make<TypeName>(begin);
    type->name = parseQualifiedName(nullptr);
    type->range = rangeFrom(begin);
    return type;
}

void Parser::parseTypeNameList(std::vector<Node*>& out)
{
    do {
        out.push_back(parseTypeNameNode());
    } while (accept(TokenKind::comma));
}

Node* Parser::parseClass()
{
    uint32_t begin = advance().range.begin;
    ClassDecl* decl = make<ClassDecl>(begin);
    const Token& name = expect(TokenKind::identifier, "a class name");
    decl->name = std::string(name.text);
    decl->nameRange = name.range;
    if (atWord("inherits")) {
        advance();
        const uint32_t baseBegin = current().range.begin;
        decl->superclass = parseTypeNameNode();
        // `inherits Vector of: T implements P`: the protocols belong to the class.
        if (at(TokenKind::keywordSelector)) {
            ValueRestorer<bool> header(headerType_, true);
            decl->superclass = parseTypeArguments(decl->superclass, baseBegin);
        }
    }
    if (atWord("implements")) {
        advance();
        do {
            const uint32_t protocolBegin = current().range.begin;
            Node* protocol = parseTypeNameNode();
            if (at(TokenKind::keywordSelector)) {
                ValueRestorer<bool> header(headerType_, true);
                protocol = parseTypeArguments(protocol, protocolBegin);
            }
            decl->protocols.push_back(protocol);
        } while (accept(TokenKind::comma));
    }
    expect(TokenKind::leftBrace, "'{' to open the class body");
    parseList(decl->members, [this]() { return parseClassMember(); });
    expect(TokenKind::rightBrace, "'}' to close the class body");
    decl->range = rangeFrom(begin);
    return decl;
}

Node* Parser::parseClassMember()
{
    uint32_t begin = current().range.begin;
    std::vector<Attribute*> attributes;
    if (at(TokenKind::attributeOpen)) {
        attributes = parseAttributes();
    }
    Node* member = nullptr;
    if ((atWord("public") || atWord("readable") || atWord("private")) && at(TokenKind::leftBrace, 1)) {
        FieldGroup* group = make<FieldGroup>(begin);
        group->visibility = atWord("public") ? Visibility::publicScope : atWord("readable") ? Visibility::readableScope : Visibility::privateScope;
        advance();
        advance();
        parseList(group->fields, [this, group]() { return parseGroupMember(group->visibility); });
        expect(TokenKind::rightBrace, "'}' to close the field group");
        group->range = rangeFrom(begin);
        member = group;
    }
    else if (atWord("msg") || atUnsafeMessage()) {
        member = parseMessage(takeOldUnsafe(attributes));
    }
    else {
        failExpected("'public {', 'readable {', 'private {' or 'msg' in the class body");
    }
    member->attributes = std::move(attributes);
    member->range.begin = begin;
    return member;
}

// A `private { }` group holds fields and private messages; the others only fields.
Node* Parser::parseGroupMember(Visibility visibility)
{
    if (!atWord("msg") && !atUnsafeMessage() && !(at(TokenKind::attributeOpen) && attributedMessageAhead())) {
        return parseField();
    }
    uint32_t begin = current().range.begin;
    std::vector<Attribute*> attributes;
    if (at(TokenKind::attributeOpen)) {
        attributes = parseAttributes();
    }
    if (visibility != Visibility::privateScope) {
        diagnostics_.error(current().range, "parse.messageInPublic",
                           std::string("messages are public already; write 'msg' outside '") + visibilityName(visibility) + " { }', or in 'private { }' to make it private");
    }
    Node* member = parseMessage(takeOldUnsafe(attributes));
    member->attributes = std::move(attributes);
    member->range.begin = begin;
    return member;
}

bool Parser::attributedMessageAhead() const
{
    size_t depth = 0;
    for (size_t offset = 0;; ++offset) {
        const Token& token = peek(offset);
        if (token.kind == TokenKind::endOfFile) {
            return false;
        }
        if (token.kind == TokenKind::attributeOpen || token.kind == TokenKind::leftBracket) {
            ++depth;
        }
        else if (token.kind == TokenKind::rightBracket) {
            if (depth == 0) {
                return false;
            }
            --depth;
            if (depth == 0) {
                const Token& next = peek(offset + 1);
                return (next.kind == TokenKind::identifier && next.text == "msg") || atUnsafeMessage(offset + 1);
            }
        }
    }
}

Node* Parser::parseField()
{
    uint32_t begin = current().range.begin;
    std::vector<Attribute*> attributes;
    if (at(TokenKind::attributeOpen)) {
        attributes = parseAttributes();
    }
    if (!atKeywordPart()) {
        failExpected("a field declaration 'name: Type;'");
    }
    FieldDecl* field = make<FieldDecl>(begin);
    field->attributes = std::move(attributes);
    field->name = takeKeywordPart(&field->nameRange);
    field->type = parseType(true);
    if (accept(TokenKind::assign)) {
        field->initializer = parseExpression();
    }
    expectTerminator();
    field->range = rangeFrom(begin);
    return field;
}

Node* Parser::parseRecord()
{
    uint32_t begin = advance().range.begin;
    RecordDecl* decl = make<RecordDecl>(begin);
    const Token& name = expect(TokenKind::identifier, "a record name");
    decl->name = std::string(name.text);
    decl->nameRange = name.range;
    if (atWord("inherits")) {
        advance();
        const uint32_t baseBegin = current().range.begin;
        decl->base = parseTypeNameNode();
        if (at(TokenKind::keywordSelector)) {
            ValueRestorer<bool> header(headerType_, true);
            decl->base = parseTypeArguments(decl->base, baseBegin);
        }
    }
    expect(TokenKind::leftBrace, "'{' to open the record body");
    parseList(decl->fields, [this]() { return parseField(); });
    expect(TokenKind::rightBrace, "'}' to close the record body");
    decl->range = rangeFrom(begin);
    return decl;
}

// `generic [T: type, size: int32] { … }` (docs/bob-proposal-generics.md §3.1). `generic` is
// special only here, before a `[`, and `requires` only at the start of an item in the block.
Node* Parser::parseGeneric()
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        return skipNested();
    }
    uint32_t begin = advance().range.begin;
    GenericDecl* decl = make<GenericDecl>(begin);
    expect(TokenKind::leftBracket, "'['");
    do {
        if (!atKeywordPart()) {
            failExpected("a parameter, as in 'generic [T: type]' or 'generic [T: type, size: int32]'");
        }
        uint32_t paramBegin = current().range.begin;
        GenericParam* param = make<GenericParam>(paramBegin);
        param->name = takeKeywordPart(&param->nameRange);
        if (atWord("type") && !at(TokenKind::dot, 1)) {
            advance();
        }
        else if (at(TokenKind::identifier)) {
            param->valueType = parseTypeNameNode();
        }
        else {
            failExpected("'type', or the type of a value such as 'int32'");
        }
        param->range = rangeFrom(paramBegin);
        for (const Node* earlier : decl->params) {
            if (static_cast<const GenericParam*>(earlier)->name == param->name) {
                diagnostics_.error(param->nameRange, "parse.duplicateParameter", "duplicate parameter name '" + param->name + "'");
                break;
            }
        }
        decl->params.push_back(param);
    } while (accept(TokenKind::comma));
    expect(TokenKind::rightBracket, "']' to close the generic's parameters");
    expect(TokenKind::leftBrace, "'{' to open the generic block");
    parseList(decl->items, [this]() { return parseGenericItem(); });
    expect(TokenKind::rightBrace, "'}' to close the generic block");
    decl->range = rangeFrom(begin);
    return decl;
}

Node* Parser::parseGenericItem()
{
    uint32_t begin = current().range.begin;
    std::vector<Attribute*> attributes;
    if (at(TokenKind::attributeOpen)) {
        attributes = parseAttributes();
    }
    Node* item = nullptr;
    if (atWord("requires") && (at(TokenKind::identifier, 1) || at(TokenKind::keywordSelector, 1))) {
        item = parseRequires();
    }
    else if (atWord("class") && at(TokenKind::identifier, 1)) {
        item = parseClass();
    }
    else if (atWord("record") && at(TokenKind::identifier, 1)) {
        item = parseRecord();
    }
    else if (atWord("enum") && (at(TokenKind::identifier, 1) || at(TokenKind::keywordSelector, 1))) {
        item = parseEnum();
    }
    else if (atWord("extends") && at(TokenKind::identifier, 1)) {
        item = parseExtends(true);
    }
    else if (atWord("msg") || atUnsafeMessage()) {
        item = parseMessage(takeOldUnsafe(attributes));
        diagnostics_.error(static_cast<MessageDecl*>(item)->selectorRange, "parse.messageInGeneric",
                           "a message can't stand alone in a 'generic' block; put it in a class or an 'extends' block");
    }
    else {
        failExpected("'requires', 'class', 'record', 'enum' or 'extends' in the generic block");
    }
    item->attributes = std::move(attributes);
    item->range.begin = begin;
    return item;
}

// `requires T { msg …; }`, `requires M: View { msg …; }`
Node* Parser::parseRequires()
{
    uint32_t begin = advance().range.begin;
    RequiresDecl* decl = make<RequiresDecl>(begin);
    if (atKeywordPart()) {
        decl->param = takeKeywordPart(&decl->paramRange);
        ValueRestorer<bool> header(headerType_, true);
        decl->base = parseType(true);
        if (accept(TokenKind::semicolon)) {
            decl->range = rangeFrom(begin);
            return decl;   // the analyzer says why it needs messages
        }
    }
    else {
        const Token& name = expect(TokenKind::identifier, "a type parameter's name");
        decl->param = std::string(name.text);
        decl->paramRange = name.range;
    }
    expect(TokenKind::leftBrace, "'{' to open the list of required messages");
    parseList(decl->messages, [this]() {
        uint32_t messageBegin = current().range.begin;
        std::vector<Attribute*> attributes;
        if (at(TokenKind::attributeOpen)) {
            attributes = parseAttributes();
        }
        if (!atWord("msg") && !atUnsafeMessage()) {
            failExpected("'msg' in the 'requires' block");
        }
        Node* message = parseMessage(takeOldUnsafe(attributes));
        message->attributes = std::move(attributes);
        message->range.begin = messageBegin;
        return message;
    });
    expect(TokenKind::rightBrace, "'}' to close the 'requires' block");
    decl->range = rangeFrom(begin);
    return decl;
}

Node* Parser::parseExtends(bool inGeneric)
{
    uint32_t begin = advance().range.begin;
    ExtendsDecl* decl = make<ExtendsDecl>(begin);
    if (inGeneric) {
        ValueRestorer<bool> target(headerType_, true);
        decl->target = parseType(true);
    }
    else {
        decl->target = parseTypeNameNode();
    }
    if (atWord("implements")) {
        advance();
        parseTypeNameList(decl->protocols);
    }
    auto targetName = nodeCast<TypeName>(decl->target);
    bool unitWrapper = !unitName_.empty() && targetName != nullptr && targetName->name == unitName_ && decl->protocols.empty();
    uint32_t headerEnd = expect(TokenKind::leftBrace, "'{' to open the extends body").range.end;
    parseList(decl->members, [this, unitWrapper]() {
        uint32_t memberBegin = current().range.begin;
        std::vector<Attribute*> attributes;
        if (at(TokenKind::attributeOpen)) {
            attributes = parseAttributes();
        }
        if (!atWord("msg") && !atUnsafeMessage()) {
            failExpected("'msg' in the extends body");
        }
        if (unitWrapper) {
            takeOldStatic(attributes);
        }
        Node* member = parseMessage(takeOldUnsafe(attributes));
        member->attributes = std::move(attributes);
        member->range.begin = memberBegin;
        return member;
    });
    uint32_t closeBegin = expect(TokenKind::rightBrace, "'}' to close the extends body").range.begin;
    decl->range = rangeFrom(begin);
    if (unitWrapper) {
        reportUnitExtends(decl, headerEnd, closeBegin);
    }
    return decl;
}

void Parser::parseDeclNameAndStorage(std::string& name, SourceRange& nameRange, Node*& storage, const char* what)
{
    if (at(TokenKind::keywordSelector)) {
        name = takeKeywordPart(&nameRange);
        storage = parseType(false);
        return;
    }
    const Token& token = expect(TokenKind::identifier, what);
    name = std::string(token.text);
    nameRange = token.range;
    if (accept(TokenKind::colon)) {
        storage = parseType(false);
    }
}

Node* Parser::parseEnum()
{
    uint32_t begin = advance().range.begin;
    EnumDecl* decl = make<EnumDecl>(begin);
    parseDeclNameAndStorage(decl->name, decl->nameRange, decl->storageType, "an enum name");
    expect(TokenKind::leftBrace, "'{' to open the enum body");
    parseList(decl->members, [this]() { return parseEnumMember(); });
    expect(TokenKind::rightBrace, "'}' to close the enum body");
    decl->range = rangeFrom(begin);
    return decl;
}

Node* Parser::parseEnumMember()
{
    uint32_t begin = current().range.begin;
    if (atKeywordPart()) {
        EnumMember* member = make<EnumMember>(begin);
        member->name = takeKeywordPart(&member->nameRange);
        member->payloadType = parseType(true);
        expectTerminator();
        member->range = rangeFrom(begin);
        return member;
    }
    const Token& name = expect(TokenKind::identifier, "an enum member name");
    EnumMember* member = make<EnumMember>(name.range.begin);
    member->name = std::string(name.text);
    member->nameRange = name.range;
    if (accept(TokenKind::assign)) {
        member->value = parseExpression();
    }
    expectTerminator();
    member->range = rangeFrom(name.range.begin);
    return member;
}

Node* Parser::parseTypeAlias()
{
    uint32_t begin = advance().range.begin;
    TypeAliasDecl* decl = make<TypeAliasDecl>(begin);
    parseDeclNameAndStorage(decl->name, decl->nameRange, decl->storageType, "a type name");
    expect(TokenKind::assign, "':=' in the type declaration");
    decl->type = parseType(true);
    if (atWord("inherits")) {
        advance();
        decl->base = parseTypeNameNode();
    }
    expectTerminator();
    decl->range = rangeFrom(begin);
    return decl;
}

bool Parser::atUnsafeMessage(size_t ahead) const
{
    return atWord("unsafe", ahead) && atWord("msg", ahead + 1);
}

Node* Parser::parseMessage(bool unsafe)
{
    uint32_t begin = current().range.begin;
    if (atWord("unsafe")) {
        advance();
        unsafe = true;
    }
    advance();
    MessageDecl* decl = make<MessageDecl>(begin);
    decl->unsafe = unsafe;
    std::vector<std::string> names;
    std::vector<FixIt> oldParts;
    SourceRange firstOld;
    auto addParam = [&](std::string label, SourceRange labelRange, std::string name, SourceRange nameRange, uint32_t paramBegin, Node* type) {
        if (std::find(names.begin(), names.end(), name) != names.end()) {
            diagnostics_.error(nameRange, "parse.duplicateParameter", "duplicate parameter name '" + name + "'");
        }
        names.push_back(name);
        MessageParam* param = make<MessageParam>(paramBegin);
        param->label = std::move(label);
        param->labelRange = labelRange;
        param->name = std::move(name);
        param->nameRange = nameRange;
        param->type = type;
        param->range = rangeFrom(paramBegin);
        decl->params.push_back(param);
    };
    // `label: (name: Type)`, or `label: (Type)` when the name is the label (design §3.6, D7).
    auto parseBinding = [&](const std::string& label, SourceRange labelRange, uint32_t paramBegin) {
        advance();
        std::string name = label;
        SourceRange nameRange = labelRange;
        if (atKeywordPart()) {
            name = takeKeywordPart(&nameRange);
        }
        else if (label.empty()) {
            failExpected("a parameter name, as in '(other: Point)'");
        }
        Node* type = parseType(true);
        expect(TokenKind::rightParen, "')' to close the parameter, as in '(name: Type)'");
        addParam(label, labelRange, name, nameRange, paramBegin, type);
    };
    // The pre-phase-19 `name:Type` forms: parsed as before, reported once per message with
    // fix-its that write each part the new way (brackets that only grouped the type go).
    auto parseOldBinding = [&](const std::string& label, SourceRange labelRange, uint32_t paramBegin, bool named) {
        std::string name = label;
        SourceRange nameRange = labelRange;
        uint32_t replaceBegin = lastEnd_;
        if (named) {
            replaceBegin = current().range.begin;
            name = takeKeywordPart(&nameRange);
        }
        uint32_t typeBegin = current().range.begin;
        Node* type = nullptr;
        {
            ValueRestorer<bool> old(oldParameter_, true);
            type = parseType(false);
        }
        std::string typeText(sourceText({typeBegin, lastEnd_}));
        if (type->kind != NodeKind::tupleType && typeText.size() >= 2 && typeText.front() == '[' && typeText.back() == ']') {
            typeText = typeText.substr(1, typeText.size() - 2);
        }
        else {
            const Node* written = type->kind == NodeKind::optionalType ? static_cast<const OptionalType*>(type)->inner : type;
            const char first = typeText.empty() ? ' ' : typeText.front();
            typeText.insert(0, written->kind == NodeKind::blockType && first == '{' ? "block " : written->kind == NodeKind::tupleType && first == '[' ? "tuple " : "");
        }
        std::string binding = "(" + (name == label ? std::string() : name + ": ") + typeText + ")";
        oldParts.push_back({{replaceBegin, lastEnd_}, named ? binding : " " + binding});
        if (firstOld.begin == firstOld.end) {
            firstOld = {paramBegin, lastEnd_};
        }
        addParam(label, labelRange, name, nameRange, paramBegin, type);
    };

    const bool isWord = at(TokenKind::kwAnd) || at(TokenKind::kwOr) || at(TokenKind::kwXor) || at(TokenKind::kwShl) || at(TokenKind::kwShr);
    if (at(TokenKind::binaryOperator) || isWord) {
        const Token& op = advance();
        decl->messageKind = MessageKind::binary;
        decl->selector = std::string(op.text);
        decl->selectorRange = op.range;
        uint32_t paramBegin = current().range.begin;
        if (at(TokenKind::leftParen)) {
            parseBinding("", {}, paramBegin);
        }
        else if (atKeywordPart()) {
            parseOldBinding("", {}, paramBegin, true);
        }
        else {
            failExpected("a parameter '(name: Type)' after the binary selector");
        }
    }
    else if (atKeywordPart()) {
        decl->messageKind = MessageKind::keyword;
        uint32_t selectorBegin = current().range.begin;
        bool first = true;
        while (atKeywordPart()) {
            uint32_t paramBegin = current().range.begin;
            SourceRange labelRange;
            std::string label = takeKeywordPart(&labelRange);
            decl->selector += label + ":";
            if (at(TokenKind::leftParen)) {
                parseBinding(label, labelRange, paramBegin);
            }
            else if (atKeywordPart()) {
                parseOldBinding(label, labelRange, paramBegin, true);
            }
            else if (!first) {
                parseOldBinding(label, labelRange, paramBegin, false);
            }
            else {
                failExpected("a parameter '(name: Type)' or '(Type)'");
            }
            first = false;
        }
        decl->selectorRange = rangeFrom(selectorBegin);
    }
    else if (at(TokenKind::identifier) && at(TokenKind::assign, 1)) {
        const Token& name = advance();
        const Token& assign = advance();
        decl->messageKind = MessageKind::setter;
        decl->selector = std::string(name.text) + ":=";
        decl->selectorRange = {name.range.begin, assign.range.end};
        uint32_t paramBegin = current().range.begin;
        if (at(TokenKind::leftParen)) {
            parseBinding("", {}, paramBegin);
        }
        else if (atKeywordPart()) {
            parseOldBinding("", {}, paramBegin, true);
        }
        else {
            failExpected("the setter's parameter '(name: Type)'");
        }
    }
    else if (at(TokenKind::identifier)) {
        const Token& name = advance();
        decl->messageKind = MessageKind::unary;
        decl->selector = std::string(name.text);
        decl->selectorRange = name.range;
    }
    else {
        failExpected("a message pattern (unary, binary or keyword)");
    }
    if (!oldParts.empty()) {
        diagnostics_.error(firstOld, "parse.oldParameter",
                           "a parameter is written in parentheses after its label: 'put: (value: T)', or 'isFat: (bool)' when the name is the label",
                           std::move(oldParts));
    }

    if (accept(TokenKind::arrow)) {
        decl->returnType = parseType(true);
    }
    else if (at(TokenKind::leftBracket)) {
        decl->returnType = parseOldResultType("msg size -> int32");
    }
    if (!accept(TokenKind::semicolon)) {
        if (!at(TokenKind::leftBrace)) {
            failExpected("'{' to start the message body, or ';' for a required message");
        }
        decl->body = parseMessageBody();
    }
    decl->range = rangeFrom(begin);
    return decl;
}

// A message body: statements, plus at most one `error { }` section at its top level.
Node* Parser::parseMessageBody()
{
    const Token& open = expect(TokenKind::leftBrace, "'{'");
    ValueRestorer<bool> condition(conditionMode_, false);
    ValueRestorer<bool> caseSubject(caseSubjectMode_, false);
    StatementGroup* group = make<StatementGroup>(open.range.begin);
    const Node* sections[3] = {nullptr, nullptr, nullptr};
    parseList(group->statements, [this, &sections]() {
        int kind = atErrorSection() ? 0 : atWord("pre") && atContractSection() ? 1 : atContractSection() ? 2 : -1;
        if (kind < 0) {
            return parseStatement({});
        }
        Node* parsed = kind == 0 ? parseErrorSection(current().range.begin) : parseContractSection(current().range.begin);
        if (sections[kind] != nullptr) {
            static const char* const names[] = {"error", "pre", "post"};
            diagnostics_.error(parsed->range, "parse.duplicateSection",
                               std::string("a message has at most one '") + names[kind] + " { }' section");
        }
        sections[kind] = parsed;
        return parsed;
    });
    expect(TokenKind::rightBrace, "'}' to close the body");
    group->range = rangeFrom(open.range.begin);
    return group;
}

bool Parser::atErrorSection() const
{
    return atWord("error") && at(TokenKind::leftBrace, 1);
}

Node* Parser::parseErrorSection(uint32_t begin)
{
    advance();
    ErrorSection* section = make<ErrorSection>(begin);
    auto block = static_cast<BlockLiteral*>(parseBlockLiteral());
    if (block->params.size() > 1) {
        diagnostics_.error(block->params[1]->range, "parse.sectionParameters", "an 'error' section has one parameter, the error: 'error { [e] … }'");
    }
    section->block = block;
    accept(TokenKind::semicolon);
    section->range = rangeFrom(begin);
    return section;
}

bool Parser::atContractSection() const
{
    return (atWord("pre") || atWord("post")) && at(TokenKind::leftBrace, 1);
}

Node* Parser::parseContractSection(uint32_t begin)
{
    bool isPost = advance().text == "post";
    ContractSection* section = make<ContractSection>(begin);
    section->isPost = isPost;
    auto block = static_cast<BlockLiteral*>(parseBlockLiteral(true));
    if (!isPost && !block->params.empty()) {
        diagnostics_.error(block->params[0]->range, "parse.sectionParameters", "a 'pre' section has no parameters");
    }
    else if (block->params.size() > 1) {
        diagnostics_.error(block->params[1]->range, "parse.sectionParameters", "a 'post' section has one parameter, the result: 'post { [result] … }'");
    }
    section->block = block;
    accept(TokenKind::semicolon);
    section->range = rangeFrom(begin);
    return section;
}

Node* Parser::parseFail(uint32_t begin)
{
    advance();
    if (at(TokenKind::colon)) {
        fail(current().range, "parse.failColon", "'fail' takes its value like 'return', without a colon: 'fail ParseError empty;'");
    }
    FailStmt* statement = make<FailStmt>(begin);
    if (!at(TokenKind::semicolon) && !at(TokenKind::rightBrace)) {
        statement->value = parseExpression();
    }
    expectTerminator();
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseDefer(uint32_t begin)
{
    advance();
    DeferStmt* statement = make<DeferStmt>(begin);
    if (atWord("ifFailed") && at(TokenKind::leftBrace, 1)) {
        advance();
        statement->onFailure = true;
    }
    if (!at(TokenKind::leftBrace)) {
        fail(current().range, "parse.deferBody", "'defer' needs a body in braces: 'defer { file close; }' or 'defer ifFailed { [e] … }'");
    }
    auto block = static_cast<BlockLiteral*>(parseBlockLiteral());
    if (!statement->onFailure && !block->params.empty()) {
        diagnostics_.error(block->params[0]->range, "parse.deferParameters",
                           "a plain 'defer' has no parameters; 'defer ifFailed { [e] … }' sees the error");
    }
    else if (block->params.size() > 1) {
        diagnostics_.error(block->params[1]->range, "parse.deferParameters", "'defer ifFailed' has one parameter, the error: 'defer ifFailed { [e] … }'");
    }
    statement->block = block;
    accept(TokenKind::semicolon);
    statement->range = rangeFrom(begin);
    return statement;
}

// ---------------------------------------------------------------------------
// statements

Node* Parser::parseStatement(std::vector<Attribute*> attributes)
{
    uint32_t begin = current().range.begin;
    if (!attributes.empty()) {
        begin = attributes.front()->range.begin;
    }
    if (at(TokenKind::attributeOpen)) {
        std::vector<Attribute*> more = parseAttributes();
        if (attributes.empty() && !more.empty()) {
            begin = more.front()->range.begin;
        }
        attributes.insert(attributes.end(), more.begin(), more.end());
    }
    bool oldUnsafe = takeOldUnsafe(attributes);

    Node* statement = nullptr;
    if (at(TokenKind::kwReturn)) {
        statement = parseReturn(begin);
    }
    else if (at(TokenKind::kwIf)) {
        statement = parseIf(begin);
    }
    else if (at(TokenKind::kwWhile)) {
        statement = parseWhile(begin);
    }
    else if (at(TokenKind::kwFor)) {
        statement = parseFor(begin);
    }
    else if (at(TokenKind::kwLoop)) {
        statement = parseLoop(begin);
    }
    else if (at(TokenKind::kwBreak) || at(TokenKind::kwContinue)) {
        statement = parseJump(begin);
    }
    else if (at(TokenKind::kwCase)) {
        statement = parseCase(begin);
    }
    else if (at(TokenKind::kwFail)) {
        statement = parseFail(begin);
    }
    else if (at(TokenKind::kwDefer)) {
        statement = parseDefer(begin);
    }
    else if (atErrorSection()) {
        statement = parseErrorSection(begin);
        diagnostics_.error(statement->range, "parse.misplacedSection",
                           "an 'error { }' section goes at the top level of a message body or of its 'pre'/'post' section, not inside a block "
                           "or statement");
    }
    else if (atContractSection()) {
        statement = parseContractSection(begin);
        diagnostics_.error(statement->range, "parse.misplacedSection",
                           "a 'pre { }' or 'post { }' section goes at the top level of a message body, not inside a block or statement");
    }
    else if (atWord("unsafe") && at(TokenKind::leftBrace, 1)) {
        statement = parseUnsafeGroup(begin);
    }
    else if (atKeywordPart()) {
        statement = parseVariableDecl(begin);
    }
    else if (at(TokenKind::leftBrace)) {
        statement = parseBlockStatement(begin);
        if (oldUnsafe && statement->kind == NodeKind::statementGroup) {
            static_cast<StatementGroup*>(statement)->unsafe = true;
        }
    }
    else if (atDestructuring()) {
        statement = parseDestructuring(begin);
    }
    else {
        statement = parseExpressionStatement(begin);
    }
    statement->attributes = std::move(attributes);
    statement->range.begin = begin;
    return statement;
}

Node* Parser::parseReturn(uint32_t begin)
{
    advance();
    ReturnStmt* statement = make<ReturnStmt>(begin);
    if (!at(TokenKind::semicolon) && !at(TokenKind::rightBrace)) {
        do {
            statement->values.push_back(parseExpression());
        } while (accept(TokenKind::comma));
    }
    expectTerminator();
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseVariableDecl(uint32_t begin)
{
    VariableDecl* decl = make<VariableDecl>(begin);
    decl->name = takeKeywordPart(&decl->nameRange);
    decl->type = parseType(true);
    if (accept(TokenKind::assign)) {
        decl->initializer = parseExpression();
    }
    expectTerminator();
    decl->range = rangeFrom(begin);
    return decl;
}

bool Parser::newlineBefore(const Token& token) const
{
    for (uint32_t i = 0; i < token.triviaCount; ++i) {
        const lexer::Trivia& trivia = stream_.trivia[token.triviaBegin + i];
        if (trivia.kind == lexer::TriviaKind::newline || trivia.kind == lexer::TriviaKind::blockComment) {
            return true;
        }
    }
    return false;
}

// A `{ ... }` at the start of a statement is a block receiver only when the
// message continues on the same line as its closing brace; otherwise it is a
// statement group and the next line starts a new statement.
bool Parser::continuesExpression() const
{
    if (newlineBefore(current())) {
        return false;
    }
    return at(TokenKind::identifier) || at(TokenKind::keywordSelector) || at(TokenKind::binaryOperator) ||
           at(TokenKind::kwAnd) || at(TokenKind::kwOr) || at(TokenKind::kwShl) || at(TokenKind::kwShr) || at(TokenKind::dot);
}

Node* Parser::parseBlockStatement(uint32_t begin)
{
    Node* block = parseBlockLiteral();
    if (continuesExpression()) {
        pendingPrimary_ = block;
        return parseExpressionStatement(begin);
    }
    auto literal = static_cast<BlockLiteral*>(block);
    if (!literal->params.empty()) {
        diagnostics_.error(literal->range, "parse.groupWithParameters",
                           "a statement group can't have block parameters; send it a message or remove the parameters");
    }
    StatementGroup* group = make<StatementGroup>(begin);
    group->statements = literal->statements;
    accept(TokenKind::semicolon);
    group->range = rangeFrom(begin);
    return group;
}

// `unsafe { … }` (design §6.4 item 6): a statement group whose code may use raw memory.
Node* Parser::parseUnsafeGroup(uint32_t begin)
{
    advance();
    Node* statement = parseBlockStatement(begin);
    if (statement->kind != NodeKind::statementGroup) {
        diagnostics_.error(statement->range, "parse.unsafeBlockValue",
                           "'unsafe { … }' is a statement group, not a block value; for a value write 'unsafe ( … )'");
        return statement;
    }
    static_cast<StatementGroup*>(statement)->unsafe = true;
    return statement;
}

Node* Parser::parseExpressionStatement(uint32_t begin)
{
    Node* expression = parseExpression();
    if (at(TokenKind::assign)) {
        if (auto unary = nodeCast<UnarySend>(expression)) {
            const Token& assign = advance();
            KeywordSend* setter = make<KeywordSend>(begin);
            setter->receiver = unary->receiver;
            setter->selector = unary->selector + ":=";
            setter->partRanges.push_back({unary->selectorRange.begin, assign.range.end});
            setter->arguments.push_back(parseExpression());
            setter->range = rangeFrom(begin);
            ExpressionStmt* statement = make<ExpressionStmt>(begin);
            statement->expression = setter;
            expectTerminator();
            statement->range = rangeFrom(begin);
            return statement;
        }
        if (expression->kind == NodeKind::arrayLiteral || expression->kind == NodeKind::tupleLiteral) {
            fail(expression->range, "parse.invalidPattern", "a destructuring pattern holds only names: '[x, y] := …', '[count: n, name: _] := …'");
        }
        if (expression->kind != NodeKind::identifier && expression->kind != NodeKind::fieldAccess && expression->kind != NodeKind::selfExpr) {
            fail(expression->range, "parse.invalidAssignmentTarget", "only a variable, a field or a unary send (a setter) can be assigned to");
        }
        advance();
        Assignment* assignment = make<Assignment>(begin);
        assignment->target = expression;
        assignment->value = parseExpression();
        expectTerminator();
        assignment->range = rangeFrom(begin);
        return assignment;
    }
    ExpressionStmt* statement = make<ExpressionStmt>(begin);
    statement->expression = expression;
    expectTerminator();
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseStatementGroupBody()
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        StatementGroup* skipped = make<StatementGroup>(current().range.begin);
        skipped->statements.push_back(skipNested());
        skipped->range = skipped->statements.front()->range;
        return skipped;
    }
    const Token& open = expect(TokenKind::leftBrace, "'{'");
    ValueRestorer<bool> condition(conditionMode_, false);
    ValueRestorer<bool> caseSubject(caseSubjectMode_, false);
    StatementGroup* group = make<StatementGroup>(open.range.begin);
    parseList(group->statements, [this]() { return parseStatement({}); });
    expect(TokenKind::rightBrace, "'}' to close the body");
    group->range = rangeFrom(open.range.begin);
    return group;
}

// Conditions are ordinary expressions, but a `{` in operand position would be
// ambiguous with the statement body, so it is rejected unless parenthesised.
Node* Parser::parseCondition()
{
    ValueRestorer<bool> condition(conditionMode_, true);
    return parseExpression();
}

Node* Parser::parseControlBody(const char* statement)
{
    if (!at(TokenKind::leftBrace)) {
        fail(current().range, "parse.expectedBraces",
             std::string("expected '{' to start the body of '") + statement + "'; bodies always need braces, even for one statement");
    }
    return parseStatementGroupBody();
}

Node* Parser::parseIf(uint32_t begin)
{
    advance();
    IfStmt* statement = make<IfStmt>(begin);
    statement->condition = parseCondition();
    statement->thenBody = parseControlBody("if");
    if (accept(TokenKind::kwElse)) {
        if (at(TokenKind::kwIf)) {
            const Nesting nesting(*this);
            statement->elseBody = nesting.tooDeep() ? skipNestedElseIfs() : parseIf(current().range.begin);
        }
        else {
            statement->elseBody = parseControlBody("else");
        }
    }
    accept(TokenKind::semicolon);
    statement->range = rangeFrom(begin);
    return statement;
}

// `if c { a } else { b }` where a value is expected (D17): one expression per arm.
Node* Parser::parseIfExpression(uint32_t begin)
{
    if (conditionMode_) {
        fail(current().range, "parse.blockInCondition",
             "an 'if' expression can't appear unparenthesised in an if/while/for/case condition; wrap it in '( )'");
    }
    advance();
    IfExpr* expression = make<IfExpr>(begin);
    expression->condition = parseCondition();
    expression->thenValue = parseValueArm("if");
    if (!at(TokenKind::kwElse)) {
        fail({lastEnd_, lastEnd_}, "parse.ifNeedsElse",
             "an 'if' that gives a value needs an 'else', so every path gives one: 'if c { a } else { b }'");
    }
    advance();
    if (at(TokenKind::kwIf)) {
        const Nesting nesting(*this);
        expression->elseValue = nesting.tooDeep() ? skipNestedElseIfs() : parseIfExpression(current().range.begin);
    }
    else {
        expression->elseValue = parseValueArm("else");
    }
    expression->range = rangeFrom(begin);
    return expression;
}

Node* Parser::parseValueArm(const char* what, BlockLiteral* bindings)
{
    if (!at(TokenKind::leftBrace)) {
        fail(current().range, "parse.expectedBraces",
             std::string("expected '{' to start the '") + what + "' arm; arms always need braces, as in 'if c { a } else { b }'");
    }
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        return skipNested();
    }
    advance();
    ValueRestorer<bool> caseMode(caseLabelMode_, false);
    ValueRestorer<bool> caseEnded(caseLabelEnded_, false);
    ValueRestorer<bool> condition(conditionMode_, false);
    ValueRestorer<bool> caseSubject(caseSubjectMode_, false);
    if (bindings != nullptr) {
        parseBlockParams(bindings);
    }
    if (at(TokenKind::rightBrace)) {
        fail(current().range, "parse.armValue", std::string("the '") + what + "' arm needs its value: one expression, as in '{ a }'");
    }
    Node* value = at(TokenKind::kwFail) ? parseFail(current().range.begin) : parseExpression();
    if (!at(TokenKind::rightBrace)) {
        diagnostics_.error(current().range, "parse.armStatements",
                           "an arm that gives a value is one expression, with no ';'; for statements use the statement form: assign "
                           "in each arm, or 'return'");
        // Skip to the arm's own '}', so the rest of the expression still parses.
        int depth = 0;
        while (!at(TokenKind::endOfFile) && !(depth == 0 && at(TokenKind::rightBrace))) {
            if (at(TokenKind::leftBrace) || at(TokenKind::leftParen) || at(TokenKind::leftBracket)) {
                ++depth;
            }
            else if (at(TokenKind::rightBrace) || at(TokenKind::rightParen) || at(TokenKind::rightBracket)) {
                --depth;
            }
            advance();
        }
    }
    expect(TokenKind::rightBrace, "'}' to close the arm");
    return value;
}

void Parser::requireParenthesized(const Node* operand)
{
    if (operand != nullptr && (operand->kind == NodeKind::ifExpr || operand->kind == NodeKind::caseExpr) && !operand->parenthesized) {
        diagnostics_.error(operand->range, "parse.conditionalOperand",
                           operand->kind == NodeKind::ifExpr ? "an 'if' expression used as an operand needs parentheses: '(if c { a } else { b })'"
                                                             : "a 'case' expression used as an operand needs parentheses: '(case s of { … })'",
                           {FixIt{{operand->range.begin, operand->range.begin}, "("}, FixIt{{operand->range.end, operand->range.end}, ")"}});
    }
}

Node* Parser::parseWhile(uint32_t begin)
{
    advance();
    WhileStmt* statement = make<WhileStmt>(begin);
    statement->condition = parseCondition();
    statement->body = parseControlBody("while");
    accept(TokenKind::semicolon);
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseFor(uint32_t begin)
{
    advance();
    ForStmt* statement = make<ForStmt>(begin);
    if (at(TokenKind::leftBracket)) {
        statement->pattern = parsePattern();
    }
    else if (at(TokenKind::keywordSelector)) {
        statement->variable = takeKeywordPart(&statement->variableRange);
        statement->variableType = parseType(false);
    }
    else {
        const Token& name = expect(TokenKind::identifier, "a loop variable name");
        statement->variable = std::string(name.text);
        statement->variableRange = name.range;
        if (accept(TokenKind::colon)) {
            statement->variableType = parseType(false);
        }
    }
    expect(TokenKind::kwIn, "'in' after the loop variable");
    statement->iterable = parseCondition();
    statement->body = parseControlBody("for");
    accept(TokenKind::semicolon);
    statement->range = rangeFrom(begin);
    return statement;
}

bool Parser::atDestructuring() const
{
    if (!at(TokenKind::leftBracket)) {
        return false;
    }
    size_t ahead = 1;
    while (at(TokenKind::identifier, ahead) || at(TokenKind::keywordSelector, ahead) || at(TokenKind::colon, ahead) ||
           at(TokenKind::comma, ahead)) {
        ++ahead;
    }
    return ahead > 1 && at(TokenKind::rightBracket, ahead) && at(TokenKind::assign, ahead + 1);
}

std::vector<Node*> Parser::parsePattern()
{
    expect(TokenKind::leftBracket, "'['");
    std::vector<Node*> elements;
    do {
        uint32_t elementBegin = current().range.begin;
        PatternElement* element = make<PatternElement>(elementBegin);
        if (atKeywordPart()) {
            element->label = takeKeywordPart(&element->labelRange);
        }
        const Token& name = expect(TokenKind::identifier, "a name in the pattern (or '_' to skip the element)");
        element->name = std::string(name.text);
        element->nameRange = name.range;
        element->range = rangeFrom(elementBegin);
        elements.push_back(element);
    } while (accept(TokenKind::comma));
    expect(TokenKind::rightBracket, "']' to close the pattern");
    return elements;
}

Node* Parser::parseDestructuring(uint32_t begin)
{
    Destructuring* statement = make<Destructuring>(begin);
    statement->elements = parsePattern();
    expect(TokenKind::assign, "':='");
    statement->value = parseExpression();
    expectTerminator();
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseLoop(uint32_t begin)
{
    advance();
    LoopStmt* statement = make<LoopStmt>(begin);
    statement->body = parseControlBody("loop");
    accept(TokenKind::semicolon);
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseJump(uint32_t begin)
{
    bool isBreak = advance().kind == TokenKind::kwBreak;
    Node* statement = isBreak ? static_cast<Node*>(make<BreakStmt>(begin)) : static_cast<Node*>(make<ContinueStmt>(begin));
    expectTerminator();
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseCase(uint32_t begin)
{
    advance();
    CaseStmt* statement = make<CaseStmt>(begin);
    {
        ValueRestorer<bool> caseSubject(caseSubjectMode_, true);
        statement->subject = parseCondition();
    }
    if (!atWord("of")) {
        failExpected("'of' after the case subject");
    }
    advance();
    expect(TokenKind::leftBrace, "'{' to open the case entries");
    parseList(statement->entries, [this]() { return parseCaseEntry(); });
    expect(TokenKind::rightBrace, "'}' to close the case entries");
    if (accept(TokenKind::kwElse)) {
        statement->elseBody = parseControlBody("else");
    }
    accept(TokenKind::semicolon);
    statement->range = rangeFrom(begin);
    return statement;
}

Node* Parser::parseCaseEntry()
{
    uint32_t begin = current().range.begin;
    CaseEntry* entry = make<CaseEntry>(begin);
    parseCaseLabels(entry);
    entry->body = parseBlockLiteral();
    accept(TokenKind::semicolon);
    entry->range = rangeFrom(begin);
    return entry;
}

void Parser::parseCaseLabels(CaseEntry* entry)
{
    {
        ValueRestorer<bool> caseMode(caseLabelMode_, true);
        ValueRestorer<bool> caseEnded(caseLabelEnded_, false);
        while (true) {
            caseLabelEnded_ = false;
            entry->labels.push_back(parseBinaryExpression(1));
            if (caseLabelEnded_) {
                break;
            }
            if (accept(TokenKind::comma)) {
                continue;
            }
            expect(TokenKind::colon, "':' after the case labels");
            break;
        }
    }
    if (!at(TokenKind::leftBrace)) {
        fail(current().range, "parse.expectedBraces", "expected '{' after the case labels; case bodies always need braces");
    }
}

// `case s of { label: { a } … } else { b }` where a value is expected (D17). The entries'
// bodies are BlockLiterals (for a payload's `[n]`) holding the one value.
Node* Parser::parseCaseExpression(uint32_t begin)
{
    if (conditionMode_) {
        fail(current().range, "parse.blockInCondition",
             "a 'case' expression can't appear unparenthesised in an if/while/for/case condition; wrap it in '( )'");
    }
    advance();
    CaseExpr* expression = make<CaseExpr>(begin);
    CaseStmt* cases = make<CaseStmt>(begin);
    expression->cases = cases;
    {
        ValueRestorer<bool> caseSubject(caseSubjectMode_, true);
        cases->subject = parseCondition();
    }
    if (!atWord("of")) {
        failExpected("'of' after the case subject");
    }
    advance();
    expect(TokenKind::leftBrace, "'{' to open the case entries");
    parseList(cases->entries, [this]() {
        uint32_t entryBegin = current().range.begin;
        CaseEntry* entry = make<CaseEntry>(entryBegin);
        parseCaseLabels(entry);
        BlockLiteral* body = make<BlockLiteral>(current().range.begin);
        body->statements.push_back(parseValueArm("case entry", body));
        body->range = rangeFrom(body->range.begin);
        entry->body = body;
        accept(TokenKind::semicolon);
        entry->range = rangeFrom(entryBegin);
        return entry;
    });
    expect(TokenKind::rightBrace, "'}' to close the case entries");
    if (accept(TokenKind::kwElse)) {
        cases->elseBody = parseValueArm("else");
    }
    cases->range = rangeFrom(begin);
    expression->range = cases->range;
    return expression;
}

// ---------------------------------------------------------------------------
// expressions

Node* Parser::parseExpression()
{
    if (atAsyncMark()) {
        return parseAsyncMark(true);
    }
    uint32_t begin = expressionBegin();
    Node* receiver = parseBinaryExpression(1);
    if (caseLabelMode_) {
        return receiver;
    }
    Node* expression = receiver;
    if (at(TokenKind::keywordSelector) && !atOldFailureHandler()) {
        requireParenthesized(receiver);
        KeywordSend* send = make<KeywordSend>(begin);
        send->receiver = receiver;
        while (at(TokenKind::keywordSelector) && !atOldFailureHandler()) {
            const Token& part = advance();
            send->selector += part.text;
            send->partRanges.push_back(part.range);
            send->arguments.push_back(atAsyncMark() ? parseAsyncMark(false) : parseBinaryExpression(1));
        }
        send->range = rangeFrom(begin);
        expression = send;
    }
    return parseFailureHandler(expression, begin);
}

// Where the expression about to be parsed starts, so a send's range covers its whole
// receiver, parentheses included: `(a + b) max: c` starts at the '('.
uint32_t Parser::expressionBegin() const
{
    return pendingPrimary_ != nullptr ? pendingPrimary_->range.begin : current().range.begin;
}

// `async` before a send (design §10.4 decision 2): a contextual word, so a name `async`
// still works where no expression can follow it (`async := 1`, `async foo: 2`).
bool Parser::atAsyncMark() const
{
    if (!atWord("async")) {
        return false;
    }
    switch (peek(1).kind) {
    case TokenKind::identifier:
    case TokenKind::kwSelf:
    case TokenKind::kwSuper:
    case TokenKind::leftParen:
    case TokenKind::leftBracket:
    case TokenKind::integerLiteral:
    case TokenKind::realLiteral:
    case TokenKind::stringLiteral:
    case TokenKind::stringHead:
    case TokenKind::charLiteral:
        return true;
    default:
        return false;
    }
}

Node* Parser::parseAsyncMark(bool wholeExpression)
{
    const Nesting nesting(*this);   // `async async …` nests without brackets
    if (nesting.tooDeep()) {
        reportTooDeep(current().range, "nested more than " + std::to_string(kMaxNesting) + " levels deep");
        ErrorNode* skipped = make<ErrorNode>(current().range.begin);
        while (atWord("async")) {
            advance();
        }
        skipped->range = rangeFrom(skipped->range.begin);
        return skipped;
    }
    uint32_t begin = advance().range.begin;
    AttributedExpr* mark = make<AttributedExpr>(begin);
    mark->async = true;
    mark->expression = wholeExpression ? parseExpression() : parseBinaryExpression(1);
    mark->range = rangeFrom(begin);
    return mark;
}

bool Parser::atOldFailureHandler() const
{
    return at(TokenKind::keywordSelector) && current().text == "ifFailed:" && at(TokenKind::leftBrace, 1);
}

// `send ifFailed { [e] … }` (design §5.6 item 4, D8.2): a clause on the whole send in
// front of it. The old `ifFailed: { … }` gives the same tree, with a fix-it.
Node* Parser::parseFailureHandler(Node* failing, uint32_t begin)
{
    bool old = atOldFailureHandler();
    if (!old && !(atWord("ifFailed") && at(TokenKind::leftBrace, 1))) {
        return failing;
    }
    const Token& word = advance();
    SourceRange wordRange = word.range;
    if (old) {
        wordRange.end = wordRange.begin + 8;
        diagnostics_.error(word.range, "parse.oldFailureHandler",
                           "a failure handler is written without a colon: 'ifFailed { [e] … }' (with a colon it would be part of the message)",
                           {FixIt{word.range, "ifFailed"}});
    }
    if (conditionMode_) {
        fail(wordRange, "parse.blockInCondition",
             "a failure handler can't appear unparenthesised in an if/while/for/case condition; wrap the send and its 'ifFailed { }' in '( )'");
    }
    KeywordSend* handler = make<KeywordSend>(begin);
    handler->receiver = failing;
    handler->selector = "ifFailed";
    handler->partRanges.push_back(wordRange);
    handler->failureHandler = true;
    handler->arguments.push_back(parseBlockLiteral());
    handler->range = rangeFrom(begin);
    return handler;
}

Node* Parser::parseBinaryExpression(int minPrecedence)
{
    uint32_t begin = expressionBegin();
    Node* left = parseUnaryExpression();
    while (!caseLabelEnded_) {
        std::string_view op;
        if (at(TokenKind::binaryOperator)) {
            op = current().text;
        }
        else if (at(TokenKind::kwAnd)) {
            op = "and";
        }
        else if (at(TokenKind::kwOr)) {
            op = "or";
        }
        else if (at(TokenKind::kwShl)) {
            op = "shl";
        }
        else if (at(TokenKind::kwShr)) {
            op = "shr";
        }
        else if (at(TokenKind::kwXor)) {
            op = "xor";
        }
        else {
            break;
        }
        int precedence = binaryPrecedence(op);
        if (precedence < minPrecedence) {
            break;
        }
        if (op == "?") {
            fail(current().range, "parse.unexpectedOperator", "'?' is only valid after a type name, as in 'Foo?'");
        }
        if (op == "&" || op == "|" || op == "^") {
            const char* word = op == "&" ? "and" : op == "|" ? "or" : "xor";
            fail(current().range, "parse.unexpectedOperator",
                 "there is no '" + std::string(op) + "' operator; bitwise operations are words: 'a " + word + " b'");
        }
        const Token& opToken = advance();
        Node* right = parseBinaryExpression(precedence + 1);
        requireParenthesized(left);
        requireParenthesized(right);
        BinarySend* send = make<BinarySend>(begin);
        send->receiver = left;
        send->selector = std::string(op);
        send->selectorRange = opToken.range;
        send->argument = right;
        send->range = rangeFrom(begin);
        left = send;
    }
    return left;
}

Node* Parser::parseUnaryExpression()
{
    uint32_t begin = expressionBegin();
    Node* receiver = parsePostfixExpression();
    while (!caseLabelEnded_) {
        if (caseSubjectMode_ && atWord("of") && at(TokenKind::leftBrace, 1)) {
            break;
        }
        if (atWord("ifFailed") && at(TokenKind::leftBrace, 1)) {
            break;
        }
        // `name :=` on a new line starts the next statement (a forgotten ';'); on
        // the same line it's a setter's selector (`p count := v`).
        if (at(TokenKind::identifier) && (!at(TokenKind::assign, 1) || !newlineBefore(current()))) {
            requireParenthesized(receiver);
            const Token& selector = advance();
            UnarySend* send = make<UnarySend>(begin);
            send->receiver = receiver;
            send->selector = std::string(selector.text);
            send->selectorRange = selector.range;
            send->range = rangeFrom(begin);
            receiver = send;
        }
        else if (caseLabelMode_ && at(TokenKind::keywordSelector) && at(TokenKind::leftBrace, 1)) {
            SourceRange selectorRange;
            std::string selector = takeKeywordPart(&selectorRange);
            UnarySend* send = make<UnarySend>(begin);
            send->receiver = receiver;
            send->selector = selector;
            send->selectorRange = selectorRange;
            send->range = {begin, selectorRange.end};
            receiver = send;
            caseLabelEnded_ = true;
        }
        else {
            break;
        }
    }
    return receiver;
}

Node* Parser::parsePostfixExpression()
{
    uint32_t begin = expressionBegin();
    Node* expression = parsePrimary();
    while (at(TokenKind::dot) && at(TokenKind::identifier, 1) && !caseLabelEnded_) {
        requireParenthesized(expression);
        advance();
        const Token& field = advance();
        FieldAccess* access = make<FieldAccess>(begin);
        access->receiver = expression;
        access->field = std::string(field.text);
        access->fieldRange = field.range;
        access->range = rangeFrom(begin);
        expression = access;
    }
    return expression;
}

Node* Parser::parsePrimary()
{
    if (pendingPrimary_ != nullptr) {
        Node* primary = pendingPrimary_;
        pendingPrimary_ = nullptr;
        return primary;
    }
    const Token& token = current();
    uint32_t begin = token.range.begin;
    switch (token.kind) {
    case TokenKind::integerLiteral:
    case TokenKind::realLiteral:
        return parseNumber(false, begin);
    case TokenKind::binaryOperator:
        if (token.text == "-" && (at(TokenKind::integerLiteral, 1) || at(TokenKind::realLiteral, 1))) {
            advance();
            return parseNumber(true, begin);
        }
        break;
    case TokenKind::stringLiteral: {
        advance();
        StringLiteral* literal = make<StringLiteral>(begin);
        lexer::decodeString(token.text, literal->value);
        literal->range = token.range;
        return literal;
    }
    case TokenKind::stringHead:
        return parseInterpolatedString(begin);
    case TokenKind::kwIf:
        return parseIfExpression(begin);
    case TokenKind::kwCase:
        return parseCaseExpression(begin);
    case TokenKind::charLiteral: {
        advance();
        CharLiteral* literal = make<CharLiteral>(begin);
        lexer::decodeChar(token.text, literal->codepoint);
        literal->range = token.range;
        return literal;
    }
    case TokenKind::kwTrue:
    case TokenKind::kwFalse: {
        advance();
        BoolLiteral* literal = make<BoolLiteral>(begin);
        literal->value = token.kind == TokenKind::kwTrue;
        literal->range = token.range;
        return literal;
    }
    case TokenKind::kwNil: {
        advance();
        Node* literal = make<NilLiteral>(begin);
        literal->range = token.range;
        return literal;
    }
    case TokenKind::kwSelf: {
        advance();
        Node* node = make<SelfExpr>(begin);
        node->range = token.range;
        return node;
    }
    case TokenKind::kwSuper: {
        advance();
        Node* node = make<SuperExpr>(begin);
        node->range = token.range;
        return node;
    }
    case TokenKind::identifier: {
        if (token.text == "unsafe" && at(TokenKind::leftParen, 1)) {
            const Nesting nesting(*this);
            if (nesting.tooDeep()) {
                return skipNested();
            }
            advance();
            return parseAttributedExpr(begin, {}, true);
        }
        advance();
        Identifier* identifier = make<Identifier>(begin);
        identifier->name = std::string(token.text);
        identifier->range = token.range;
        return identifier;
    }
    case TokenKind::keywordSelector:
        if (caseLabelMode_ && at(TokenKind::leftBrace, 1)) {
            Identifier* identifier = make<Identifier>(begin);
            SourceRange nameRange;
            identifier->name = takeKeywordPart(&nameRange);
            identifier->range = nameRange;
            caseLabelEnded_ = true;
            return identifier;
        }
        break;
    case TokenKind::leftParen: {
        const Nesting nesting(*this);
        if (nesting.tooDeep()) {
            return skipNested();
        }
        advance();
        ValueRestorer<bool> caseMode(caseLabelMode_, false);
        ValueRestorer<bool> caseEnded(caseLabelEnded_, false);
        ValueRestorer<bool> condition(conditionMode_, false);
        ValueRestorer<bool> caseSubject(caseSubjectMode_, false);
        Node* inner = atTypeMessage() && !triesType_ ? parseTypeOrExpression() : parseExpression();
        expect(TokenKind::rightParen, "')'");
        inner->parenthesized = true;
        return inner;
    }
    case TokenKind::leftBrace:
        if (conditionMode_) {
            fail(token.range, "parse.blockInCondition",
                 "a block can't appear unparenthesised in an if/while/for/case condition; wrap that part of the condition in '( )'");
        }
        return parseBlockLiteral();
    case TokenKind::leftBracket:
        return parseArrayLiteral();
    case TokenKind::attributeOpen: {
        const Nesting nesting(*this);
        if (nesting.tooDeep()) {
            Node* skipped = skipNested();
            skipGroup();   // the `( … )` after the attributes
            skipped->range = rangeFrom(begin);
            return skipped;
        }
        std::vector<Attribute*> attributes = parseAttributes();
        bool unsafe = takeOldUnsafe(attributes);
        if (atWord("unsafe") && at(TokenKind::leftParen, 1)) {
            advance();
            unsafe = true;
        }
        return parseAttributedExpr(begin, std::move(attributes), unsafe);
    }
    default:
        break;
    }
    failExpected("an expression");
}

Node* Parser::parseAttributedExpr(uint32_t begin, std::vector<Attribute*> attributes, bool unsafe)
{
    expect(TokenKind::leftParen, "'(' after expression attributes, as in '@[overflow: wrap] (a + b)'");
    ValueRestorer<bool> caseMode(caseLabelMode_, false);
    ValueRestorer<bool> caseEnded(caseLabelEnded_, false);
    ValueRestorer<bool> condition(conditionMode_, false);
    ValueRestorer<bool> caseSubject(caseSubjectMode_, false);
    AttributedExpr* expression = make<AttributedExpr>(begin);
    expression->attributes = std::move(attributes);
    expression->unsafe = unsafe;
    expression->expression = parseExpression();
    expect(TokenKind::rightParen, "')'");
    expression->range = rangeFrom(begin);
    return expression;
}

Node* Parser::parseNumber(bool negative, uint32_t begin)
{
    const Token& token = advance();
    lexer::NumberValue value;
    lexer::decodeNumber(token.text, value);
    if (value.isReal) {
        RealLiteral* literal = make<RealLiteral>(begin);
        literal->text = (negative ? "-" : "") + std::string(token.text);
        literal->value = negative ? -value.real : value.real;
        literal->suffix = value.suffix;
        literal->range = rangeFrom(begin);
        return literal;
    }
    IntegerLiteral* literal = make<IntegerLiteral>(begin);
    literal->text = (negative ? "-" : "") + std::string(token.text);
    literal->value = value.integer;
    literal->negative = negative;
    literal->suffix = value.suffix;
    literal->range = rangeFrom(begin);
    return literal;
}

Node* Parser::parseBlockLiteral(bool allowErrorSection)
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        BlockLiteral* skipped = make<BlockLiteral>(current().range.begin);
        skipped->statements.push_back(skipNested());
        skipped->range = skipped->statements.front()->range;
        return skipped;
    }
    const Token& open = expect(TokenKind::leftBrace, "'{'");
    ValueRestorer<bool> caseMode(caseLabelMode_, false);
    ValueRestorer<bool> caseEnded(caseLabelEnded_, false);
    BlockLiteral* block = make<BlockLiteral>(open.range.begin);
    if (at(TokenKind::colon)) {
        fail(current().range, "parse.oldBlockParameters", "block parameters are written in brackets: '{ [a, b] a < b }', '{ [i: int32] i * i }'");
    }
    parseBlockParams(block);
    const Node* guard = nullptr;
    parseList(block->statements, [this, allowErrorSection, &guard]() {
        if (!allowErrorSection || !atErrorSection()) {
            return parseStatement({});
        }
        Node* parsed = parseErrorSection(current().range.begin);
        if (guard != nullptr) {
            diagnostics_.error(parsed->range, "parse.duplicateSection", "a 'pre' or 'post' section has at most one 'error { }' block");
        }
        guard = parsed;
        return parsed;
    });
    expect(TokenKind::rightBrace, "'}' to close the block");
    block->range = rangeFrom(open.range.begin);
    return block;
}

void Parser::parseBlockParams(BlockLiteral* block)
{
    if (atDestructuring() || !accept(TokenKind::leftBracket)) {
        return;
    }
    if (at(TokenKind::rightBracket)) {
        fail(current().range, "parse.emptyBlockParameters", "a block without parameters has no brackets: '{ x := 1; }'");
    }
    do {
        uint32_t paramBegin = current().range.begin;
        BlockParam* param = make<BlockParam>(paramBegin);
        if (atKeywordPart()) {
            param->name = takeKeywordPart(nullptr);
            param->type = parseType(true);
        }
        else {
            param->name = std::string(expect(TokenKind::identifier, "a block parameter name").text);
        }
        param->range = rangeFrom(paramBegin);
        block->params.push_back(param);
    } while (accept(TokenKind::comma));
    expect(TokenKind::rightBracket, "']' after the block parameters");
}

Node* Parser::parseArrayLiteral()
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        return skipNested();
    }
    const Token& open = advance();
    ValueRestorer<bool> caseMode(caseLabelMode_, false);
    ValueRestorer<bool> caseEnded(caseLabelEnded_, false);
    ValueRestorer<bool> condition(conditionMode_, false);
    ValueRestorer<bool> caseSubject(caseSubjectMode_, false);
    if (atKeywordPart()) {
        TupleLiteral* tuple = make<TupleLiteral>(open.range.begin);
        do {
            SourceRange labelRange;
            if (!atKeywordPart()) {
                fail(current().range, "parse.unnamedTupleElement", "every element of a named tuple has a name: '[count: 3, name: \"x\"]'");
            }
            tuple->labels.push_back(takeKeywordPart(&labelRange));
            tuple->labelRanges.push_back(labelRange);
            tuple->elements.push_back(parseExpression());
        } while (accept(TokenKind::comma));
        expect(TokenKind::rightBracket, "']' to close the tuple");
        tuple->range = rangeFrom(open.range.begin);
        return tuple;
    }
    ArrayLiteral* array = make<ArrayLiteral>(open.range.begin);
    while (!at(TokenKind::rightBracket) && !at(TokenKind::endOfFile)) {
        array->elements.push_back(parseExpression());
        if (!accept(TokenKind::comma)) {
            break;
        }
    }
    expect(TokenKind::rightBracket, "']' to close the array literal");
    array->range = rangeFrom(open.range.begin);
    return array;
}

Node* Parser::parseInterpolatedString(uint32_t begin)
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        return skipNested();
    }
    ValueRestorer<bool> caseMode(caseLabelMode_, false);
    ValueRestorer<bool> caseEnded(caseLabelEnded_, false);
    ValueRestorer<bool> condition(conditionMode_, false);
    ValueRestorer<bool> caseSubject(caseSubjectMode_, false);
    InterpolatedString* string = make<InterpolatedString>(begin);
    while (true) {
        const Token& piece = advance();
        StringLiteral* literal = make<StringLiteral>(piece.range.begin);
        lexer::decodeStringPart(piece.text, literal->value);
        literal->range = piece.range;
        if (!literal->value.empty()) {
            string->parts.push_back(literal);
        }
        if (piece.kind == TokenKind::stringTail) {
            break;
        }
        string->parts.push_back(parseExpression());
        if (!at(TokenKind::stringMiddle) && !at(TokenKind::stringTail)) {
            failExpected("')' to close the string interpolation '\\(…)'");
        }
    }
    string->range = rangeFrom(begin);
    return string;
}

bool Parser::atTypeMessage() const
{
    size_t next = 0;
    while (at(TokenKind::identifier, next) && at(TokenKind::dot, next + 1)) {
        next += 2;
    }
    if (!at(TokenKind::identifier, next) || !at(TokenKind::keywordSelector, next + 1)) {
        return false;
    }
    const std::string_view selector = peek(next + 1).text;
    return selector == "of:" || (selector == "keys:" && atWord("hashtable"));
}

Node* Parser::parseTypeOrExpression()
{
    const DiagnosticEngine::Mark mark = diagnostics_.mark();
    const size_t start = pos_;
    const uint32_t startEnd = lastEnd_;
    const bool wasTooDeep = tooDeepReported_;
    const uint32_t begin = current().range.begin;
    const auto goBack = [&] {
        diagnostics_.rewind(mark);
        pos_ = start;
        lastEnd_ = startEnd;
        tooDeepReported_ = wasTooDeep;
        pendingPrimary_ = nullptr;
    };
    // The whole of `( … )`, without an error; null if it isn't that.
    const auto attempt = [&](auto parse) -> Node* {
        try {
            Node* node = parse();
            return at(TokenKind::rightParen) && diagnostics_.mark().errorCount == mark.errorCount ? node : nullptr;
        }
        catch (const ParseAbort&) {
            return nullptr;
        }
    };

    TypeMessage* type = nullptr;
    {
        ValueRestorer<bool> tries(triesType_, true);
        type = nodeCast<TypeMessage>(attempt([&] { return parseType(true); }));
    }
    const size_t typeEnd = pos_;
    const uint32_t typeLastEnd = lastEnd_;
    goBack();
    if (type == nullptr) {
        return parseExpression();
    }

    auto send = nodeCast<KeywordSend>(attempt([&] { return parseExpression(); }));
    if (send == nullptr) {
        goBack();
        pos_ = typeEnd;
        lastEnd_ = typeLastEnd;
        Identifier* receiver = make<Identifier>(begin);
        receiver->name = nodeCast<TypeName>(type->receiver)->name;
        receiver->range = type->receiver->range;
        send = make<KeywordSend>(begin);
        send->receiver = receiver;
        send->selector = type->selector;
        send->range = type->range;
        send->isType = true;
    }
    send->type = type;
    measure(type);
    type->parent = send;
    return send;
}

// ---------------------------------------------------------------------------
// types

Node* Parser::parseType(bool allowTypeMessage, bool allowConstant)
{
    uint32_t begin = current().range.begin;
    ValueRestorer<bool> notArgument(typeArgument_, false);
    ValueRestorer<bool> notOfArgument(ofArgument_, false);
    ValueRestorer<bool> notList(listArgument_, false);
    Node* term = parseTypeTerm(allowConstant);
    if (allowTypeMessage && at(TokenKind::keywordSelector)) {
        return parseTypeArguments(term, begin);
    }
    if (!allowConstant && !isTypeNode(term) && term->kind != NodeKind::error) {
        fail(term->range, "parse.expectedType",
             "expected a type; a constant is only valid as part of a type message such as '0 to: 100'");
    }
    return term;
}

Node* Parser::parseTypeArguments(Node* receiver, uint32_t begin)
{
    TypeMessage* message = make<TypeMessage>(begin);
    message->receiver = receiver;
    // bob's own `of:` types take one type, never a list.
    static const std::unordered_set<std::string> own{"array", "dictionary", "hashtable", "set", "slice", "pointer", "volatilePointer", "port", "Task", "Class", "block"};
    auto name = nodeCast<TypeName>(receiver);
    const bool isGeneric = name == nullptr || own.count(name->name) == 0;
    while (at(TokenKind::keywordSelector)) {
        const std::string_view part = advance().text;
        message->selector += part;
        ValueRestorer<bool> argument(typeArgument_, true);
        ValueRestorer<bool> ofArgument(ofArgument_, part == "of:");
        ValueRestorer<bool> list(listArgument_, part == "of:" && isGeneric);
        message->arguments.push_back(parseTypeTerm(ofArgument_));
    }
    message->range = rangeFrom(begin);
    return message;
}

// What follows the first operand of `SIZE * 2 - 1` in a type; nothing else there starts with an operator.
Node* Parser::parseConstantArithmetic(Node* first)
{
    if (!atArithmetic()) {
        return first;
    }
    pendingPrimary_ = first;
    return parseBinaryExpression(binaryPrecedence("+"));
}

Node* Parser::parseTypeTerm(bool allowBool)
{
    uint32_t begin = current().range.begin;
    if (at(TokenKind::leftBracket)) {
        bool argument = typeArgument_;
        Node* inner = parseBracketType(ofArgument_);
        if (inner->kind == NodeKind::tupleType && inner->range.begin == begin) {
            static_cast<TupleType*>(inner)->isList = listArgument_;
            if (!listArgument_ && !oldParameter_) {
                diagnostics_.error(inner->range, "parse.tupleTypeWord", "a tuple type starts with 'tuple': 'tuple [int32, string]'", {FixIt{{begin, begin}, "tuple "}});
            }
        }
        checkTypeBrackets(inner, begin, argument);
        return parseOptionalSuffix(inner, begin);
    }
    if (at(TokenKind::leftBrace)) {
        return parseOptionalSuffix(parseBlockType(true), begin);
    }
    // `@[noalloc] block { uint8 }`: attributes of a block type.
    if (at(TokenKind::attributeOpen)) {
        std::vector<Attribute*> attributes = parseAttributes();
        const bool hasWord = atWord("block") && at(TokenKind::leftBrace, 1);
        if (!hasWord && !at(TokenKind::leftBrace)) {
            failExpected("a block type after the attributes, as in '@[noalloc] block { uint8 }'");
        }
        if (hasWord) {
            advance();
        }
        Node* block = parseBlockType(!hasWord);
        block->attributes = std::move(attributes);
        block->range = rangeFrom(begin);
        return parseOptionalSuffix(block, begin);
    }
    if (at(TokenKind::integerLiteral) || at(TokenKind::realLiteral) || at(TokenKind::charLiteral) ||
        (atOperator("-") && (at(TokenKind::integerLiteral, 1) || at(TokenKind::realLiteral, 1))) ||
        (allowBool && (at(TokenKind::kwTrue) || at(TokenKind::kwFalse))) || atConstantGroup()) {
        return parseConstantArithmetic(parsePrimary());
    }
    if (at(TokenKind::identifier)) {
        std::string name = parseQualifiedName(nullptr);
        // In `extends block {` the brace opens the body, and so it does in `msg f -> block { return …`, a bare `block`.
        if (name == "block" && at(TokenKind::leftBrace) && !at(TokenKind::kwReturn, 1) && (!headerType_ || typeArgument_)) {
            Node* block = parseBlockType();
            block->range = rangeFrom(begin);
            return parseOptionalSuffix(block, begin);
        }
        if (name == "tuple" && at(TokenKind::leftBracket)) {
            Node* tuple = parseBracketType();
            if (tuple->kind != NodeKind::tupleType || tuple->range.end != lastEnd_) {
                if (tuple->kind != NodeKind::error) {
                    diagnostics_.error(rangeFrom(begin), "parse.tupleTypeParts",
                                       "a tuple of one part needs a name for it, as in 'tuple [count: int32]'; without one, write just the type");
                }
                return parseOptionalSuffix(tuple, begin);
            }
            tuple->range = rangeFrom(begin);
            return parseOptionalSuffix(tuple, begin);
        }
        if (name == "cFunction" && at(TokenKind::leftBrace)) {
            auto block = static_cast<BlockType*>(parseBlockType());
            block->cFunction = true;
            block->range = rangeFrom(begin);
            return parseOptionalSuffix(block, begin);
        }
        // `opaque inherits HGDIOBJ`: the base belongs to the type declaration (parseTypeAlias).
        bool handleBase = name == "opaque" && atWord("inherits");
        // `extends array of: T implements P`: the protocols belong to the `extends`.
        bool headerProtocols = headerType_ && atWord("implements");
        if (at(TokenKind::identifier) && !at(TokenKind::colon, 1) && !handleBase && !headerProtocols) {
            Identifier* identifier = make<Identifier>(begin);
            identifier->name = name;
            identifier->range = rangeFrom(begin);
            Node* expression = identifier;
            while (at(TokenKind::identifier) && !at(TokenKind::colon, 1)) {
                const Token& selector = advance();
                UnarySend* send = make<UnarySend>(begin);
                send->receiver = expression;
                send->selector = std::string(selector.text);
                send->selectorRange = selector.range;
                send->range = rangeFrom(begin);
                expression = send;
            }
            return parseConstantArithmetic(expression);
        }
        if (atArithmetic()) {
            Identifier* constant = make<Identifier>(begin);
            constant->name = name;
            constant->range = rangeFrom(begin);
            return parseConstantArithmetic(constant);
        }
        TypeName* type = make<TypeName>(begin);
        type->name = name;
        type->range = rangeFrom(begin);
        return parseOptionalSuffix(type, begin);
    }
    failExpected("a type");
}

Node* Parser::parseBracketType(bool allowConstants)
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        return skipNested();
    }
    const Token& open = expect(TokenKind::leftBracket, "'['");
    std::vector<Node*> elements;
    bool named = false;
    if (at(TokenKind::rightBracket)) {
        failExpected("a type inside '[ ]'");
    }
    do {
        uint32_t begin = current().range.begin;
        TupleTypeElement* element = make<TupleTypeElement>(begin);
        if (atKeywordPart()) {
            element->name = takeKeywordPart(nullptr);
            named = true;
        }
        element->type = parseType(true, allowConstants);
        element->range = rangeFrom(begin);
        elements.push_back(element);
    } while (accept(TokenKind::comma));
    expect(TokenKind::rightBracket, "']'");
    if (elements.size() == 1 && !named) {
        return static_cast<TupleTypeElement*>(elements.front())->type;
    }
    TupleType* tuple = make<TupleType>(open.range.begin);
    tuple->elements = std::move(elements);
    tuple->range = rangeFrom(open.range.begin);
    return tuple;
}

// One bracket rule (design §3.6, D7): brackets group a type message that is an argument of
// another type (`array of: [Task of: int32]`) or comes before `?`, and nowhere else.
void Parser::checkTypeBrackets(const Node* inner, uint32_t open, bool argument)
{
    bool group = inner->range.begin != open;
    if (!group || oldParameter_) {
        return;
    }
    bool needed = inner->kind == NodeKind::typeMessage && (argument || atOperator("?"));
    bool plain = inner->kind == NodeKind::typeName || inner->kind == NodeKind::optionalType || inner->kind == NodeKind::blockType ||
                 inner->kind == NodeKind::tupleType || inner->kind == NodeKind::typeMessage;
    if (needed || !plain) {
        return;
    }
    uint32_t openEnd = open + 1;
    while (openEnd < text_.size() && (text_[openEnd] == ' ' || text_[openEnd] == '\t')) {
        ++openEnd;
    }
    uint32_t closeBegin = lastEnd_ - 1;
    while (closeBegin > openEnd && (text_[closeBegin - 1] == ' ' || text_[closeBegin - 1] == '\t')) {
        --closeBegin;
    }
    diagnostics_.error({open, lastEnd_}, "parse.typeBrackets",
                       "brackets only group a type message inside another type ('array of: [Task of: int32]') or before '?' "
                       "('[array of: int32]?'); write '" + std::string(sourceText({openEnd, closeBegin})) + "' without them",
                       {FixIt{{open, openEnd}, ""}, FixIt{{closeBegin, lastEnd_}, ""}});
}

// After `block` or `cFunction`. `{ [R] }` and `{ T [R] }` are the old spellings of `{ -> R }` and `{ T -> R }`.
// A lone bracketed entry without `?` is read as the old result: as a parameter
// its brackets would be redundant.
Node* Parser::parseBlockType(bool needsWord)
{
    const Nesting nesting(*this);
    if (nesting.tooDeep()) {
        BlockType* skipped = make<BlockType>(current().range.begin);
        skipped->range = skipNested()->range;
        return skipped;
    }
    const Token& open = expect(TokenKind::leftBrace, "'{'");
    BlockType* block = make<BlockType>(open.range.begin);
    constexpr const char* example = "block { int32 -> bool }";
    bool oldResultFirst = at(TokenKind::leftBracket);
    if (oldResultFirst) {
        size_t depth = 0;
        for (size_t ahead = 0;; ++ahead) {
            TokenKind kind = peek(ahead).kind;
            if (kind == TokenKind::leftBracket) {
                ++depth;
            }
            else if (kind == TokenKind::rightBracket && --depth == 0) {
                oldResultFirst = at(TokenKind::rightBrace, ahead + 1);
                break;
            }
            else if (kind == TokenKind::endOfFile) {
                oldResultFirst = false;
                break;
            }
        }
    }
    if (oldResultFirst) {
        block->result = parseOldResultType("block { -> int32 }");
    }
    else {
        if (!at(TokenKind::rightBrace) && !at(TokenKind::arrow)) {
            bool unlabelled = false;
            do {
                if (at(TokenKind::keywordSelector)) {
                    SourceRange labelRange;
                    block->labels.push_back(takeKeywordPart(&labelRange));
                    block->labelRanges.push_back(labelRange);
                }
                else {
                    unlabelled = true;
                }
                block->params.push_back(parseType(true));
            } while (accept(TokenKind::comma));
            if (unlabelled && !block->labels.empty()) {
                diagnostics_.error(block->labelRanges.front(), "parse.blockTypeLabels",
                                   "label every parameter of a block type or none, as in 'block { width: int32, height: int32 -> int32 }'");
                block->labels.clear();
                block->labelRanges.clear();
            }
        }
        if (accept(TokenKind::arrow)) {
            block->result = parseType(true);
        }
        else if (at(TokenKind::leftBracket)) {
            block->result = parseOldResultType(example);
        }
    }
    expect(TokenKind::rightBrace, "'}' to end the block type, as in 'block { int32 -> bool }'");
    block->range = rangeFrom(open.range.begin);
    if (needsWord && !oldParameter_) {
        diagnostics_.error(block->range, "parse.blockTypeWord", "a block type starts with 'block': 'block { int32 -> bool }'",
                           {FixIt{{open.range.begin, open.range.begin}, "block "}});
    }
    return block;
}

// The pre-2026-11-29 `[R]` result: parsed as before so the tree stays usable
// (and a rewrite tool can convert it), reported with the new spelling.
Node* Parser::parseOldResultType(const char* example)
{
    uint32_t begin = current().range.begin;
    Node* result = parseBracketType();
    SourceRange range = rangeFrom(begin);
    std::string_view written = sourceText(range);
    std::string_view inner = written;
    if (result->kind != NodeKind::tupleType && written.size() >= 2) {
        inner = written.substr(1, written.size() - 2);
        while (!inner.empty() && (inner.front() == ' ' || inner.front() == '\t')) {
            inner.remove_prefix(1);
        }
        while (!inner.empty() && (inner.back() == ' ' || inner.back() == '\t')) {
            inner.remove_suffix(1);
        }
    }
    diagnostics_.error(range, "parse.oldResultType",
                       "a result type is written after '->': '-> " + std::string(result->kind == NodeKind::tupleType ? "tuple " : "") + std::string(inner) + "' (as in '" + example + "')");
    return result;
}

std::string_view Parser::sourceText(SourceRange range) const
{
    if (range.end > text_.size() || range.begin > range.end) {
        return {};
    }
    return text_.substr(range.begin, range.end - range.begin);
}

Node* Parser::parseOptionalSuffix(Node* inner, uint32_t begin)
{
    if (!atOperator("?")) {
        return inner;
    }
    advance();
    OptionalType* optional = make<OptionalType>(begin);
    optional->inner = inner;
    optional->range = rangeFrom(begin);
    return optional;
}

}
