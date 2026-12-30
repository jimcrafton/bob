#include "ast/astClone.h"

namespace bob::ast {

namespace {

class Cloner {
public:
    Cloner(AstArena& arena, uint32_t copyNumber) : arena_(arena), copyNumber_(copyNumber) {}

    Node* clone(const Node* node);

private:
    // The node itself, with its children still the original's.
    template <class T>
    T* copy(const Node* node)
    {
        T* made = arena_.make<T>(node->range);
        const NodeId id = made->id;
        *made = *static_cast<const T*>(node);
        made->id = id;
        made->parent = nullptr;
        all(made->attributes);
        mark(made->range);
        if constexpr (requires { made->nameRange; }) { mark(made->nameRange); }
        if constexpr (requires { made->nameRanges; }) { mark(made->nameRanges); }
        if constexpr (requires { made->labelRange; }) { mark(made->labelRange); }
        if constexpr (requires { made->labelRanges; }) { mark(made->labelRanges); }
        if constexpr (requires { made->selectorRange; }) { mark(made->selectorRange); }
        if constexpr (requires { made->partRanges; }) { mark(made->partRanges); }
        if constexpr (requires { made->paramRange; }) { mark(made->paramRange); }
        if constexpr (requires { made->variableRange; }) { mark(made->variableRange); }
        if constexpr (requires { made->fieldRange; }) { mark(made->fieldRange); }
        return made;
    }

    void mark(SourceRange& range) const { range.copy = copyNumber_; }
    void mark(std::vector<SourceRange>& ranges) const
    {
        for (SourceRange& range : ranges) {
            mark(range);
        }
    }

    template <class T>
    void one(T*& child)
    {
        child = child != nullptr ? static_cast<T*>(clone(child)) : nullptr;
    }

    template <class T>
    void all(std::vector<T*>& children)
    {
        for (T*& child : children) {
            one(child);
        }
    }

    AstArena& arena_;
    uint32_t copyNumber_;
};

Node* Cloner::clone(const Node* node)
{
    switch (node->kind) {
    case NodeKind::unit: {
        auto n = copy<Unit>(node);
        all(n->imports);
        all(n->uses);
        all(n->items);
        return n;
    }
    case NodeKind::failStmt: {
        auto n = copy<FailStmt>(node);
        one(n->value);
        n->lowered = nullptr;
        return n;
    }
    case NodeKind::forStmt: {
        auto n = copy<ForStmt>(node);
        one(n->variableType);
        all(n->pattern);
        one(n->iterable);
        one(n->body);
        n->lowered = nullptr;
        return n;
    }
    case NodeKind::caseExpr: {
        auto n = copy<CaseExpr>(node);
        one(n->cases);
        return n;
    }
    case NodeKind::import:
        return copy<Import>(node);
    case NodeKind::use:
        return copy<Use>(node);
    case NodeKind::namespaceDecl: {
        auto n = copy<NamespaceDecl>(node);
        all(n->items);
        return n;
    }
    case NodeKind::unitSection: {
        auto n = copy<UnitSection>(node);
        all(n->items);
        return n;
    }
    case NodeKind::classDecl: {
        auto n = copy<ClassDecl>(node);
        one(n->superclass);
        all(n->protocols);
        all(n->members);
        return n;
    }
    case NodeKind::recordDecl: {
        auto n = copy<RecordDecl>(node);
        one(n->base);
        all(n->fields);
        return n;
    }
    case NodeKind::extendsDecl: {
        auto n = copy<ExtendsDecl>(node);
        one(n->target);
        all(n->protocols);
        all(n->members);
        return n;
    }
    case NodeKind::genericDecl: {
        auto n = copy<GenericDecl>(node);
        all(n->params);
        all(n->items);
        return n;
    }
    case NodeKind::genericParam: {
        auto n = copy<GenericParam>(node);
        one(n->valueType);
        return n;
    }
    case NodeKind::requiresDecl: {
        auto n = copy<RequiresDecl>(node);
        one(n->base);
        all(n->messages);
        return n;
    }
    case NodeKind::enumDecl: {
        auto n = copy<EnumDecl>(node);
        one(n->storageType);
        all(n->members);
        return n;
    }
    case NodeKind::enumMember: {
        auto n = copy<EnumMember>(node);
        one(n->value);
        one(n->payloadType);
        return n;
    }
    case NodeKind::typeAliasDecl: {
        auto n = copy<TypeAliasDecl>(node);
        one(n->storageType);
        one(n->type);
        one(n->base);
        return n;
    }
    case NodeKind::fieldGroup: {
        auto n = copy<FieldGroup>(node);
        all(n->fields);
        return n;
    }
    case NodeKind::fieldDecl: {
        auto n = copy<FieldDecl>(node);
        one(n->type);
        one(n->initializer);
        return n;
    }
    case NodeKind::messageDecl: {
        auto n = copy<MessageDecl>(node);
        one(n->returnType);
        one(n->body);
        all(n->params);
        return n;
    }
    case NodeKind::messageParam: {
        auto n = copy<MessageParam>(node);
        one(n->type);
        return n;
    }
    case NodeKind::attribute: {
        auto n = copy<Attribute>(node);
        one(n->value);
        return n;
    }
    case NodeKind::variableDecl: {
        auto n = copy<VariableDecl>(node);
        one(n->type);
        one(n->initializer);
        return n;
    }
    case NodeKind::assignment: {
        auto n = copy<Assignment>(node);
        one(n->target);
        one(n->value);
        return n;
    }
    case NodeKind::returnStmt: {
        auto n = copy<ReturnStmt>(node);
        all(n->values);
        return n;
    }
    case NodeKind::deferStmt: {
        auto n = copy<DeferStmt>(node);
        one(n->block);
        return n;
    }
    case NodeKind::errorSection: {
        auto n = copy<ErrorSection>(node);
        one(n->block);
        return n;
    }
    case NodeKind::contractSection: {
        auto n = copy<ContractSection>(node);
        one(n->block);
        return n;
    }
    case NodeKind::expressionStmt: {
        auto n = copy<ExpressionStmt>(node);
        one(n->expression);
        return n;
    }
    case NodeKind::statementGroup: {
        auto n = copy<StatementGroup>(node);
        all(n->statements);
        return n;
    }
    case NodeKind::ifStmt: {
        auto n = copy<IfStmt>(node);
        one(n->condition);
        one(n->thenBody);
        one(n->elseBody);
        return n;
    }
    case NodeKind::whileStmt: {
        auto n = copy<WhileStmt>(node);
        one(n->condition);
        one(n->body);
        return n;
    }
    case NodeKind::loopStmt: {
        auto n = copy<LoopStmt>(node);
        one(n->body);
        return n;
    }
    case NodeKind::breakStmt:
        return copy<BreakStmt>(node);
    case NodeKind::continueStmt:
        return copy<ContinueStmt>(node);
    case NodeKind::caseStmt: {
        auto n = copy<CaseStmt>(node);
        one(n->subject);
        one(n->elseBody);
        all(n->entries);
        return n;
    }
    case NodeKind::integerLiteral:
        return copy<IntegerLiteral>(node);
    case NodeKind::realLiteral:
        return copy<RealLiteral>(node);
    case NodeKind::stringLiteral:
        return copy<StringLiteral>(node);
    case NodeKind::interpolatedString: {
        auto n = copy<InterpolatedString>(node);
        all(n->parts);
        return n;
    }
    case NodeKind::charLiteral:
        return copy<CharLiteral>(node);
    case NodeKind::boolLiteral:
        return copy<BoolLiteral>(node);
    case NodeKind::nilLiteral:
        return copy<NilLiteral>(node);
    case NodeKind::selfExpr:
        return copy<SelfExpr>(node);
    case NodeKind::superExpr:
        return copy<SuperExpr>(node);
    case NodeKind::identifier:
        return copy<Identifier>(node);
    case NodeKind::fieldAccess: {
        auto n = copy<FieldAccess>(node);
        one(n->receiver);
        return n;
    }
    case NodeKind::arrayLiteral: {
        auto n = copy<ArrayLiteral>(node);
        all(n->elements);
        return n;
    }
    case NodeKind::tupleLiteral: {
        auto n = copy<TupleLiteral>(node);
        all(n->elements);
        return n;
    }
    case NodeKind::destructuring: {
        auto n = copy<Destructuring>(node);
        one(n->value);
        all(n->elements);
        return n;
    }
    case NodeKind::patternElement:
        return copy<PatternElement>(node);
    case NodeKind::blockLiteral: {
        auto n = copy<BlockLiteral>(node);
        all(n->params);
        all(n->statements);
        return n;
    }
    case NodeKind::blockParam: {
        auto n = copy<BlockParam>(node);
        one(n->type);
        return n;
    }
    case NodeKind::unarySend: {
        auto n = copy<UnarySend>(node);
        one(n->receiver);
        return n;
    }
    case NodeKind::binarySend: {
        auto n = copy<BinarySend>(node);
        one(n->receiver);
        one(n->argument);
        return n;
    }
    case NodeKind::keywordSend: {
        auto n = copy<KeywordSend>(node);
        one(n->receiver);
        all(n->arguments);
        one(n->type);
        return n;
    }
    case NodeKind::caseEntry: {
        auto n = copy<CaseEntry>(node);
        one(n->body);
        all(n->labels);
        return n;
    }
    case NodeKind::attributedExpr: {
        auto n = copy<AttributedExpr>(node);
        one(n->expression);
        return n;
    }
    case NodeKind::ifExpr: {
        auto n = copy<IfExpr>(node);
        one(n->condition);
        one(n->thenValue);
        one(n->elseValue);
        return n;
    }
    case NodeKind::typeName:
        return copy<TypeName>(node);
    case NodeKind::optionalType: {
        auto n = copy<OptionalType>(node);
        one(n->inner);
        return n;
    }
    case NodeKind::tupleType: {
        auto n = copy<TupleType>(node);
        all(n->elements);
        return n;
    }
    case NodeKind::tupleTypeElement: {
        auto n = copy<TupleTypeElement>(node);
        one(n->type);
        return n;
    }
    case NodeKind::typeMessage: {
        auto n = copy<TypeMessage>(node);
        one(n->receiver);
        all(n->arguments);
        return n;
    }
    case NodeKind::blockType: {
        auto n = copy<BlockType>(node);
        one(n->result);
        all(n->params);
        return n;
    }
    case NodeKind::error:
        return copy<ErrorNode>(node);
    }
    return nullptr;
}

}

Node* cloneTree(AstArena& arena, const Node* node, uint32_t copy)
{
    if (node == nullptr) {
        return nullptr;
    }
    Node* made = Cloner(arena, copy).clone(node);
    linkParents(made);
    made->parent = node->parent;
    return made;
}

}
