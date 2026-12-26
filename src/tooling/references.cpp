#include "workspaceImpl.h"

#include "sourceText.h"
#include "uses.h"

#include <algorithm>
#include <new>
#include <set>
#include <stdexcept>
#include <utility>

namespace bob::tooling {

namespace {

// What every open document knows about which module is built on which.
class ModuleGraph {
public:
    void add(const std::string& module, const std::vector<std::string>& dependencies)
    {
        dependencies_[module].insert(dependencies.begin(), dependencies.end());
    }

    // `module` is one of `homes` or built on one. A module nothing is known about may be.
    bool reaches(const std::string& module, const std::set<std::string>& homes) const
    {
        std::vector<std::string> pending{module};
        std::set<std::string> seen;
        while (!pending.empty()) {
            const std::string name = pending.back();
            pending.pop_back();
            if (homes.count(name) > 0) {
                return true;
            }
            if (!seen.insert(name).second) {
                continue;
            }
            const auto found = dependencies_.find(name);
            if (found == dependencies_.end()) {
                return true;
            }
            pending.insert(pending.end(), found->second.begin(), found->second.end());
        }
        return false;
    }

    const std::map<std::string, std::set<std::string>>& modules() const { return dependencies_; }

private:
    std::map<std::string, std::set<std::string>> dependencies_;
};

}

std::string Workspace::Impl::identityOf(const Document& document)
{
    // A program, or a module another open document stands in for: nothing imports it, so the path tells it apart.
    return !document.moduleName.empty() && provider(document.moduleName) == &document ? document.moduleName : '\0' + keyOf(document.path);
}

// The symbol and everything that has to keep one name with it, over `searched`: `Symbol::module` is an identity here.
std::vector<UseIndex::Symbol> Workspace::Impl::familyOf(UseIndex::Symbol symbol, const std::vector<Searched>& searched)
{
    std::vector<UseIndex::Symbol> family{std::move(symbol)};
    std::set<std::string> known{UseIndex::keyOf(family.front().module, family.front().name)};
    for (size_t i = 0; i < family.size(); ++i) {
        for (const Searched& each : searched) {
            const UseIndex& uses = *each.document->uses;
            const std::string module = family[i].module == each.identity ? std::string() : family[i].module;
            const auto id = uses.byKey.find(UseIndex::keyOf(module, family[i].name));
            const auto linked = id != uses.byKey.end() ? uses.links.find(id->second) : uses.links.end();
            if (linked == uses.links.end()) {
                continue;
            }
            for (const uint32_t other : linked->second) {
                UseIndex::Symbol next = uses.symbols[other];
                if (next.module.empty()) {
                    next.module = each.identity;
                }
                if (known.insert(UseIndex::keyOf(next.module, next.name)).second) {
                    family.push_back(std::move(next));
                }
            }
        }
    }
    return family;
}

Workspace::Impl::Uses Workspace::Impl::findUses(Document& document, const UseIndex::Use& use)
{
    Uses result;
    UseIndex::Symbol symbol = document.uses->symbols[use.symbol];
    if (symbol.module.empty()) {
        symbol.module = identityOf(document);
    }
    result.searched.push_back({&document, identityOf(document)});
    result.family = familyOf(symbol, result.searched);
    if (std::any_of(result.family.begin(), result.family.end(), [](const UseIndex::Symbol& each) { return each.shared; })) {
        result.searched.clear();
        std::vector<Document*> failed;
        for (auto& [key, other] : documents_) {
            try {
                if (!analyzed(other).hasSyntaxError()) {
                    result.searched.push_back({&other, identityOf(other)});
                    continue;
                }
            }
            catch (const std::bad_alloc&) {
                throw;
            }
            catch (const std::exception&) {
                // A bug in bob, which that document's own requests report.
            }
            failed.push_back(&other);
        }
        result.family = familyOf(symbol, result.searched);
        std::set<std::string> homes;
        for (const UseIndex::Symbol& each : result.family) {
            homes.insert(each.module);
        }
        ModuleGraph graph;
        for (const Searched& each : result.searched) {
            for (const auto& [module, dependencies] : each.document->uses->modules) {
                if (provider(module) == nullptr) {
                    graph.add(module, dependencies);
                }
            }
        }
        for (const auto& [key, other] : documents_) {
            if (!other.moduleName.empty()) {
                graph.add(other.moduleName, {other.imports.begin(), other.imports.end()});
            }
        }
        for (const auto& [module, dependencies] : graph.modules()) {
            if (provider(module) == nullptr && graph.reaches(module, homes)) {
                result.notSearched.push_back(module);
            }
        }
        // Modules that import each other don't see each other's names: what they'd use of it isn't known.
        for (const Searched& each : result.searched) {
            std::set<std::string> others = homes;
            others.erase(each.identity);
            const std::map<std::string, std::vector<std::string>>& read = each.document->uses->modules;
            if (std::any_of(each.document->imports.begin(), each.document->imports.end(),
                            [&](const std::string& module) { return read.count(module) == 0 && provider(module) != nullptr && !others.empty() && graph.reaches(module, others); })) {
                result.notAnalyzed.push_back(each.document);
            }
        }
        for (Document* other : failed) {
            const bool concerned = homes.count(identityOf(*other)) > 0 ||
                                   std::any_of(other->imports.begin(), other->imports.end(),
                                               [&](const std::string& module) { return graph.reaches(module, homes); });
            if (concerned) {
                result.notAnalyzed.push_back(other);
            }
        }
    }
    for (const Searched& each : result.searched) {
        const UseIndex& uses = *each.document->uses;
        std::set<uint32_t> wanted;
        for (const UseIndex::Symbol& member : result.family) {
            const auto id = uses.byKey.find(UseIndex::keyOf(member.module == each.identity ? std::string() : member.module, member.name));
            if (id != uses.byKey.end()) {
                wanted.insert(id->second);
            }
        }
        if (wanted.empty()) {
            continue;
        }
        for (const UseIndex::Use& found : uses.uses) {
            if (wanted.count(found.symbol) > 0) {
                result.sites.push_back({each.document, &found});
            }
        }
    }
    return result;
}

References Workspace::references(const std::string& path, Position position, bool includeDeclaration)
{
    Impl::Document& document = impl_->document(path);
    const query::Session& session = impl_->analyzed(document);
    References result;
    if (session.hasSyntaxError()) {
        result.notAnalyzed.push_back(document.path);
        return result;
    }
    const std::optional<uint32_t> offset = offsetOf(session.file(), position);
    const UseIndex::Use* at = offset ? document.uses->at(*offset) : nullptr;
    if (at == nullptr) {
        return result;
    }
    Impl::Uses uses = impl_->findUses(document, *at);
    result.notSearched = std::move(uses.notSearched);
    for (const Impl::Document* other : uses.notAnalyzed) {
        result.notAnalyzed.push_back(other->path);
    }
    for (const Impl::Site& site : uses.sites) {
        if (site.use->kind == ReferenceKind::declaration && !includeDeclaration) {
            continue;
        }
        Reference& reference = result.references.emplace_back();
        reference.kind = site.use->kind;
        reference.implied = site.use->implied;
        for (const SourceRange& part : site.use->parts) {
            reference.parts.push_back(rangeIn(site.document->session->file(), part));
        }
        reference.location = Location{site.document->path, reference.parts.front(), {}, std::nullopt};
    }
    return result;
}

}
