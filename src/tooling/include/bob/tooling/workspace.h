#pragma once

#include "bob/tooling/types.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bob::query {
class Session;
}

namespace bob::tooling {

// The documents an editor has open and what the front end says about them (docs/tooling.md).
class Workspace {
public:
    Workspace();
    ~Workspace();
    // A moved-from workspace can only be destroyed or assigned to.
    Workspace(Workspace&& other) noexcept;
    Workspace& operator=(Workspace&& other) noexcept;
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    // For documents opened later.
    void setDefaults(Options options);
    const Options& defaults() const;

    // Opening an open document replaces it.
    void open(const std::string& path, std::string text, int64_t version, std::optional<Options> options = std::nullopt);
    // False when the path isn't open.
    bool change(const std::string& path, std::string text, int64_t version);
    bool close(const std::string& path);
    bool isOpen(const std::string& path) const;
    // As they were given to `open`, sorted by `keyOf`.
    std::vector<std::string> openPaths() const;

    // These analyze the document if its text changed; the path must be open (else std::out_of_range).
    int64_t version(const std::string& path) const;
    std::vector<Problem> diagnostics(const std::string& path);
    // The document doesn't parse, so nothing was checked and `classes` comes from the syntax only.
    bool hasSyntaxError(const std::string& path);
    std::vector<OutlineItem> outline(const std::string& path);
    // Every class, protocol, record and enum the document declares, in source order, for a class view.
    std::vector<TypeItem> classes(const std::string& path);
    std::vector<Location> definition(const std::string& path, Position position);
    std::optional<Hover> hover(const std::string& path, Position position);
    // After a receiver and a space (`item |`, `item co|`): the selectors of the receiver's static type (a class and
    // its superclasses and protocols, extensions, an enum's members on the type); otherwise the names in scope.
    // Filtered by the word typed so far.
    Completions complete(const std::string& path, Position position);

    // The open documents whose analysis took this one's interface (an open module or lib, its text as it is now),
    // directly or through another open module. Their analyses are dropped, so they are analyzed again against its
    // current text. Call after open and change, and before close.
    std::vector<std::string> importersOf(const std::string& path);

    // The analysis behind the answers. To use it, link bob::semantic and include its query.h.
    std::shared_ptr<const query::Session> session(const std::string& path);

    // Paths name one document whatever their case or slashes.
    static std::string keyOf(const std::string& path);

private:
    friend struct WorkspaceInternals;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
