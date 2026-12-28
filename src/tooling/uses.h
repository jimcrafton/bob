#pragma once

#include "ast/ast.h"
#include "bob/tooling/types.h"
#include "query.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace bob::tooling {

// Every name in one analyzed document that stands for a declaration, and which one (docs/tooling.md, "Symbols").
struct UseIndex {
    // A declaration, named the same way in every document that uses it.
    struct Symbol {
        std::string module;    // empty: this document's own
        std::string name;      // its path in there: `net.Socket`, `net.Socket#port`, `net.Socket>>send:to:`, a local's `@offset`
        bool shared = false;   // other modules can use it
        const ast::Node* decl = nullptr;   // null for a local; lives as long as the document's session
        SemanticToken meaning;             // without its range
    };
    // A name that stands for something that isn't a symbol: a built-in message or type, a tuple's label, a module or namespace.
    struct Name {
        SourceRange range;
        SemanticToken meaning;
    };
    struct Use {
        uint32_t symbol = 0;
        ReferenceKind kind = ReferenceKind::read;
        bool implied = false;
        std::vector<SourceRange> parts;
    };

    std::vector<Symbol> symbols;
    std::unordered_map<std::string, uint32_t> byKey;   // keyOf(module, name)
    std::vector<Use> uses;                             // in source order
    std::vector<Name> names;                           // in no order; one may be at a use's place, which then counts
    // Messages and fields that have to keep one name, both ways: an override and what it overrides, and so on.
    std::unordered_map<uint32_t, std::vector<uint32_t>> links;
    // Messages a generic block requires that some type has from bob itself: which type.
    std::unordered_map<uint32_t, std::string> metByBuiltin;
    // Every module the analysis read, and those each was built with.
    std::map<std::string, std::vector<std::string>> modules;
    std::map<std::string, std::string> interfacePaths;   // of those, by name
    // Parameters named by their label (`at: (int32)`): where the label begins -> where a name of their own would go.
    std::unordered_map<uint32_t, uint32_t> namedByLabel;

    static std::string keyOf(const std::string& module, const std::string& name) { return module + '\n' + name; }
    // The use whose name is at `offset` (or ends there), or null.
    const Use* at(uint32_t offset) const;
};

UseIndex usesOf(const query::Session& session);

class UseCollector;

// Where a piece of the unit's text is analyzed: a generic block's code in the copy of it that is filled in with its own
// blanks (SemanticModel::blockModel), everything else in the unit itself.
struct AnalyzedCode {
    const sema::SemanticModel* model = nullptr;
    const ast::Node* root = nullptr;
};
AnalyzedCode codeAt(const query::Session& session, uint32_t offset);
// The trees codeAt chooses from, besides the unit. Each has a class, an `extends` or a `requires` of a generic block.
std::vector<const ast::Node*> blockCode(const query::Session& session);
// The class in the generic block that `info` was made from, or its own declaration.
const ast::Node* writtenClass(const sema::ClassInfo* info);
// The same of any type's origin and declaration.
const ast::Node* writtenType(const sema::Origin& origin, const ast::Node* decl);
// What a class, record or enum is called where it's declared; empty for anything else.
std::string_view typeNameOf(const ast::Node* decl);

// The symbols of any declaration a session knows, used or not.
class SymbolNames {
public:
    explicit SymbolNames(const query::Session& session);
    ~SymbolNames();
    // Null for what bob itself declares.
    std::optional<UseIndex::Symbol> of(const ast::Node* decl);

private:
    std::unique_ptr<UseCollector> collector_;
};

}
