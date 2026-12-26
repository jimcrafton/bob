#pragma once

#include "bob/tooling/types.h"
#include "query.h"

#include <cstdint>
#include <map>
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
    // Messages and fields that have to keep one name, both ways: an override and what it overrides, and so on.
    std::unordered_map<uint32_t, std::vector<uint32_t>> links;
    // Every module the analysis read, and those each was built with.
    std::map<std::string, std::vector<std::string>> modules;

    static std::string keyOf(const std::string& module, const std::string& name) { return module + '\n' + name; }
    // The use whose name is at `offset` (or ends there), or null.
    const Use* at(uint32_t offset) const;
};

UseIndex usesOf(const query::Session& session);

}
