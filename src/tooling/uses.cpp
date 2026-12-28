#include "uses.h"

#include "ast/ast.h"
#include "sourceText.h"

#include <algorithm>
#include <numeric>
#include <optional>
#include <set>

namespace bob::tooling {

using namespace bob::ast;

namespace {

const Unit* rootOf(const Node* node)
{
    while (node->parent != nullptr) {
        node = node->parent;
    }
    return nodeCast<Unit>(node);
}

SemanticToken meaningOf(SemanticKind kind)
{
    SemanticToken meaning;
    meaning.kind = kind;
    return meaning;
}

std::string fieldOf(const std::string& accessor)
{
    const size_t end = accessor.find(':');
    return accessor.substr(0, end);
}

}

std::vector<const Node*> blockCode(const query::Session& session)
{
    std::vector<const Node*> trees;
    if (session.model().blockModel == nullptr) {
        return trees;
    }
    for (const auto& copy : session.model().blockModel->genericCopies) {
        if (copy->isOwn) {
            trees.push_back(copy->tree);
            trees.insert(trees.end(), copy->requirements.begin(), copy->requirements.end());
        }
    }
    return trees;
}

AnalyzedCode codeAt(const query::Session& session, uint32_t offset)
{
    for (const Node* tree : blockCode(session)) {
        if (offset >= tree->range.begin && offset < tree->range.end) {
            return {session.model().blockModel.get(), tree};
        }
    }
    return {&session.model(), session.unit()};
}

const Node* writtenType(const sema::Origin& origin, const Node* decl)
{
    return origin.copy != nullptr && origin.copy->tree == decl && origin.copy->pattern != nullptr ? origin.copy->pattern : decl;
}

const Node* writtenClass(const sema::ClassInfo* info)
{
    return writtenType(info->origin, info->decl);
}

std::string_view typeNameOf(const Node* decl)
{
    if (auto cls = nodeCast<ClassDecl>(decl)) {
        return cls->name;
    }
    if (auto record = nodeCast<RecordDecl>(decl)) {
        return record->name;
    }
    auto enumeration = nodeCast<EnumDecl>(decl);
    return enumeration != nullptr ? std::string_view(enumeration->name) : std::string_view{};
}

class UseCollector {
public:
    explicit UseCollector(const query::Session& session) : session_(session), model_(&session.model()), text_(session.file().text())
    {
        if (session_.unit() == nullptr || session_.hasSyntaxError()) {
            return;
        }
        units_[session_.unit()] = {"", text_};
        addModel(session.model());
        if (session.model().blockModel != nullptr) {
            addModel(*session.model().blockModel);
        }
        for (const auto& module : model_->modules) {
            std::vector<std::string>& dependencies = index_.modules[module->name];
            for (const auto& [name, fingerprint] : module->dependencies) {
                dependencies.push_back(name);
            }
            index_.interfacePaths[module->name] = module->interfacePath;
        }
    }

    std::optional<UseIndex::Symbol> symbolFor(const Node* decl)
    {
        const std::optional<uint32_t> id = symbolOf(decl);
        return id ? std::optional<UseIndex::Symbol>(index_.symbols[*id]) : std::nullopt;
    }

    UseIndex collect()
    {
        if (session_.unit() == nullptr || session_.hasSyntaxError()) {
            return std::move(index_);
        }
        const sema::SemanticModel* const blocks = model_->blockModel.get();
        findAbstract(*model_);
        if (blocks != nullptr) {
            findAbstract(*blocks);
        }
        nameUnit();
        linkMessages();
        linkRequirements();
        if (blocks != nullptr) {
            model_ = blocks;
            linkMessages();
            linkRequirements();
            model_ = &session_.model();
        }
        for (const auto& constant : model_->constants) {
            if (constant->decl != nullptr && constant->origin.module == nullptr) {
                add(symbolOf(constant->decl), ReferenceKind::declaration, {startOf(constant->nameRange, constant->name)});
            }
        }
        for (const auto& variable : model_->threadLocals) {
            add(symbolOf(variable->decl), ReferenceKind::declaration, {startOf(variable->nameRange, variable->name)});
        }
        for (const auto& executor : model_->executors) {
            if (executor->origin.module == nullptr) {
                add(symbolOf(executor->decl), ReferenceKind::declaration, {executor->nameRange});
            }
        }
        for (const auto& [id, context] : model_->blockContexts) {
            for (const sema::LocalInfo* local : context.locals) {
                addLocal(local, local->nameRange, false);
            }
        }
        // A list, not recursion: an expression can be a thousand operations high.
        std::set<std::pair<uint32_t, uint32_t>> inBlocks;
        for (const Node* tree : blockCode(session_)) {
            inBlocks.insert({tree->range.begin, tree->range.end});
        }
        visitAll(session_.unit(), inBlocks);
        if (blocks != nullptr) {
            model_ = blocks;
            for (const Node* tree : blockCode(session_)) {
                visitAll(tree, {});
            }
            model_ = &session_.model();
        }
        // Of two names at one place (`msg at: (int32)` names the message's part and the parameter) the longer is first.
        std::stable_sort(index_.uses.begin(), index_.uses.end(), [](const UseIndex::Use& a, const UseIndex::Use& b) {
            const SourceRange& first = a.parts.front();
            const SourceRange& second = b.parts.front();
            return first.begin != second.begin ? first.begin < second.begin : first.end > second.end;
        });
        return std::move(index_);
    }

private:
    void addModel(const sema::SemanticModel& model)
    {
        for (const auto& module : model.modules) {
            if (module->parsed != nullptr && module->parsed->unit != nullptr) {
                units_[module->parsed->unit] = {module->name, module->text};
            }
        }
        for (const auto& copy : model.genericCopies) {
            if (copy->pattern != nullptr) {
                patterns_[copy->tree] = copy->pattern;
            }
        }
    }

    void findAbstract(const sema::SemanticModel& model)
    {
        for (const auto& message : model.messages) {
            if (message->isRequired && message->decl != nullptr) {
                abstract_.insert(message->decl);
            }
        }
        for (const auto& info : model.classes) {
            if (!info->isProtocol && info->decl != nullptr && info->isAbstract()) {
                abstract_.insert({info->decl, writtenClass(info.get())});
            }
        }
    }

    SemanticToken meaningOfDeclaration(const Node* decl) const
    {
        SemanticToken meaning;
        meaning.isAbstract = abstract_.count(decl) != 0;
        switch (decl->kind) {
        case NodeKind::classDecl:
            meaning.kind = hasAttribute(decl, "protocol") ? SemanticKind::protocol : SemanticKind::classType;
            break;
        case NodeKind::recordDecl:
            meaning.kind = SemanticKind::record;
            break;
        case NodeKind::enumDecl:
            meaning.kind = SemanticKind::enumType;
            break;
        case NodeKind::enumMember:
            meaning.kind = SemanticKind::enumCase;
            break;
        case NodeKind::typeAliasDecl:
            meaning.kind = hasAttribute(decl, "alias") ? SemanticKind::alias : SemanticKind::distinctType;
            break;
        case NodeKind::messageDecl: {
            const Node* around = ownerOf(decl);
            meaning.kind = around != nullptr && isStatic(decl) ? SemanticKind::classMessage : SemanticKind::message;
            meaning.isMutating = hasAttribute(decl, "mutating");
            meaning.isAbstract = meaning.isAbstract || (around != nullptr && around->kind == NodeKind::requiresDecl);
            break;
        }
        case NodeKind::fieldDecl: {
            auto group = nodeCast<FieldGroup>(decl->parent);
            meaning.kind = SemanticKind::field;
            meaning.isReadonly = group != nullptr && group->visibility == Visibility::readableScope;
            break;
        }
        default:
            // In a generic block's code a blank is an alias of its type, or a constant.
            if (decl->kind == NodeKind::genericParam && static_cast<const GenericParam*>(decl)->valueType == nullptr) {
                meaning.kind = SemanticKind::alias;
                break;
            }
            // Constants, executors and the unit's variables.
            meaning.kind = hasAttribute(decl, "threadLocal") ? SemanticKind::field : SemanticKind::constant;
            meaning.isReadonly = meaning.kind == SemanticKind::constant;
            break;
        }
        return meaning;
    }

    void addPlain(SourceRange range, SemanticToken meaning)
    {
        if (range.begin < range.end) {
            index_.names.push_back({range, meaning});
        }
    }

    // `net.http`: a range for each of its pieces, or none when it isn't written in one go.
    std::vector<SourceRange> segmentsOf(uint32_t begin, const std::string& path) const
    {
        std::vector<SourceRange> segments;
        if (text_.substr(begin, path.size()) != path) {
            return segments;
        }
        size_t start = 0;
        for (size_t dot = path.find('.'); ; dot = path.find('.', start)) {
            const size_t end = dot == std::string::npos ? path.size() : dot;
            segments.push_back({begin + static_cast<uint32_t>(start), begin + static_cast<uint32_t>(end)});
            if (dot == std::string::npos) {
                return segments;
            }
            start = dot + 1;
        }
    }

    // How many of a path's segments name a module; the others are namespaces. As Analyzer::resolveSpacePath looks them up.
    size_t moduleSegments(const std::string& path, const Node* at) const
    {
        const Unit* const unit = session_.unit();
        const std::string first = path.substr(0, path.find('.'));
        for (const Use* use : unit->uses) {
            if (use != at && !use->alias.empty() && use->alias == first) {
                return namesModule(use->path) ? 1 : 0;
            }
        }
        std::vector<std::string> around;
        for (const Node* node = at->parent; node != nullptr; node = node->parent) {
            if (auto space = nodeCast<NamespaceDecl>(node)) {
                around.insert(around.begin(), space->name + ".");
            }
        }
        for (;;) {
            if (spaces_.count(std::accumulate(around.begin(), around.end(), std::string()) + first) != 0) {
                return 0;
            }
            if (around.empty()) {
                break;
            }
            around.pop_back();
        }
        size_t end = path.size();
        while (end != std::string::npos) {
            if (namesModule(path.substr(0, end))) {
                return 1 + static_cast<size_t>(std::count(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(end), '.'));
            }
            end = end == 0 ? std::string::npos : path.rfind('.', end - 1);
        }
        return 0;
    }

    bool namesModule(const std::string& path) const { return session_.model().moduleNamed(path) != nullptr; }

    void addPath(const std::vector<SourceRange>& segments, const std::string& path, const Node* at)
    {
        const size_t modules = moduleSegments(path, at);
        for (size_t i = 0; i < segments.size(); ++i) {
            addPlain(segments[i], meaningOf(i < modules ? SemanticKind::module : SemanticKind::nameSpace));
        }
    }

    // `a.b` in front of the name that `access` ends with.
    void addQualifier(const FieldAccess* access)
    {
        std::vector<SourceRange> segments;
        std::string path;
        const Node* node = access->receiver;
        for (auto outer = nodeCast<FieldAccess>(node); outer != nullptr; outer = nodeCast<FieldAccess>(node)) {
            segments.insert(segments.begin(), outer->fieldRange);
            path = "." + outer->field + path;
            node = outer->receiver;
        }
        if (auto first = nodeCast<Identifier>(node)) {
            segments.insert(segments.begin(), first->range);
            addPath(segments, first->name + path, access);
        }
    }

    void nameUnit()
    {
        const Unit* const unit = session_.unit();
        SemanticToken declared = meaningOf(SemanticKind::module);
        declared.isDeclaration = true;
        for (const SourceRange& segment : segmentsOf(unit->nameRange.begin, unit->name)) {
            addPlain(segment, declared);
        }
        for (const Import* import : unit->imports) {
            for (const SourceRange& segment : namesModule(import->name) ? segmentsOf(import->nameRange.begin, import->name) : std::vector<SourceRange>{}) {
                addPlain(segment, meaningOf(SemanticKind::module));
            }
        }
        std::vector<const std::vector<Node*>*> pending{&unit->items};
        while (!pending.empty()) {
            const std::vector<Node*>& items = *pending.back();
            pending.pop_back();
            for (const Node* item : items) {
                if (auto section = nodeCast<UnitSection>(item)) {
                    pending.push_back(&section->items);
                }
                if (auto space = nodeCast<NamespaceDecl>(item)) {
                    const std::string path = inNamespace(space, space->name);
                    for (size_t dot = path.find('.'); dot != std::string::npos; dot = path.find('.', dot + 1)) {
                        spaces_.insert(path.substr(0, dot));
                    }
                    spaces_.insert(path);
                    pending.push_back(&space->items);
                }
            }
        }
    }

    // `apart`: the generic items that are looked at in copies of their own.
    void visitAll(const Node* root, const std::set<std::pair<uint32_t, uint32_t>>& apart)
    {
        std::vector<const Node*> pending{root};
        while (!pending.empty()) {
            const Node* node = pending.back();
            pending.pop_back();
            if (node->parent != nullptr && node->parent->kind == NodeKind::genericDecl && apart.count({node->range.begin, node->range.end}) != 0) {
                continue;
            }
            visit(node);
            for (const ChildRef& child : childrenOf(node)) {
                pending.push_back(child.node);
            }
        }
    }

    static SourceRange startOf(SourceRange range, const std::string& name)
    {
        return {range.begin, range.begin + static_cast<uint32_t>(name.size())};
    }

    // `Socket` in `io.net.Socket`.
    static SourceRange lastSegment(SourceRange range, const std::string& name)
    {
        const size_t dot = name.find_last_of('.');
        const size_t size = dot == std::string::npos ? name.size() : name.size() - dot - 1;
        return {range.end - static_cast<uint32_t>(size), range.end};
    }

    uint32_t symbol(const std::string& module, std::string name, bool shared, const Node* decl = nullptr)
    {
        const auto [found, added] = index_.byKey.emplace(UseIndex::keyOf(module, name), static_cast<uint32_t>(index_.symbols.size()));
        if (added) {
            index_.symbols.push_back(UseIndex::Symbol{module, std::move(name), shared || !module.empty(), decl, decl != nullptr ? meaningOfDeclaration(decl) : SemanticToken{}});
        }
        return found->second;
    }

    void add(std::optional<uint32_t> symbol, ReferenceKind kind, std::vector<SourceRange> parts, bool implied = false)
    {
        if (symbol && !parts.empty()) {
            index_.uses.push_back(UseIndex::Use{*symbol, kind, implied, std::move(parts)});
        }
    }

    void link(std::optional<uint32_t> a, std::optional<uint32_t> b)
    {
        if (!a || !b || *a == *b) {
            return;
        }
        std::vector<uint32_t>& known = index_.links[*a];
        if (std::find(known.begin(), known.end(), *b) == known.end()) {
            known.push_back(*b);
            index_.links[*b].push_back(*a);
        }
    }

    static bool isStatic(const Node* message)
    {
        return std::any_of(message->attributes.begin(), message->attributes.end(),
                           [](const Attribute* attribute) { return attribute->name == "static" || attribute->name == "extern"; });
    }

    // The declaration around a member: its class, record, enum or `extends`; null for a unit's own.
    static const Node* ownerOf(const Node* member)
    {
        for (const Node* node = member->parent; node != nullptr; node = node->parent) {
            switch (node->kind) {
            case NodeKind::classDecl:
            case NodeKind::recordDecl:
            case NodeKind::enumDecl:
            case NodeKind::extendsDecl:
            case NodeKind::requiresDecl:
                return node;
            default:
                break;
            }
        }
        return nullptr;
    }

    static bool isShared(const Node* node)
    {
        for (; node != nullptr; node = node->parent) {
            if (auto group = nodeCast<FieldGroup>(node); group != nullptr && group->visibility == Visibility::privateScope) {
                return false;
            }
            if (auto section = nodeCast<UnitSection>(node)) {
                return section->isInterface;
            }
        }
        return false;
    }

    static std::string inNamespace(const Node* node, std::string name)
    {
        for (node = node->parent; node != nullptr; node = node->parent) {
            if (auto space = nodeCast<NamespaceDecl>(node)) {
                name = space->name + "." + name;
            }
        }
        return name;
    }

    // `extends array of: T` as written, which only a generic block can say.
    std::string writtenTarget(const ExtendsDecl* extends) const
    {
        const auto unit = units_.find(rootOf(extends));
        const SourceRange range = extends->target->range;
        return unit != units_.end() && range.end <= unit->second.text.size() ? "extends " + std::string(unit->second.text.substr(range.begin, range.end - range.begin)) : "";
    }

    // A generic block has no name: its first item, which nothing else in the unit is called, stands for it.
    std::string blankPath(const GenericDecl* block, const std::string& blank) const
    {
        std::string first;
        for (const Node* item : block->items) {
            if (const std::string_view name = typeNameOf(item); !name.empty()) {
                first = name;
                break;
            }
            if (auto extends = nodeCast<ExtendsDecl>(item)) {
                auto message = nodeCast<MessageDecl>(extends->members.empty() ? nullptr : extends->members.front());
                first = writtenTarget(extends) + (message != nullptr ? "." + message->selector : "");
                break;
            }
        }
        return "generic " + first + "#" + blank;
    }

    // A type's or constant's path in its unit.
    std::string pathOf(const Node* decl) const
    {
        if (const std::string_view name = typeNameOf(decl); !name.empty()) {
            const auto pattern = patterns_.find(decl);
            return inNamespace(decl, std::string(pattern != patterns_.end() ? typeNameOf(pattern->second) : name));
        }
        if (auto n = nodeCast<GenericParam>(decl)) {
            return blankPath(static_cast<const GenericDecl*>(decl->parent), n->name);
        }
        if (auto n = nodeCast<RequiresDecl>(decl)) {
            return blankPath(static_cast<const GenericDecl*>(decl->parent), n->param);
        }
        if (auto n = nodeCast<TypeAliasDecl>(decl)) {
            return inNamespace(decl, n->name);
        }
        if (auto n = nodeCast<VariableDecl>(decl)) {
            return inNamespace(decl, n->name);
        }
        if (auto n = nodeCast<Assignment>(decl)) {
            if (auto target = nodeCast<Identifier>(n->target)) {
                return inNamespace(decl, target->name);
            }
        }
        if (auto n = nodeCast<ExpressionStmt>(decl)) {   // `@[executor] ui;`
            if (auto name = nodeCast<Identifier>(n->expression)) {
                return inNamespace(decl, name->name);
            }
        }
        return {};
    }

    const Node* declarationOf(const sema::Type* type) const
    {
        if (type->classInfo != nullptr) {
            return type->classInfo->decl;
        }
        if (type->record != nullptr) {
            return type->record->decl;
        }
        for (const auto& named : model_->namedTypes) {
            if (named->type == type && !named->isAlias) {
                return named->decl;
            }
        }
        return type->enumInfo != nullptr ? type->enumInfo->decl : nullptr;
    }

    struct Owner {
        std::string path;
        bool shared = false;
    };

    // What `extends T { }` adds to: T itself when it is a class of the same unit, else this unit's extension of T.
    Owner extended(const ExtendsDecl* extends, const Unit* unit) const
    {
        const auto found = extends->target != nullptr ? model_->typeNodes.find(extends->target->id) : model_->typeNodes.end();
        const sema::Type* type = found != model_->typeNodes.end() ? sema::canonical(found->second) : nullptr;
        Owner owner{"extends ", isShared(extends)};
        if (extends->parent != nullptr && extends->parent->kind == NodeKind::genericDecl) {
            return {writtenTarget(extends), owner.shared};
        }
        if (type == nullptr || type->kind == sema::TypeKind::error) {
            auto name = nodeCast<TypeName>(extends->target);
            owner.path += name != nullptr ? name->name : std::string();
            return owner;
        }
        const Node* decl = declarationOf(type);
        const Unit* home = decl != nullptr ? rootOf(decl) : nullptr;
        const auto module = units_.find(home);
        if (home == nullptr || module == units_.end()) {
            owner.path += sema::typeName(type);
            return owner;
        }
        if (home == unit) {
            return type->classInfo != nullptr ? Owner{pathOf(decl), isShared(decl)} : Owner{owner.path + pathOf(decl), owner.shared};
        }
        owner.path += module->second.name + ":" + pathOf(decl);
        return owner;
    }

    // Null for what bob itself declares (`File`, `IoError`).
    std::optional<uint32_t> symbolOf(const Node* decl)
    {
        if (decl == nullptr) {
            return std::nullopt;
        }
        const auto known = symbols_.find(decl);
        if (known != symbols_.end()) {
            return known->second;
        }
        const std::optional<uint32_t> made = makeSymbol(decl);
        symbols_[decl] = made;
        return made;
    }

    std::optional<uint32_t> makeSymbol(const Node* decl)
    {
        const Unit* unit = rootOf(decl);
        const auto module = unit != nullptr ? units_.find(unit) : units_.end();
        if (module == units_.end()) {
            return std::nullopt;
        }
        const Node* around = ownerOf(decl);
        Owner owner;
        if (around != nullptr) {
            auto extends = nodeCast<ExtendsDecl>(around);
            owner = extends != nullptr ? extended(extends, unit) : Owner{pathOf(around), isShared(around)};
        }
        const bool shared = around != nullptr ? owner.shared && !isPrivateMember(decl) : isShared(decl);
        if (auto message = nodeCast<MessageDecl>(decl)) {
            return symbol(module->second.name, owner.path + (around != nullptr && isStatic(message) ? " class>>" : ">>") + message->selector, shared, decl);
        }
        if (auto field = nodeCast<FieldDecl>(decl)) {
            return symbol(module->second.name, owner.path + "#" + field->name, shared, decl);
        }
        if (auto member = nodeCast<EnumMember>(decl)) {
            return symbol(module->second.name, owner.path + "#" + member->name, shared, decl);
        }
        const std::string path = pathOf(decl);
        if (path.empty()) {
            return std::nullopt;
        }
        return symbol(module->second.name, path, shared, decl);
    }

    static bool isPrivateMember(const Node* decl)
    {
        auto group = nodeCast<FieldGroup>(decl->parent);
        return group != nullptr && group->visibility == Visibility::privateScope;
    }

    std::optional<uint32_t> symbolOf(const sema::MessageInfo* message)
    {
        return symbolOf(message->accessorField != nullptr ? static_cast<const Node*>(message->accessorField->decl)
                                                          : static_cast<const Node*>(message->decl));
    }

    // Which messages and fields share a name whatever happens, and how each of the unit's own relates to the others.
    void linkMessages()
    {
        for (const auto& info : model_->classes) {
            if (info->decl == nullptr) {
                continue;
            }
            for (const sema::MessageInfo* message : info->methodList) {
                if (message->owner == info.get() && message->decl != nullptr) {
                    linkInherited(info.get(), message);
                }
                // A public field that defines an abstract message.
                const sema::MessageInfo* above = message->accessorField != nullptr && info->superclass != nullptr ? info->superclass->lookup(message->selector) : nullptr;
                if (above != nullptr && message->owner == info.get()) {
                    link(symbolOf(message), symbolOf(above));
                    relate(message->accessorField->decl, ReferenceKind::implements);
                }
            }
            if (info->isProtocol) {
                continue;
            }
            for (const sema::MessageInfo* message : info->classMethodList) {
                if (message->overridden != nullptr) {
                    link(symbolOf(message), symbolOf(message->overridden));
                    relate(message->decl, ReferenceKind::override);
                }
            }
            for (const sema::ClassInfo* protocol : info->conformedProtocols()) {
                for (const sema::MessageInfo* required : protocol->methodList) {
                    const sema::MessageInfo* found = info->lookup(required->selector);
                    if (found == nullptr || found == required) {
                        continue;
                    }
                    link(symbolOf(found), symbolOf(required));
                    relate(found->accessorField != nullptr ? static_cast<const Node*>(found->accessorField->decl) : found->decl,
                           required->isProtocolDefault && found->owner == info.get() ? ReferenceKind::override : ReferenceKind::implements);
                }
            }
        }
    }

    // What a generic block requires has one name with what each type that fills in the blank has for it.
    void linkRequirements()
    {
        for (const auto& copy : model_->genericCopies) {
            for (const Node* item : copy->block->items) {
                auto requirement = nodeCast<RequiresDecl>(item);
                if (requirement == nullptr || copy->isOwn) {
                    continue;
                }
                for (size_t i = 0; i < copy->arguments.size(); ++i) {
                    if (static_cast<const GenericParam*>(copy->block->params[i])->name != requirement->param || copy->arguments[i].type == nullptr) {
                        continue;
                    }
                    for (const Node* node : requirement->messages) {
                        meet(node, sema::canonical(copy->arguments[i].type), static_cast<const MessageDecl*>(node)->selector);
                    }
                }
            }
        }
    }

    void meet(const Node* required, const sema::Type* type, const std::string& selector)
    {
        std::vector<std::optional<uint32_t>> found;
        if (const auto blank = model_->blankMessages.find(type); blank != model_->blankMessages.end()) {
            for (const auto& message : blank->second) {
                if (message.decl->selector == selector) {
                    found.push_back(symbolOf(message.decl));
                }
            }
        }
        const sema::MessageInfo* own = type->classInfo != nullptr ? type->classInfo->lookup(selector) : nullptr;
        const sema::FieldInfo* field = type->record != nullptr ? type->record->field(selector) : nullptr;
        for (const sema::ClassInfo* info = type->classInfo; info != nullptr && own == nullptr && field == nullptr; info = info->superclass) {
            const sema::FieldInfo* its = info->field(selector);
            field = its != nullptr && its->isPublic ? its : nullptr;
        }
        if (own != nullptr || field != nullptr) {
            found.push_back(own != nullptr ? symbolOf(own) : symbolOf(field->decl));
        }
        for (const auto& extension : model_->extensions) {
            const auto added = extension->type == type ? extension->methods.find(selector) : extension->methods.end();
            if (added != extension->methods.end()) {
                found.push_back(symbolOf(added->second));
            }
        }
        const std::optional<uint32_t> requirement = symbolOf(required);
        for (const std::optional<uint32_t>& each : found) {
            link(requirement, each);
        }
        if (requirement && std::none_of(found.begin(), found.end(), [](const std::optional<uint32_t>& each) { return each.has_value(); })) {
            index_.metByBuiltin.emplace(*requirement, sema::typeName(type));
        }
    }

    void linkInherited(const sema::ClassInfo* info, const sema::MessageInfo* message)
    {
        const auto overrides = [&](const sema::MessageInfo* inherited) {
            if (inherited != nullptr && inherited != message && !inherited->isCopy) {
                link(symbolOf(message), symbolOf(inherited));
                relate(message->decl, inherited->isRequired && !info->isProtocol ? ReferenceKind::implements : ReferenceKind::override);
            }
        };
        if (info->superclass != nullptr) {
            overrides(info->superclass->lookup(message->selector));
        }
        if (info->isProtocol) {
            for (const sema::ClassInfo* refined : info->conformedProtocols()) {
                const auto found = refined->methods.find(message->selector);
                overrides(found != refined->methods.end() ? found->second : nullptr);
            }
            return;
        }
        // `msg count` in place of the getter a public field `count` would have, `msg count := (n: T)` of its setter.
        const bool setter = message->decl->messageKind == MessageKind::setter;
        if (setter || message->decl->messageKind == MessageKind::unary) {
            const sema::FieldInfo* field = info->field(fieldOf(message->selector));
            if (field != nullptr && field->isPublic) {
                link(symbolOf(message), symbolOf(field->decl));
                if (!setter || !field->onlyReadable) {
                    relate(message->decl, ReferenceKind::override);
                }
            }
        }
    }

    // An override stays one, whatever protocol asks for it too.
    void relate(const Node* decl, ReferenceKind kind)
    {
        if (decl != nullptr && relations_[decl] != ReferenceKind::override) {
            relations_[decl] = kind;
        }
    }

    void addDeclaration(const Node* decl, std::vector<SourceRange> parts)
    {
        const auto relation = relations_.find(decl);
        add(symbolOf(decl), relation != relations_.end() ? relation->second : ReferenceKind::declaration, std::move(parts));
    }

    void addLocal(const sema::LocalInfo* local, SourceRange range, bool written)
    {
        if (local == nullptr || local->nameRange.begin == local->nameRange.end) {
            return;
        }
        // What makes a @[threadLocal] variable declares a local of its name.
        if (std::any_of(model_->threadLocals.begin(), model_->threadLocals.end(), [&](const auto& variable) { return variable->decl == local->decl; })) {
            return;
        }
        const ReferenceKind kind = range.begin == local->nameRange.begin ? ReferenceKind::declaration
                                   : written                             ? ReferenceKind::write
                                                                         : ReferenceKind::read;
        const uint32_t id = symbol("", "@" + std::to_string(local->nameRange.begin), false);
        SemanticToken& meaning = index_.symbols[id].meaning;
        const bool ofBlock = local->decl != nullptr && local->decl->kind == NodeKind::blockParam;
        meaning.kind = ofBlock ? SemanticKind::blockParameter : local->isParameter ? SemanticKind::parameter : SemanticKind::local;
        meaning.isReadonly = local->readOnly;
        add(id, kind, {startOf(range, sema::capturedName(local))});
    }

    template <typename Map>
    static auto valueOf(const Map& map, const Node* node) -> typename Map::mapped_type
    {
        const auto found = map.find(node->id);
        return found == map.end() ? typename Map::mapped_type{} : found->second;
    }

    // Assigned, or sent a message that changes it (`xs add: 1`, a @[mutating] one).
    bool isWritten(const Node* node) const
    {
        if (auto assignment = nodeCast<Assignment>(node->parent)) {
            return assignment->target == node;
        }
        // `r width up`, with `r` a value, changes `r`.
        while (node->parent != nullptr && model_->writeBacks.count(node->parent->id) != 0 && !sema::isClass(model_->typeOf(node))) {
            node = node->parent;
        }
        const sema::SendInfo* send = node->parent != nullptr && sema::sendReceiver(node->parent) == node ? model_->sendOf(node->parent) : nullptr;
        return send != nullptr && writes(*send);
    }

    // `hits add: 1` and the others on an @[atomic] field too.
    static bool writes(const sema::SendInfo& send)
    {
        return sema::changesReceiver(send) || (send.kind == sema::SendKind::lockOperation && send.op.rfind("atomic ", 0) == 0);
    }

    static bool isType(const Node* decl)
    {
        return decl->kind == NodeKind::classDecl || decl->kind == NodeKind::recordDecl || decl->kind == NodeKind::enumDecl ||
               decl->kind == NodeKind::typeAliasDecl || (decl->kind == NodeKind::genericParam && static_cast<const GenericParam*>(decl)->valueType == nullptr);
    }

    static const Node* blankNamed(const GenericDecl* block, const std::string& name)
    {
        const auto found = std::find_if(block->params.begin(), block->params.end(), [&](const Node* param) { return static_cast<const GenericParam*>(param)->name == name; });
        return found != block->params.end() ? *found : nullptr;
    }

    // `Pair of: [K: string, V: int32]` names the blanks it fills in.
    void addNamedBlanks(const TypeMessage* message)
    {
        const Node* decl = valueOf(model_->nameDeclarations, message->receiver);
        auto block = nodeCast<GenericDecl>(decl != nullptr ? decl->parent : nullptr);
        auto list = nodeCast<TupleType>(block != nullptr && block->params.size() > 1 && message->selector == "of:" ? message->arguments[0] : nullptr);
        for (const Node* node : list != nullptr ? list->elements : std::vector<Node*>{}) {
            auto element = static_cast<const TupleTypeElement*>(node);
            const Node* blank = blankNamed(block, element->name);
            if (blank != nullptr) {
                add(symbolOf(blank), ReferenceKind::typeUse, {startOf(element->range, element->name)});
            }
        }
    }

    // A name that stands alone: a variable, a field of self, a constant or a type.
    void addName(const Node* node, const std::string& name)
    {
        const SourceRange range = lastSegment(node->range, name);
        const ReferenceKind access = isWritten(node) ? ReferenceKind::write : ReferenceKind::read;
        if (const sema::LocalInfo* local = valueOf(model_->localRefs, node)) {
            addLocal(local, node->range, isWritten(node));
        }
        else if (const sema::FieldInfo* field = valueOf(model_->selfFieldRefs, node)) {
            add(symbolOf(field->threadLocal != nullptr ? field->threadLocal->decl : field->decl), access, {range});
        }
        else if (const sema::ConstantInfo* constant = valueOf(model_->constantRefs, node)) {
            add(symbolOf(constant->decl), ReferenceKind::read, {range});
        }
        else if (const Node* decl = valueOf(model_->nameDeclarations, node)) {
            add(symbolOf(decl), isType(decl) ? ReferenceKind::typeUse : ReferenceKind::read, {range});
        }
        else {
            addBuiltin(node, range);
            return;
        }
        if (auto access = nodeCast<FieldAccess>(node)) {
            addQualifier(access);
        }
        else if (const size_t dot = name.rfind('.'); dot != std::string::npos) {
            const std::string path = name.substr(0, dot);
            addPath(segmentsOf(node->range.begin, path), path, node);
        }
    }

    // A type that bob itself declares, or a module that something is sent to.
    void addBuiltin(const Node* node, SourceRange range)
    {
        const sema::Type* type = model_->typeOf(node);
        type = type != nullptr ? type : valueOf(model_->typeNodes, node);
        auto extends = nodeCast<ExtendsDecl>(node->parent);
        const bool isUnit = extends != nullptr && extends->target == node && node->kind == NodeKind::typeName &&
                            static_cast<const TypeName*>(node)->name == session_.unit()->name;
        if (isUnit || (type != nullptr && isModule(type))) {
            addPlain(range, meaningOf(SemanticKind::module));
            if (auto access = nodeCast<FieldAccess>(node)) {
                addQualifier(access);
            }
            return;
        }
        // `Task of: int32`, whose first word has no type of its own.
        auto message = nodeCast<TypeMessage>(node->parent);
        const bool isContainer = type == nullptr && message != nullptr && message->receiver == node && model_->typeNodes.count(message->id) != 0;
        if (!isContainer && (type == nullptr || type->kind == sema::TypeKind::error)) {
            return;
        }
        const bool isCapital = text_[range.begin] >= 'A' && text_[range.begin] <= 'Z';
        if (isContainer) {
            addPlain(isCapital ? range : SourceRange{}, meaningOf(SemanticKind::classType));
            return;
        }
        type = type->kind == sema::TypeKind::meta && type->instance != nullptr ? type->instance : type;
        if (type->classInfo != nullptr) {
            addPlain(range, meaningOf(type->classInfo->isProtocol ? SemanticKind::protocol : SemanticKind::classType));
        }
        else if (type->record != nullptr && !type->record->isTuple) {
            addPlain(range, meaningOf(SemanticKind::record));
        }
        else if (type->enumInfo != nullptr) {
            addPlain(range, meaningOf(SemanticKind::enumType));
        }
        else if (type->distinctOf != nullptr) {
            addPlain(range, meaningOf(SemanticKind::distinctType));
        }
        else if (isCapital) {
            addPlain(range, meaningOf(SemanticKind::classType));   // `Console`, `Semaphore`
        }
    }

    bool isModule(const sema::Type* type) const
    {
        return type == model_->program.type || std::any_of(model_->modules.begin(), model_->modules.end(), [&](const auto& module) { return module->type == type; });
    }

    void visit(const Node* node)
    {
        switch (node->kind) {
        case NodeKind::classDecl:
            addDeclaration(node, {static_cast<const ClassDecl*>(node)->nameRange});
            break;
        case NodeKind::genericParam:
            addDeclaration(node, {static_cast<const GenericParam*>(node)->nameRange});
            break;
        case NodeKind::requiresDecl: {
            auto requirement = static_cast<const RequiresDecl*>(node);
            if (const Node* blank = blankNamed(static_cast<const GenericDecl*>(node->parent), requirement->param)) {
                add(symbolOf(blank), ReferenceKind::typeUse, {requirement->paramRange});
            }
            break;
        }
        case NodeKind::namespaceDecl: {
            auto space = static_cast<const NamespaceDecl*>(node);
            SemanticToken declared = meaningOf(SemanticKind::nameSpace);
            declared.isDeclaration = true;
            for (const SourceRange& segment : segmentsOf(space->nameRange.begin, space->name)) {
                addPlain(segment, declared);
            }
            break;
        }
        case NodeKind::tupleTypeElement: {
            auto element = static_cast<const TupleTypeElement*>(node);
            SemanticToken declared = meaningOf(SemanticKind::field);
            declared.isDeclaration = true;
            addPlain(startOf(node->range, element->name), declared);
            break;
        }
        case NodeKind::tupleLiteral: {
            auto tuple = static_cast<const TupleLiteral*>(node);
            for (size_t i = 0; i < tuple->labels.size(); ++i) {
                addPlain(startOf(tuple->labelRanges[i], tuple->labels[i]), meaningOf(SemanticKind::field));
            }
            break;
        }
        case NodeKind::blockType: {
            auto block = static_cast<const BlockType*>(node);
            SemanticToken declared = meaningOf(SemanticKind::blockParameter);
            declared.isDeclaration = declared.isReadonly = true;
            for (size_t i = 0; i < block->labels.size(); ++i) {
                addPlain(startOf(block->labelRanges[i], block->labels[i]), declared);
            }
            break;
        }
        case NodeKind::typeMessage:
            addNamedBlanks(static_cast<const TypeMessage*>(node));
            break;
        case NodeKind::recordDecl:
            addDeclaration(node, {static_cast<const RecordDecl*>(node)->nameRange});
            break;
        case NodeKind::enumDecl:
            addDeclaration(node, {static_cast<const EnumDecl*>(node)->nameRange});
            break;
        case NodeKind::enumMember:
            addDeclaration(node, {static_cast<const EnumMember*>(node)->nameRange});
            break;
        case NodeKind::typeAliasDecl:
            addDeclaration(node, {static_cast<const TypeAliasDecl*>(node)->nameRange});
            break;
        case NodeKind::fieldDecl:
            addDeclaration(node, {static_cast<const FieldDecl*>(node)->nameRange});
            break;
        case NodeKind::messageDecl:
            addDeclaration(node, partsOf(static_cast<const MessageDecl*>(node)));
            break;
        case NodeKind::messageParam: {
            auto param = static_cast<const MessageParam*>(node);
            addLocal(valueOf(model_->localRefs, node), param->nameRange, false);
            // In a message that a generic block requires it's only a name.
            if (node->parent->parent != nullptr && node->parent->parent->kind == NodeKind::requiresDecl && param->nameRange.begin != param->nameRange.end) {
                add(symbol("", "@" + std::to_string(param->nameRange.begin), false), ReferenceKind::declaration, {param->nameRange});
            }
            if (param->type != nullptr && !param->label.empty() && param->nameRange.begin == param->labelRange.begin) {
                const size_t bracket = text_.rfind('(', param->type->range.begin > 0 ? param->type->range.begin - 1 : 0);
                if (bracket != std::string_view::npos && bracket >= param->labelRange.end) {
                    index_.namedByLabel[param->labelRange.begin] = static_cast<uint32_t>(bracket + 1);
                }
            }
            break;
        }
        case NodeKind::blockParam:
            addLocal(valueOf(model_->localRefs, node), node->range, false);
            break;
        case NodeKind::variableDecl:
            addLocal(valueOf(model_->localRefs, node), static_cast<const VariableDecl*>(node)->nameRange, false);
            break;
        case NodeKind::forStmt:
            addLocal(valueOf(model_->localRefs, node), static_cast<const ForStmt*>(node)->variableRange, false);
            break;
        case NodeKind::patternElement:
            addLocal(valueOf(model_->localRefs, node), static_cast<const PatternElement*>(node)->nameRange, true);
            addPlain(startOf(static_cast<const PatternElement*>(node)->labelRange, static_cast<const PatternElement*>(node)->label), meaningOf(SemanticKind::field));
            break;
        case NodeKind::use: {
            auto use = static_cast<const Use*>(node);
            const std::vector<const Node*> declarations = valueOf(model_->useDeclarations, node);
            for (size_t i = 0; i < declarations.size(); ++i) {
                add(symbolOf(declarations[i]), ReferenceKind::import, {use->nameRanges[i]});
            }
            if (model_->useDeclarations.count(node->id) == 0) {
                break;   // it names nothing
            }
            addPath(segmentsOf(use->pathRange.begin, use->path), use->path, use);
            if (!use->alias.empty()) {
                SemanticToken declared = meaningOf(namesModule(use->path) ? SemanticKind::module : SemanticKind::nameSpace);
                declared.isDeclaration = true;
                addPlain(use->aliasRange, declared);
            }
            break;
        }
        case NodeKind::typeName:
            addName(node, static_cast<const TypeName*>(node)->name);
            break;
        case NodeKind::identifier:
            addName(node, static_cast<const Identifier*>(node)->name);
            break;
        case NodeKind::fieldAccess: {
            auto access = static_cast<const FieldAccess*>(node);
            if (const sema::FieldInfo* field = valueOf(model_->fieldRefs, node)) {
                add(symbolOf(field->decl), isWritten(node) ? ReferenceKind::write : ReferenceKind::read, {access->fieldRange});
                addPlain(access->fieldRange, meaningOf(SemanticKind::field));
            }
            else {
                addName(node, access->field);
            }
            break;
        }
        case NodeKind::unarySend: {
            auto send = static_cast<const UnarySend*>(node);
            addSend(node, send->receiver, send->selector, {send->selectorRange});
            break;
        }
        case NodeKind::binarySend: {
            auto send = static_cast<const BinarySend*>(node);
            addSend(node, send->receiver, send->selector, {send->selectorRange});
            break;
        }
        case NodeKind::keywordSend: {
            auto send = static_cast<const KeywordSend*>(node);
            addSend(node, send->receiver, send->selector, send->partRanges);
            break;
        }
        default:
            break;
        }
    }

    // A keyword's colon belongs to it; a setter's `:=` isn't part of the name.
    std::vector<SourceRange> partsOf(const MessageDecl* message) const
    {
        if (message->messageKind == MessageKind::setter) {
            return {startOf(message->selectorRange, fieldOf(message->selector))};
        }
        if (message->messageKind != MessageKind::keyword) {
            return {message->selectorRange};
        }
        std::vector<SourceRange> parts;
        for (const Node* param : message->params) {
            SourceRange label = static_cast<const MessageParam*>(param)->labelRange;
            if (label.end < text_.size() && text_[label.end] == ':') {
                ++label.end;
            }
            parts.push_back(label);
        }
        return parts;
    }

    static std::vector<std::string> keywordsOf(const std::string& selector)
    {
        std::vector<std::string> keywords;
        size_t begin = 0;
        for (size_t colon = selector.find(':'); colon != std::string::npos; colon = selector.find(':', begin)) {
            keywords.push_back(selector.substr(begin, colon - begin));
            begin = colon + 1;
        }
        return keywords;
    }

    void addSend(const Node* node, const Node* receiver, const std::string& selector, std::vector<SourceRange> parts)
    {
        if (const MessageDecl* required = valueOf(model_->requiredSends, node)) {
            add(symbolOf(required), ReferenceKind::send, std::move(parts));
            return;
        }
        const auto found = model_->sends.find(node->id);
        if (found == model_->sends.end()) {
            addMemberOfNamed(receiver, selector, parts);
            return;
        }
        const sema::SendInfo& send = found->second;
        nameParts(node, receiver, send, parts);
        if (const KeywordSend* stores = model_->writeBackOf(node)) {
            const sema::SendInfo& stored = *model_->sendOf(stores);
            const std::optional<uint32_t> setterSymbol = stored.target != nullptr ? symbolOf(stored.target) : symbolOf(stored.field->decl);
            const std::optional<uint32_t> getterSymbol = send.target != nullptr  ? symbolOf(send.target)
                                                         : send.field != nullptr ? symbolOf(send.field->decl)
                                                                                 : std::nullopt;
            // This send needs both to have one name.
            if (getterSymbol && setterSymbol && *getterSymbol != *setterSymbol) {
                link(getterSymbol, setterSymbol);
            }
            else if (!getterSymbol) {
                add(setterSymbol, ReferenceKind::send, {startOf(parts.front(), selector)}, true);
            }
        }
        const bool setter = selector.size() > 2 && selector.compare(selector.size() - 2, 2, ":=") == 0;
        if (send.target != nullptr) {
            // Not `Kernel interruptEntry: "timer"`, whose target is the handler.
            if (send.target->selector == selector) {
                if (setter) {
                    parts = {startOf(parts.front(), fieldOf(selector))};
                }
                add(symbolOf(send.target), ReferenceKind::send, std::move(parts), node->id >= model_->syntheticNodes.firstId() && node->id < model_->copiedNodes.firstId());
            }
            return;
        }
        switch (send.kind) {
        case sema::SendKind::fieldGet:
        case sema::SendKind::fieldSet:
            if (send.field != nullptr) {
                add(symbolOf(send.field->decl), ReferenceKind::send, {startOf(parts.front(), fieldOf(selector))});
            }
            break;
        case sema::SendKind::constructObject:
        case sema::SendKind::recordConstructor: {
            const std::vector<std::string> keywords = keywordsOf(selector);
            for (size_t i = 0; i < keywords.size() && i < parts.size(); ++i) {
                const sema::FieldInfo* field = send.record != nullptr      ? send.record->field(keywords[i])
                                               : send.classInfo != nullptr ? send.classInfo->field(keywords[i])
                                                                           : nullptr;
                if (field != nullptr) {
                    add(symbolOf(field->decl), ReferenceKind::send, {startOf(parts[i], keywords[i])});
                }
            }
            break;
        }
        case sema::SendKind::constant:
        case sema::SendKind::enumConstruct:
        case sema::SendKind::enumMember:
        case sema::SendKind::enumQuery: {
            const sema::Type* type = send.resultType != nullptr ? sema::canonical(send.resultType) : nullptr;
            const sema::EnumInfo* info = send.enumInfo != nullptr ? send.enumInfo : type != nullptr ? type->enumInfo : nullptr;
            const std::string name = fieldOf(selector);
            if (const sema::EnumMemberInfo* member = info != nullptr ? info->member(name) : nullptr) {
                add(symbolOf(member->decl), ReferenceKind::read, {startOf(parts.front(), name)});
            }
            break;
        }
        default:
            break;
        }
    }

    // What a send's words are when nothing in bob source declares them.
    void nameParts(const Node* node, const Node* receiver, const sema::SendInfo& send, const std::vector<SourceRange>& parts)
    {
        if (node->id >= model_->syntheticNodes.firstId() && node->id < model_->copiedNodes.firstId()) {
            return;
        }
        SemanticToken meaning = meaningOf(SemanticKind::message);
        const sema::Type* type = model_->typeOf(receiver);
        switch (send.kind) {
        case sema::SendKind::fieldGet:
        case sema::SendKind::fieldSet:
        case sema::SendKind::constructObject:
        case sema::SendKind::recordConstructor:
            meaning.kind = SemanticKind::field;
            break;
        case sema::SendKind::enumConstruct:
        case sema::SendKind::enumMember:
            meaning.kind = SemanticKind::enumCase;
            break;
        default:
            if (type != nullptr && type->kind == sema::TypeKind::meta && send.executor == nullptr) {
                meaning.kind = SemanticKind::classMessage;
            }
            meaning.isMutating = writes(send);
            break;
        }
        for (const SourceRange& part : parts) {
            // `count :=`
            const std::string_view word = text_.substr(part.begin, part.end - part.begin);
            const bool setter = word.find(":=") != std::string_view::npos;
            addPlain({part.begin, setter ? part.begin + static_cast<uint32_t>(word.find_first_of(" \t:")) : part.end}, meaning);
        }
    }

    // `Day mon` as a bound in a type isn't a send.
    void addMemberOfNamed(const Node* receiver, const std::string& selector, const std::vector<SourceRange>& parts)
    {
        auto decl = nodeCast<EnumDecl>(receiver != nullptr ? valueOf(model_->nameDeclarations, receiver) : nullptr);
        if (decl == nullptr) {
            return;
        }
        for (const Node* node : decl->members) {
            if (auto member = nodeCast<EnumMember>(node); member != nullptr && member->name == selector) {
                add(symbolOf(member), ReferenceKind::read, parts);
                return;
            }
        }
    }

    const query::Session& session_;
    // The unit's, or while the code of its generic blocks is looked at, theirs.
    const sema::SemanticModel* model_;
    std::string_view text_;
    UseIndex index_;
    struct Source {
        std::string name;
        std::string_view text;
    };
    std::unordered_map<const Unit*, Source> units_;   // this one and the interfaces it read, with the module's name
    std::unordered_map<const Node*, const Node*> patterns_;   // a filled-in class's tree -> the class in the block
    std::unordered_map<const Node*, std::optional<uint32_t>> symbols_;
    std::unordered_map<const Node*, ReferenceKind> relations_;
    std::set<const Node*> abstract_;   // messages without a body and the classes that don't define one
    std::set<std::string> spaces_;     // the unit's own namespaces, by path
};

const UseIndex::Use* UseIndex::at(uint32_t offset) const
{
    for (const uint32_t place : {offset, offset > 0 ? offset - 1 : offset}) {
        for (const Use& use : uses) {
            if (use.implied) {
                continue;
            }
            for (const SourceRange& part : use.parts) {
                if (place >= part.begin && place < part.end) {
                    return &use;
                }
            }
        }
    }
    return nullptr;
}

UseIndex usesOf(const query::Session& session)
{
    return UseCollector(session).collect();
}

SymbolNames::SymbolNames(const query::Session& session) : collector_(std::make_unique<UseCollector>(session))
{
}

SymbolNames::~SymbolNames() = default;

std::optional<UseIndex::Symbol> SymbolNames::of(const Node* decl)
{
    return collector_->symbolFor(decl);
}

}
