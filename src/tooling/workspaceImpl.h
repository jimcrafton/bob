#pragma once

#include "bob/tooling/workspace.h"
#include "moduleSearch.h"
#include "query.h"
#include "uses.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

namespace bob::tooling {

struct Workspace::Impl {
    // The analysis `complete` answers from while the text has a syntax error: a repaired copy's (repair.h).
    struct Draft {
        std::string source;   // the text without the word being typed: the draft serves while it's the same
        std::shared_ptr<query::Session> session;   // null: there's no copy that parses
        std::set<std::string> loaded;
    };

    // The document's last text without a syntax error, which `semanticTokens` answers from while it has one. Only its own
    // texts decide what it is, not what was asked: the analysis is made anew when there's none.
    struct Clean {
        std::string text;
        std::shared_ptr<query::Session> session;
        std::optional<UseIndex> uses;
        std::set<std::string> loaded;
    };

    struct Document {
        std::string path;
        std::string text;
        int64_t version = 0;
        Options options;
        // From parsing the text alone: the module or lib it is (empty for a program) and what it imports.
        std::string moduleName;
        std::set<std::string> imports;
        bool parses = false;
        // From an analysis: every module it read, so also those a `.bobi` in between imports. `loaded` outlives the
        // session (a change of one of them still concerns this document); `extraImports`, the open ones the
        // imports alone didn't lead to, goes with the session.
        std::set<std::string> loaded;
        std::set<std::string> extraImports;
        std::shared_ptr<query::Session> session;
        // Made with the session, and there while it is.
        std::optional<UseIndex> uses;
        // Imported interfaces' texts, for positions in them, by interface path.
        std::map<std::string, std::unique_ptr<SourceFile>> interfaces;
        // Its interface as an importer sees it (made when one asks); empty when it can't be written.
        std::optional<std::string> interfaceText;
        // Outlives a change of the text, but not of its options or of what it imports.
        std::optional<Draft> draft;
        // Set while the text has a syntax error, if an earlier one had none.
        std::optional<Clean> clean;

        void dropAnalysis()
        {
            session.reset();
            uses.reset();
            interfaces.clear();
            interfaceText.reset();
            extraImports.clear();
        }
    };

    // What analyzing one document takes: the documents it reaches, imported ones first, without the others in its own
    // import cycle. `cycles`: documents that import each other have the same number.
    struct Plan {
        std::vector<Document*> order;
        std::map<const Document*, size_t> cycles;
    };

    Document& document(const std::string& path);
    // What a document is for: its platform folder's system, else this machine's.
    static sema::ModulePlatform platformOf(const Document& document);
    // The open document `import name;` means, or null. Of two as good for the platform, the last by key.
    Document* provider(const std::string& name, const sema::ModulePlatform& platform = {hostSystem, true});
    std::vector<Document*> importedBy(const Document& document);
    // Its entries in `modules_` and `importers_`; removed before its names change and added after.
    void addNames(const std::string& key, const Document& document);
    void removeNames(const std::string& key, const Document& document);
    // Opened anew: its options, its place or what it is changed.
    void dropEarlier(Document& document);
    // A new text: its names, and the analysis dropped.
    void setText(Document& document, std::string text, int64_t version);
    // Drops the analyses of the documents that import `names`, directly or through other modules; returns their paths.
    std::vector<std::string> dropImporters(const std::string& key, std::set<std::string> names);

    Plan planFor(Document& document);
    query::Session& analyzed(Document& document);
    // False when it read an open module's `.bobi` because the imports hadn't led there: it needs a new plan.
    bool analyze(Document& document, const Plan& plan);
    // What analyzing `text` as `document` gives. `reached`: the open documents whose interfaces it was given.
    std::shared_ptr<query::Session> analyzeText(const Document& document, const std::string& text, const Plan& plan,
                                                std::set<const Document*>& reached);
    // The modules `session` read; `missed` gets the open ones not in `reached`.
    std::set<std::string> modulesOf(const Document& document, const query::Session& session, const std::set<const Document*>& reached, std::set<std::string>& missed);
    // The analysis of `text`, something else than the document's own, and in `loaded` the modules it read.
    std::shared_ptr<query::Session> analyzeCopy(Document& document, const std::string& text, std::set<std::string>& loaded);
    // `clean` with its analysis; null when there's none.
    const Clean* cleanAnalysis(Document& document);
    // The analysis to complete the word [wordBegin, wordEnd) from: the document's own, or a draft's. Null when neither can be had.
    std::shared_ptr<query::Session> forCompletion(Document& document, uint32_t wordBegin, uint32_t wordEnd);
    // The open modules' interfaces, made from their texts, for `document`'s imports. `reached` gets all it leads to.
    std::map<std::string, sema::InterfaceText> interfacesFor(const Document& document, const Plan& plan, std::set<const Document*>& reached);
    struct Searched {
        Document* document;
        std::string identity;
    };
    // What a document's own symbols are of, for the others: its module, or what stands for it when no `import` can.
    std::string identityOf(const Document& document);
    std::vector<UseIndex::Symbol> familyOf(UseIndex::Symbol symbol, const std::vector<Searched>& searched);
    struct Site {
        Document* document;
        const UseIndex::Use* use;
    };
    // Every use of a symbol's family, and what couldn't be looked through (types.h, References).
    struct Uses {
        std::vector<UseIndex::Symbol> family;   // `module` is an identity
        std::vector<Searched> searched;
        std::vector<Site> sites;
        std::vector<std::string> notSearched;
        std::vector<Document*> notAnalyzed;
    };
    Uses findUses(Document& document, const UseIndex::Use& use);
    // Why `at` can't get another name, whatever that is.
    std::optional<RenameRefusal> refusalOf(const Uses& uses, const Document& document, const UseIndex::Use& at);
    // What stands where nothing that has a declaration does.
    static RenameRefusal nothingAt(const Document& document, std::optional<uint32_t> offset);
    // Where `decl` (in `module`'s interface `file`) is in the module's source, when the source can be found.
    std::optional<Location> inSource(const Document& document, const sema::ModuleInfo& module, const SourceFile& file, const ast::Node* decl);

    Options defaults_;
    std::map<std::string, Document> documents_;
    std::map<std::string, std::set<std::string>> modules_;     // module name -> the documents (keys) that are it
    std::map<std::string, std::set<std::string>> importers_;   // module name -> the documents that import or read it
    std::function<void(const std::string& path)> onAnalyze_;   // called as each analysis starts
};

// For this library's files and bob's own tests: public clients see only Workspace.
struct WorkspaceInternals {
    using Impl = Workspace::Impl;
    static Workspace::Impl& of(Workspace& workspace) { return *workspace.impl_; }
};

}
