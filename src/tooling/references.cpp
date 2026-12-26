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
    UseIndex::Symbol symbol = document.uses->symbols[at->symbol];
    if (symbol.module.empty()) {
        symbol.module = impl_->identityOf(document);
    }
    std::vector<Impl::Searched> searched{{&document, impl_->identityOf(document)}};
    std::vector<UseIndex::Symbol> family = impl_->familyOf(symbol, searched);
    if (std::any_of(family.begin(), family.end(), [](const UseIndex::Symbol& each) { return each.shared; })) {
        searched.clear();
        std::vector<Impl::Document*> failed;
        for (auto& [key, other] : impl_->documents_) {
            try {
                if (!impl_->analyzed(other).hasSyntaxError()) {
                    searched.push_back({&other, impl_->identityOf(other)});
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
        family = impl_->familyOf(symbol, searched);
        std::set<std::string> homes;
        for (const UseIndex::Symbol& each : family) {
            homes.insert(each.module);
        }
        ModuleGraph graph;
        for (const Impl::Searched& each : searched) {
            for (const auto& [module, dependencies] : each.document->uses->modules) {
                if (impl_->provider(module) == nullptr) {
                    graph.add(module, dependencies);
                }
            }
        }
        for (const auto& [key, other] : impl_->documents_) {
            if (!other.moduleName.empty()) {
                graph.add(other.moduleName, {other.imports.begin(), other.imports.end()});
            }
        }
        for (const auto& [module, dependencies] : graph.modules()) {
            if (impl_->provider(module) == nullptr && graph.reaches(module, homes)) {
                result.notSearched.push_back(module);
            }
        }
        for (const Impl::Document* other : failed) {
            const bool concerned = homes.count(impl_->identityOf(*other)) > 0 ||
                                   std::any_of(other->imports.begin(), other->imports.end(),
                                               [&](const std::string& module) { return graph.reaches(module, homes); });
            if (concerned) {
                result.notAnalyzed.push_back(other->path);
            }
        }
    }
    for (const Impl::Searched& each : searched) {
        const UseIndex& uses = *each.document->uses;
        std::set<uint32_t> wanted;
        for (const UseIndex::Symbol& member : family) {
            const auto id = uses.byKey.find(UseIndex::keyOf(member.module == each.identity ? std::string() : member.module, member.name));
            if (id != uses.byKey.end()) {
                wanted.insert(id->second);
            }
        }
        if (wanted.empty()) {
            continue;
        }
        const SourceFile& file = each.document->session->file();
        for (const UseIndex::Use& use : uses.uses) {
            if (wanted.count(use.symbol) == 0 || (use.kind == ReferenceKind::declaration && !includeDeclaration)) {
                continue;
            }
            Reference& reference = result.references.emplace_back();
            reference.kind = use.kind;
            reference.implied = use.implied;
            for (const SourceRange& part : use.parts) {
                reference.parts.push_back(rangeIn(file, part));
            }
            reference.location = Location{each.document->path, reference.parts.front(), {}, std::nullopt};
        }
    }
    return result;
}

}
