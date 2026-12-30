#include "workspaceImpl.h"

#include "ast/ast.h"
#include "lexer/lexer.h"
#include "problems.h"
#include "sourceText.h"
#include "uses.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace bob::tooling {

using namespace bob::ast;

namespace {

using Document = WorkspaceInternals::Impl::Document;
using Searched = WorkspaceInternals::Impl::Searched;
using Site = WorkspaceInternals::Impl::Site;
using Uses = WorkspaceInternals::Impl::Uses;

struct Edit {
    uint32_t begin = 0;
    uint32_t end = 0;
    std::string text;
};

// One document's edits, sorted, and where they put every other place.
class EditMap {
public:
    void add(uint32_t begin, uint32_t end, std::string text)
    {
        const auto place = std::lower_bound(edits_.begin(), edits_.end(), std::make_pair(begin, end), [](const Edit& edit, const std::pair<uint32_t, uint32_t>& at) {
            return std::make_pair(edit.begin, edit.end) < at;
        });
        if (place == edits_.end() || place->begin != begin || place->end != end) {
            edits_.insert(place, Edit{begin, end, std::move(text)});
        }
    }

    // What stands at an insertion moves behind it; what an edit replaces stays where that begins.
    uint32_t toNew(uint32_t offset) const
    {
        int64_t delta = 0;
        for (const Edit& edit : edits_) {
            if (edit.end > offset) {
                return static_cast<uint32_t>((edit.begin < offset ? edit.begin : offset) + delta);
            }
            delta += static_cast<int64_t>(edit.text.size()) - (edit.end - edit.begin);
        }
        return static_cast<uint32_t>(offset + delta);
    }

    uint32_t toOld(uint32_t offset) const
    {
        int64_t delta = 0;
        for (const Edit& edit : edits_) {
            const int64_t begin = edit.begin + delta;
            if (offset < begin) {
                break;
            }
            if (offset < begin + static_cast<int64_t>(edit.text.size())) {
                return edit.begin;
            }
            delta += static_cast<int64_t>(edit.text.size()) - (edit.end - edit.begin);
        }
        return static_cast<uint32_t>(offset - delta);
    }

    std::string applyTo(const std::string& text) const
    {
        std::string result;
        size_t done = 0;
        for (const Edit& edit : edits_) {
            result.append(text, done, edit.begin - done);
            result += edit.text;
            done = edit.end;
        }
        return result.append(text, done, std::string::npos);
    }

    const std::vector<Edit>& edits() const { return edits_; }

private:
    std::vector<Edit> edits_;
};

// A new or an old name: `count`, or the keywords of `at:put:`.
struct Name {
    std::string whole;
    std::vector<std::string> keywords;   // with their colons; empty for one word
};

// Where a symbol's own name begins in its path (uses.h, Symbol::name).
size_t leafOf(const std::string& path)
{
    const size_t message = path.find(">>");
    if (message != std::string::npos) {
        return message + 2;
    }
    const size_t mark = path.find('#');
    if (mark != std::string::npos) {
        return mark + 1;
    }
    const size_t dot = path.find_last_of('.');
    return dot != std::string::npos ? dot + 1 : 0;
}

bool isLocal(const UseIndex::Symbol& symbol)
{
    return symbol.name[0] == '@';
}

bool isSetter(const std::string& selector)
{
    return selector.size() > 2 && selector.compare(selector.size() - 2, 2, ":=") == 0;
}

std::vector<std::string> keywordsOf(const std::string& selector)
{
    std::vector<std::string> keywords;
    size_t begin = 0;
    for (size_t colon = selector.find(':'); colon != std::string::npos; colon = selector.find(':', begin)) {
        keywords.push_back(selector.substr(begin, colon + 1 - begin));
        begin = colon + 1;
    }
    return keywords;
}

Name nameOf(const UseIndex::Symbol& symbol, const UseIndex::Use& use, std::string_view text)
{
    if (isLocal(symbol)) {
        return {std::string(text.substr(use.parts.front().begin, use.parts.front().end - use.parts.front().begin)), {}};
    }
    std::string leaf = symbol.name.substr(leafOf(symbol.name));
    if (isSetter(leaf)) {
        leaf.resize(leaf.size() - 2);
    }
    std::vector<std::string> keywords = keywordsOf(leaf);
    return {std::move(leaf), std::move(keywords)};
}

bool isType(const Node* decl)
{
    if (auto blank = nodeCast<GenericParam>(decl)) {
        return blank->valueType == nullptr;
    }
    return decl != nullptr && (decl->kind == NodeKind::classDecl || decl->kind == NodeKind::recordDecl || decl->kind == NodeKind::enumDecl ||
                               decl->kind == NodeKind::typeAliasDecl);
}

bool isMember(const UseIndex::Symbol& symbol)
{
    return symbol.decl != nullptr && (symbol.decl->kind == NodeKind::messageDecl || symbol.decl->kind == NodeKind::fieldDecl);
}

// Selectors bob sends, or reads, by themselves.
bool isSpecial(const std::string& selector)
{
    static const std::unordered_set<std::string> names{"init", "destroy", "copy", "class", "isOnStack", "supports:", "meta", "address", "main", "main:", "main:reflector:"};
    return names.count(selector) > 0 || selector.rfind("init:", 0) == 0;
}

bool isWord(const std::string& word)
{
    DiagnosticEngine ignored;
    const lexer::TokenStream stream = lexer::tokenize(word, ignored);
    return stream.tokens.size() == 2 && stream.tokens.front().kind == lexer::TokenKind::identifier && stream.tokens.front().text == word && word != "_";
}

std::string quoted(const std::string& name)
{
    return "'" + name + "'";
}

Location placeIn(const Document& document, SourceRange range)
{
    return Location{document.path, rangeIn(document.session->file(), range), {}, std::nullopt};
}

Location startOfFile(const std::string& path)
{
    return Location{path, Range{{1, 1}, {1, 1}, 0, 0}, {}, std::nullopt};
}

// Why `newName` can't be the name of what `old` is, by its spelling alone.
std::optional<RenameRefusal> checkSpelling(const UseIndex::Symbol& symbol, const Name& old, const std::string& newName, Name& result)
{
    const auto invalid = [](std::string message) { return RenameRefusal{"rename.invalidName", std::move(message), std::nullopt}; };
    result.whole = newName;
    if (old.keywords.empty()) {
        if (!isWord(newName)) {
            return invalid(lexer::isReservedWord(newName) ? quoted(newName) + " is a reserved word"
                                                          : quoted(newName) + " isn't a name: one word of letters, digits and '_', not starting with a digit");
        }
        const char first = newName[0];
        if (isType(symbol.decl) && !(first >= 'A' && first <= 'Z')) {
            return invalid("a type's name starts with a capital letter, and " + quoted(newName) + " doesn't");
        }
    }
    else {
        result.keywords = keywordsOf(newName);
        if (newName.empty() || newName.back() != ':') {
            return invalid(quoted(newName) + " must end with a colon, as " + quoted(old.whole) + " does");
        }
        for (const std::string& keyword : result.keywords) {
            const std::string word = keyword.substr(0, keyword.size() - 1);
            if (!isWord(word)) {
                return invalid(lexer::isReservedWord(word) ? quoted(word) + " is a reserved word" : quoted(newName) + " isn't a message's name: words that each end with a colon");
            }
        }
        if (result.keywords.size() != old.keywords.size()) {
            return RenameRefusal{"rename.keywordCount",
                                 quoted(old.whole) + " takes " + std::to_string(old.keywords.size()) + " argument(s) and " + quoted(newName) + " would take " +
                                     std::to_string(result.keywords.size()) + "; a rename keeps the number",
                                 std::nullopt};
        }
    }
    if (isMember(symbol) && isSpecial(newName)) {
        return RenameRefusal{"rename.special", quoted(newName) + " means something to bob itself, so nothing can be renamed to it", std::nullopt};
    }
    return std::nullopt;
}

// Where a symbol (`module` an identity) is declared in the documents looked through.
std::optional<Location> declarationOf(const UseIndex::Symbol& symbol, const std::vector<Searched>& searched)
{
    for (const Searched& each : searched) {
        if (each.identity != symbol.module) {
            continue;
        }
        const UseIndex& uses = *each.document->uses;
        const auto id = uses.byKey.find(UseIndex::keyOf("", symbol.name));
        if (id == uses.byKey.end()) {
            continue;
        }
        for (const UseIndex::Use& use : uses.uses) {
            if (use.symbol == id->second &&
                (use.kind == ReferenceKind::declaration || use.kind == ReferenceKind::override || use.kind == ReferenceKind::implements)) {
                return placeIn(*each.document, use.parts.front());
            }
        }
    }
    return std::nullopt;
}

// A declaration that has the new name already, where the renamed one would meet it.
class CollisionFinder {
public:
    CollisionFinder(const Uses& uses, const Name& old, const Name& name) : uses_(uses), old_(old), name_(name)
    {
        for (const UseIndex::Symbol& symbol : uses.family) {
            family_.insert(UseIndex::keyOf(symbol.module, symbol.name));
            onlyPrivateFields_ = onlyPrivateFields_ && symbol.decl != nullptr && symbol.decl->kind == NodeKind::fieldDecl && isPrivate(symbol.decl);
        }
    }

    std::optional<RenameRefusal> find()
    {
        for (const UseIndex::Symbol& symbol : uses_.family) {
            if (isLocal(symbol)) {
                return std::nullopt;   // hiding another is allowed as long as every use keeps its meaning
            }
            if (std::optional<RenameRefusal> found = besides(symbol)) {
                return found;
            }
        }
        for (const Searched& each : uses_.searched) {
            if (std::optional<RenameRefusal> found = inClasses(each)) {
                return found;
            }
        }
        return std::nullopt;
    }

private:
    static bool isPrivate(const Node* field)
    {
        auto group = nodeCast<FieldGroup>(field->parent);
        return group != nullptr && group->visibility == Visibility::privateScope;
    }

    RenameRefusal collision(const std::string& where, std::optional<Location> location) const
    {
        return {"rename.collision", where + " already has " + quoted(name_.whole) + ", so " + quoted(old_.whole) + " can't be renamed to it", std::move(location)};
    }

    // In the same class, record, enum, namespace or unit.
    std::optional<RenameRefusal> besides(const UseIndex::Symbol& symbol)
    {
        const size_t leaf = leafOf(symbol.name);
        const std::string around = symbol.name.substr(0, leaf);
        std::vector<std::string> taken{around + name_.whole + (isSetter(symbol.name) ? ":=" : "")};
        if (symbol.decl != nullptr && symbol.decl->kind == NodeKind::fieldDecl && !isPrivate(symbol.decl)) {
            taken.push_back(around.substr(0, leaf - 1) + ">>" + name_.whole);
        }
        for (const std::string& path : taken) {
            const UseIndex::Symbol other{symbol.module, path, false, nullptr};
            if (std::optional<Location> location = declarationOf(other, uses_.searched)) {
                return collision(leaf == 0 || around == ">>" ? std::string("the unit") : quoted(ownerName(around)), location);
            }
        }
        if ((isType(symbol.decl) && symbol.decl->kind != NodeKind::genericParam) || (symbol.name.find('#') == std::string::npos && symbol.name.find(">>") == std::string::npos)) {
            return inImporters(symbol);
        }
        return std::nullopt;
    }

    static std::string ownerName(std::string around)
    {
        while (!around.empty() && (around.back() == '>' || around.back() == '#' || around.back() == '.')) {
            around.pop_back();
        }
        return around;
    }

    // A document that uses the module and declares the name itself would hide the renamed one.
    std::optional<RenameRefusal> inImporters(const UseIndex::Symbol& symbol)
    {
        if (!symbol.shared) {
            return std::nullopt;
        }
        for (const Searched& each : uses_.searched) {
            if (each.identity == symbol.module || each.document->uses->modules.count(symbol.module) == 0) {
                continue;
            }
            if (std::optional<Location> location = declarationOf({each.identity, name_.whole, false, nullptr}, uses_.searched)) {
                return collision("a document that imports " + quoted(symbol.module), location);
            }
        }
        return std::nullopt;
    }

    static const sema::FieldInfo* fieldOf(const sema::ClassInfo* info, const std::string& name)
    {
        for (; info != nullptr; info = info->superclass) {
            if (const sema::FieldInfo* field = info->field(name)) {
                return field;
            }
        }
        return nullptr;
    }

    // Up and down the classes and protocols that have a member of the family.
    std::optional<RenameRefusal> inClasses(const Searched& each)
    {
        if (!std::any_of(uses_.family.begin(), uses_.family.end(), [](const UseIndex::Symbol& symbol) { return isMember(symbol); })) {
            return std::nullopt;
        }
        SymbolNames names(*each.document->session);
        const auto symbolOf = [&](const Node* decl) {
            std::optional<UseIndex::Symbol> symbol = decl != nullptr ? names.of(decl) : std::nullopt;
            if (symbol && symbol->module.empty()) {
                symbol->module = each.identity;
            }
            return symbol;
        };
        const auto declOf = [](const sema::MessageInfo* message) {
            return message->accessorField != nullptr ? static_cast<const Node*>(message->accessorField->decl) : static_cast<const Node*>(message->decl);
        };
        const auto isOurs = [&](const Node* decl) {
            const std::optional<UseIndex::Symbol> symbol = symbolOf(decl);
            return symbol && family_.count(UseIndex::keyOf(symbol->module, symbol->name)) > 0;
        };
        const auto forms = [](const Name& name) {
            std::vector<std::string> result{name.whole};
            if (name.keywords.empty()) {
                result.push_back(name.whole + ":=");
            }
            return result;
        };
        const sema::SemanticModel& model = each.document->session->model();
        std::vector<const sema::ClassInfo*> classes;
        for (const sema::SemanticModel* from : {&model, static_cast<const sema::SemanticModel*>(model.blockModel.get())}) {
            for (size_t i = 0; from != nullptr && i < from->classes.size(); ++i) {
                classes.push_back(from->classes[i].get());
            }
        }
        for (const sema::ClassInfo* info : classes) {
            const sema::MessageInfo* classSide = info->lookupClassSide(old_.whole);
            const sema::MessageInfo* classTaken = classSide != nullptr && isOurs(declOf(classSide)) ? info->lookupClassSide(name_.whole) : nullptr;
            if (classTaken != nullptr) {
                const std::optional<UseIndex::Symbol> symbol = symbolOf(declOf(classTaken));
                return collision(quoted(info->name), symbol ? declarationOf(*symbol, uses_.searched) : std::nullopt);
            }
            const sema::FieldInfo* field = fieldOf(info, old_.whole);
            bool ours = field != nullptr && isOurs(field->decl);
            for (const std::string& selector : forms(old_)) {
                const sema::MessageInfo* message = ours ? nullptr : info->lookup(selector);
                ours = ours || (message != nullptr && isOurs(declOf(message)));
            }
            if (!ours) {
                continue;
            }
            const Node* taken = nullptr;
            bool found = false;
            if (const sema::FieldInfo* other = fieldOf(info, name_.whole); other != nullptr && (field != nullptr || other->isPublic)) {
                taken = other->decl;
                found = true;
            }
            for (const std::string& selector : forms(name_)) {
                const sema::MessageInfo* message = found || onlyPrivateFields_ ? nullptr : info->lookup(selector);
                if (message != nullptr) {
                    taken = declOf(message);
                    found = true;
                }
            }
            if (found) {
                const std::optional<UseIndex::Symbol> symbol = symbolOf(taken);
                return collision(quoted(info->name), symbol ? declarationOf(*symbol, uses_.searched) : std::nullopt);
            }
        }
        return std::nullopt;
    }

    const Uses& uses_;
    const Name& old_;
    const Name& name_;
    std::unordered_set<std::string> family_;
    bool onlyPrivateFields_ = true;
};

// One document before and after the edits.
struct Changed {
    Document* before = nullptr;
    Document* after = nullptr;
    std::string identity;
    EditMap edits;
    // Parameters that get a name of their own (`at: (int32)` -> `to: (at: int32)`): the label's place -> the name's.
    std::unordered_map<uint32_t, uint32_t> moved;
};

// Compares what every name means before and after. What differs is why the rename can't be done.
class MeaningCheck {
public:
    MeaningCheck(const Uses& uses, const std::vector<Changed>& documents, const Name& old, const Name& name)
        : uses_(uses), documents_(documents), old_(old), name_(name)
    {
        for (const UseIndex::Symbol& symbol : uses.family) {
            family_.insert(UseIndex::keyOf(symbol.module, symbol.name));
        }
        for (const Changed& each : documents) {
            before_.push_back({each.before, each.identity});
            after_.push_back({each.after, each.identity});
        }
    }

    std::optional<RenameRefusal> run()
    {
        for (const Changed& each : documents_) {
            compareProblems(each);
        }
        for (const Changed& each : documents_) {
            if (!compareUses(each)) {
                break;
            }
        }
        if (!culprit_ && !place_) {
            for (const Changed& each : documents_) {
                compareLinks(each);
            }
        }
        if (!culprit_ && !place_ && !problem_) {
            return std::nullopt;
        }
        if (!culprit_ && !uses_.family.empty() && isLocal(uses_.family.front())) {
            culprit_ = localWithTheName();
        }
        if (culprit_) {
            return RenameRefusal{"rename.collision",
                                 "there's a " + quoted(name_.whole) + " already, and with " + quoted(old_.whole) + " renamed to it a use would mean the other one",
                                 culprit_};
        }
        if (problem_) {
            const bool syntax = problem_->code.rfind("parse.", 0) == 0 || problem_->code.rfind("lex.", 0) == 0;
            return RenameRefusal{syntax ? "rename.invalidName" : "rename.changesMeaning",
                                 "with " + quoted(old_.whole) + " renamed to " + quoted(name_.whole) + ": " + problem_->message, problemPlace_};
        }
        return RenameRefusal{"rename.changesMeaning", "this would mean something else with " + quoted(old_.whole) + " renamed to " + quoted(name_.whole), place_};
    }

private:
    struct Row {
        uint32_t begin;
        bool local;   // of two names at one place, the parameter is last
        const UseIndex::Use* use;
        const UseIndex::Symbol* symbol;
    };

    static std::string keyOf(const UseIndex::Symbol& symbol, const std::string& identity)
    {
        return UseIndex::keyOf(symbol.module.empty() || isLocal(symbol) ? identity : symbol.module, symbol.name);
    }

    static std::vector<Row> rowsOf(const UseIndex& uses, const Changed* moved)
    {
        std::vector<Row> rows;
        for (const UseIndex::Use& use : uses.uses) {
            const UseIndex::Symbol& symbol = uses.symbols[use.symbol];
            uint32_t begin = use.parts.front().begin;
            if (moved != nullptr) {
                const auto place = isLocal(symbol) ? moved->moved.find(begin) : moved->moved.end();
                begin = place != moved->moved.end() ? place->second : moved->edits.toNew(begin);
            }
            rows.push_back({begin, isLocal(symbol), &use, &symbol});
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return std::tie(a.begin, a.local) < std::tie(b.begin, b.local); });
        return rows;
    }

    // New ones only: renaming can't be blamed for the others.
    void compareProblems(const Changed& each)
    {
        if (problem_) {
            return;
        }
        std::map<std::pair<std::string, uint32_t>, int> known;
        for (const Problem& problem : problemsOf(each.before->session->file(), each.before->session->diagnostics())) {
            ++known[{problem.code, each.edits.toNew(problem.range.offset)}];
        }
        for (Problem& problem : problemsOf(each.after->session->file(), each.after->session->diagnostics())) {
            if (--known[{problem.code, problem.range.offset}] < 0) {
                const uint32_t begin = each.edits.toOld(problem.range.offset);
                const uint32_t end = std::max(begin, each.edits.toOld(problem.range.endOffset));
                problemPlace_ = placeIn(*each.before, {begin, end});
                problem_ = std::move(problem);
                return;
            }
        }
    }

    bool compareUses(const Changed& each)
    {
        const std::vector<Row> before = rowsOf(*each.before->uses, &each);
        const std::vector<Row> after = rowsOf(*each.after->uses, nullptr);
        for (size_t i = 0; i < before.size() || i < after.size(); ++i) {
            const Row* a = i < before.size() ? &before[i] : nullptr;
            const Row* b = i < after.size() ? &after[i] : nullptr;
            if (a == nullptr || (b != nullptr && b->begin < a->begin)) {
                const uint32_t place = each.edits.toOld(b->begin);
                place_ = placeIn(*each.before, {place, place});
                return false;
            }
            const std::string from = keyOf(*a->symbol, each.identity);
            const std::string to = b != nullptr && b->begin == a->begin ? keyOf(*b->symbol, each.identity) : std::string();
            const bool same = !to.empty() && forward_.emplace(from, to).first->second == to && backward_.emplace(to, from).first->second == from;
            if (!same) {
                place_ = placeIn(*each.before, a->use->parts.front());
                culprit_ = family_.count(from) == 0 ? declaredBefore(from) : to.empty() ? std::nullopt : declaredAfter(to);
                return false;
            }
            if (a->use->kind != b->use->kind || a->use->implied != b->use->implied || a->use->parts.size() != b->use->parts.size()) {
                place_ = placeIn(*each.before, a->use->parts.front());
                return false;
            }
        }
        return true;
    }

    void compareLinks(const Changed& each)
    {
        const auto linksOf = [&](const UseIndex& uses, const std::unordered_map<std::string, std::string>& known, bool mapped) {
            std::set<std::pair<std::string, std::string>> links;
            for (const auto& [from, others] : uses.links) {
                const auto a = known.find(keyOf(uses.symbols[from], each.identity));
                for (const uint32_t other : others) {
                    const auto b = known.find(keyOf(uses.symbols[other], each.identity));
                    if (a != known.end() && b != known.end()) {
                        links.insert(mapped ? std::make_pair(a->second, b->second) : std::make_pair(a->first, b->first));
                    }
                }
            }
            return links;
        };
        if (!place_ && linksOf(*each.before->uses, forward_, true) != linksOf(*each.after->uses, backward_, false)) {
            place_ = startOfFile(each.before->path);
        }
    }

    static UseIndex::Symbol symbolOf(const std::string& key)
    {
        const size_t end = key.find('\n');
        return {key.substr(0, end), key.substr(end + 1), false, nullptr};
    }

    std::optional<Location> declaredBefore(const std::string& key) const { return declarationOf(symbolOf(key), before_); }

    // In the old text; none when that is of the family itself.
    std::optional<Location> declaredAfter(const std::string& key) const
    {
        const std::optional<Location> found = declarationOf(symbolOf(key), after_);
        if (!found) {
            return std::nullopt;
        }
        for (const Changed& each : documents_) {
            if (each.after->path != found->path) {
                continue;
            }
            const uint32_t begin = each.edits.toOld(found->range.offset);
            for (const Edit& edit : each.edits.edits()) {
                if (edit.begin == begin) {
                    return std::nullopt;
                }
            }
            return placeIn(*each.before, {begin, each.edits.toOld(found->range.endOffset)});
        }
        return std::nullopt;
    }

    // The nearest one declared in the same message.
    std::optional<Location> localWithTheName() const
    {
        const Changed& each = documents_.front();
        const std::string_view text = each.before->session->file().text();
        const uint32_t place = static_cast<uint32_t>(std::stoul(uses_.family.front().name.substr(1)));
        const Node* message = findInnermostNode(const_cast<Unit*>(each.before->session->unit()), place);
        while (message != nullptr && message->kind != NodeKind::messageDecl) {
            message = message->parent;
        }
        const SourceRange around = message != nullptr ? message->range : SourceRange{0, static_cast<uint32_t>(text.size())};
        const UseIndex::Use* nearest = nullptr;
        const auto distance = [&](const UseIndex::Use& use) {
            const uint32_t begin = use.parts.front().begin;
            return begin > place ? begin - place : place - begin;
        };
        for (const UseIndex::Use& use : each.before->uses->uses) {
            const SourceRange& part = use.parts.front();
            if (use.kind == ReferenceKind::declaration && isLocal(each.before->uses->symbols[use.symbol]) && part.begin >= around.begin &&
                part.end <= around.end && text.substr(part.begin, part.end - part.begin) == name_.whole &&
                (nearest == nullptr || distance(use) < distance(*nearest))) {
                nearest = &use;
            }
        }
        return nearest != nullptr ? std::optional<Location>(placeIn(*each.before, nearest->parts.front())) : std::nullopt;
    }

    const Uses& uses_;
    const std::vector<Changed>& documents_;
    const Name& old_;
    const Name& name_;
    std::vector<Searched> before_;
    std::vector<Searched> after_;
    std::unordered_set<std::string> family_;
    std::unordered_map<std::string, std::string> forward_;
    std::unordered_map<std::string, std::string> backward_;
    std::optional<Problem> problem_;
    std::optional<Location> problemPlace_;
    std::optional<Location> place_;     // the first use that differs
    std::optional<Location> culprit_;   // the other declaration it's about
};

// Each document's edits, for those that get any.
std::map<Document*, Changed> editsFor(const Uses& uses, const Name& old, const Name& name)
{
    std::map<Document*, Changed> result;
    for (const Site& site : uses.sites) {
        Changed& changed = result[site.document];
        const UseIndex& index = *site.document->uses;
        const auto nameApart = [&](uint32_t label, const std::string& own) {
            changed.edits.add(index.namedByLabel.at(label), index.namedByLabel.at(label), own + ": ");
            changed.moved[label] = 0;
        };
        const bool local = isLocal(index.symbols[site.use->symbol]);
        for (size_t i = 0; i < site.use->parts.size(); ++i) {
            const SourceRange& part = site.use->parts[i];
            if (local && index.namedByLabel.count(part.begin) > 0) {
                nameApart(part.begin, name.whole);   // the label is the message's
                continue;
            }
            const std::string& text = name.keywords.empty() ? name.whole : name.keywords[i];
            if (!name.keywords.empty() && text == old.keywords[i]) {
                continue;
            }
            changed.edits.add(part.begin, part.end, text);
            if (index.namedByLabel.count(part.begin) == 0 || site.use->kind == ReferenceKind::send) {
                continue;
            }
            // A parameter named by the label keeps its name, if anything uses it.
            const auto param = index.byKey.find(UseIndex::keyOf("", "@" + std::to_string(part.begin)));
            const auto count = param == index.byKey.end() ? 0 : std::count_if(index.uses.begin(), index.uses.end(), [&](const UseIndex::Use& use) {
                return use.symbol == param->second;
            });
            if (count > 1) {
                nameApart(part.begin, old.keywords[i].substr(0, old.keywords[i].size() - 1));
            }
        }
    }
    for (auto& [document, changed] : result) {
        changed.before = document;
        for (auto& [label, place] : changed.moved) {
            const uint32_t at = document->uses->namedByLabel.at(label);
            uint32_t inserted = 0;
            for (const Edit& edit : changed.edits.edits()) {
                if (edit.begin == at && edit.end == at) {
                    inserted = static_cast<uint32_t>(edit.text.size());
                }
            }
            place = changed.edits.toNew(at) - inserted;
        }
    }
    return result;
}

}

RenameRefusal Workspace::Impl::nothingAt(const Document& document, std::optional<uint32_t> offset)
{
    const auto at = [&](const char* code, std::string message, SourceRange range) { return RenameRefusal{code, std::move(message), placeIn(document, range)}; };
    const std::string_view text = document.session->file().text();
    if (offset) {
        DiagnosticEngine ignored;
        const lexer::TokenStream stream = lexer::tokenize(text, ignored);
        for (const lexer::Trivia& trivia : stream.trivia) {
            const bool comment = trivia.kind == lexer::TriviaKind::lineComment || trivia.kind == lexer::TriviaKind::blockComment;
            if (comment && *offset >= trivia.range.begin && *offset < trivia.range.end) {
                return at("rename.inText", "this is in a comment", trivia.range);
            }
        }
        // The caret may be right behind a word.
        for (const uint32_t place : {*offset, *offset > 0 ? *offset - 1 : *offset}) {
            for (const lexer::Token& token : stream.tokens) {
                if (place < token.range.begin || place >= token.range.end) {
                    continue;
                }
                const std::string word(token.text);
                switch (token.kind) {
                case lexer::TokenKind::stringLiteral:
                case lexer::TokenKind::stringHead:
                case lexer::TokenKind::stringMiddle:
                case lexer::TokenKind::stringTail:
                case lexer::TokenKind::charLiteral:
                    return at("rename.inText", "this is the text of a literal", token.range);
                case lexer::TokenKind::identifier:
                case lexer::TokenKind::keywordSelector:
                    return at("rename.builtIn",
                              quoted(word) + " isn't declared by bob source: it's built in, a label or the name of a module or namespace, or it can't be resolved",
                              token.range);
                default:
                    if (lexer::isReservedWord(token.text)) {
                        return at("rename.keyword", quoted(word) + " is a reserved word", token.range);
                    }
                    break;
                }
            }
        }
    }
    return {"rename.nothing", "there's no name here", std::nullopt};
}

std::optional<RenameRefusal> Workspace::Impl::refusalOf(const Uses& uses, const Document& document, const UseIndex::Use& at)
{
    const Name old = nameOf(document.uses->symbols[at.symbol], at, document.session->file().text());
    if (!uses.notAnalyzed.empty()) {
        const Document& broken = *uses.notAnalyzed.front();
        const bool parses = broken.session != nullptr && !broken.session->hasSyntaxError();
        std::optional<Location> location = startOfFile(broken.path);
        if (broken.session != nullptr) {
            for (const Problem& problem : problemsOf(broken.session->file(), broken.session->diagnostics())) {
                if (problem.severity == Severity::error) {
                    location->range = problem.range;
                    break;
                }
            }
        }
        return RenameRefusal{parses ? "rename.notAnalyzed" : "rename.syntaxError",
                             "'" + broken.path + "' may use " + quoted(old.whole) + (parses ? " but can't import its module" : " but has a syntax error"),
                             std::move(location)};
    }
    if (!uses.notSearched.empty()) {
        const auto isHome = [&](const std::string& module) {
            return std::any_of(uses.family.begin(), uses.family.end(), [&](const UseIndex::Symbol& symbol) { return symbol.module == module; });
        };
        const auto home = std::find_if(uses.notSearched.begin(), uses.notSearched.end(), isHome);
        const std::string& module = home != uses.notSearched.end() ? *home : uses.notSearched.front();
        std::optional<Location> location;
        for (const Searched& each : uses.searched) {
            const auto path = each.document->uses->interfacePaths.find(module);
            if (path != each.document->uses->interfacePaths.end() && !path->second.empty()) {
                location = startOfFile(path->second);
            }
        }
        return RenameRefusal{"rename.notSource",
                             quoted(old.whole) + (home != uses.notSearched.end() ? " is declared in module " : " may be used in module ") + quoted(module) +
                                 ", which isn't open as source",
                             std::move(location)};
    }
    for (const Site& site : uses.sites) {
        if (site.use->implied) {
            return RenameRefusal{"rename.implicitUse", quoted(old.whole) + " is sent here without being written, by a 'for' over an object or to store a changed value", placeIn(*site.document, site.use->parts.front())};
        }
    }
    for (const UseIndex::Symbol& symbol : uses.family) {
        auto message = nodeCast<MessageDecl>(symbol.decl);
        if (message == nullptr) {
            continue;
        }
        const bool inC = hasAttribute(message, "extern") && !hasAttribute(message, "symbol");
        if (message->messageKind == MessageKind::binary || isSpecial(message->selector) || inC) {
            return RenameRefusal{"rename.special",
                                 quoted(message->selector) + (message->messageKind == MessageKind::binary ? " is an operator"
                                                              : inC                                       ? " is the function's name in C; give it a @[symbol: \"...\"] first"
                                                                                                          : " has its name from bob, which runs it"),
                                 declarationOf(symbol, uses.searched)};
        }
    }
    for (const Searched& each : uses.searched) {
        const UseIndex& index = *each.document->uses;
        for (const UseIndex::Symbol& symbol : uses.family) {
            const auto id = index.byKey.find(UseIndex::keyOf(symbol.module == each.identity ? std::string() : symbol.module, symbol.name));
            const auto met = id != index.byKey.end() ? index.metByBuiltin.find(id->second) : index.metByBuiltin.end();
            if (met != index.metByBuiltin.end()) {
                return RenameRefusal{"rename.builtIn", "a generic block requires " + quoted(old.whole) + ", and " + quoted(met->second) + ", which fills in its blank, has it from bob itself",
                                     declarationOf(symbol, uses.searched)};
            }
        }
    }
    return std::nullopt;
}

PrepareRename Workspace::prepareRename(const std::string& path, Position position)
{
    Impl::Document& document = impl_->document(path);
    const query::Session& session = impl_->analyzed(document);
    PrepareRename result;
    const std::optional<uint32_t> offset = offsetOf(session.file(), position);
    const UseIndex::Use* at = offset && !session.hasSyntaxError() ? document.uses->at(*offset) : nullptr;
    if (at == nullptr) {
        result.refusal = Impl::nothingAt(document, offset);
        if (session.hasSyntaxError() && (result.refusal->code == "rename.builtIn" || result.refusal->code == "rename.nothing")) {
            result.refusal = RenameRefusal{"rename.syntaxError", "'" + document.path + "' has a syntax error", std::nullopt};
            for (const Problem& problem : problemsOf(session.file(), session.diagnostics())) {
                if (problem.severity == Severity::error) {
                    result.refusal->location = Location{document.path, problem.range, {}, std::nullopt};
                    break;
                }
            }
        }
        return result;
    }
    result.refusal = impl_->refusalOf(impl_->findUses(document, *at), document, *at);
    if (result.refusal) {
        return result;
    }
    SourceRange here = at->parts.front();
    for (const SourceRange& part : at->parts) {
        if (*offset >= part.begin && *offset <= part.end) {
            here = part;
        }
    }
    result.target = RenameTarget{rangeIn(session.file(), here), nameOf(document.uses->symbols[at->symbol], *at, session.file().text()).whole};
    return result;
}

Rename Workspace::rename(const std::string& path, Position position, const std::string& newName)
{
    Rename result;
    result.refusal = prepareRename(path, position).refusal;
    if (result.refusal) {
        return result;
    }
    Impl::Document& document = impl_->document(path);
    const query::Session& session = impl_->analyzed(document);
    const UseIndex::Use* at = document.uses->at(*offsetOf(session.file(), position));
    const UseIndex::Symbol& symbol = document.uses->symbols[at->symbol];
    const Name old = nameOf(symbol, *at, session.file().text());
    Name name;
    result.refusal = checkSpelling(symbol, old, newName, name);
    if (result.refusal || newName == old.whole) {
        return result;
    }
    const Impl::Uses uses = impl_->findUses(document, *at);
    result.refusal = CollisionFinder(uses, old, name).find();
    if (result.refusal) {
        return result;
    }

    std::map<Document*, Changed> edits = editsFor(uses, old, name);
    Workspace after;
    after.impl_->defaults_ = impl_->defaults_;
    for (auto& [key, other] : impl_->documents_) {
        const auto edited = edits.find(&other);
        after.open(other.path, edited != edits.end() ? edited->second.edits.applyTo(other.text) : other.text, other.version, other.options);
    }
    std::vector<Changed> changed;
    for (const Impl::Searched& each : uses.searched) {
        const auto edited = edits.find(each.document);
        const bool reads = std::any_of(uses.family.begin(), uses.family.end(),
                                       [&](const UseIndex::Symbol& member) { return each.document->uses->modules.count(member.module) > 0; });
        if (edited == edits.end() && !reads) {
            continue;
        }
        Changed& entry = changed.emplace_back(edited != edits.end() ? edited->second : Changed{});
        entry.before = each.document;
        entry.identity = each.identity;
        entry.after = &after.impl_->document(each.document->path);
        after.impl_->analyzed(*entry.after);
    }
    result.refusal = MeaningCheck(uses, changed, old, name).run();
    if (result.refusal) {
        return result;
    }
    for (const Impl::Searched& each : uses.searched) {
        const auto edited = edits.find(each.document);
        if (edited == edits.end() || edited->second.edits.edits().empty()) {
            continue;
        }
        FileEdits& file = result.files.emplace_back(FileEdits{each.document->path, each.document->version, {}});
        for (const Edit& edit : edited->second.edits.edits()) {
            file.edits.push_back({rangeIn(each.document->session->file(), {edit.begin, edit.end}), edit.text});
        }
    }
    return result;
}

}
