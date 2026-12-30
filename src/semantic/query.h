#pragma once

#include "analyzer.h"
#include "parser/parser.h"
#include "source/sourceFile.h"

#include <memory>
#include <string>
#include <vector>

// The query API over an analyzed unit (design §11.4), for tools and the Python
// bindings (src/python, docs/python.md). It only parses and analyzes: constants
// aren't computed (that needs the compiler's JIT), so their values aren't here.
namespace bob::query {

// A send site of the unit: its node, how it's implemented, its selector and where
// the selector starts.
struct SendSite {
    const ast::Node* node = nullptr;
    const sema::SendInfo* info = nullptr;
    std::string selector;
    uint32_t offset = 0;
};

// One analyzed unit: the source, its syntax tree, its semantic model and the
// diagnostics, owned together, so whatever a tool takes from a session stays valid
// for as long as the session does. Analysis always completes, so a unit with errors
// still has a (partial) model.
class Session {
public:
    // Imports are looked up next to `path`, then in `options.modulePaths`. Null, with
    // `error` set, when the file can't be read.
    static std::shared_ptr<Session> analyzeFile(const std::string& path, sema::AnalyzeOptions options, std::string& error);
    static std::shared_ptr<Session> analyzeSource(std::string text, std::string path, sema::AnalyzeOptions options);

    const SourceFile& file() const { return *file_; }
    const ast::Unit* unit() const { return parsed_.unit; }
    const sema::SemanticModel& model() const { return model_; }
    const DiagnosticEngine& diagnostics() const { return diagnostics_; }
    // The unit didn't parse, so it wasn't analyzed and the model is empty.
    bool hasSyntaxError() const { return syntaxError_; }
    LineColumn position(uint32_t offset) const { return file_->lineColumn(offset); }
    // A node of this unit (not of an imported module), or null.
    const ast::Node* node(ast::NodeId id) const;

    // What the unit itself declares: not imported, not built in. In declaration order.
    std::vector<const sema::ClassInfo*> classes() const;
    std::vector<const sema::RecordInfo*> records() const;
    std::vector<const sema::EnumInfo*> enums() const;
    // The program's own messages (`msg` at unit level).
    std::vector<const sema::MessageInfo*> programMessages() const;
    // Every block literal written in the unit, in source order.
    std::vector<const sema::BlockInfo*> blocks() const;

    // Every send site in the unit, in source order.
    std::vector<SendSite> sends() const;
    // The send sites in one message's body (blocks inside it too), in source order.
    std::vector<SendSite> sendsIn(const sema::MessageInfo* message) const;

private:
    Session() = default;
    SendSite site(const ast::Node* node, const sema::SendInfo& info) const;
    void analyze(sema::AnalyzeOptions options);

    std::unique_ptr<SourceFile> file_;
    parser::ParsedUnit parsed_;
    sema::SemanticModel model_;
    DiagnosticEngine diagnostics_;
    bool syntaxError_ = false;
};

// Stable names for tools: "directMethodCall", "classType", …
const char* sendKindName(sema::SendKind kind);
const char* typeKindName(sema::TypeKind kind);

}
