#include "workspace.h"

#include "ast/ast.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <type_traits>

namespace bob::serve {

namespace {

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

bool contains(SourceRange range, uint32_t offset)
{
    return offset >= range.begin && offset < range.end;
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

// What a name in the source stands for.
struct Target {
    const Node* decl = nullptr;
    // Where the name was found (for hover's range).
    SourceRange at;
    std::string text;
    // The declaration's name, when nameRangeOf(decl) isn't it.
    std::optional<SourceRange> declName;
};

class Resolver {
public:
    Resolver(const query::Session& session) : session_(session), model_(session.model()) {}

    std::optional<Target> resolve(uint32_t offset) const
    {
        Node* root = const_cast<Unit*>(session_.unit());
        if (root == nullptr) {
            return std::nullopt;
        }
        for (uint32_t at : {offset, offset > 0 ? offset - 1 : offset}) {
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
    std::optional<Target> typeAt(uint32_t offset) const
    {
        Node* root = const_cast<Unit*>(session_.unit());
        for (const Node* node = findInnermostNode(root, offset); node != nullptr; node = node->parent) {
            auto found = model_.expressionTypes.find(node->id);
            if (found != model_.expressionTypes.end() && found->second != nullptr) {
                return Target{nullptr, node->range, "type " + sema::typeName(found->second)};
            }
        }
        return std::nullopt;
    }

private:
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
            return namedType(lastSegment(static_cast<const TypeName*>(node)->name), node->range);
        case NodeKind::fieldAccess: {
            auto access = static_cast<const FieldAccess*>(node);
            if (contains(access->fieldRange, offset)) {
                if (const sema::FieldInfo* field = lookup(model_.fieldRefs, node->id)) {
                    return fieldTarget(field, access->fieldRange);
                }
            }
            return std::nullopt;
        }
        case NodeKind::unarySend:
        case NodeKind::binarySend:
        case NodeKind::keywordSend:
            return resolveSend(node, offset);
        default:
            break;
        }
        if (isDeclaration(node) && contains(nameRangeOf(node), offset)) {
            return resolveDeclaration(node);
        }
        return std::nullopt;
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
        auto found = model_.sends.find(node->id);
        if (found == model_.sends.end()) {
            return std::nullopt;
        }
        const sema::SendInfo& send = found->second;
        SourceRange at = selectorAt(node, offset);
        std::string dispatch = query::sendKindName(send.kind);
        if (send.slot >= 0) {
            dispatch += ", slot " + std::to_string(send.slot);
        }
        std::optional<Target> target;
        if (send.target != nullptr) {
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
        if (const sema::LocalInfo* local = lookup(model_.localRefs, node->id)) {
            return localTarget(local, node->range);
        }
        if (const sema::FieldInfo* field = lookup(model_.fieldRefs, node->id)) {
            return fieldTarget(field, node->range);
        }
        if (const sema::FieldInfo* field = lookup(model_.selfFieldRefs, node->id)) {
            return fieldTarget(field, node->range);
        }
        if (const sema::ConstantInfo* constant = lookup(model_.constantRefs, node->id)) {
            std::string text = "constant " + constant->name;
            if (constant->type != nullptr) {
                text += ": " + sema::typeName(constant->type);
            }
            return Target{constant->decl, node->range, text};
        }
        return namedType(name, node->range);
    }

    std::optional<Target> resolveDeclaration(const Node* node) const
    {
        SourceRange at = nameRangeOf(node);
        for (const auto& message : model_.messages) {
            if (message->decl == node) {
                return messageTarget(message.get(), at);
            }
        }
        for (const auto& info : model_.classes) {
            if (info->decl == node) {
                return classTarget(info.get(), at);
            }
        }
        for (const auto& local : model_.locals) {
            if (local->decl == node) {
                return localTarget(local.get(), at);
            }
        }
        if (auto field = nodeCast<FieldDecl>(node)) {
            for (const auto& info : model_.classes) {
                for (const sema::FieldInfo& candidate : info->fields) {
                    if (candidate.decl == field) {
                        return fieldTarget(&candidate, at);
                    }
                }
            }
            for (const auto& record : model_.records) {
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
            for (const auto& info : model_.classes) {
                if (info->name == name && (info->origin.module == nullptr) == own && info->decl != nullptr) {
                    return classTarget(info.get(), at);
                }
            }
            for (const auto& info : model_.records) {
                if (info->name == name && (info->origin.module == nullptr) == own && info->decl != nullptr) {
                    return Target{info->decl, at, "record " + info->name};
                }
            }
            for (const auto& info : model_.enums) {
                if (info->name == name && (info->origin.module == nullptr) == own && info->decl != nullptr) {
                    return Target{info->decl, at, "enum " + info->name};
                }
            }
            for (const auto& info : model_.namedTypes) {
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
        return "";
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
        if (message->origin.module != nullptr) {
            text += "\nfrom " + message->origin.module->name;
        }
        return Target{message->decl, at, text};
    }

    Target classTarget(const sema::ClassInfo* info, SourceRange at) const
    {
        std::string text = (info->isProtocol ? "protocol " : "class ") + info->name;
        if (info->superclass != nullptr) {
            text += " : " + info->superclass->name;
        }
        if (info->origin.module != nullptr) {
            text += "\nfrom " + info->origin.module->name;
        }
        return Target{info->decl, at, text};
    }

    Target fieldTarget(const sema::FieldInfo* field, SourceRange at) const
    {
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
        for (const auto& [id, context] : model_.blockContexts) {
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
    const sema::SemanticModel& model_;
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
        OutlineItem group = item(file, node, "section", n->visibility == Visibility::privateScope ? "private" : "public", "");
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

std::string Workspace::keyOf(const std::string& path)
{
    std::string key = path;
    for (char& c : key) {
        if (c == '/') {
            c = '\\';
        }
        else {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return key;
}

void Workspace::open(const std::string& path, std::string text, int64_t version, std::optional<Options> options)
{
    Document& document = documents_[keyOf(path)];
    document = Document{};
    document.path = path;
    document.text = std::move(text);
    document.version = version;
    document.options = options ? std::move(*options) : defaults_;
}

bool Workspace::change(const std::string& path, std::string text, int64_t version)
{
    auto found = documents_.find(keyOf(path));
    if (found == documents_.end()) {
        return false;
    }
    found->second.text = std::move(text);
    found->second.version = version;
    found->second.session.reset();
    found->second.interfaces.clear();
    return true;
}

bool Workspace::close(const std::string& path)
{
    return documents_.erase(keyOf(path)) > 0;
}

bool Workspace::isOpen(const std::string& path) const
{
    return documents_.count(keyOf(path)) > 0;
}

Workspace::Document& Workspace::document(const std::string& path)
{
    auto found = documents_.find(keyOf(path));
    if (found == documents_.end()) {
        throw std::out_of_range("Workspace: '" + path + "' isn't open");
    }
    return found->second;
}

const Workspace::Document& Workspace::document(const std::string& path) const
{
    auto found = documents_.find(keyOf(path));
    if (found == documents_.end()) {
        throw std::out_of_range("Workspace: '" + path + "' isn't open");
    }
    return found->second;
}

int64_t Workspace::version(const std::string& path) const
{
    return document(path).version;
}

query::Session& Workspace::analyzed(Document& document)
{
    if (document.session == nullptr) {
        sema::AnalyzeOptions options;
        size_t slash = document.path.find_last_of("/\\");
        options.modulePaths.push_back(slash == std::string::npos ? "." : document.path.substr(0, slash));
        options.modulePaths.insert(options.modulePaths.end(), document.options.modulePaths.begin(), document.options.modulePaths.end());
        sema::parseReflectLevel(document.options.reflectMax, options.reflectMax);
        options.freestanding = document.options.profile == "freestanding" || document.options.profile == "uefi";
        options.entrySymbol = document.options.entry;
        if (document.options.profile == "uefi" && options.entrySymbol.empty()) {
            options.entrySymbol = "efi_main";
        }
        options.contractsOff = document.options.contractsOff;
        options.errorTraces = true;
        document.session = query::Session::analyzeSource(document.text, document.path, std::move(options));
        document.interfaces.clear();
    }
    return *document.session;
}

std::shared_ptr<const query::Session> Workspace::session(const std::string& path)
{
    Document& doc = document(path);
    analyzed(doc);
    return doc.session;
}

std::vector<Problem> Workspace::diagnostics(const std::string& path)
{
    query::Session& session = analyzed(document(path));
    std::vector<Problem> result;
    for (const Diagnostic& diagnostic : session.diagnostics().diagnostics()) {
        Problem problem;
        problem.range = rangeIn(session.file(), diagnostic.range);
        problem.severity = diagnostic.severity;
        problem.code = diagnostic.code;
        problem.message = diagnostic.message;
        for (const FixIt& fix : diagnostic.fixIts) {
            problem.fixes.push_back(Fix{rangeIn(session.file(), fix.range), fix.replacement});
        }
        result.push_back(std::move(problem));
    }
    return result;
}

std::vector<OutlineItem> Workspace::outline(const std::string& path)
{
    query::Session& session = analyzed(document(path));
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
    Document& doc = document(path);
    query::Session& session = analyzed(doc);
    std::vector<Location> result;
    std::optional<uint32_t> offset = offsetOf(session.file(), position);
    if (!offset) {
        return result;
    }
    std::optional<Target> target = Resolver(session).resolve(*offset);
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
    for (const auto& module : session.model().modules) {
        if (module->parsed != nullptr && module->parsed->unit == root) {
            std::unique_ptr<SourceFile>& file = doc.interfaces[module->interfacePath];
            if (file == nullptr) {
                file = std::make_unique<SourceFile>(module->interfacePath, module->text);
            }
            result.push_back(Location{module->interfacePath, rangeIn(*file, nameRangeOf(target->decl))});
            break;
        }
    }
    return result;
}

std::optional<Hover> Workspace::hover(const std::string& path, Position position)
{
    query::Session& session = analyzed(document(path));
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
