#include "ast/ast.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace bob::ast {

const char* visibilityName(Visibility visibility)
{
    switch (visibility) {
    case Visibility::publicScope:
        return "public";
    case Visibility::readableScope:
        return "readable";
    case Visibility::privateScope:
        break;
    }
    return "private";
}

namespace {

void addAll(ChildList& out, const char* role, const std::vector<Node*>& nodes)
{
    for (Node* node : nodes) {
        out.push_back({role, node});
    }
}

void addOne(ChildList& out, const char* role, Node* node)
{
    if (node != nullptr) {
        out.push_back({role, node});
    }
}

std::string formatReal(double value)
{
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
}

const char* unitKindName(UnitKind kind)
{
    switch (kind) {
    case UnitKind::fragment:
        return "fragment";
    case UnitKind::program:
        return "program";
    case UnitKind::library:
        return "lib";
    case UnitKind::module:
        return "module";
    }
    return "fragment";
}

const char* messageKindName(MessageKind kind)
{
    switch (kind) {
    case MessageKind::unary:
        return "unary";
    case MessageKind::binary:
        return "binary";
    case MessageKind::keyword:
        return "keyword";
    case MessageKind::setter:
        return "setter";
    }
    return "unary";
}

}

AstArena::~AstArena()
{
    for (Node* node : nodes_) {
        if (node != nullptr) {
            node->~Node();
        }
    }
}

AstArena::AstArena(AstArena&& other)
    : firstId_(other.firstId_), nodes_(std::exchange(other.nodes_, {})), chunks_(std::exchange(other.chunks_, {})),
      used_(std::exchange(other.used_, 0)), chunkSize_(std::exchange(other.chunkSize_, 0))
{
}

AstArena& AstArena::operator=(AstArena&& other)
{
    AstArena taken(std::move(other));
    std::swap(firstId_, taken.firstId_);
    nodes_.swap(taken.nodes_);
    chunks_.swap(taken.chunks_);
    std::swap(used_, taken.used_);
    std::swap(chunkSize_, taken.chunkSize_);
    return *this;
}

// Chunks grow with the arena, so the many small units (an interface, an editor's snippet) stay small.
void* AstArena::place(size_t size)
{
    constexpr size_t alignment = alignof(std::max_align_t);
    constexpr size_t smallest = 4096;
    constexpr size_t largest = 1024 * 1024;
    size = (size + alignment - 1) / alignment * alignment;
    if (used_ + size > chunkSize_) {
        chunkSize_ = std::min(largest, std::max(smallest, chunkSize_ * 2));
        chunks_.push_back(std::make_unique_for_overwrite<std::byte[]>(chunkSize_));
        used_ = 0;
    }
    void* at = chunks_.back().get() + used_;
    used_ += size;
    return at;
}

Node* AstArena::byId(NodeId id) const
{
    if (id < firstId_ || id - firstId_ >= nodes_.size()) {
        return nullptr;
    }
    return nodes_[id - firstId_];
}

const char* nodeKindName(NodeKind kind)
{
    switch (kind) {
    case NodeKind::unit:
        return "Unit";
    case NodeKind::import:
        return "Import";
    case NodeKind::use:
        return "Use";
    case NodeKind::namespaceDecl:
        return "Namespace";
    case NodeKind::unitSection:
        return "Section";
    case NodeKind::classDecl:
        return "Class";
    case NodeKind::recordDecl:
        return "Record";
    case NodeKind::extendsDecl:
        return "Extends";
    case NodeKind::genericDecl:
        return "Generic";
    case NodeKind::genericParam:
        return "GenericParam";
    case NodeKind::requiresDecl:
        return "Requires";
    case NodeKind::enumDecl:
        return "Enum";
    case NodeKind::enumMember:
        return "EnumMember";
    case NodeKind::typeAliasDecl:
        return "TypeAlias";
    case NodeKind::fieldGroup:
        return "FieldGroup";
    case NodeKind::fieldDecl:
        return "Field";
    case NodeKind::messageDecl:
        return "Message";
    case NodeKind::messageParam:
        return "Param";
    case NodeKind::attribute:
        return "Attribute";
    case NodeKind::variableDecl:
        return "VarDecl";
    case NodeKind::assignment:
        return "Assign";
    case NodeKind::returnStmt:
        return "Return";
    case NodeKind::failStmt:
        return "Fail";
    case NodeKind::deferStmt:
        return "Defer";
    case NodeKind::errorSection:
        return "ErrorSection";
    case NodeKind::contractSection:
        return "ContractSection";
    case NodeKind::expressionStmt:
        return "ExprStmt";
    case NodeKind::statementGroup:
        return "Group";
    case NodeKind::ifStmt:
        return "If";
    case NodeKind::whileStmt:
        return "While";
    case NodeKind::forStmt:
        return "For";
    case NodeKind::loopStmt:
        return "Loop";
    case NodeKind::breakStmt:
        return "Break";
    case NodeKind::continueStmt:
        return "Continue";
    case NodeKind::caseStmt:
        return "Case";
    case NodeKind::integerLiteral:
        return "Int";
    case NodeKind::realLiteral:
        return "Real";
    case NodeKind::stringLiteral:
        return "String";
    case NodeKind::interpolatedString:
        return "InterpolatedString";
    case NodeKind::charLiteral:
        return "Char";
    case NodeKind::boolLiteral:
        return "Bool";
    case NodeKind::nilLiteral:
        return "Nil";
    case NodeKind::selfExpr:
        return "Self";
    case NodeKind::superExpr:
        return "Super";
    case NodeKind::identifier:
        return "Ident";
    case NodeKind::fieldAccess:
        return "FieldAccess";
    case NodeKind::arrayLiteral:
        return "Array";
    case NodeKind::tupleLiteral:
        return "TupleLiteral";
    case NodeKind::destructuring:
        return "Destructuring";
    case NodeKind::patternElement:
        return "PatternElement";
    case NodeKind::blockLiteral:
        return "Block";
    case NodeKind::blockParam:
        return "BlockParam";
    case NodeKind::unarySend:
        return "Unary";
    case NodeKind::binarySend:
        return "Binary";
    case NodeKind::keywordSend:
        return "Keyword";
    case NodeKind::caseEntry:
        return "CaseEntry";
    case NodeKind::attributedExpr:
        return "AttributedExpr";
    case NodeKind::ifExpr:
        return "IfExpr";
    case NodeKind::caseExpr:
        return "CaseExpr";
    case NodeKind::typeName:
        return "Type";
    case NodeKind::optionalType:
        return "Optional";
    case NodeKind::tupleType:
        return "Tuple";
    case NodeKind::tupleTypeElement:
        return "TupleElement";
    case NodeKind::typeMessage:
        return "TypeMessage";
    case NodeKind::blockType:
        return "BlockType";
    case NodeKind::error:
        return "Error";
    }
    return "Unknown";
}

ChildList childrenOf(const Node* node)
{
    ChildList out;
    if (node == nullptr) {
        return out;
    }
    for (Attribute* attribute : node->attributes) {
        out.push_back({"attribute", attribute});
    }
    switch (node->kind) {
    case NodeKind::unit: {
        auto n = static_cast<const Unit*>(node);
        for (Import* import : n->imports) {
            out.push_back({"import", import});
        }
        for (Use* use : n->uses) {
            out.push_back({"use", use});
        }
        addAll(out, "item", n->items);
        break;
    }
    case NodeKind::namespaceDecl:
        addAll(out, "item", static_cast<const NamespaceDecl*>(node)->items);
        break;
    case NodeKind::unitSection:
        addAll(out, "item", static_cast<const UnitSection*>(node)->items);
        break;
    case NodeKind::classDecl: {
        auto n = static_cast<const ClassDecl*>(node);
        addOne(out, "inherits", n->superclass);
        addAll(out, "implements", n->protocols);
        addAll(out, "member", n->members);
        break;
    }
    case NodeKind::recordDecl: {
        auto n = static_cast<const RecordDecl*>(node);
        addOne(out, "inherits", n->base);
        addAll(out, "field", n->fields);
        break;
    }
    case NodeKind::extendsDecl: {
        auto n = static_cast<const ExtendsDecl*>(node);
        addOne(out, "target", n->target);
        addAll(out, "implements", n->protocols);
        addAll(out, "member", n->members);
        break;
    }
    case NodeKind::genericDecl: {
        auto n = static_cast<const GenericDecl*>(node);
        addAll(out, "param", n->params);
        addAll(out, "item", n->items);
        break;
    }
    case NodeKind::genericParam:
        addOne(out, "type", static_cast<const GenericParam*>(node)->valueType);
        break;
    case NodeKind::requiresDecl:
        addOne(out, "base", static_cast<const RequiresDecl*>(node)->base);
        addAll(out, "message", static_cast<const RequiresDecl*>(node)->messages);
        break;
    case NodeKind::enumDecl: {
        auto n = static_cast<const EnumDecl*>(node);
        addOne(out, "storage", n->storageType);
        addAll(out, "member", n->members);
        break;
    }
    case NodeKind::enumMember: {
        auto n = static_cast<const EnumMember*>(node);
        addOne(out, "value", n->value);
        addOne(out, "payload", n->payloadType);
        break;
    }
    case NodeKind::typeAliasDecl: {
        auto n = static_cast<const TypeAliasDecl*>(node);
        addOne(out, "storage", n->storageType);
        addOne(out, "type", n->type);
        addOne(out, "inherits", n->base);
        break;
    }
    case NodeKind::fieldGroup:
        for (Node* member : static_cast<const FieldGroup*>(node)->fields) {
            addOne(out, member->kind == NodeKind::messageDecl ? "message" : "field", member);
        }
        break;
    case NodeKind::fieldDecl: {
        auto n = static_cast<const FieldDecl*>(node);
        addOne(out, "type", n->type);
        addOne(out, "init", n->initializer);
        break;
    }
    case NodeKind::messageDecl: {
        auto n = static_cast<const MessageDecl*>(node);
        addAll(out, "param", n->params);
        addOne(out, "returns", n->returnType);
        addOne(out, "body", n->body);
        break;
    }
    case NodeKind::messageParam:
        addOne(out, "type", static_cast<const MessageParam*>(node)->type);
        break;
    case NodeKind::attribute:
        addOne(out, "value", static_cast<const Attribute*>(node)->value);
        break;
    case NodeKind::variableDecl: {
        auto n = static_cast<const VariableDecl*>(node);
        addOne(out, "type", n->type);
        addOne(out, "init", n->initializer);
        break;
    }
    case NodeKind::assignment: {
        auto n = static_cast<const Assignment*>(node);
        addOne(out, "target", n->target);
        addOne(out, "value", n->value);
        break;
    }
    case NodeKind::returnStmt:
        addAll(out, "value", static_cast<const ReturnStmt*>(node)->values);
        break;
    case NodeKind::failStmt:
        addOne(out, "value", static_cast<const FailStmt*>(node)->value);
        break;
    case NodeKind::deferStmt:
        addOne(out, "block", static_cast<const DeferStmt*>(node)->block);
        break;
    case NodeKind::errorSection:
        addOne(out, "block", static_cast<const ErrorSection*>(node)->block);
        break;
    case NodeKind::contractSection:
        addOne(out, "block", static_cast<const ContractSection*>(node)->block);
        break;
    case NodeKind::expressionStmt:
        addOne(out, "expression", static_cast<const ExpressionStmt*>(node)->expression);
        break;
    case NodeKind::statementGroup:
        addAll(out, "statement", static_cast<const StatementGroup*>(node)->statements);
        break;
    case NodeKind::ifStmt: {
        auto n = static_cast<const IfStmt*>(node);
        addOne(out, "condition", n->condition);
        addOne(out, "then", n->thenBody);
        addOne(out, "else", n->elseBody);
        break;
    }
    case NodeKind::whileStmt: {
        auto n = static_cast<const WhileStmt*>(node);
        addOne(out, "condition", n->condition);
        addOne(out, "body", n->body);
        break;
    }
    case NodeKind::forStmt: {
        auto n = static_cast<const ForStmt*>(node);
        addAll(out, "pattern", n->pattern);
        if (n->lowered != nullptr) {
            // The body's statements live in the lowered send's block.
            addOne(out, "type", n->variableType);
            addOne(out, "iterable", n->iterable);
            addOne(out, "lowered", n->lowered);
            break;
        }
        addOne(out, "type", n->variableType);
        addOne(out, "iterable", n->iterable);
        addOne(out, "body", n->body);
        break;
    }
    case NodeKind::loopStmt:
        addOne(out, "body", static_cast<const LoopStmt*>(node)->body);
        break;
    case NodeKind::caseStmt: {
        auto n = static_cast<const CaseStmt*>(node);
        addOne(out, "subject", n->subject);
        addAll(out, "entry", n->entries);
        addOne(out, "else", n->elseBody);
        break;
    }
    case NodeKind::fieldAccess:
        addOne(out, "receiver", static_cast<const FieldAccess*>(node)->receiver);
        break;
    case NodeKind::arrayLiteral:
        addAll(out, "element", static_cast<const ArrayLiteral*>(node)->elements);
        break;
    case NodeKind::tupleLiteral:
        addAll(out, "element", static_cast<const TupleLiteral*>(node)->elements);
        break;
    case NodeKind::destructuring: {
        auto n = static_cast<const Destructuring*>(node);
        addAll(out, "pattern", n->elements);
        addOne(out, "value", n->value);
        break;
    }
    case NodeKind::blockParam:
        addOne(out, "type", static_cast<const BlockParam*>(node)->type);
        break;
    case NodeKind::blockLiteral: {
        auto n = static_cast<const BlockLiteral*>(node);
        addAll(out, "param", n->params);
        addAll(out, "statement", n->statements);
        break;
    }
    case NodeKind::unarySend:
        addOne(out, "receiver", static_cast<const UnarySend*>(node)->receiver);
        break;
    case NodeKind::binarySend: {
        auto n = static_cast<const BinarySend*>(node);
        addOne(out, "receiver", n->receiver);
        addOne(out, "argument", n->argument);
        break;
    }
    case NodeKind::keywordSend: {
        auto n = static_cast<const KeywordSend*>(node);
        if (n->isType) {
            addOne(out, "type", n->type);
            break;
        }
        addOne(out, "receiver", n->receiver);
        addAll(out, "argument", n->arguments);
        break;
    }
    case NodeKind::caseEntry: {
        auto n = static_cast<const CaseEntry*>(node);
        addAll(out, "label", n->labels);
        addOne(out, "body", n->body);
        break;
    }
    case NodeKind::attributedExpr:
        addOne(out, "expression", static_cast<const AttributedExpr*>(node)->expression);
        break;
    case NodeKind::ifExpr: {
        auto n = static_cast<const IfExpr*>(node);
        addOne(out, "condition", n->condition);
        addOne(out, "then", n->thenValue);
        addOne(out, "else", n->elseValue);
        break;
    }
    case NodeKind::caseExpr:
        addOne(out, "cases", static_cast<const CaseExpr*>(node)->cases);
        break;
    case NodeKind::optionalType:
        addOne(out, "inner", static_cast<const OptionalType*>(node)->inner);
        break;
    case NodeKind::tupleType:
        addAll(out, "element", static_cast<const TupleType*>(node)->elements);
        break;
    case NodeKind::tupleTypeElement:
        addOne(out, "type", static_cast<const TupleTypeElement*>(node)->type);
        break;
    case NodeKind::typeMessage: {
        auto n = static_cast<const TypeMessage*>(node);
        addOne(out, "receiver", n->receiver);
        addAll(out, "argument", n->arguments);
        break;
    }
    case NodeKind::blockType: {
        auto n = static_cast<const BlockType*>(node);
        addAll(out, "param", n->params);
        addOne(out, "result", n->result);
        break;
    }
    case NodeKind::interpolatedString:
        addAll(out, "part", static_cast<const InterpolatedString*>(node)->parts);
        break;
    case NodeKind::import:
    case NodeKind::use:
    case NodeKind::integerLiteral:
    case NodeKind::realLiteral:
    case NodeKind::stringLiteral:
    case NodeKind::charLiteral:
    case NodeKind::boolLiteral:
    case NodeKind::nilLiteral:
    case NodeKind::selfExpr:
    case NodeKind::superExpr:
    case NodeKind::identifier:
    case NodeKind::typeName:
    case NodeKind::breakStmt:
    case NodeKind::continueStmt:
    case NodeKind::error:
        break;
    }
    return out;
}

std::vector<Property> propertiesOf(const Node* node)
{
    std::vector<Property> out;
    if (node == nullptr) {
        return out;
    }
    switch (node->kind) {
    case NodeKind::unit: {
        auto n = static_cast<const Unit*>(node);
        out.push_back({"kind", unitKindName(n->unitKind)});
        if (!n->name.empty()) {
            out.push_back({"name", n->name});
        }
        if (!n->version.empty()) {
            out.push_back({"version", n->version});
        }
        break;
    }
    case NodeKind::import: {
        auto n = static_cast<const Import*>(node);
        out.push_back({"name", n->name});
        if (!n->version.empty()) {
            out.push_back({"version", n->version});
        }
        break;
    }
    case NodeKind::use: {
        auto n = static_cast<const Use*>(node);
        out.push_back({"path", n->path});
        if (!n->alias.empty()) {
            out.push_back({"alias", n->alias});
        }
        if (n->selective) {
            std::string names;
            for (const std::string& name : n->names) {
                names += (names.empty() ? "" : " ") + name;
            }
            out.push_back({"names", names});
        }
        break;
    }
    case NodeKind::namespaceDecl:
        out.push_back({"name", static_cast<const NamespaceDecl*>(node)->name});
        break;
    case NodeKind::unitSection:
        out.push_back({"kind", static_cast<const UnitSection*>(node)->isInterface ? "interface" : "implementation"});
        break;
    case NodeKind::classDecl:
        out.push_back({"name", static_cast<const ClassDecl*>(node)->name});
        break;
    case NodeKind::recordDecl:
        out.push_back({"name", static_cast<const RecordDecl*>(node)->name});
        break;
    case NodeKind::genericParam: {
        auto n = static_cast<const GenericParam*>(node);
        out.push_back({"name", n->name});
        out.push_back({"kind", n->valueType == nullptr ? "type" : "value"});
        break;
    }
    case NodeKind::requiresDecl:
        out.push_back({"name", static_cast<const RequiresDecl*>(node)->param});
        break;
    case NodeKind::enumDecl:
        out.push_back({"name", static_cast<const EnumDecl*>(node)->name});
        break;
    case NodeKind::enumMember:
        out.push_back({"name", static_cast<const EnumMember*>(node)->name});
        break;
    case NodeKind::typeAliasDecl:
        out.push_back({"name", static_cast<const TypeAliasDecl*>(node)->name});
        break;
    case NodeKind::fieldGroup:
        out.push_back({"visibility", visibilityName(static_cast<const FieldGroup*>(node)->visibility)});
        break;
    case NodeKind::fieldDecl:
        out.push_back({"name", static_cast<const FieldDecl*>(node)->name});
        break;
    case NodeKind::messageDecl: {
        auto n = static_cast<const MessageDecl*>(node);
        out.push_back({"selector", n->selector});
        out.push_back({"kind", messageKindName(n->messageKind)});
        if (n->body == nullptr) {
            out.push_back({"required", "true"});
        }
        if (n->unsafe) {
            out.push_back({"unsafe", "true"});
        }
        break;
    }
    case NodeKind::messageParam: {
        auto n = static_cast<const MessageParam*>(node);
        if (!n->label.empty() && n->label != n->name) {
            out.push_back({"label", n->label});
        }
        out.push_back({"name", n->name});
        break;
    }
    case NodeKind::attribute:
        out.push_back({"name", static_cast<const Attribute*>(node)->name});
        break;
    case NodeKind::variableDecl:
        out.push_back({"name", static_cast<const VariableDecl*>(node)->name});
        break;
    case NodeKind::integerLiteral: {
        auto n = static_cast<const IntegerLiteral*>(node);
        out.push_back({"value", (n->negative ? "-" : "") + std::to_string(n->value)});
        if (!n->suffix.empty()) {
            out.push_back({"suffix", n->suffix});
        }
        break;
    }
    case NodeKind::realLiteral: {
        auto n = static_cast<const RealLiteral*>(node);
        out.push_back({"value", formatReal(n->value)});
        if (!n->suffix.empty()) {
            out.push_back({"suffix", n->suffix});
        }
        break;
    }
    case NodeKind::stringLiteral:
        out.push_back({"value", static_cast<const StringLiteral*>(node)->value});
        break;
    case NodeKind::charLiteral: {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "U+%04X", static_cast<const CharLiteral*>(node)->codepoint);
        out.push_back({"codepoint", buffer});
        break;
    }
    case NodeKind::boolLiteral:
        out.push_back({"value", static_cast<const BoolLiteral*>(node)->value ? "true" : "false"});
        break;
    case NodeKind::identifier:
        out.push_back({"name", static_cast<const Identifier*>(node)->name});
        break;
    case NodeKind::fieldAccess:
        out.push_back({"field", static_cast<const FieldAccess*>(node)->field});
        break;
    case NodeKind::blockParam:
        out.push_back({"name", static_cast<const BlockParam*>(node)->name});
        break;
    case NodeKind::unarySend:
        out.push_back({"selector", static_cast<const UnarySend*>(node)->selector});
        break;
    case NodeKind::binarySend:
        out.push_back({"selector", static_cast<const BinarySend*>(node)->selector});
        break;
    case NodeKind::keywordSend:
        out.push_back({"selector", static_cast<const KeywordSend*>(node)->selector});
        if (static_cast<const KeywordSend*>(node)->failureHandler) {
            out.push_back({"failureHandler", "true"});
        }
        break;
    case NodeKind::typeName:
        out.push_back({"name", static_cast<const TypeName*>(node)->name});
        break;
    case NodeKind::tupleTypeElement: {
        auto n = static_cast<const TupleTypeElement*>(node);
        if (!n->name.empty()) {
            out.push_back({"name", n->name});
        }
        break;
    }
    case NodeKind::typeMessage:
        out.push_back({"selector", static_cast<const TypeMessage*>(node)->selector});
        break;
    case NodeKind::blockType: {
        auto n = static_cast<const BlockType*>(node);
        if (n->cFunction) {
            out.push_back({"cFunction", "true"});
        }
        if (!n->labels.empty()) {
            std::string labels;
            for (size_t i = 0; i < n->labels.size(); ++i) {
                labels += (i == 0 ? "" : ",") + n->labels[i];
            }
            out.push_back({"labels", labels});
        }
        break;
    }
    case NodeKind::forStmt:
        if (!static_cast<const ForStmt*>(node)->variable.empty()) {
            out.push_back({"variable", static_cast<const ForStmt*>(node)->variable});
        }
        break;
    case NodeKind::tupleLiteral: {
        std::string labels;
        for (const std::string& label : static_cast<const TupleLiteral*>(node)->labels) {
            labels += (labels.empty() ? "" : ",") + label;
        }
        out.push_back({"labels", labels});
        break;
    }
    case NodeKind::patternElement: {
        auto n = static_cast<const PatternElement*>(node);
        if (!n->label.empty()) {
            out.push_back({"label", n->label});
        }
        out.push_back({"name", n->name});
        break;
    }
    case NodeKind::contractSection:
        out.push_back({"part", static_cast<const ContractSection*>(node)->isPost ? "post" : "pre"});
        break;
    case NodeKind::deferStmt:
        out.push_back({"when", static_cast<const DeferStmt*>(node)->onFailure ? "ifFailed" : "always"});
        break;
    case NodeKind::statementGroup:
        if (static_cast<const StatementGroup*>(node)->unsafe) {
            out.push_back({"unsafe", "true"});
        }
        break;
    case NodeKind::attributedExpr:
        if (static_cast<const AttributedExpr*>(node)->unsafe) {
            out.push_back({"unsafe", "true"});
        }
        if (static_cast<const AttributedExpr*>(node)->async) {
            out.push_back({"async", "true"});
        }
        break;
    case NodeKind::ifStmt:
    case NodeKind::ifExpr:
    case NodeKind::caseExpr:
    case NodeKind::whileStmt:
    case NodeKind::loopStmt:
    case NodeKind::breakStmt:
    case NodeKind::continueStmt:
    case NodeKind::caseStmt:
    case NodeKind::extendsDecl:
    case NodeKind::genericDecl:
    case NodeKind::assignment:
    case NodeKind::returnStmt:
    case NodeKind::failStmt:
    case NodeKind::errorSection:
    case NodeKind::expressionStmt:
    case NodeKind::nilLiteral:
    case NodeKind::selfExpr:
    case NodeKind::superExpr:
    case NodeKind::arrayLiteral:
    case NodeKind::destructuring:
    case NodeKind::interpolatedString:
    case NodeKind::blockLiteral:
    case NodeKind::caseEntry:
    case NodeKind::optionalType:
    case NodeKind::tupleType:
    case NodeKind::error:
        break;
    }
    return out;
}

const ErrorSection* errorSectionOf(const MessageDecl* decl)
{
    auto body = decl != nullptr ? nodeCast<StatementGroup>(decl->body) : nullptr;
    if (body == nullptr) {
        return nullptr;
    }
    for (const Node* statement : body->statements) {
        if (auto section = nodeCast<ErrorSection>(statement)) {
            return section;
        }
    }
    return nullptr;
}

const ContractSection* contractSectionOf(const MessageDecl* decl, bool post)
{
    auto body = decl != nullptr ? nodeCast<StatementGroup>(decl->body) : nullptr;
    if (body == nullptr) {
        return nullptr;
    }
    for (const Node* statement : body->statements) {
        if (auto section = nodeCast<ContractSection>(statement); section != nullptr && section->isPost == post) {
            return section;
        }
    }
    return nullptr;
}

bool isContractOnly(const MessageDecl* decl)
{
    auto body = decl != nullptr ? nodeCast<StatementGroup>(decl->body) : nullptr;
    if (body == nullptr || body->statements.empty()) {
        return false;
    }
    for (const Node* statement : body->statements) {
        if (statement->kind != NodeKind::contractSection) {
            return false;
        }
    }
    return true;
}

const ErrorSection* guardOf(const ContractSection* section)
{
    auto block = section != nullptr ? nodeCast<BlockLiteral>(section->block) : nullptr;
    if (block == nullptr) {
        return nullptr;
    }
    for (const Node* statement : block->statements) {
        if (auto guard = nodeCast<ErrorSection>(statement)) {
            return guard;
        }
    }
    return nullptr;
}

void linkParents(Node* root)
{
    if (root == nullptr) {
        return;
    }
    std::vector<Node*> pending{root};
    while (!pending.empty()) {
        Node* node = pending.back();
        pending.pop_back();
        const auto link = [&] {
            for (const ChildRef& child : childrenOf(node)) {
                child.node->parent = node;
                pending.push_back(child.node);
            }
        };
        link();
        if (auto send = nodeCast<KeywordSend>(node); send != nullptr && send->type != nullptr) {
            send->isType = !send->isType;   // the other reading, which may turn out to be the right one
            link();
            send->isType = !send->isType;
        }
    }
}

Node* findInnermostNode(Node* root, uint32_t offset)
{
    if (root == nullptr || offset < root->range.begin || offset >= root->range.end) {
        return nullptr;
    }
    Node* best = root;
    bool descended = true;
    while (descended) {
        descended = false;
        for (const ChildRef& child : childrenOf(best)) {
            if (offset >= child.node->range.begin && offset < child.node->range.end) {
                best = child.node;
                descended = true;
                break;
            }
        }
    }
    return best;
}

bool isTypeNode(const Node* node)
{
    if (node == nullptr) {
        return false;
    }
    switch (node->kind) {
    case NodeKind::typeName:
    case NodeKind::optionalType:
    case NodeKind::tupleType:
    case NodeKind::typeMessage:
    case NodeKind::blockType:
        return true;
    default:
        return false;
    }
}

}
