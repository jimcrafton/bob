#include "interfaceSelection.h"

#include "diagnostics/diagnostics.h"
#include "layout.h"
#include "lexer/lexer.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace bob::sema {

using namespace ast;

namespace {

// `item20.Item20` -> `Item20`. Declarations of one name are selected together, whichever module each is in.
std::string lastName(const std::string& dotted)
{
    return dotted.substr(dotted.rfind('.') + 1);
}

std::vector<std::string> wordsOf(const std::string& selector)
{
    std::vector<std::string> words;
    std::string word;
    for (char c : selector + ":") {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || static_cast<unsigned char>(c) >= 0x80) {
            word += c;
        }
        else if (!word.empty()) {
            words.push_back(word);
            word.clear();
        }
    }
    return words;
}

void addWords(std::string_view source, std::set<std::string>& words)
{
    DiagnosticEngine ignored;
    for (const lexer::Token& token : lexer::tokenize(source, ignored).tokens) {
        if (token.kind == lexer::TokenKind::identifier || token.kind == lexer::TokenKind::keywordSelector) {
            for (std::string& word : wordsOf(std::string(token.text))) {
                words.insert(std::move(word));
            }
        }
    }
}

const Attribute* attributeNamed(const Node* node, std::string_view name)
{
    for (const Attribute* attribute : node->attributes) {
        if (attribute->name == name) {
            return attribute;
        }
    }
    return nullptr;
}

std::string stringAttribute(const Node* node, std::string_view name)
{
    const Attribute* attribute = attributeNamed(node, name);
    auto text = attribute != nullptr ? nodeCast<StringLiteral>(attribute->value) : nullptr;
    return text != nullptr ? text->value : std::string();
}

void addMentions(const Node* node, std::vector<std::string>& names)
{
    if (node == nullptr) {
        return;
    }
    if (auto type = nodeCast<TypeName>(node)) {
        names.push_back(lastName(type->name));
    }
    else if (auto identifier = nodeCast<Identifier>(node)) {
        names.push_back(identifier->name);
    }
    else if (auto access = nodeCast<FieldAccess>(node)) {
        names.push_back(access->field);
    }
    for (const ChildRef& child : childrenOf(node)) {
        addMentions(child.node, names);
    }
}

// A value of a class that's only passed on: its class matters to nobody here. Of `array of: C` or a block that's
// given a C, the caller can get one and send to it.
bool isPlainType(const Node* type)
{
    auto optional = nodeCast<OptionalType>(type);
    return nodeCast<TypeName>(optional != nullptr ? optional->inner : type) != nullptr;
}

}

SelectionNames namesIn(std::string_view source)
{
    SelectionNames result;
    result.names = {"init", "destroy", "copy", "hash", "iterate", "message", "main"};
    addWords(source, result.names);
    return result;
}

InterfaceIndex::InterfaceIndex(const Unit* unit, std::string_view text) : text_(text), name_(unit->name)
{
    facts_ = "module " + name_ + " " + unit->version + " dll=" + stringAttribute(unit, "dll") + " links=" + stringAttribute(unit, "links") +
             (attributeNamed(unit, "reflector") != nullptr ? " reflector" : "") + "\n";
    std::stringstream lines(stringAttribute(unit, "lines"));
    for (uint32_t line = 0; lines >> line;) {
        lines_.push_back(line);
    }
    for (const Use* use : unit->uses) {
        facts_ += std::string(text_.substr(use->range.begin, use->range.end - use->range.begin)) + "\n";
    }
    add(unit->items, "");
    const bool isDll = attributeNamed(unit, "dll") != nullptr;
    size_t generics = 0;
    for (size_t i = 0; i < items_.size(); ++i) {
        Item& item = items_[i];
        item.isWhole = item.isWhole || isDll;
        for (const std::string& name : item.names) {
            byName_[name].push_back(i);
        }
        for (const std::string& parent : item.parents) {
            byParent_[parent].push_back(i);
        }
        if (!item.targets.empty() || item.node->kind == NodeKind::messageDecl) {
            extensions_.push_back(i);
        }
        if (item.node->kind == NodeKind::genericDecl) {
            item.line = generics < lines_.size() ? lines_[generics] : 0;
            ++generics;
        }
    }
}

void InterfaceIndex::add(const std::vector<Node*>& nodes, const std::string& space)
{
    for (const Node* node : nodes) {
        if (auto section = nodeCast<UnitSection>(node)) {
            add(section->items, space);
            continue;
        }
        if (auto inner = nodeCast<NamespaceDecl>(node)) {
            add(inner->items, space.empty() ? inner->name : space + "." + inner->name);
            continue;
        }
        Item item;
        item.node = node;
        item.space = space;
        if (auto info = nodeCast<ClassDecl>(node)) {
            item.names.push_back(info->name);
            addMentions(info->superclass, item.parents);
            for (const Node* protocol : info->protocols) {
                addMentions(protocol, item.parents);
            }
            item.isWhole = attributeNamed(node, "protocol") != nullptr || attributeNamed(node, "open") != nullptr;
            addMembers(item, info->members);
        }
        else if (auto extends = nodeCast<ExtendsDecl>(node)) {
            addMentions(extends->target, item.targets);
            for (const Node* protocol : extends->protocols) {
                addMentions(protocol, item.parents);
            }
            item.isWhole = !extends->protocols.empty();
            addMembers(item, extends->members);
        }
        else if (nodeCast<MessageDecl>(node) != nullptr) {
            addMembers(item, {const_cast<Node*>(node)});
        }
        else if (auto generic = nodeCast<GenericDecl>(node)) {
            for (const Node* inner : generic->items) {
                if (auto made = nodeCast<ClassDecl>(inner)) {
                    item.names.push_back(made->name);
                }
                else if (auto record = nodeCast<RecordDecl>(inner)) {
                    item.names.push_back(record->name);
                }
                else if (auto choice = nodeCast<EnumDecl>(inner)) {
                    item.names.push_back(choice->name);
                }
                else if (auto extension = nodeCast<ExtendsDecl>(inner)) {
                    addMentions(extension->target, item.targets);
                    for (const Node* member : extension->members) {
                        addMembers(item, {const_cast<Node*>(member)});
                    }
                }
            }
            item.isWhole = true;
            std::set<std::string> words;
            addWords(text_.substr(node->range.begin, node->range.end - node->range.begin), words);
            item.words.assign(words.begin(), words.end());
        }
        else {
            if (auto record = nodeCast<RecordDecl>(node)) {
                item.names.push_back(record->name);
            }
            else if (auto choice = nodeCast<EnumDecl>(node)) {
                item.names.push_back(choice->name);
            }
            else if (auto type = nodeCast<TypeAliasDecl>(node)) {
                item.names.push_back(type->name);
            }
            else if (auto variable = nodeCast<VariableDecl>(node)) {
                item.names.push_back(variable->name);
            }
            else if (auto constant = nodeCast<Assignment>(node)) {
                addMentions(constant->target, item.names);
            }
            else if (auto executor = nodeCast<ExpressionStmt>(node)) {
                addMentions(executor->expression, item.names);
            }
            addMentions(node, item.mentions.types);
        }
        for (const Attribute* attribute : node->attributes) {
            addMentions(attribute, item.mentions.types);
        }
        items_.push_back(std::move(item));
    }
}

void InterfaceIndex::addMembers(Item& item, const std::vector<Node*>& members)
{
    for (const Node* member : members) {
        if (auto decl = nodeCast<MessageDecl>(member)) {
            Message message;
            message.decl = decl;
            message.words = wordsOf(decl->selector);
            message.isAlwaysNeeded = attributeNamed(decl, "abstract") != nullptr;
            addMentions(decl->returnType, message.mentions.types);
            for (const Node* param : decl->params) {
                const Node* type = static_cast<const MessageParam*>(param)->type;
                addMentions(type, isPlainType(type) ? message.mentions.passed : message.mentions.types);
            }
            for (const Attribute* attribute : decl->attributes) {
                addMentions(attribute, message.mentions.types);
            }
            item.messages.push_back(std::move(message));
            continue;
        }
        auto group = nodeCast<FieldGroup>(member);
        for (const Node* each : group != nullptr ? group->fields : std::vector<Node*>{}) {
            auto field = nodeCast<FieldDecl>(each);
            const bool isHidden = field != nullptr && group->visibility == Visibility::privateScope && isPlainType(field->type);
            addMentions(each, isHidden ? item.mentions.passed : item.mentions.types);
        }
    }
}

class Selector {
public:
    Selector(const std::vector<const InterfaceIndex*>& interfaces, const SelectionNames& names, InterfaceSelection& result)
        : interfaces_(interfaces), names_(names), result_(result)
    {
        std::sort(interfaces_.begin(), interfaces_.end(), [](const InterfaceIndex* a, const InterfaceIndex* b) { return a->name_ < b->name_; });
        interfaces_.erase(std::unique(interfaces_.begin(), interfaces_.end()), interfaces_.end());
    }

    void run()
    {
        for (const std::string& name : names_.names) {
            need(name);
        }
        // What a message mentions can need more names, and a generic block has more words.
        while (!pending_.empty() || isGrown_) {
            isGrown_ = false;
            openPending();
            for (const InterfaceIndex* index : interfaces_) {
                for (size_t i : index->extensions_) {
                    extend(index->items_[i]);
                }
            }
            for (size_t i = 0; i < open_.size(); ++i) {
                selectMessages(*open_[i]);
            }
        }
        write();
    }

private:
    using Item = InterfaceIndex::Item;
    using Message = InterfaceIndex::Message;
    using Part = InterfaceSelection::Part;

    void need(const std::string& name)
    {
        if (needed_.insert(name).second) {
            pending_.push_back(name);
            isGrown_ = true;
        }
    }

    void need(const InterfaceIndex::Mentions& mentions)
    {
        for (const std::string& name : mentions.types) {
            need(name);
        }
        for (const std::string& name : mentions.passed) {
            pass(name);
        }
    }

    // Only a class can be just a name: the size and the values of anything else matter to who passes one.
    void pass(const std::string& name)
    {
        if (needed_.count(name) != 0 || !passed_.insert(name).second) {
            return;
        }
        bool isClass = true;
        for (const InterfaceIndex* index : interfaces_) {
            if (auto known = index->byName_.find(name); known != index->byName_.end()) {
                isClass = isClass && std::all_of(known->second.begin(), known->second.end(),
                                                 [&](size_t i) { return index->items_[i].node->kind == NodeKind::classDecl; });
            }
        }
        if (!isClass) {
            need(name);
        }
    }

    void openPending()
    {
        while (!pending_.empty()) {
            const std::string name = std::move(pending_.back());
            pending_.pop_back();
            for (const InterfaceIndex* index : interfaces_) {
                if (auto known = index->byName_.find(name); known != index->byName_.end()) {
                    for (size_t i : known->second) {
                        open(index->items_[i]);
                    }
                }
            }
        }
    }

    void open(const Item& item)
    {
        if (!isOpen_.insert(&item).second) {
            return;
        }
        open_.push_back(&item);
        need(item.mentions);
        for (const std::string& parent : item.parents) {
            need(parent);
        }
        for (const std::string& word : item.words) {
            if (names_.names.insert(word).second) {
                isGrown_ = true;
            }
            need(word);
        }
        // What overrides its messages decides how they're called.
        if (item.node->kind == NodeKind::classDecl) {
            for (const InterfaceIndex* other : interfaces_) {
                if (auto below = other->byParent_.find(item.names.front()); below != other->byParent_.end()) {
                    for (size_t i : below->second) {
                        open(other->items_[i]);
                    }
                }
            }
        }
    }

    // An `extends` of a type that's used, or of one of bob's own, which always are; and a module's own message.
    void extend(const Item& item)
    {
        if (isOpen_.count(&item) != 0) {
            return;
        }
        for (const std::string& target : item.targets) {
            if (needed_.count(target) == 0 && isDeclared(target)) {
                return;
            }
        }
        const bool isUsed = (item.isWhole && item.node->kind == NodeKind::extendsDecl) ||
                            std::any_of(item.messages.begin(), item.messages.end(), [&](const Message& message) { return isNamed(message); });
        if (isUsed) {
            open(item);
        }
    }

    bool isDeclared(const std::string& name) const
    {
        return std::any_of(interfaces_.begin(), interfaces_.end(), [&](const InterfaceIndex* index) { return index->byName_.count(name) != 0; });
    }

    bool isNamed(const Message& message) const
    {
        return std::all_of(message.words.begin(), message.words.end(), [&](const std::string& word) { return names_.names.count(word) != 0; });
    }

    bool isWhole(const Item& item) const
    {
        if (item.isWhole || item.node->kind != NodeKind::classDecl) {
            return item.isWhole;
        }
        const std::string& name = item.names.front();
        return names_.wholeClasses.count(name) != 0 ||
               std::any_of(interfaces_.begin(), interfaces_.end(), [&](const InterfaceIndex* index) { return index->byParent_.count(name) != 0; });
    }

    // The selectors of the classes and protocols above a class: a class that leaves one out would look as if it didn't
    // override or implement it.
    const std::set<std::string>& inherited(const Item& item)
    {
        auto [known, isNew] = inherited_.insert({&item, {}});
        if (!isNew) {
            return known->second;
        }
        std::set<std::string> selectors;
        for (const std::string& parent : item.parents) {
            for (const InterfaceIndex* index : interfaces_) {
                auto above = index->byName_.find(parent);
                for (size_t i : above != index->byName_.end() ? above->second : std::vector<size_t>{}) {
                    for (const Message& message : index->items_[i].messages) {
                        selectors.insert(message.decl->selector);
                    }
                    const std::set<std::string>& more = inherited(index->items_[i]);
                    selectors.insert(more.begin(), more.end());
                }
            }
        }
        return inherited_[&item] = std::move(selectors);
    }

    void selectMessages(const Item& item)
    {
        if (item.messages.empty() || item.node->kind == NodeKind::genericDecl) {
            return;
        }
        const bool all = isWhole(item);
        const std::set<std::string>& above = inherited(item);
        for (const Message& message : item.messages) {
            if (selected_.count(&message) == 0 && (all || message.isAlwaysNeeded || isNamed(message) || above.count(message.decl->selector) != 0)) {
                selected_.insert(&message);
                need(message.mentions);
            }
        }
    }

    void write()
    {
        std::string& out = result_.text_;
        for (const InterfaceIndex* index : interfaces_) {
            out += index->facts_;
            for (const Item& item : index->items_) {
                const bool isOpen = isOpen_.count(&item) != 0;
                const bool isPassed = !isOpen && item.node->kind == NodeKind::classDecl && passed_.count(item.names.front()) != 0;
                if (!isOpen && !isPassed) {
                    continue;
                }
                result_.parts_[item.node->id] = isOpen ? Part::open : Part::nameOnly;
                out += item.space.empty() ? "" : item.space + " ";
                if (isPassed) {
                    out += "class " + item.names.front() + ";\n";
                    continue;
                }
                out += item.line != 0 ? "line " + std::to_string(item.line) + " " : "";
                // Each message on its own, so that one left out between two others can't be told.
                uint32_t from = item.node->range.begin;
                for (const Message& message : item.messages) {
                    if (item.node->kind == NodeKind::genericDecl) {
                        break;
                    }
                    const SourceRange range = message.decl->range;
                    out += trimmed(index->text_.substr(from, range.begin - from));
                    from = range.end;
                    if (selected_.count(&message) != 0) {
                        out += trimmed(index->text_.substr(range.begin, range.end - range.begin));
                    }
                    else {
                        result_.leftOut_.insert(message.decl->id);
                    }
                }
                out += trimmed(index->text_.substr(from, item.node->range.end - from));
            }
        }
        result_.fingerprint_ = fingerprintOf(out);
    }

    static std::string trimmed(std::string_view text)
    {
        const size_t begin = text.find_first_not_of(" \r\n\t");
        return begin == std::string_view::npos ? "" : std::string(text.substr(begin, text.find_last_not_of(" \r\n\t") - begin + 1)) + "\n";
    }

    std::vector<const InterfaceIndex*> interfaces_;
    SelectionNames names_;
    InterfaceSelection& result_;
    std::unordered_set<std::string> needed_;
    std::unordered_set<std::string> passed_;
    std::vector<std::string> pending_;
    bool isGrown_ = false;
    std::unordered_set<const Item*> isOpen_;
    std::vector<const Item*> open_;
    std::unordered_set<const Message*> selected_;
    std::unordered_map<const Item*, std::set<std::string>> inherited_;
};

InterfaceSelection::InterfaceSelection(const std::vector<const InterfaceIndex*>& interfaces, const SelectionNames& names)
{
    Selector(interfaces, names, *this).run();
}

InterfaceSelection::Part InterfaceSelection::partOf(const Node* declaration) const
{
    const auto known = parts_.find(declaration->id);
    return known != parts_.end() ? known->second : Part::none;
}

}
