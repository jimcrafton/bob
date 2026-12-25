#pragma once

#include "bob/tooling/workspace.h"
#include "query.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

namespace bob::tooling {

struct Workspace::Impl {
    struct Document {
        std::string path;
        std::string text;
        int64_t version = 0;
        Options options;
        std::shared_ptr<query::Session> session;
        // Imported interfaces' texts, for positions in them, by interface path.
        std::map<std::string, std::unique_ptr<SourceFile>> interfaces;
        // From the last analysis: the module or lib it is (empty for a program), the modules it imports, and its
        // interface as an importer sees it (made when one asks).
        std::string moduleName;
        std::set<std::string> imports;
        std::optional<std::string> interfaceText;
    };

    Document& document(const std::string& path);
    query::Session& analyzed(Document& document);
    // Every other open module's interface, made from its text, for `document`'s imports.
    std::map<std::string, sema::InterfaceText> openInterfaces(const Document& document);
    // Where `decl` (in `module`'s interface `file`) is in the module's source, when the source can be found.
    std::optional<Location> inSource(const Document& document, const sema::ModuleInfo& module, const SourceFile& file, const ast::Node* decl);

    Options defaults_;
    std::map<std::string, Document> documents_;
    std::set<std::string> analyzing_;   // keys of documents being analyzed (an import cycle stops there)
    std::function<void(const std::string& path)> onAnalyze_;   // called as each analysis starts
};

// For bob's own tests: public clients see only Workspace.
struct WorkspaceInternals {
    static Workspace::Impl& of(Workspace& workspace) { return *workspace.impl_; }
};

}
