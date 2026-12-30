#pragma once

#include "ast/ast.h"
#include "diagnostics/diagnostics.h"
#include "lexer/token.h"

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bob::parser {

// The arena owns the tree. Token and AST text refer into the source text, so
// the source must outlive the ParsedUnit.
struct ParsedUnit {
    std::unique_ptr<ast::AstArena> arena;
    lexer::TokenStream tokens;
    ast::Unit* unit = nullptr;
};

// How deep brackets, blocks, types, statements and `else if`s may nest, and how high the tree of one statement or
// declaration may be: a long chain (`a + b + c …`, `x a b c …`) makes a high tree without nesting. Past either it's
// `parse.tooDeep`, reported once, and an ErrorNode. Everything that walks a tree by recursion relies on them.
inline constexpr int kMaxNesting = 256;
inline constexpr int kMaxTreeHeight = 1000;

// `firstId`: the id of the first node (see AstArena).
ParsedUnit parseSource(std::string_view text, DiagnosticEngine& diagnostics, ast::NodeId firstId = 1);

// Recursive-descent parser for the grammar in docs/grammar.md. It never fails
// as a whole: syntax errors become diagnostics plus ast::ErrorNode placeholders,
// and parseUnit() always returns a complete tree with parent links set.
class Parser {
public:
    Parser(std::string_view text, const lexer::TokenStream& stream, ast::AstArena& arena, DiagnosticEngine& diagnostics);

    ast::Unit* parseUnit();

private:
    struct ParseAbort {};

    const lexer::Token& peek(size_t ahead = 0) const;
    const lexer::Token& current() const { return peek(0); }
    bool at(lexer::TokenKind kind, size_t ahead = 0) const;
    bool atWord(std::string_view word, size_t ahead = 0) const;
    bool atOperator(std::string_view op, size_t ahead = 0) const;
    // At one of `+ - * / %`, the operators a constant in a type may use.
    bool atArithmetic(size_t ahead = 0) const;
    // At `( … )` with such an operator inside: a constant, since types have no parentheses.
    bool atConstantGroup() const;
    bool atKeywordPart(size_t ahead = 0) const;
    const lexer::Token& advance();
    bool accept(lexer::TokenKind kind);
    const lexer::Token& expect(lexer::TokenKind kind, const char* what);
    [[noreturn]] void fail(SourceRange range, const char* code, const std::string& message);
    [[noreturn]] void failExpected(const char* what);
    void expectTerminator();
    SourceRange rangeFrom(uint32_t begin) const;
    std::string takeKeywordPart(SourceRange* range);

    template <class T>
    T* make(uint32_t begin)
    {
        return arena_.make<T>(SourceRange{begin, begin});
    }

    // One more level for as long as it lives.
    class Nesting {
    public:
        explicit Nesting(Parser& parser) : depth_(parser.nesting_) { ++depth_; }
        ~Nesting() { --depth_; }
        Nesting(const Nesting&) = delete;
        Nesting& operator=(const Nesting&) = delete;
        bool tooDeep() const { return depth_ > kMaxNesting; }

    private:
        int& depth_;
    };
    // Past the limit: skips the bracketed group starting at (or after a name before) the current token.
    ast::Node* skipNested();
    void skipGroup();
    ast::Node* skipNestedElseIfs();
    void reportTooDeep(SourceRange range, const std::string& message);
    // The height of the tree under `node`; links parents on the way. Each node is walked once.
    int measure(ast::Node* node);

    void synchronize();
    ast::Node* recover(uint32_t begin);
    template <class ParseOne>
    void parseList(std::vector<ast::Node*>& out, ParseOne parseOne);

    std::vector<ast::Attribute*> parseAttributes();
    bool takeOldUnsafe(std::vector<ast::Attribute*>& attributes);
    void takeOldStatic(std::vector<ast::Attribute*>& attributes);
    SourceRange lineRemoval(SourceRange range) const;
    void reportUnitExtends(const ast::ExtendsDecl* decl, uint32_t headerEnd, uint32_t closeBegin);
    bool atUnsafeMessage(size_t ahead = 0) const;
    ast::Node* parseUnsafeGroup(uint32_t begin);
    ast::Node* parseAttributedExpr(uint32_t begin, std::vector<ast::Attribute*> attributes, bool unsafe);
    ast::Node* parseAttributeValue();
    std::string parseQualifiedName(SourceRange* range);
    std::string parseVersion();
    ast::Import* parseImport();
    ast::Use* parseUse();

    ast::Node* parseUnitItem();
    ast::Node* parseNamespace();
    ast::Node* parseUnitSection();
    ast::Node* parseClass();
    ast::Node* parseClassMember();
    ast::Node* parseRecord();
    // In a generic block the target may be a type message (`extends array of: T`).
    ast::Node* parseExtends(bool inGeneric = false);
    ast::Node* parseGeneric();
    ast::Node* parseGenericItem();
    ast::Node* parseRequires();
    ast::Node* parseEnum();
    ast::Node* parseEnumMember();
    ast::Node* parseTypeAlias();
    ast::Node* parseField();
    ast::Node* parseGroupMember(ast::Visibility visibility);
    bool attributedMessageAhead() const;
    ast::Node* parseMessage(bool unsafe = false);
    ast::Node* parseTypeNameNode();
    void parseTypeNameList(std::vector<ast::Node*>& out);
    void parseDeclNameAndStorage(std::string& name, SourceRange& nameRange, ast::Node*& storage, const char* what);

    ast::Node* parseStatement(std::vector<ast::Attribute*> attributes);
    ast::Node* parseReturn(uint32_t begin);
    ast::Node* parseFail(uint32_t begin);
    ast::Node* parseDefer(uint32_t begin);
    bool atErrorSection() const;
    ast::Node* parseErrorSection(uint32_t begin);
    bool atContractSection() const;
    ast::Node* parseContractSection(uint32_t begin);
    ast::Node* parseMessageBody();
    ast::Node* parseVariableDecl(uint32_t begin);
    ast::Node* parseBlockStatement(uint32_t begin);
    ast::Node* parseExpressionStatement(uint32_t begin);
    ast::Node* parseStatementGroupBody();
    ast::Node* parseIf(uint32_t begin);
    ast::Node* parseIfExpression(uint32_t begin);
    // One expression (or a `fail`) in braces; a case entry's `[n]` goes into `bindings`.
    ast::Node* parseValueArm(const char* what, ast::BlockLiteral* bindings = nullptr);
    ast::Node* parseCaseExpression(uint32_t begin);
    void parseCaseLabels(ast::CaseEntry* entry);
    void parseBlockParams(ast::BlockLiteral* block);
    // `a + if …` or `(if …) foo` unparenthesised: an if/case expression as an operand.
    void requireParenthesized(const ast::Node* operand);
    ast::Node* parseWhile(uint32_t begin);
    ast::Node* parseFor(uint32_t begin);
    // `[x, count: n, _]` followed by `:=`: a destructuring, not an array literal or block parameters.
    bool atDestructuring() const;
    std::vector<ast::Node*> parsePattern();
    ast::Node* parseDestructuring(uint32_t begin);
    ast::Node* parseLoop(uint32_t begin);
    ast::Node* parseJump(uint32_t begin);
    ast::Node* parseCase(uint32_t begin);
    ast::Node* parseCaseEntry();
    ast::Node* parseCondition();
    ast::Node* parseControlBody(const char* statement);
    bool continuesExpression() const;
    bool newlineBefore(const lexer::Token& token) const;

    ast::Node* parseExpression();
    bool atAsyncMark() const;
    ast::Node* parseAsyncMark(bool wholeExpression);
    bool atOldFailureHandler() const;
    ast::Node* parseFailureHandler(ast::Node* failing, uint32_t begin);
    uint32_t expressionBegin() const;
    ast::Node* parseBinaryExpression(int minPrecedence);
    ast::Node* parseUnaryExpression();
    ast::Node* parsePostfixExpression();
    ast::Node* parsePrimary();
    // At a name and `of:`, or `hashtable keys:`, which may be a type.
    bool atTypeMessage() const;
    // After the `(`: what it may be read as, a type and a send (KeywordSend::type).
    ast::Node* parseTypeOrExpression();
    ast::Node* parseNumber(bool negative, uint32_t begin);
    // `allowErrorSection`: a contract section's block, where `error { }` makes a guard.
    ast::Node* parseBlockLiteral(bool allowErrorSection = false);
    ast::Node* parseArrayLiteral();
    ast::Node* parseInterpolatedString(uint32_t begin);

    // `allowConstant`: an element of the list after `of:`, which may be a constant.
    ast::Node* parseType(bool allowTypeMessage, bool allowConstant = false);
    ast::Node* parseTypeTerm(bool allowBool = false);
    ast::Node* parseConstantArithmetic(ast::Node* first);
    // The keywords and arguments after `receiver`: `of: int32`.
    ast::Node* parseTypeArguments(ast::Node* receiver, uint32_t begin);
    ast::Node* parseBracketType(bool allowConstants = false);
    void checkTypeBrackets(const ast::Node* inner, uint32_t open, bool argument);
    // From its `{`. `needsWord`: nothing says it's a type, which is an error.
    ast::Node* parseBlockType(bool needsWord = false);
    ast::Node* parseOldResultType(const char* example);
    ast::Node* parseOptionalSuffix(ast::Node* inner, uint32_t begin);
    std::string_view sourceText(SourceRange range) const;

    std::string_view text_;
    const lexer::TokenStream& stream_;
    std::vector<lexer::Token> tokens_;
    ast::AstArena& arena_;
    DiagnosticEngine& diagnostics_;
    size_t pos_ = 0;
    uint32_t lastEnd_ = 0;
    int nesting_ = 0;
    bool tooDeepReported_ = false;
    std::vector<int> heights_;   // by node id, from the arena's first; 0 = not measured yet
    struct Visit {
        ast::Node* node = nullptr;
        ast::ChildList children;
        size_t next = 0;
        int below = 0;
    };
    std::vector<Visit> visits_;   // measure's, kept so that it's allocated once
    ast::Node* pendingPrimary_ = nullptr;
    // What removing an attribute deletes: its whole `@[…]` group, or it and one comma.
    struct AttributeRemoval {
        SourceRange removal;
        bool wholeGroup = false;
    };
    std::unordered_map<const ast::Attribute*, AttributeRemoval> attributeRemovals_;
    std::string unitName_;
    // Inside an old `name:Type` parameter, whose fix-it handles the brackets itself.
    bool oldParameter_ = false;
    bool typeArgument_ = false;
    // The type being read is what `of:` fills in, so a bracketed list may hold constants.
    bool ofArgument_ = false;
    // And it's a generic type's `of:`, where bare brackets hold an item for each blank.
    bool listArgument_ = false;
    // Trying to read a `( … )` as a type, whose constants hold no other types.
    bool triesType_ = false;
    // Reading an `extends` target or a class's superclass, which the word `implements` ends.
    bool headerType_ = false;
    bool caseLabelMode_ = false;
    bool caseLabelEnded_ = false;
    bool conditionMode_ = false;
    bool caseSubjectMode_ = false;
};

int binaryPrecedence(std::string_view op);

}
