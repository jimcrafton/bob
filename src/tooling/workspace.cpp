#include "workspaceImpl.h"

#include "ast/ast.h"
#include "builtinMessages.h"
#include "core.h"
#include "lexer/lexer.h"
#include "problems.h"
#include "repair.h"
#include "source/pathText.h"
#include "sourceText.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <new>
#include <sstream>
#include <cctype>
#include <stdexcept>
#include <type_traits>

namespace bob::tooling {

using namespace bob::ast;

Range rangeIn(const SourceFile& file, SourceRange range)
{
    LineColumn start = file.lineColumn(range.begin);
    LineColumn end = file.lineColumn(range.end);
    return Range{{start.line, start.column}, {end.line, end.column}, range.begin, range.end};
}

std::optional<uint32_t> offsetOf(const SourceFile& file, Position position)
{
    std::string_view line = file.lineText(position.line);
    if (line.data() == nullptr || position.column == 0) {
        return std::nullopt;
    }
    uint32_t offset = static_cast<uint32_t>(line.data() - file.text().data());
    uint32_t column = 1;
    size_t i = 0;
    while (column < position.column && i < line.size()) {
        ++i;
        while (i < line.size() && (static_cast<unsigned char>(line[i]) & 0xC0) == 0x80) {
            ++i;
        }
        ++column;
    }
    return offset + static_cast<uint32_t>(i);
}

std::string textOf(std::string_view text, const Node* node)
{
    if (node == nullptr || node->range.end > text.size() || node->range.begin > node->range.end) {
        return {};
    }
    return std::string(text.substr(node->range.begin, node->range.end - node->range.begin));
}

bool hasAttribute(const Node* node, std::string_view name)
{
    for (const Attribute* attribute : node->attributes) {
        if (attribute->name == name) {
            return true;
        }
    }
    return false;
}

namespace {

bool contains(SourceRange range, uint32_t offset)
{
    return offset >= range.begin && offset < range.end;
}

// The part of a declaration that names it.
SourceRange nameRangeOf(const Node* node)
{
    if (auto n = nodeCast<ClassDecl>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<RecordDecl>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<EnumDecl>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<EnumMember>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<GenericParam>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<GenericDecl>(node); n != nullptr && !n->params.empty()) {
        return {n->params.front()->range.begin, n->params.back()->range.end};
    }
    if (auto n = nodeCast<TypeAliasDecl>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<FieldDecl>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<MessageDecl>(node)) {
        return n->selectorRange;
    }
    if (auto n = nodeCast<MessageParam>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<VariableDecl>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<NamespaceDecl>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<PatternElement>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<ForStmt>(node)) {
        return n->variableRange;
    }
    if (auto n = nodeCast<Import>(node)) {
        return n->nameRange;
    }
    if (auto n = nodeCast<Unit>(node)) {
        return n->nameRange;
    }
    return node->range;
}

bool isDeclaration(const Node* node)
{
    switch (node->kind) {
    case NodeKind::classDecl:
    case NodeKind::recordDecl:
    case NodeKind::enumDecl:
    case NodeKind::enumMember:
    case NodeKind::typeAliasDecl:
    case NodeKind::fieldDecl:
    case NodeKind::messageDecl:
    case NodeKind::messageParam:
    case NodeKind::variableDecl:
    case NodeKind::patternElement:
    case NodeKind::blockParam:
    case NodeKind::forStmt:
    case NodeKind::import:
    case NodeKind::genericParam:
        return true;
    default:
        return false;
    }
}

const Unit* rootOf(const Node* node)
{
    while (node != nullptr && node->parent != nullptr) {
        node = node->parent;
    }
    return nodeCast<Unit>(node);
}

std::string lastSegment(const std::string& name)
{
    size_t dot = name.find_last_of('.');
    return dot == std::string::npos ? name : name.substr(dot + 1);
}

// The text of the unit, or the interface, that `node` is from.
std::string_view unitText(const query::Session& session, const Node* node)
{
    const Unit* root = rootOf(node);
    if (root == session.unit()) {
        return session.file().text();
    }
    for (const sema::SemanticModel* model : {&session.model(), static_cast<const sema::SemanticModel*>(session.model().blockModel.get())}) {
        for (size_t i = 0; model != nullptr && i < model->modules.size(); ++i) {
            if (model->modules[i]->parsed != nullptr && model->modules[i]->parsed->unit == root) {
                return model->modules[i]->text;
            }
        }
    }
    return {};
}

// What a name in the source stands for.
struct Target {
    const Node* decl = nullptr;
    // Where the name was found (for hover's range).
    SourceRange at;
    std::string text;
    // The declaration's name, when nameRangeOf(decl) isn't it.
    std::optional<SourceRange> declName;
};

const char* kindOf(const Node* decl)
{
    return decl->kind == NodeKind::recordDecl ? "record" : decl->kind == NodeKind::enumDecl ? "enum" : hasAttribute(decl, "protocol") ? "protocol" : "class";
}

class Resolver {
public:
    Resolver(const query::Session& session) : session_(session), model_(&session.model()) {}

    std::optional<Target> resolve(uint32_t offset)
    {
        if (session_.unit() == nullptr) {
            return std::nullopt;
        }
        for (uint32_t at : {offset, offset > 0 ? offset - 1 : offset}) {
            Node* root = enter(at);
            for (const Node* node = findInnermostNode(root, at); node != nullptr; node = node->parent) {
                if (std::optional<Target> target = resolveNode(node, at)) {
                    return target;
                }
            }
            if (offset == 0) {
                break;
            }
        }
        return std::nullopt;
    }

    // The type of the innermost expression at the offset, for hover where nothing is named.
    std::optional<Target> typeAt(uint32_t offset)
    {
        Node* root = enter(offset);
        for (const Node* node = findInnermostNode(root, offset); node != nullptr; node = node->parent) {
            auto found = model_->expressionTypes.find(node->id);
            if (found != model_->expressionTypes.end() && found->second != nullptr) {
                return Target{nullptr, node->range, "type " + sema::typeName(found->second)};
            }
        }
        return std::nullopt;
    }

private:
    // From here on names mean what they do in the code around `offset`.
    Node* enter(uint32_t offset)
    {
        const AnalyzedCode code = codeAt(session_, offset);
        model_ = code.model;
        return const_cast<Node*>(code.root);
    }

    template <typename Map>
    static auto lookup(const Map& map, NodeId id) -> std::remove_cvref_t<decltype(map.begin()->second)>
    {
        auto found = map.find(id);
        return found == map.end() ? nullptr : found->second;
    }

    std::optional<Target> resolveNode(const Node* node, uint32_t offset) const
    {
        switch (node->kind) {
        case NodeKind::identifier:
            return resolveName(node, static_cast<const Identifier*>(node)->name);
        case NodeKind::typeName:
            if (std::optional<Target> target = genericName(node)) {
                return target;
            }
            return namedType(lastSegment(static_cast<const TypeName*>(node)->name), node->range);
        case NodeKind::fieldAccess: {
            auto access = static_cast<const FieldAccess*>(node);
            if (const sema::ExecutorInfo* executor = lookup(model_->executorRefs, node->id); executor != nullptr && contains(access->fieldRange, offset)) {
                return executorTarget(executor, access->fieldRange);
            }
            if (contains(access->fieldRange, offset)) {
                if (const sema::FieldInfo* field = lookup(model_->fieldRefs, node->id)) {
                    return fieldTarget(field, access->fieldRange);
                }
            }
            return std::nullopt;
        }
        case NodeKind::unarySend:
        case NodeKind::binarySend:
        case NodeKind::keywordSend:
            return resolveSend(node, offset);
        case NodeKind::requiresDecl: {
            auto requirement = static_cast<const RequiresDecl*>(node);
            for (const Node* param : static_cast<const GenericDecl*>(node->parent)->params) {
                if (contains(requirement->paramRange, offset) && static_cast<const GenericParam*>(param)->name == requirement->param) {
                    return blankTarget(static_cast<const GenericParam*>(param), requirement->paramRange);
                }
            }
            return std::nullopt;
        }
        default:
            break;
        }
        if (isDeclaration(node) && contains(nameRangeOf(node), offset)) {
            return resolveDeclaration(node);
        }
        return std::nullopt;
    }

    // A generic type, or a blank of the generic block around the name.
    std::optional<Target> genericName(const Node* node) const
    {
        const Node* decl = lookup(model_->nameDeclarations, node->id);
        if (auto param = nodeCast<GenericParam>(decl)) {
            return blankTarget(param, node->range);
        }
        if (decl != nullptr && !typeNameOf(decl).empty() && decl->parent != nullptr && decl->parent->kind == NodeKind::genericDecl) {
            return genericTarget(decl, node->range);
        }
        return std::nullopt;
    }

    std::string written(const Node* node) const { return textOf(unitText(session_, node), node); }

    Target genericTarget(const Node* decl, SourceRange at) const
    {
        const Node* block = decl->parent;
        const SourceRange blanks = nameRangeOf(block);
        std::string text = std::string("generic ") + kindOf(decl) + " " + std::string(typeNameOf(decl)) + " [" +
                           std::string(unitText(session_, block).substr(blanks.begin, blanks.end - blanks.begin)) + "]";
        const auto copy = std::find_if(model_->classes.begin(), model_->classes.end(), [&](const auto& info) { return writtenClass(info.get()) == decl; });
        if (copy != model_->classes.end() && (*copy)->executor != nullptr) {
            text += "\nruns on " + (*copy)->executor->name;
        }
        for (const auto& module : model_->modules) {
            if (module->parsed != nullptr && module->parsed->unit == rootOf(decl)) {
                text += "\nfrom " + module->name;
            }
        }
        return Target{decl, at, text};
    }

    // `T: type`, with what the block requires of it.
    Target blankTarget(const GenericParam* param, SourceRange at) const
    {
        std::string text = "blank " + written(param);
        for (const Node* item : static_cast<const GenericDecl*>(param->parent)->items) {
            auto requirement = nodeCast<RequiresDecl>(item);
            if (requirement == nullptr || requirement->param != param->name) {
                continue;
            }
            if (requirement->base != nullptr) {
                text += "\nrequires a " + written(requirement->base);
            }
            for (const Node* message : requirement->messages) {
                text += "\nrequires " + written(message);
            }
        }
        return Target{param, at, text};
    }

    static Target requiredTarget(const MessageDecl* message, const std::string& text, SourceRange at)
    {
        auto requirement = nodeCast<RequiresDecl>(message->parent);
        return Target{message, at, text + "\nrequired of " + (requirement != nullptr ? requirement->param : "")};
    }

    bool inSelector(const Node* node, uint32_t offset) const
    {
        if (auto unary = nodeCast<UnarySend>(node)) {
            return contains(unary->selectorRange, offset);
        }
        if (auto binary = nodeCast<BinarySend>(node)) {
            return contains(binary->selectorRange, offset);
        }
        if (auto keyword = nodeCast<KeywordSend>(node)) {
            return std::any_of(keyword->partRanges.begin(), keyword->partRanges.end(), [&](SourceRange part) { return contains(part, offset); });
        }
        return false;
    }

    SourceRange selectorAt(const Node* node, uint32_t offset) const
    {
        if (auto unary = nodeCast<UnarySend>(node)) {
            return unary->selectorRange;
        }
        if (auto binary = nodeCast<BinarySend>(node)) {
            return binary->selectorRange;
        }
        auto keyword = static_cast<const KeywordSend*>(node);
        for (SourceRange part : keyword->partRanges) {
            if (contains(part, offset)) {
                return part;
            }
        }
        return node->range;
    }

    std::optional<Target> resolveSend(const Node* node, uint32_t offset) const
    {
        if (!inSelector(node, offset)) {
            return std::nullopt;
        }
        if (const MessageDecl* required = lookup(model_->requiredSends, node->id)) {
            return requiredTarget(required, written(required), selectorAt(node, offset));
        }
        auto found = model_->sends.find(node->id);
        if (found == model_->sends.end()) {
            return std::nullopt;
        }
        const sema::SendInfo& send = found->second;
        SourceRange at = selectorAt(node, offset);
        std::string dispatch = query::sendKindName(send.kind);
        if (send.slot >= 0) {
            dispatch += ", slot " + std::to_string(send.slot);
        }
        std::optional<Target> target;
        if (send.core != nullptr) {
            target = messageTarget(send.core, at);
            if (send.resultType != nullptr && send.resultType != send.core->returnType) {
                target->text += "\nanswers " + sema::typeName(send.resultType) + " here";
            }
        }
        else if (send.target != nullptr) {
            target = messageTarget(send.target, at);
        }
        else if (send.field != nullptr) {
            target = fieldTarget(send.field, at);
        }
        else if (send.enumInfo != nullptr) {
            if (auto unary = nodeCast<UnarySend>(node)) {
                if (const sema::EnumMemberInfo* member = send.enumInfo->member(unary->selector)) {
                    target = Target{member->decl, at, "enum member " + send.enumInfo->name + "." + member->name};
                }
            }
            if (!target) {
                target = Target{send.enumInfo->decl, at, "enum " + send.enumInfo->name};
            }
        }
        else if (send.classInfo != nullptr) {
            target = classTarget(send.classInfo, at);
        }
        else if (send.record != nullptr) {
            target = Target{send.record->decl, at, "record " + send.record->name};
        }
        else {
            target = Target{nullptr, at, ""};
        }
        if (send.resultType != nullptr && target->text.empty()) {
            target->text = "-> " + sema::typeName(send.resultType);
        }
        target->text += (target->text.empty() ? "" : "\n") + dispatch;
        return target;
    }

    std::optional<Target> resolveName(const Node* node, const std::string& name) const
    {
        if (const sema::LocalInfo* local = lookup(model_->localRefs, node->id)) {
            return localTarget(local, node->range);
        }
        if (const sema::FieldInfo* field = lookup(model_->fieldRefs, node->id)) {
            return fieldTarget(field, node->range);
        }
        if (const sema::FieldInfo* field = lookup(model_->selfFieldRefs, node->id)) {
            return fieldTarget(field, node->range);
        }
        if (std::optional<Target> target = genericName(node)) {
            return target;
        }
        if (const sema::ConstantInfo* constant = lookup(model_->constantRefs, node->id)) {
            std::string text = "constant " + constant->name;
            if (constant->type != nullptr) {
                text += ": " + sema::typeName(constant->type);
            }
            return Target{constant->decl, node->range, text};
        }
        if (const sema::ExecutorInfo* executor = lookup(model_->executorRefs, node->id)) {
            return executorTarget(executor, node->range);
        }
        return namedType(name, node->range);
    }

    std::optional<Target> resolveDeclaration(const Node* node) const
    {
        SourceRange at = nameRangeOf(node);
        if (auto param = nodeCast<GenericParam>(node)) {
            return blankTarget(param, at);
        }
        if (auto message = nodeCast<MessageDecl>(node); message != nullptr && message->parent != nullptr && message->parent->kind == NodeKind::requiresDecl) {
            return requiredTarget(message, written(message), at);
        }
        for (const auto& variable : model_->threadLocals) {
            if (variable->decl == node) {
                return threadLocalTarget(variable.get(), at);
            }
        }
        for (const auto& message : model_->messages) {
            if (message->decl == node) {
                return messageTarget(message.get(), at);
            }
        }
        for (const auto& info : model_->classes) {
            if (info->decl == node) {
                return writtenClass(info.get()) != info->decl ? genericTarget(writtenClass(info.get()), at) : classTarget(info.get(), at);
            }
        }
        for (const auto& local : model_->locals) {
            if (local->decl == node) {
                return localTarget(local.get(), at);
            }
        }
        if (auto field = nodeCast<FieldDecl>(node)) {
            for (const auto& info : model_->classes) {
                for (const sema::FieldInfo& candidate : info->fields) {
                    if (candidate.decl == field) {
                        return fieldTarget(&candidate, at);
                    }
                }
            }
            for (const auto& record : model_->records) {
                for (const sema::FieldInfo& candidate : record->fields) {
                    if (candidate.decl == field) {
                        return fieldTarget(&candidate, at);
                    }
                }
            }
        }
        if (auto import = nodeCast<Import>(node)) {
            return Target{node, at, "import " + import->name + (import->version.empty() ? "" : ", " + import->version)};
        }
        for (const auto& copy : model_->genericCopies) {
            if (copy->tree == node && copy->pattern != nullptr) {
                return genericTarget(copy->pattern, at);
            }
        }
        if (nodeCast<RecordDecl>(node) || nodeCast<EnumDecl>(node) || nodeCast<TypeAliasDecl>(node)) {
            return namedType(declName(node), at);
        }
        if (auto member = nodeCast<EnumMember>(node)) {
            return Target{node, at, "enum member " + member->name};
        }
        return std::nullopt;
    }

    static std::string declName(const Node* node)
    {
        if (auto n = nodeCast<RecordDecl>(node)) {
            return n->name;
        }
        if (auto n = nodeCast<EnumDecl>(node)) {
            return n->name;
        }
        if (auto n = nodeCast<TypeAliasDecl>(node)) {
            return n->name;
        }
        return {};
    }

    // A class, record, enum or alias by name; the unit's own first, then imported ones.
    std::optional<Target> namedType(const std::string& name, SourceRange at) const
    {
        for (int pass = 0; pass < 2; ++pass) {
            bool own = pass == 0;
            for (const auto& info : model_->classes) {
                if (info->name == name && (info->origin.module == nullptr) == own && info->decl != nullptr) {
                    return classTarget(info.get(), at);
                }
            }
            for (const auto& info : model_->records) {
                if (info->name == name && (info->origin.module == nullptr) == own && info->decl != nullptr) {
                    return Target{info->decl, at, "record " + info->name};
                }
            }
            for (const auto& info : model_->enums) {
                if (info->name == name && (info->origin.module == nullptr) == own && info->decl != nullptr) {
                    return Target{info->decl, at, "enum " + info->name};
                }
            }
            for (const auto& info : model_->namedTypes) {
                if (info->name == name && (info->origin.module == nullptr) == own && info->decl != nullptr) {
                    std::string text = "type " + info->name;
                    if (info->type != nullptr) {
                        text += " := " + sema::typeName(info->type);
                    }
                    return Target{info->decl, at, text};
                }
            }
        }
        return std::nullopt;
    }

    static std::string ownerName(const sema::MessageInfo* message)
    {
        if (message->owner != nullptr) {
            return message->owner->name;
        }
        return message->extension != nullptr ? sema::typeName(message->extension->type) : "";
    }

    Target messageTarget(const sema::MessageInfo* message, SourceRange at) const
    {
        std::string owner = ownerName(message);
        std::string text = "msg " + (owner.empty() ? "" : owner + ">>") + message->selector;
        if (!message->params.empty()) {
            text += " (";
            for (size_t i = 0; i < message->params.size(); ++i) {
                const sema::LocalInfo* param = message->params[i];
                text += (i == 0 ? "" : ", ") + param->name + ": " + (param->type != nullptr ? sema::typeName(param->type) : "?");
            }
            text += ")";
        }
        if (message->returnType != nullptr) {
            text += " -> " + sema::typeName(message->returnType);
        }
        if (message->executor != nullptr) {
            text += "\nruns on " + message->executor->name;
        }
        if (const sema::ModuleInfo* home = sema::homeOf(message->origin)) {
            text += "\nfrom " + home->name;
        }
        return Target{message->decl, at, text};
    }

    Target classTarget(const sema::ClassInfo* info, SourceRange at) const
    {
        std::string text = (info->isProtocol ? "protocol " : "class ") + info->name;
        if (info->superclass != nullptr) {
            text += " : " + info->superclass->name;
        }
        if (info->executor != nullptr) {
            text += "\nruns on " + info->executor->name;
        }
        if (const sema::ModuleInfo* home = sema::homeOf(info->origin)) {
            text += "\nfrom " + home->name;
        }
        return Target{info->decl, at, text};
    }

    Target threadLocalTarget(const sema::ThreadLocalInfo* variable, SourceRange at) const
    {
        Target target{variable->decl, at, "@[threadLocal] " + variable->name + ": " + sema::typeName(variable->field.type)};
        target.declName = variable->nameRange;
        return target;
    }

    Target executorTarget(const sema::ExecutorInfo* executor, SourceRange at) const
    {
        Target target{executor->decl, at, "executor " + executor->name + (executor->origin.module != nullptr ? "\nfrom " + executor->origin.module->name : "")};
        target.declName = executor->nameRange;
        return target;
    }

    Target fieldTarget(const sema::FieldInfo* field, SourceRange at) const
    {
        if (field->threadLocal != nullptr) {
            return threadLocalTarget(field->threadLocal, at);
        }
        std::string text = "field " + (field->owner != nullptr ? field->owner->name + "." : "") + field->name;
        if (field->type != nullptr) {
            text += ": " + sema::typeName(field->type);
        }
        return Target{field->decl, at, text};
    }

    Target localTarget(const sema::LocalInfo* local, SourceRange at) const
    {
        std::string text = (local->isParameter ? "parameter " : "local ") + sema::capturedName(local);
        if (local->type != nullptr) {
            text += ": " + sema::typeName(local->type);
        }
        Target target{local->decl, at, text};
        // A `{ ... } context: [count: 0]` entry: its label, not the send.
        for (const auto& [id, context] : model_->blockContexts) {
            for (size_t i = 0; i < context.locals.size(); ++i) {
                if (context.locals[i] != local || context.send == nullptr || context.send->arguments.empty()) {
                    continue;
                }
                if (auto tuple = nodeCast<TupleLiteral>(context.send->arguments[0]); tuple != nullptr && i < tuple->labelRanges.size()) {
                    target.declName = tuple->labelRanges[i];
                }
            }
        }
        return target;
    }

    const query::Session& session_;
    const sema::SemanticModel* model_;
};

void outlineInto(std::vector<OutlineItem>& out, const Node* node, const SourceFile& file);

OutlineItem item(const SourceFile& file, const Node* node, std::string kind, std::string name, std::string detail)
{
    OutlineItem result;
    result.kind = std::move(kind);
    result.name = std::move(name);
    result.detail = std::move(detail);
    result.range = rangeIn(file, node->range);
    result.nameRange = rangeIn(file, nameRangeOf(node));
    return result;
}

void outlineChildren(OutlineItem& parent, const std::vector<Node*>& nodes, const SourceFile& file)
{
    for (const Node* child : nodes) {
        outlineInto(parent.children, child, file);
    }
}

void outlineInto(std::vector<OutlineItem>& out, const Node* node, const SourceFile& file)
{
    if (node == nullptr) {
        return;
    }
    std::string_view text = file.text();
    switch (node->kind) {
    case NodeKind::unitSection: {
        auto n = static_cast<const UnitSection*>(node);
        OutlineItem section = item(file, node, "section", n->isInterface ? "interface" : "implementation", "");
        outlineChildren(section, n->items, file);
        out.push_back(std::move(section));
        break;
    }
    case NodeKind::namespaceDecl: {
        auto n = static_cast<const NamespaceDecl*>(node);
        OutlineItem space = item(file, node, "namespace", n->name, "");
        outlineChildren(space, n->items, file);
        out.push_back(std::move(space));
        break;
    }
    case NodeKind::classDecl: {
        auto n = static_cast<const ClassDecl*>(node);
        OutlineItem cls = item(file, node, hasAttribute(node, "protocol") ? "protocol" : "class", n->name, textOf(text, n->superclass));
        outlineChildren(cls, n->members, file);
        out.push_back(std::move(cls));
        break;
    }
    case NodeKind::genericDecl: {
        auto n = static_cast<const GenericDecl*>(node);
        const SourceRange blanks = nameRangeOf(node);
        OutlineItem generic = item(file, node, "generic", "[" + std::string(text.substr(blanks.begin, blanks.end - blanks.begin)) + "]", "");
        outlineChildren(generic, n->items, file);
        out.push_back(std::move(generic));
        break;
    }
    case NodeKind::requiresDecl: {
        auto n = static_cast<const RequiresDecl*>(node);
        OutlineItem requirement = item(file, node, "requires", n->param, "");
        requirement.nameRange = rangeIn(file, n->paramRange);
        outlineChildren(requirement, n->messages, file);
        out.push_back(std::move(requirement));
        break;
    }
    case NodeKind::recordDecl: {
        auto n = static_cast<const RecordDecl*>(node);
        OutlineItem record = item(file, node, "record", n->name, textOf(text, n->base));
        outlineChildren(record, n->fields, file);
        out.push_back(std::move(record));
        break;
    }
    case NodeKind::enumDecl: {
        auto n = static_cast<const EnumDecl*>(node);
        OutlineItem enumeration = item(file, node, "enum", n->name, textOf(text, n->storageType));
        outlineChildren(enumeration, n->members, file);
        out.push_back(std::move(enumeration));
        break;
    }
    case NodeKind::enumMember: {
        auto n = static_cast<const EnumMember*>(node);
        out.push_back(item(file, node, "member", n->name, textOf(text, n->payloadType)));
        break;
    }
    case NodeKind::typeAliasDecl: {
        auto n = static_cast<const TypeAliasDecl*>(node);
        out.push_back(item(file, node, "type", n->name, textOf(text, n->type)));
        break;
    }
    case NodeKind::extendsDecl: {
        auto n = static_cast<const ExtendsDecl*>(node);
        OutlineItem extends = item(file, node, "extends", textOf(text, n->target), "");
        outlineChildren(extends, n->members, file);
        out.push_back(std::move(extends));
        break;
    }
    case NodeKind::fieldGroup: {
        auto n = static_cast<const FieldGroup*>(node);
        OutlineItem group = item(file, node, "section", visibilityName(n->visibility), "");
        outlineChildren(group, n->fields, file);
        out.push_back(std::move(group));
        break;
    }
    case NodeKind::fieldDecl: {
        auto n = static_cast<const FieldDecl*>(node);
        out.push_back(item(file, node, "field", n->name, textOf(text, n->type)));
        break;
    }
    case NodeKind::messageDecl: {
        auto n = static_cast<const MessageDecl*>(node);
        out.push_back(item(file, node, "message", n->selector, textOf(text, n->returnType)));
        break;
    }
    case NodeKind::import: {
        auto n = static_cast<const Import*>(node);
        out.push_back(item(file, node, "import", n->name, n->version));
        break;
    }
    default:
        break;
    }
}

}

Workspace::Workspace() : impl_(std::make_unique<Impl>()) {}
Workspace::~Workspace() = default;
Workspace::Workspace(Workspace&& other) noexcept = default;
Workspace& Workspace::operator=(Workspace&& other) noexcept = default;

void Workspace::setDefaults(Options options)
{
    impl_->defaults_ = std::move(options);
}

const Options& Workspace::defaults() const
{
    return impl_->defaults_;
}

std::string Workspace::keyOf(const std::string& path)
{
    std::string key = path;
    for (char& c : key) {
        if (c == '/') {
            c = '\\';
        }
        else if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');   // std::tolower goes by the locale, which UTF-8 bytes aren't in
        }
    }
    return key;
}

namespace {

struct Header {
    std::string moduleName;
    std::set<std::string> imports;
    bool parses = false;
};

Header headerOf(const std::string& text)
{
    Header header;
    DiagnosticEngine diagnostics;
    const parser::ParsedUnit parsed = parser::parseSource(text, diagnostics);
    header.parses = diagnostics.errorCount() == 0;
    if (parsed.unit == nullptr) {
        return header;
    }
    if (parsed.unit->unitKind == UnitKind::module || parsed.unit->unitKind == UnitKind::library) {
        header.moduleName = parsed.unit->name;
    }
    for (const Import* import : parsed.unit->imports) {
        header.imports.insert(import->name);
    }
    return header;
}

}

std::vector<std::string> Workspace::open(const std::string& path, std::string text, int64_t version, std::optional<Options> options)
{
    const std::string key = keyOf(path);
    Impl::Document& document = impl_->documents_[key];
    const std::string oldName = document.moduleName;
    document.path = path;
    document.options = options ? std::move(*options) : impl_->defaults_;
    impl_->dropEarlier(document);
    impl_->setText(document, std::move(text), version);
    return impl_->dropImporters(key, {oldName, document.moduleName});
}

std::vector<std::string> Workspace::change(const std::string& path, std::string text, int64_t version)
{
    Impl::Document& document = impl_->document(path);
    const std::string oldName = document.moduleName;
    impl_->setText(document, std::move(text), version);
    return impl_->dropImporters(keyOf(path), {oldName, document.moduleName});
}

std::vector<std::string> Workspace::close(const std::string& path)
{
    const std::string key = keyOf(path);
    const Impl::Document& document = impl_->document(path);
    std::vector<std::string> importers = impl_->dropImporters(key, {document.moduleName});
    impl_->removeNames(key, document);
    impl_->documents_.erase(key);
    return importers;
}

void Workspace::Impl::addNames(const std::string& key, const Document& document)
{
    if (!document.moduleName.empty()) {
        modules_[document.moduleName].insert(key);
    }
    for (const std::set<std::string>* names : {&document.imports, &document.loaded, document.draft ? &document.draft->loaded : nullptr,
                                               document.clean ? &document.clean->loaded : nullptr}) {
        if (names == nullptr) {
            continue;
        }
        for (const std::string& name : *names) {
            importers_[name].insert(key);
        }
    }
}

void Workspace::Impl::removeNames(const std::string& key, const Document& document)
{
    const auto remove = [&key](std::map<std::string, std::set<std::string>>& from, const std::string& name) {
        const auto found = from.find(name);
        if (found != from.end()) {
            found->second.erase(key);
            if (found->second.empty()) {
                from.erase(found);
            }
        }
    };
    remove(modules_, document.moduleName);
    for (const std::set<std::string>* names : {&document.imports, &document.loaded, document.draft ? &document.draft->loaded : nullptr,
                                               document.clean ? &document.clean->loaded : nullptr}) {
        if (names == nullptr) {
            continue;
        }
        for (const std::string& name : *names) {
            remove(importers_, name);
        }
    }
}

void Workspace::Impl::dropEarlier(Document& document)
{
    const std::string key = keyOf(document.path);
    removeNames(key, document);
    document.draft.reset();
    document.clean.reset();
    document.parses = false;
    addNames(key, document);
}

void Workspace::Impl::setText(Document& document, std::string text, int64_t version)
{
    Header header = headerOf(text);
    const std::string key = keyOf(document.path);
    removeNames(key, document);
    if (header.parses) {
        document.clean.reset();
    }
    else if (document.parses) {
        document.clean = Clean{std::move(document.text), std::move(document.session), std::move(document.uses), std::move(document.loaded)};
    }
    document.parses = header.parses;
    document.text = std::move(text);
    document.version = version;
    document.moduleName = std::move(header.moduleName);
    document.imports = std::move(header.imports);
    document.loaded.clear();
    document.dropAnalysis();
    addNames(key, document);
}

std::vector<std::string> Workspace::Impl::dropImporters(const std::string& key, std::set<std::string> names)
{
    names.erase(std::string());
    std::vector<std::string> result;
    std::set<std::string> done{key};
    // Passes over the documents by key: one that follows from a document after it waits for the next pass.
    std::set<std::string> pass;
    std::set<std::string> nextPass;
    std::string at;
    const auto addImportersOf = [&](const std::string& name) {
        const auto found = importers_.find(name);
        if (found == importers_.end()) {
            return;
        }
        for (const std::string& importer : found->second) {
            if (done.count(importer) == 0) {
                (importer > at ? pass : nextPass).insert(importer);
            }
        }
    };
    for (const std::string& name : names) {
        addImportersOf(name);
    }
    while (!pass.empty() || !nextPass.empty()) {
        if (pass.empty()) {
            pass.swap(nextPass);
        }
        at = *pass.begin();
        pass.erase(pass.begin());
        if (!done.insert(at).second) {
            continue;
        }
        Document& importer = documents_.at(at);
        result.push_back(importer.path);
        importer.dropAnalysis();
        if (importer.draft) {
            importer.draft->source.clear();   // `loaded` stays, as the document's own does
            importer.draft->session.reset();
        }
        if (importer.clean) {
            importer.clean->session.reset();
            importer.clean->uses.reset();
        }
        if (!importer.moduleName.empty() && names.insert(importer.moduleName).second) {
            addImportersOf(importer.moduleName);   // its importers see it change too
        }
    }
    return result;
}

bool Workspace::isOpen(const std::string& path) const
{
    return impl_->documents_.count(keyOf(path)) > 0;
}

std::vector<std::string> Workspace::openPaths() const
{
    std::vector<std::string> result;
    for (const auto& [key, document] : impl_->documents_) {
        result.push_back(document.path);
    }
    return result;
}

Workspace::Impl::Document& Workspace::Impl::document(const std::string& path)
{
    auto found = documents_.find(keyOf(path));
    if (found == documents_.end()) {
        throw std::out_of_range("Workspace: '" + path + "' isn't open");
    }
    return found->second;
}

int64_t Workspace::version(const std::string& path) const
{
    return impl_->document(path).version;
}

sema::ModulePlatform Workspace::Impl::platformOf(const Document& document)
{
    return {sema::systemOfFile(document.path, hostSystem), document.options.profile != "freestanding" && document.options.profile != "uefi"};
}

// Of the open versions of a module, the one for the platform, as sema::findModule chooses among files.
Workspace::Impl::Document* Workspace::Impl::provider(const std::string& name, const sema::ModulePlatform& platform)
{
    Document* best = nullptr;
    int bestRank = 0;
    if (const auto found = modules_.find(name); found != modules_.end()) {
        for (const std::string& key : found->second) {
            Document& document = documents_.at(key);
            const std::optional<int> rank = sema::platformRank(document.path, platform);
            if (rank && (best == nullptr || *rank <= bestRank)) {
                best = &document;
                bestRank = *rank;
            }
        }
    }
    return best;
}

std::vector<Workspace::Impl::Document*> Workspace::Impl::importedBy(const Document& document)
{
    std::vector<Document*> result;
    const sema::ModulePlatform platform = platformOf(document);
    for (const std::set<std::string>* names : {&document.imports, &document.extraImports}) {
        for (const std::string& name : *names) {
            Document* imported = provider(name, platform);
            if (imported != nullptr && imported != &document) {
                result.push_back(imported);
            }
        }
    }
    return result;
}

// Tarjan's strongly connected components, with a list in place of recursion: a component is finished after every
// component it imports.
Workspace::Impl::Plan Workspace::Impl::planFor(Document& document)
{
    struct Visit {
        Document* document;
        std::vector<Document*> imported;
        size_t next = 0;
    };
    struct Mark {
        size_t index = 0;
        size_t lowest = 0;
        bool open = true;   // its component isn't finished
    };
    Plan plan;
    std::map<const Document*, Mark> marks;
    std::vector<Document*> component;
    std::vector<Visit> visits;
    const auto enter = [&](Document* entered) {
        const size_t index = marks.size();
        marks[entered] = Mark{index, index, true};
        component.push_back(entered);
        visits.push_back(Visit{entered, importedBy(*entered)});
    };
    enter(&document);
    while (!visits.empty()) {
        Visit& visit = visits.back();
        if (visit.next < visit.imported.size()) {
            Document* imported = visit.imported[visit.next];
            ++visit.next;
            const auto seen = marks.find(imported);
            if (seen == marks.end()) {
                enter(imported);
            }
            else if (seen->second.open) {
                Mark& mark = marks[visit.document];
                mark.lowest = std::min(mark.lowest, seen->second.index);
            }
            continue;
        }
        Document* const finished = visit.document;
        const Mark mark = marks[finished];
        visits.pop_back();
        if (!visits.empty()) {
            Mark& importer = marks[visits.back().document];
            importer.lowest = std::min(importer.lowest, mark.lowest);
        }
        if (mark.lowest != mark.index) {
            continue;
        }
        Document* member = nullptr;
        while (member != finished) {
            member = component.back();
            component.pop_back();
            marks[member].open = false;
            plan.cycles[member] = mark.index;
            // The last component is `document`'s own: the others in it don't give it their interfaces.
            if (!visits.empty() || member == &document) {
                plan.order.push_back(member);
            }
        }
    }
    return plan;
}

query::Session& Workspace::Impl::analyzed(Document& document)
{
    std::set<const Document*> failed;
    while (document.session == nullptr) {
        const Plan plan = planFor(document);
        for (Document* next : plan.order) {
            if (next->session != nullptr || failed.count(next) > 0) {
                continue;
            }
            try {
                if (!analyze(*next, plan)) {
                    break;
                }
            }
            catch (const std::bad_alloc&) {
                throw;
            }
            catch (const std::exception&) {
                if (next == &document) {
                    throw;
                }
                failed.insert(next);   // its own requests report it
            }
        }
    }
    return *document.session;
}

std::shared_ptr<query::Session> Workspace::Impl::analyzeText(const Document& document, const std::string& text, const Plan& plan,
                                                             std::set<const Document*>& reached)
{
    sema::AnalyzeOptions options;
    size_t slash = document.path.find_last_of("/\\");
    options.modulePaths = sema::importFolders(slash == std::string::npos ? "." : document.path.substr(0, slash));
    options.assumedTarget = platformOf(document).system;
    options.modulePaths.insert(options.modulePaths.end(), document.options.modulePaths.begin(), document.options.modulePaths.end());
    sema::parseReflectLevel(document.options.reflectMax, options.reflectMax);
    options.freestanding = document.options.profile == "freestanding" || document.options.profile == "uefi";
    options.uefi = document.options.profile == "uefi";
    options.entrySymbol = document.options.entry;
    if (document.options.profile == "uefi" && options.entrySymbol.empty()) {
        options.entrySymbol = "efi_main";
    }
    options.contractsOff = document.options.contractsOff;
    options.errorTraces = true;
    if (onAnalyze_) {
        onAnalyze_(document.path);
    }
    options.interfaces = interfacesFor(document, plan, reached);
    return query::Session::analyzeSource(text, document.path, std::move(options));
}

std::set<std::string> Workspace::Impl::modulesOf(const Document& document, const query::Session& session, const std::set<const Document*>& reached,
                                                 std::set<std::string>& missed)
{
    std::set<std::string> loaded;
    for (const auto& module : session.model().modules) {
        loaded.insert(module->name);
        const Document* open = provider(module->name, platformOf(document));
        if (open != nullptr && reached.count(open) == 0) {
            missed.insert(module->name);
        }
    }
    return loaded;
}

bool Workspace::Impl::analyze(Document& document, const Plan& plan)
{
    std::set<const Document*> reached;
    std::shared_ptr<query::Session> session = analyzeText(document, document.text, plan, reached);
    std::set<std::string> missed;
    std::set<std::string> loaded = modulesOf(document, *session, reached, missed);
    const std::string key = keyOf(document.path);
    removeNames(key, document);
    document.loaded = std::move(loaded);
    addNames(key, document);
    if (missed.empty()) {
        document.uses = usesOf(*session);
        document.session = std::move(session);
        return true;
    }
    document.extraImports.insert(missed.begin(), missed.end());
    return false;
}

std::shared_ptr<query::Session> Workspace::Impl::analyzeCopy(Document& document, const std::string& text, std::set<std::string>& loaded)
{
    // The document's own analysis stopped at the syntax error, so it doesn't know which further modules its imports
    // read: `extraImports` has them while the plans for the copy are made.
    const std::set<std::string> own = document.extraImports;
    std::shared_ptr<query::Session> result;
    try {
        while (result == nullptr) {
            const Plan plan = planFor(document);
            for (Document* next : plan.order) {
                if (next != &document && next->session == nullptr) {
                    try {
                        analyzed(*next);
                    }
                    catch (const std::bad_alloc&) {
                        throw;
                    }
                    catch (const std::exception&) {
                        continue;   // its own requests report it
                    }
                }
            }
            std::set<const Document*> reached;
            std::shared_ptr<query::Session> session = analyzeText(document, text, plan, reached);
            std::set<std::string> missed;
            loaded = modulesOf(document, *session, reached, missed);
            const size_t known = document.extraImports.size();
            document.extraImports.insert(missed.begin(), missed.end());
            if (document.extraImports.size() == known) {
                result = std::move(session);
            }
        }
    }
    catch (...) {
        document.extraImports = own;
        throw;
    }
    document.extraImports = own;
    return result;
}

const Workspace::Impl::Clean* Workspace::Impl::cleanAnalysis(Document& document)
{
    if (document.clean && document.clean->session == nullptr) {
        std::set<std::string> loaded;
        std::shared_ptr<query::Session> session = analyzeCopy(document, document.clean->text, loaded);
        const std::string key = keyOf(document.path);
        removeNames(key, document);
        document.clean->uses = usesOf(*session);
        document.clean->session = std::move(session);
        document.clean->loaded = std::move(loaded);
        addNames(key, document);
    }
    return document.clean ? &*document.clean : nullptr;
}

std::shared_ptr<query::Session> Workspace::Impl::forCompletion(Document& document, uint32_t wordBegin, uint32_t wordEnd)
{
    if (!analyzed(document).hasSyntaxError()) {
        return document.session;
    }
    const std::string source = document.text.substr(0, wordBegin) + '\0' + document.text.substr(wordEnd);
    if (document.draft && document.draft->source == source) {
        return document.draft->session;
    }
    Draft draft;
    draft.source = source;
    if (const std::optional<std::string> copy = repairedCopy(document.text, wordBegin, wordEnd)) {
        draft.session = analyzeCopy(document, *copy, draft.loaded);
    }
    const std::string key = keyOf(document.path);
    removeNames(key, document);
    document.draft = std::move(draft);
    addNames(key, document);
    return document.draft->session;
}

std::map<std::string, sema::InterfaceText> Workspace::Impl::interfacesFor(const Document& document, const Plan& plan,
                                                                              std::set<const Document*>& reached)
{
    std::map<std::string, sema::InterfaceText> result;
    reached = {&document};
    std::vector<Document*> pending = importedBy(document);
    while (!pending.empty()) {
        Document& other = *pending.back();
        pending.pop_back();
        if (!reached.insert(&other).second) {
            continue;
        }
        const std::vector<Document*> further = importedBy(other);
        pending.insert(pending.end(), further.begin(), further.end());
        if (other.session == nullptr || other.session->unit() == nullptr || plan.cycles.at(&other) == plan.cycles.at(&document)) {
            continue;
        }
        if (!other.interfaceText) {
            try {
                std::string fingerprint;
                other.interfaceText = sema::writeInterface(other.session->unit(), other.session->model(), fingerprint, other.path);
            }
            catch (const std::bad_alloc&) {
                throw;
            }
            catch (const std::exception&) {
                other.interfaceText = std::string();   // a unit the writer can't take yet: importers use the .bobi
            }
        }
        if (other.interfaceText->empty()) {
            continue;
        }
        std::string interfacePath = other.path;
        const size_t dot = interfacePath.find_last_of('.');
        const size_t slash = interfacePath.find_last_of("/\\");
        interfacePath = (dot != std::string::npos && (slash == std::string::npos || dot > slash) ? interfacePath.substr(0, dot) : interfacePath) + ".bobi";
        // Files of two platforms can reach two versions of a module: the document's own platform decides.
        if (result.count(other.moduleName) == 0 || provider(other.moduleName, platformOf(document)) == &other) {
            result[other.moduleName] = sema::InterfaceText{interfacePath, *other.interfaceText, other.path};
        }
    }
    return result;
}

std::optional<Location> Workspace::Impl::inSource(const Document& document, const sema::ModuleInfo& module, const SourceFile& file, const ast::Node* decl)
{
    // The declaration's path of names in the interface (sections aside), then the same path in the source.
    struct Step {
        std::string kind;
        std::string name;
    };
    std::vector<OutlineItem> interfaceItems;
    for (const Node* child : module.parsed->unit->items) {
        outlineInto(interfaceItems, child, file);
    }
    const uint32_t at = nameRangeOf(decl).begin;
    std::vector<Step> steps;
    std::function<bool(const std::vector<OutlineItem>&)> trace = [&](const std::vector<OutlineItem>& items) {
        for (const OutlineItem& item : items) {
            if (item.range.offset > at || at > item.range.endOffset) {
                continue;
            }
            const bool named = item.kind != "section" && item.kind != "generic";
            if (named) {
                steps.push_back({item.kind, item.name});
            }
            if (item.nameRange.offset == at || trace(item.children)) {
                return true;
            }
            if (named) {
                steps.pop_back();
            }
        }
        return false;
    };
    if (!trace(interfaceItems) || steps.empty()) {
        return std::nullopt;
    }

    std::string sourcePath = module.sourcePath;
    if (sourcePath.empty() || !fileExists(pathFromUtf8(sourcePath))) {
        sourcePath.clear();
        const size_t slash = document.path.find_last_of("/\\");
        std::vector<std::string> folders = sema::importFolders(slash == std::string::npos ? "." : document.path.substr(0, slash));
        folders.insert(folders.end(), document.options.modulePaths.begin(), document.options.modulePaths.end());
        const sema::FoundModule found = sema::findModule(module.name, folders, platformOf(document), sema::ModuleFiles::sourcesOrInterfaces);
        if (found.path.size() > 4 && found.path.substr(found.path.size() - 4) == ".bob") {
            sourcePath = found.path;
        }
    }
    if (sourcePath.empty()) {
        return std::nullopt;
    }
    std::string text;
    const auto open = documents_.find(keyOf(sourcePath));
    if (open != documents_.end()) {
        text = open->second.text;
        sourcePath = open->second.path;
    }
    else {
        std::ifstream in(pathFromUtf8(sourcePath), std::ios::binary);
        std::ostringstream read;
        read << in.rdbuf();
        text = read.str();
    }
    DiagnosticEngine diagnostics;
    parser::ParsedUnit parsed = parser::parseSource(text, diagnostics);
    if (parsed.unit == nullptr || parsed.unit->name != module.name) {
        return std::nullopt;   // not that module's source (any more)
    }
    SourceFile source(sourcePath, text);
    std::vector<OutlineItem> sourceItems;
    for (const Node* child : parsed.unit->items) {
        outlineInto(sourceItems, child, source);
    }
    // Two `extends array of: T` can stand side by side: the one that has the rest of the path is meant.
    std::function<const OutlineItem*(const std::vector<OutlineItem>&, size_t)> find = [&](const std::vector<OutlineItem>& items, size_t step) -> const OutlineItem* {
        for (const OutlineItem& item : items) {
            const OutlineItem* inside = nullptr;
            if (item.kind == "section" || item.kind == "generic") {
                inside = find(item.children, step);
            }
            else if (item.kind == steps[step].kind && item.name == steps[step].name) {
                inside = step + 1 == steps.size() ? &item : find(item.children, step + 1);
            }
            if (inside != nullptr) {
                return inside;
            }
        }
        return nullptr;
    };
    const OutlineItem* hit = find(sourceItems, 0);
    if (hit == nullptr) {
        return std::nullopt;
    }
    Location location;
    location.path = sourcePath;
    location.range = hit->nameRange;
    return location;
}

std::shared_ptr<const query::Session> Workspace::session(const std::string& path)
{
    Impl::Document& doc = impl_->document(path);
    impl_->analyzed(doc);
    return doc.session;
}

std::vector<Problem> Workspace::diagnostics(const std::string& path)
{
    query::Session& session = impl_->analyzed(impl_->document(path));
    return problemsOf(session.file(), session.diagnostics());
}

bool Workspace::hasSyntaxError(const std::string& path)
{
    return impl_->analyzed(impl_->document(path)).hasSyntaxError();
}

std::vector<OutlineItem> Workspace::outline(const std::string& path)
{
    query::Session& session = impl_->analyzed(impl_->document(path));
    std::vector<OutlineItem> result;
    const Unit* unit = session.unit();
    if (unit == nullptr) {
        return result;
    }
    const char* kind = unit->unitKind == UnitKind::program ? "program"
                       : unit->unitKind == UnitKind::module ? "module"
                       : unit->unitKind == UnitKind::library ? "lib"
                                                             : "fragment";
    OutlineItem root = item(session.file(), unit, "unit", unit->name, kind);
    for (const Import* import : unit->imports) {
        outlineInto(root.children, import, session.file());
    }
    for (const Node* child : unit->items) {
        outlineInto(root.children, child, session.file());
    }
    result.push_back(std::move(root));
    return result;
}

std::vector<Location> Workspace::definition(const std::string& path, Position position)
{
    Impl::Document& doc = impl_->document(path);
    query::Session& session = impl_->analyzed(doc);
    std::vector<Location> result;
    std::optional<uint32_t> offset = offsetOf(session.file(), position);
    if (!offset) {
        return result;
    }
    Resolver resolver(session);
    std::optional<Target> target = resolver.resolve(*offset);
    if (!target || target->decl == nullptr) {
        return result;
    }
    const Unit* root = rootOf(target->decl);
    if (root == nullptr) {
        return result;
    }
    if (auto import = nodeCast<Import>(target->decl)) {
        for (const auto& module : session.model().modules) {
            if (module->name == import->name && !module->interfacePath.empty()) {
                result.push_back(Location{module->interfacePath, Range{{1, 1}, {1, 1}, 0, 0}});
                break;
            }
        }
        return result;
    }
    if (root == session.unit()) {
        result.push_back(Location{doc.path, rangeIn(session.file(), target->declName.value_or(nameRangeOf(target->decl)))});
        return result;
    }
    if (session.model().core != nullptr && session.model().core->unit == root) {
        const SourceFile& core = sema::coreFile();
        result.push_back(Location{core.path(), rangeIn(core, nameRangeOf(target->decl)), {}, std::nullopt});
        return result;
    }
    // A unit's generic blocks are analyzed apart, with a core of their own; the parsed one is shared.
    if (session.model().core != nullptr && session.model().core->containersUnit == root) {
        const SourceFile& core = sema::containersFile();
        result.push_back(Location{core.path(), rangeIn(core, nameRangeOf(target->decl)), {}, std::nullopt});
        return result;
    }
    // The code of the unit's generic blocks has read the interfaces for itself.
    std::vector<const sema::ModuleInfo*> modules;
    for (const sema::SemanticModel* model : {&session.model(), static_cast<const sema::SemanticModel*>(session.model().blockModel.get())}) {
        for (size_t i = 0; model != nullptr && i < model->modules.size(); ++i) {
            modules.push_back(model->modules[i].get());
        }
    }
    for (const sema::ModuleInfo* module : modules) {
        if (module->parsed != nullptr && module->parsed->unit == root) {
            std::unique_ptr<SourceFile>& file = doc.interfaces[module->interfacePath];
            if (file == nullptr) {
                file = std::make_unique<SourceFile>(module->interfacePath, module->text);
            }
            Location inInterface{module->interfacePath, rangeIn(*file, nameRangeOf(target->decl))};
            std::optional<Location> mapped = impl_->inSource(doc, *module, *file, target->decl);
            if (mapped) {
                mapped->interfacePath = inInterface.path;
                mapped->interfaceRange = inInterface.range;
                result.push_back(std::move(*mapped));
            }
            else {
                result.push_back(std::move(inInterface));
            }
            break;
        }
    }
    return result;
}

std::optional<std::string> Workspace::builtinSource(const std::string& path)
{
    for (const SourceFile* core : {&sema::coreFile(), &sema::containersFile()}) {
        if (keyOf(path) == keyOf(core->path())) {
            return std::string(core->text());
        }
    }
    return std::nullopt;
}

namespace {

// Where the group that ends at `end` with a `)` opens.
std::optional<uint32_t> openingOf(std::string_view text, uint32_t end)
{
    DiagnosticEngine ignored;
    const lexer::TokenStream stream = lexer::tokenize(text.substr(0, end), ignored);
    std::vector<uint32_t> open;
    std::optional<uint32_t> last;
    for (const lexer::Token& token : stream.tokens) {
        if (token.kind == lexer::TokenKind::leftParen) {
            open.push_back(token.range.begin);
        }
        else if (token.kind == lexer::TokenKind::rightParen && !open.empty()) {
            last = token.range.end == end ? std::optional<uint32_t>(open.back()) : std::nullopt;
            open.pop_back();
        }
    }
    return last;
}

// The receiver of a word after `end`: the static type of the expression ending there, null when none. classSide: it is a
// type's name. locked: it is an @[atomic], @[mutex] or @[spinLock] field, whose messages are its own. known: every type
// `supports:` proved of it.
const sema::Type* typeEndingAt(const query::Session& session, uint32_t end, bool& classSide, const sema::FieldInfo*& locked,
                               std::vector<const sema::Type*>& known, std::optional<uint32_t> group = std::nullopt)
{
    classSide = false;
    locked = nullptr;
    known.clear();
    if (session.unit() == nullptr || end == 0) {
        return nullptr;
    }
    const AnalyzedCode code = codeAt(session, end - 1);
    Node* root = const_cast<Node*>(code.root);
    const sema::SemanticModel& model = *code.model;
    const sema::Type* found = nullptr;
    for (const Node* node = findInnermostNode(root, end - 1); node != nullptr && node->range.end == end; node = node->parent) {
        if (group && node->range.begin <= *group) {
            break;
        }
        if (!group && (node->kind == NodeKind::binarySend || node->kind == NodeKind::keywordSend)) {
            break;   // what is typed next goes to its last argument
        }
        const sema::Type* type = nullptr;
        for (const auto* fields : {&model.fieldRefs, &model.selfFieldRefs}) {
            const auto field = fields->find(node->id);
            if (field != fields->end() && field->second != nullptr && (field->second->isAtomic || field->second->isMutex || field->second->isSpinLock)) {
                locked = field->second;
                return locked->type;
            }
        }
        if (auto typed = model.expressionTypes.find(node->id); typed != model.expressionTypes.end()) {
            type = typed->second;
            if (model.classValues.count(node->id) != 0) {
                type = type->inner;   // a name with nothing sent to it yet
                classSide = true;
            }
        }
        else if (auto local = model.localRefs.find(node->id); local != model.localRefs.end() && local->second != nullptr) {
            type = local->second->type;
        }
        else if (auto field = model.fieldRefs.find(node->id); field != model.fieldRefs.end() && field->second != nullptr) {
            type = field->second->type;
        }
        else if (auto own = model.selfFieldRefs.find(node->id); own != model.selfFieldRefs.end() && own->second != nullptr) {
            type = own->second->type;
        }
        else if (auto name = nodeCast<Identifier>(node)) {
            // A type's name: its class side (a class's static messages, an enum's members).
            for (const auto& c : model.classes) {
                if (c->name == name->name && c->type != nullptr) {
                    type = c->type;
                    classSide = true;
                }
            }
            for (const auto& e : model.enums) {
                if (e->name == name->name && e->type != nullptr) {
                    type = e->type;
                    classSide = true;
                }
            }
        }
        if (type != nullptr && type->kind != sema::TypeKind::error && type->kind != sema::TypeKind::voidType) {
            found = type;
            const auto supported = model.supportedReads.find(node->id);
            known = supported != model.supportedReads.end() ? supported->second : std::vector<const sema::Type*>{};
        }
    }
    // Parentheses aren't in the tree: the receiver is all that is in them.
    const std::string_view text = session.file().text();
    if (found == nullptr && text[end - 1] == ')') {
        if (const std::optional<uint32_t> open = openingOf(text, end)) {
            uint32_t inner = end - 1;
            while (inner > *open + 1 && std::isspace(static_cast<unsigned char>(text[inner - 1])) != 0) {
                --inner;
            }
            return typeEndingAt(session, inner, classSide, locked, known, open);
        }
    }
    return found;
}

std::string messageDetail(const std::string& owner, const sema::MessageInfo* message, const sema::Type* result)
{
    std::string detail = owner.empty() ? message->selector : owner + ">>" + message->selector;
    if (result != nullptr && result->kind != sema::TypeKind::voidType) {
        detail += " -> " + sema::typeName(result);
    }
    return detail;
}

std::string messageDetail(const std::string& owner, const sema::MessageInfo* message)
{
    return messageDetail(owner, message, message->returnType);
}

}

Completions Workspace::complete(const std::string& path, Position position)
{
    Impl::Document& document = impl_->document(path);
    const SourceFile file(document.path, document.text);
    Completions result;
    const std::optional<uint32_t> offset = offsetOf(file, position);
    if (!offset) {
        return result;
    }
    const std::string_view text = file.text();
    const auto isWord = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    uint32_t start = *offset;
    while (start > 0 && isWord(text[start - 1])) {
        --start;
    }
    uint32_t end = *offset;
    while (end < text.size() && isWord(text[end])) {
        ++end;
    }
    result.range = rangeIn(file, SourceRange{start, *offset});
    const std::shared_ptr<query::Session> analysis = impl_->forCompletion(document, start, end);
    if (analysis == nullptr || analysis->unit() == nullptr) {
        return result;
    }
    const query::Session& session = *analysis;
    const AnalyzedCode code = codeAt(session, start > 0 ? start - 1 : 0);
    const sema::SemanticModel& model = *code.model;
    const bool freestanding = document.options.profile == "freestanding" || document.options.profile == "uefi";
    const std::string prefix(text.substr(start, *offset - start));
    std::set<std::string> seen;
    const auto add = [&](const std::string& name, const char* kind, std::string detail) {
        if (name.empty() || name.compare(0, prefix.size(), prefix) != 0 || !seen.insert(name).second) {
            return;
        }
        result.items.push_back(Completion{name, kind, std::move(detail)});
    };
    const auto sortItems = [&result]() {
        std::sort(result.items.begin(), result.items.end(), [](const Completion& a, const Completion& b) { return a.name < b.name; });
    };

    // The message (and blocks) the position is in.
    const Node* inside = findInnermostNode(const_cast<Node*>(code.root), start > 0 ? start - 1 : 0);
    const sema::MessageInfo* message = nullptr;
    for (const Node* node = inside; node != nullptr && message == nullptr; node = node->parent) {
        if (node->kind != NodeKind::messageDecl) {
            continue;
        }
        for (const auto& candidate : model.messages) {
            if (candidate->decl == node) {
                message = candidate.get();
            }
        }
    }

    uint32_t before = start;
    while (before > 0 && (text[before - 1] == ' ' || text[before - 1] == '\t')) {
        --before;
    }
    bool named = false;
    const sema::FieldInfo* locked = nullptr;
    const bool sameStatement = before < start && before > 0 && text[before - 1] != ';';
    std::vector<const sema::Type*> known;
    const sema::Type* receiver = sameStatement ? typeEndingAt(session, before, named, locked, known) : nullptr;
    if (receiver != nullptr) {
        const bool classSide = named || receiver->kind == sema::TypeKind::meta;
        const sema::Type* type = receiver->kind == sema::TypeKind::meta && receiver->instance != nullptr ? receiver->instance : receiver;
        result.receiver = sema::typeName(type);
        const auto addBuiltin = [&](const std::vector<const sema::BuiltinMessage*>& messages) {
            for (const sema::BuiltinMessage* message : messages) {
                if (message->hosting != sema::Hosting::any && (message->hosting == sema::Hosting::freestanding) != freestanding) {
                    continue;
                }
                if (message->receiverEnds != nullptr && !std::string_view(text).substr(0, before).ends_with(message->receiverEnds)) {
                    continue;
                }
                const std::string answer = sema::resultType(*message, type);
                add(message->selector, "message", sema::typeName(type) + ">>" + message->selector + (answer.empty() ? "" : " -> " + answer));
            }
        };
        if (locked != nullptr) {
            addBuiltin(sema::builtinMessagesOf(*locked));
            sortItems();
            return result;
        }
        const bool classValue = sema::isClassValue(type);
        const sema::ClassInfo* info = classValue ? type->inner->classInfo : type->classInfo;
        if (info != nullptr) {
            const std::string_view sent = std::string_view(text).substr(0, before);
            const auto endsWithWord = [&](std::string_view word) {
                return sent.ends_with(word) && (sent.size() == word.size() || !isWord(sent[sent.size() - word.size() - 1]));
            };
            const bool onSelf = endsWithWord("self") || endsWithWord("super");
            const sema::ClassInfo* codeClass = message != nullptr ? message->owner : nullptr;
            std::vector<const sema::ClassInfo*> classes;
            for (const sema::ClassInfo* c = info; c != nullptr; c = c->superclass) {
                classes.push_back(c);
            }
            for (const sema::ClassInfo* protocol : info->conformedProtocols()) {
                classes.push_back(protocol);
            }
            for (const sema::Type* each : known) {
                if (each->classInfo != info) {
                    classes.push_back(each->classInfo);
                    const std::vector<const sema::ClassInfo*> refined = each->classInfo->conformedProtocols();
                    classes.insert(classes.end(), refined.begin(), refined.end());
                }
            }
            for (const sema::ClassInfo* c : classes) {
                if (classSide || classValue) {
                    for (const auto& [selector, offered] : c->classMethods) {
                        const bool allowed = !offered->isPrivate || sema::canUsePrivate(codeClass, offered->owner, true);
                        // C functions belong to the class by name.
                        if (allowed && info->lookupClassSide(selector) == offered && (classSide || offered->self != nullptr)) {
                            add(selector, "message", messageDetail(c->name, offered));
                        }
                    }
                    continue;
                }
                for (const sema::MessageInfo* offered : c->methodList) {
                    if (!offered->isPrivate || sema::canSendPrivate(codeClass, offered, info, onSelf)) {
                        add(offered->selector, "message", messageDetail(c->name, offered));
                    }
                }
            }
        }
        if (classSide && type->enumInfo != nullptr) {
            for (const sema::EnumMemberInfo& member : type->enumInfo->members) {
                add(member.name, "member", type->enumInfo->name);
            }
        }
        if (const auto blank = model.blankMessages.find(type); blank != model.blankMessages.end() && !classSide) {
            for (const auto& required : blank->second) {
                const bool answers = required.result != nullptr && required.result->kind != sema::TypeKind::voidType;
                add(required.decl->selector, "message", sema::typeName(type) + ">>" + required.decl->selector + (answers ? " -> " + sema::typeName(required.result) : ""));
            }
        }
        for (const auto& extension : model.extensions) {
            if (extension->type != type || extension->isFromArguments) {
                continue;   // one made for some arguments' types is offered as it's written, below
            }
            for (const sema::MessageInfo* each : extension->messageList) {
                const bool instance = extension->methods.count(each->selector) > 0;
                if (instance != classSide && !model.isFromCore(each->origin)) {   // offered below, sent or not
                    add(each->selector, "message", messageDetail(sema::typeName(type), each));
                }
            }
        }
        if (const auto offers = model.genericOffers.find(type); offers != model.genericOffers.end()) {
            for (const MessageDecl* each : offers->second) {
                if (hasAttribute(each, "static") == classSide) {
                    const std::string answer = textOf(unitText(session, each), each->returnType);
                    add(each->selector, "message", sema::typeName(type) + ">>" + each->selector + (answer.empty() ? "" : " -> " + answer));
                }
            }
        }
        if (!classSide || type->enumInfo == nullptr) {   // an enum's name offers its members
            addBuiltin(sema::builtinMessagesOf(type, classSide));
            for (const sema::MessageInfo* declared : model.coreMessagesOf(type, classSide)) {
                if (isWord(declared->selector.front())) {   // not `+`
                    add(declared->selector, "message", messageDetail(sema::typeName(type), declared, sema::coreResult(type, declared)));
                }
            }
            for (const MessageDecl* declared : model.coreGenericMessagesOf(type, classSide)) {
                add(declared->selector, "message", sema::typeName(type) + ">>" + declared->selector);
            }
        }
        if (!classSide && sema::isBlock(type) && !type->labels.empty()) {
            std::string selector;
            for (const std::string& label : type->labels) {
                selector += label + ":";
            }
            add(selector, "message", sema::typeName(type) + ">>" + selector);
        }
    }
    else {
        // Its parameters and the locals declared before the position.
        const auto addLocal = [&](const sema::LocalInfo* local) {
            if (local->decl == nullptr || local->decl->range.begin < start) {
                add(local->name, local->isParameter ? "parameter" : "local", sema::typeName(local->type));
            }
        };
        if (message != nullptr) {
            for (const sema::LocalInfo* local : message->params) {
                addLocal(local);
            }
            for (const sema::LocalInfo* local : message->locals) {
                addLocal(local);
            }
            for (const auto& block : model.blockInfos) {
                // Not one in another copy of the same generic code, nor in an interface.
                const bool isHere = block->node != nullptr && block->node->range.copy == message->decl->range.copy && contains(block->node->range, start);
                if (isHere && rootOf(block->node) == session.unit()) {
                    for (const sema::LocalInfo* local : block->params) {
                        addLocal(local);
                    }
                    for (const sema::LocalInfo* local : block->locals) {
                        addLocal(local);
                    }
                }
            }
            for (const sema::ClassInfo* c = message->owner; c != nullptr; c = c->superclass) {
                for (const sema::FieldInfo& field : c->fields) {
                    add(field.name, "field", sema::typeName(field.type));
                }
            }
            if (message->owner != nullptr && message->isInstance) {
                add("self", "local", message->owner->name);
                if (message->owner->superclass != nullptr) {
                    add("super", "local", message->owner->superclass->name);
                }
            }
        }
        for (const sema::MessageInfo* own : model.program.messages) {
            add(own->selector, "message", messageDetail("", own));
        }
        for (const Node* node = inside; node != nullptr; node = node->parent) {
            for (const Node* each : node->kind == NodeKind::genericDecl ? static_cast<const GenericDecl*>(node)->params : std::vector<Node*>{}) {
                auto param = static_cast<const GenericParam*>(each);
                add(param->name, param->valueType == nullptr ? "type" : "parameter", textOf(text, param->valueType));
            }
        }
        const std::function<void(const std::vector<Node*>&, bool)> addGenerics = [&](const std::vector<Node*>& items, bool isGeneric) {
            for (const Node* node : items) {
                if (auto section = nodeCast<UnitSection>(node)) {
                    addGenerics(section->items, false);
                }
                else if (auto block = nodeCast<GenericDecl>(node)) {
                    addGenerics(block->items, true);
                }
                else if (const std::string_view name = typeNameOf(node); !name.empty() && isGeneric) {
                    const SourceRange blanks = nameRangeOf(node->parent);
                    add(std::string(name), kindOf(node),
                        "generic [" + std::string(unitText(session, node).substr(blanks.begin, blanks.end - blanks.begin)) + "]");
                }
            }
        };
        addGenerics(session.unit()->items, false);
        for (const auto& module : model.modules) {
            if (module->parsed != nullptr && module->parsed->unit != nullptr) {
                addGenerics(module->parsed->unit->items, false);
            }
        }
        for (const auto& c : model.classes) {
            if (c->decl != nullptr && writtenClass(c.get()) == c->decl) {
                add(c->name, c->isProtocol ? "protocol" : "class", c->superclass != nullptr ? c->superclass->name : "");
            }
        }
        for (const auto& record : model.records) {
            if (!record->name.empty() && writtenType(record->origin, record->decl) == record->decl) {
                add(record->name, "record", "");
            }
        }
        for (const auto& e : model.enums) {
            if (e->decl != nullptr && writtenType(e->origin, e->decl) == e->decl) {
                add(e->name, "enum", "");
            }
        }
        for (const auto& module : model.modules) {
            add(module->name, "module", module->version);
        }
        for (const std::string& name : sema::builtinReceiverNames(freestanding)) {
            add(name, "type", "");
        }
        if (model.core != nullptr) {
            for (const auto& [type, declared] : model.core->types) {
                if (!declared.classMethods.empty()) {
                    add(type->name, "type", "");
                }
            }
        }
    }
    sortItems();
    return result;
}

std::optional<Hover> Workspace::hover(const std::string& path, Position position)
{
    query::Session& session = impl_->analyzed(impl_->document(path));
    std::optional<uint32_t> offset = offsetOf(session.file(), position);
    if (!offset) {
        return std::nullopt;
    }
    Resolver resolver(session);
    std::optional<Target> target = resolver.resolve(*offset);
    if (!target || target->text.empty()) {
        target = resolver.typeAt(*offset);
    }
    if (!target || target->text.empty()) {
        return std::nullopt;
    }
    return Hover{rangeIn(session.file(), target->at), target->text};
}

}
