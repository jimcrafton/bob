#pragma once

#include "diagnostics/diagnostics.h"
#include "query.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The documents an editor has open and what the front end says about them (docs/serve.md).
// Plain structs only, so the JSON server and (later) Python can both wrap it.
namespace bob::serve {

// What `--module-path=`, `--profile=`, `--entry=`, `--reflect-max=` and `--contracts=` set for bobc.
struct Options {
    std::vector<std::string> modulePaths;
    std::string profile = "hosted";
    std::string entry;
    std::string reflectMax = "invoke";
    bool contractsOff = false;
};

// 1-based line, column in code points.
struct Position {
    uint32_t line = 0;
    uint32_t column = 0;
};

// End exclusive. `offset`/`endOffset` are UTF-8 bytes into the text.
struct Range {
    Position start;
    Position end;
    uint32_t offset = 0;
    uint32_t endOffset = 0;
};

struct Fix {
    Range range;
    std::string text;
};

struct Problem {
    Range range;
    Severity severity = Severity::error;
    std::string code;
    std::string message;
    std::vector<Fix> fixes;
};

struct OutlineItem {
    std::string kind;
    std::string name;
    std::string detail;
    Range range;
    Range nameRange;
    std::vector<OutlineItem> children;
};

struct Location {
    std::string path;
    Range range;
};

struct Hover {
    Range range;
    std::string text;
};

class Workspace {
public:
    void setDefaults(Options options) { defaults_ = std::move(options); }
    const Options& defaults() const { return defaults_; }

    // Opening an open document replaces it.
    void open(const std::string& path, std::string text, int64_t version, std::optional<Options> options = std::nullopt);
    // False when the path isn't open.
    bool change(const std::string& path, std::string text, int64_t version);
    bool close(const std::string& path);
    bool isOpen(const std::string& path) const;

    // These analyze the document if its text changed; the path must be open (else std::out_of_range).
    int64_t version(const std::string& path) const;
    std::vector<Problem> diagnostics(const std::string& path);
    std::vector<OutlineItem> outline(const std::string& path);
    std::vector<Location> definition(const std::string& path, Position position);
    std::optional<Hover> hover(const std::string& path, Position position);

    // The analysis behind the answers, for tools that want more.
    std::shared_ptr<const query::Session> session(const std::string& path);

    // Paths name one document whatever their case or slashes.
    static std::string keyOf(const std::string& path);

private:
    struct Document {
        std::string path;
        std::string text;
        int64_t version = 0;
        Options options;
        std::shared_ptr<query::Session> session;
        // Imported interfaces' texts, for positions in them, by interface path.
        std::map<std::string, std::unique_ptr<SourceFile>> interfaces;
    };

    Document& document(const std::string& path);
    const Document& document(const std::string& path) const;
    query::Session& analyzed(Document& document);

    Options defaults_;
    std::map<std::string, Document> documents_;
};

}
