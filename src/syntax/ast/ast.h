#pragma once

#include "source/sourceFile.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace bob::ast {

using NodeId = uint32_t;

enum class NodeKind : uint8_t {
    unit,
    import,
    use,
    namespaceDecl,
    unitSection,
    classDecl,
    recordDecl,
    extendsDecl,
    genericDecl,
    genericParam,
    requiresDecl,
    enumDecl,
    enumMember,
    typeAliasDecl,
    fieldGroup,
    fieldDecl,
    messageDecl,
    messageParam,
    attribute,
    variableDecl,
    assignment,
    returnStmt,
    failStmt,
    deferStmt,
    errorSection,
    contractSection,
    expressionStmt,
    statementGroup,
    ifStmt,
    whileStmt,
    forStmt,
    loopStmt,
    breakStmt,
    continueStmt,
    caseStmt,
    integerLiteral,
    realLiteral,
    stringLiteral,
    interpolatedString,
    charLiteral,
    boolLiteral,
    nilLiteral,
    selfExpr,
    superExpr,
    identifier,
    fieldAccess,
    arrayLiteral,
    tupleLiteral,
    destructuring,
    patternElement,
    blockLiteral,
    blockParam,
    unarySend,
    binarySend,
    keywordSend,
    caseEntry,
    attributedExpr,
    ifExpr,
    caseExpr,
    typeName,
    optionalType,
    tupleType,
    tupleTypeElement,
    typeMessage,
    blockType,
    error,
};

struct Attribute;

// Nodes are owned by an AstArena; links between nodes are non-owning pointers.
// `id` is stable for the arena's lifetime (1-based, 0 = none), suitable for
// tools and scripting bindings to refer to nodes.
struct Node {
    explicit Node(NodeKind nodeKind) : kind(nodeKind) {}
    virtual ~Node() = default;

    NodeKind kind;
    NodeId id = 0;
    SourceRange range;
    Node* parent = nullptr;
    std::vector<Attribute*> attributes;
    // Written in its own parentheses: `(a + b)`.
    bool parenthesized = false;
};

template <NodeKind K>
struct NodeOf : Node {
    static constexpr NodeKind staticKind = K;
    NodeOf() : Node(K) {}
};

enum class UnitKind : uint8_t {
    fragment,
    program,
    library,
    module,
};

enum class Visibility : uint8_t {
    publicScope,
    // Read by anyone, changed only by the class.
    readableScope,
    privateScope,
};

// As a section spells it.
const char* visibilityName(Visibility visibility);

enum class MessageKind : uint8_t {
    unary,
    binary,
    keyword,
    // `msg count := n:T`: selector `count:=`, one parameter, no result.
    setter,
};

struct Attribute : NodeOf<NodeKind::attribute> {
    std::string name;
    Node* value = nullptr;
};

struct Import : NodeOf<NodeKind::import> {
    std::string name;
    std::string version;
    SourceRange nameRange;
};

// `use io.net;` opens a namespace, `use io.net { Socket, Request };` some of its
// names, `use rpc := io.net.rpc;` names it (design §11.5a).
struct Use : NodeOf<NodeKind::use> {
    std::string path;
    SourceRange pathRange;
    std::string alias;
    SourceRange aliasRange;
    bool selective = false;
    std::vector<std::string> names;
    std::vector<SourceRange> nameRanges;
};

struct Unit : NodeOf<NodeKind::unit> {
    UnitKind unitKind = UnitKind::fragment;
    std::string name;
    std::string version;
    SourceRange nameRange;
    std::vector<Import*> imports;
    std::vector<Use*> uses;
    std::vector<Node*> items;
};

// `interface { … }` or `implementation { … }` at unit level (Pascal units): the
// declarations a module exports, and the ones it keeps to itself.
struct UnitSection : NodeOf<NodeKind::unitSection> {
    bool isInterface = false;
    std::vector<Node*> items;
};

struct NamespaceDecl : NodeOf<NodeKind::namespaceDecl> {
    std::string name;
    SourceRange nameRange;
    std::vector<Node*> items;
};

struct ClassDecl : NodeOf<NodeKind::classDecl> {
    std::string name;
    SourceRange nameRange;
    Node* superclass = nullptr;
    std::vector<Node*> protocols;
    std::vector<Node*> members;
};

struct RecordDecl : NodeOf<NodeKind::recordDecl> {
    std::string name;
    SourceRange nameRange;
    Node* base = nullptr;
    std::vector<Node*> fields;
};

// `target` is a TypeName, or inside a generic block also a TypeMessage (`extends array of: T`).
struct ExtendsDecl : NodeOf<NodeKind::extendsDecl> {
    Node* target = nullptr;
    std::vector<Node*> protocols;
    std::vector<Node*> members;
};

// One blank of a generic block: `T: type`, or a value of a stated type, `size: int32`.
struct GenericParam : NodeOf<NodeKind::genericParam> {
    std::string name;
    SourceRange nameRange;
    // The value's type; null for `T: type`.
    Node* valueType = nullptr;
};

// `generic [T: type, size: int32] { … }`: `items` are RequiresDecls, ClassDecls and ExtendsDecls
// in source order (and a misplaced MessageDecl, which the parser has reported).
struct GenericDecl : NodeOf<NodeKind::genericDecl> {
    std::vector<Node*> params;
    std::vector<Node*> items;
};

// `requires T { msg < (rhs: T) -> bool; }`: the messages a type must have to fill in `T`.
// `requires M: View { … }`: and the class, `base`, it must be or inherit; else null.
struct RequiresDecl : NodeOf<NodeKind::requiresDecl> {
    std::string param;
    SourceRange paramRange;
    Node* base = nullptr;
    std::vector<Node*> messages;
};

struct EnumMember : NodeOf<NodeKind::enumMember> {
    std::string name;
    SourceRange nameRange;
    Node* value = nullptr;
    // `number: int64;`: the member carries a value of this type.
    Node* payloadType = nullptr;
};

struct EnumDecl : NodeOf<NodeKind::enumDecl> {
    std::string name;
    SourceRange nameRange;
    Node* storageType = nullptr;
    std::vector<Node*> members;
};

struct TypeAliasDecl : NodeOf<NodeKind::typeAliasDecl> {
    std::string name;
    SourceRange nameRange;
    Node* storageType = nullptr;
    Node* type = nullptr;
    // `type HBRUSH := opaque inherits HGDIOBJ;`: the handle it converts to.
    Node* base = nullptr;
};

struct FieldDecl : NodeOf<NodeKind::fieldDecl> {
    std::string name;
    SourceRange nameRange;
    Node* type = nullptr;
    Node* initializer = nullptr;
};

struct FieldGroup : NodeOf<NodeKind::fieldGroup> {
    Visibility visibility = Visibility::publicScope;
    std::vector<Node*> fields;
};

struct MessageParam : NodeOf<NodeKind::messageParam> {
    std::string label;
    std::string name;
    SourceRange labelRange;
    SourceRange nameRange;
    Node* type = nullptr;
};

struct StatementGroup;

struct MessageDecl : NodeOf<NodeKind::messageDecl> {
    MessageKind messageKind = MessageKind::unary;
    std::string selector;
    SourceRange selectorRange;
    std::vector<Node*> params;
    Node* returnType = nullptr;
    Node* body = nullptr;
    bool unsafe = false;
};

struct VariableDecl : NodeOf<NodeKind::variableDecl> {
    std::string name;
    SourceRange nameRange;
    Node* type = nullptr;
    Node* initializer = nullptr;
};

struct Assignment : NodeOf<NodeKind::assignment> {
    Node* target = nullptr;
    Node* value = nullptr;
};

struct ReturnStmt : NodeOf<NodeKind::returnStmt> {
    std::vector<Node*> values;
};

// `fail value;` (design §5.6 item 4), or a bare `fail;` in an error section, which passes
// on the failure being handled (P20-03): `value` is null, and the analyzer sets `lowered`
// to a read of the caught error, whose node lives in the semantic model.
struct FailStmt : NodeOf<NodeKind::failStmt> {
    Node* value = nullptr;
    Node* lowered = nullptr;

    const Node* error() const { return value != nullptr ? value : lowered; }
};

// `defer { … }` / `defer ifFailed { [e] … }` (design §5.6 item 4.6): `block` is a
// BlockLiteral, with at most one parameter (the error) when `onFailure`.
struct DeferStmt : NodeOf<NodeKind::deferStmt> {
    bool onFailure = false;
    Node* block = nullptr;
};

// `error { [e] … }` among a message body's top-level statements; `block` is a
// BlockLiteral with at most one parameter.
struct ErrorSection : NodeOf<NodeKind::errorSection> {
    Node* block = nullptr;
};

// `pre { … }` or `post { [result] … }` among a message body's top-level statements
// (design §5.6 item 3). `block` is a BlockLiteral; an `error { }` among its top-level
// statements makes the section a guard.
struct ContractSection : NodeOf<NodeKind::contractSection> {
    bool isPost = false;
    Node* block = nullptr;
};

struct ExpressionStmt : NodeOf<NodeKind::expressionStmt> {
    Node* expression = nullptr;
};

struct StatementGroup : NodeOf<NodeKind::statementGroup> {
    std::vector<Node*> statements;
    bool unsafe = false;
};

// `elseBody` is a StatementGroup, another IfStmt (`else if`), or null.
struct IfStmt : NodeOf<NodeKind::ifStmt> {
    Node* condition = nullptr;
    Node* thenBody = nullptr;
    Node* elseBody = nullptr;
};

// `if c { a } else { b }` where a value is expected (D17). Each arm is one expression, or a
// FailStmt (it leaves); `elseValue` is the else arm's, or another IfExpr (`else if`).
struct IfExpr : NodeOf<NodeKind::ifExpr> {
    Node* condition = nullptr;
    Node* thenValue = nullptr;
    Node* elseValue = nullptr;
};

struct WhileStmt : NodeOf<NodeKind::whileStmt> {
    Node* condition = nullptr;
    Node* body = nullptr;
};

struct ForStmt : NodeOf<NodeKind::forStmt> {
    std::string variable;
    SourceRange variableRange;
    Node* variableType = nullptr;
    // `for [k, v] in …`: PatternElements, and `variable` is empty.
    std::vector<Node*> pattern;
    Node* iterable = nullptr;
    Node* body = nullptr;
    // Set by the analyzer for `for x in obj` over a class's `do:` (design §5.5, D19): the
    // send `obj do: { [x] body }` the loop runs as. Its nodes live in the semantic model.
    Node* lowered = nullptr;
};

struct LoopStmt : NodeOf<NodeKind::loopStmt> {
    Node* body = nullptr;
};

struct BreakStmt : NodeOf<NodeKind::breakStmt> {
};

struct ContinueStmt : NodeOf<NodeKind::continueStmt> {
};

struct IntegerLiteral : NodeOf<NodeKind::integerLiteral> {
    std::string text;
    uint64_t value = 0;
    bool negative = false;
    std::string suffix;
};

struct RealLiteral : NodeOf<NodeKind::realLiteral> {
    std::string text;
    double value = 0.0;
    std::string suffix;
};

struct StringLiteral : NodeOf<NodeKind::stringLiteral> {
    std::string value;
};

// `"x = \(x)!"`: parts in source order, StringLiteral pieces (empty ones left out)
// and the interpolated expressions.
struct InterpolatedString : NodeOf<NodeKind::interpolatedString> {
    std::vector<Node*> parts;
};

struct CharLiteral : NodeOf<NodeKind::charLiteral> {
    uint32_t codepoint = 0;
};

struct BoolLiteral : NodeOf<NodeKind::boolLiteral> {
    bool value = false;
};

struct NilLiteral : NodeOf<NodeKind::nilLiteral> {
};

struct SelfExpr : NodeOf<NodeKind::selfExpr> {
};

struct SuperExpr : NodeOf<NodeKind::superExpr> {
};

struct Identifier : NodeOf<NodeKind::identifier> {
    std::string name;
};

struct FieldAccess : NodeOf<NodeKind::fieldAccess> {
    Node* receiver = nullptr;
    std::string field;
    SourceRange fieldRange;
};

struct ArrayLiteral : NodeOf<NodeKind::arrayLiteral> {
    std::vector<Node*> elements;
};

// `[count: 3, name: "x"]`: a named tuple (design §3.6, D1). An unnamed `[a, b]` is an
// ArrayLiteral that the analyzer makes a tuple where one is expected.
struct TupleLiteral : NodeOf<NodeKind::tupleLiteral> {
    std::vector<Node*> elements;
    std::vector<std::string> labels;
    std::vector<SourceRange> labelRanges;
};

// One name in a destructuring pattern: `x`, `count: n`, `_` (skips).
struct PatternElement : NodeOf<NodeKind::patternElement> {
    std::string label;
    SourceRange labelRange;
    std::string name;
    SourceRange nameRange;
};

// `[x, y] := value;` (elements are PatternElements).
struct Destructuring : NodeOf<NodeKind::destructuring> {
    std::vector<Node*> elements;
    Node* value = nullptr;
};

struct BlockParam : NodeOf<NodeKind::blockParam> {
    std::string name;
    Node* type = nullptr;
};

struct BlockLiteral : NodeOf<NodeKind::blockLiteral> {
    std::vector<Node*> params;
    std::vector<Node*> statements;
};

struct UnarySend : NodeOf<NodeKind::unarySend> {
    Node* receiver = nullptr;
    std::string selector;
    SourceRange selectorRange;
};

struct BinarySend : NodeOf<NodeKind::binarySend> {
    Node* receiver = nullptr;
    std::string selector;
    SourceRange selectorRange;
    Node* argument = nullptr;
};

// A setter send `p count := v` is a KeywordSend with selector `count:=`; its one
// part range covers `count :=`.
// With failureHandler, `send ifFailed { [e] … }` (design §5.6 item 4): not a message;
// the receiver is the failing send, the one argument the handler, the selector "ifFailed".
// `(Box of: string)` can also be read as a type, `type`, a TypeMessage. What `Box` is decides, so the analyzer sets
// `isType`, and `type` is then the only child. With `Box of: int32?`, which no message can be, the parser sets it, and
// there are no arguments.
struct KeywordSend : NodeOf<NodeKind::keywordSend> {
    Node* receiver = nullptr;
    std::string selector;
    std::vector<SourceRange> partRanges;
    std::vector<Node*> arguments;
    bool failureHandler = false;
    Node* type = nullptr;
    mutable bool isType = false;
};

// The body is a BlockLiteral; entries don't bind values, so it has no parameters.
struct CaseEntry : NodeOf<NodeKind::caseEntry> {
    std::vector<Node*> labels;
    Node* body = nullptr;
};

// As a statement the else is a StatementGroup. Inside a CaseExpr each entry's body holds
// one statement, the arm's value (an expression, or a FailStmt), and the else is that value.
struct CaseStmt : NodeOf<NodeKind::caseStmt> {
    Node* subject = nullptr;
    std::vector<Node*> entries;
    Node* elseBody = nullptr;
};

// `case s of { … } else { … }` where a value is expected (D17): the labels, bindings and
// arms as a CaseStmt (above), so a case expression is checked and compiled as one.
struct CaseExpr : NodeOf<NodeKind::caseExpr> {
    CaseStmt* cases = nullptr;
};

// `@[overflow: wrap] (e)`, `unsafe (e)` or both: `@[overflow: wrap] unsafe (e)`.
// With async, `async send` (no attributes, no parentheses; design §10.4 decision 2).
struct AttributedExpr : NodeOf<NodeKind::attributedExpr> {
    Node* expression = nullptr;
    bool unsafe = false;
    bool async = false;
};

struct TypeName : NodeOf<NodeKind::typeName> {
    std::string name;
};

struct OptionalType : NodeOf<NodeKind::optionalType> {
    Node* inner = nullptr;
};

// In the list after `of:`, `type` may also be a constant (`RingBuffer of: [Packet, 64]`).
struct TupleTypeElement : NodeOf<NodeKind::tupleTypeElement> {
    std::string name;
    Node* type = nullptr;
};

// `tuple [int32, string]`. Without the word, after `of:`, it's a list with one item for each blank.
struct TupleType : NodeOf<NodeKind::tupleType> {
    std::vector<Node*> elements;
    bool isList = false;
};

// Compile-time type construction in a type position: `array of: Part`,
// `0 to: 100`, `hashtable keys: K values: V`. Receiver and arguments are type
// nodes or constant expressions.
struct TypeMessage : NodeOf<NodeKind::typeMessage> {
    Node* receiver = nullptr;
    std::string selector;
    std::vector<Node*> arguments;
};

// A block type: `block { int32, int32 -> bool }`, `block { int32 }` (no result), `block { -> int32 }`
// (no parameters), `block { }` (neither). `result` is null when there's no `-> T`.
// `cFunction { … }` is the same shape as a plain C function pointer.
struct BlockType : NodeOf<NodeKind::blockType> {
    std::vector<Node*> params;
    // `block { width: int32, height: int32 -> int32 }` (D18): one label per parameter, or none.
    std::vector<std::string> labels;
    std::vector<SourceRange> labelRanges;
    Node* result = nullptr;
    bool cFunction = false;
};

// Placeholder for source the parser couldn't make sense of; spans the skipped text.
struct ErrorNode : NodeOf<NodeKind::error> {
};

// Ids start after `firstId - 1`, so units analyzed together (a unit and the
// interfaces it imports) can give their arenas disjoint id ranges. Nodes lie one after another in
// large chunks, in the order they were made: most of what reads them does so in about that order.
class AstArena {
public:
    explicit AstArena(NodeId firstId = 1) : firstId_(firstId) {}
    ~AstArena();
    AstArena(AstArena&& other);
    AstArena& operator=(AstArena&& other);

    template <class T>
    T* make(SourceRange range)
    {
        static_assert(alignof(T) <= alignof(std::max_align_t));
        nodes_.push_back(nullptr);
        T* node = new (place(sizeof(T))) T();
        nodes_.back() = node;
        node->id = static_cast<NodeId>(firstId_ + nodes_.size() - 1);
        node->range = range;
        return node;
    }

    Node* byId(NodeId id) const;
    size_t size() const { return nodes_.size(); }
    NodeId firstId() const { return firstId_; }
    NodeId nextId() const { return static_cast<NodeId>(firstId_ + nodes_.size()); }

private:
    void* place(size_t size);

    NodeId firstId_ = 1;
    std::vector<Node*> nodes_;
    std::vector<std::unique_ptr<std::byte[]>> chunks_;
    size_t used_ = 0;       // of the last chunk
    size_t chunkSize_ = 0;
};

template <class T>
T* nodeCast(Node* node)
{
    return node != nullptr && node->kind == T::staticKind ? static_cast<T*>(node) : nullptr;
}

template <class T>
const T* nodeCast(const Node* node)
{
    return node != nullptr && node->kind == T::staticKind ? static_cast<const T*>(node) : nullptr;
}

// Generic, kind-independent access used by the dumps, tools and scripting.
struct ChildRef {
    const char* role;
    Node* node;
};

struct Property {
    const char* name;
    std::string value;
};

const char* nodeKindName(NodeKind kind);
// Lists of up to `inlineCount` need no memory of their own: walking a tree asks for one at each node.
class ChildList {
public:
    void push_back(const ChildRef& child)
    {
        if (size_ < inlineCount) {
            inline_[size_] = child;
        }
        else {
            if (size_ == inlineCount) {
                all_.reserve(4 * inlineCount);
                all_.assign(inline_, inline_ + inlineCount);
            }
            all_.push_back(child);
        }
        ++size_;
    }

    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    const ChildRef* begin() const { return size_ <= inlineCount ? inline_ : all_.data(); }
    const ChildRef* end() const { return begin() + size_; }
    std::reverse_iterator<const ChildRef*> rbegin() const { return std::reverse_iterator<const ChildRef*>(end()); }
    std::reverse_iterator<const ChildRef*> rend() const { return std::reverse_iterator<const ChildRef*>(begin()); }
    const ChildRef& operator[](size_t index) const { return begin()[index]; }
    const ChildRef& front() const { return begin()[0]; }
    const ChildRef& back() const { return begin()[size_ - 1]; }

private:
    static constexpr size_t inlineCount = 4;

    size_t size_ = 0;
    ChildRef inline_[inlineCount] = {};
    std::vector<ChildRef> all_;
};

ChildList childrenOf(const Node* node);
std::vector<Property> propertiesOf(const Node* node);

// The `error { }` section of a message body, or null.
const ErrorSection* errorSectionOf(const MessageDecl* decl);
// The `pre { }` or `post { }` section of a message body, or null.
const ContractSection* contractSectionOf(const MessageDecl* decl, bool post);
// A body holding `pre`/`post` sections and nothing else (a protocol requirement with a contract).
bool isContractOnly(const MessageDecl* decl);
// The guard's `error { }` inside a contract section's block, or null.
const ErrorSection* guardOf(const ContractSection* section);

void linkParents(Node* root);
Node* findInnermostNode(Node* root, uint32_t offset);
bool isTypeNode(const Node* node);

}
