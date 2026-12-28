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

    // Each returns the other open documents whose answers may differ now: they import this one, directly or through
    // other modules. Opening an open document replaces it; to change or close, the path must be open (else
    // std::out_of_range).
    std::vector<std::string> open(const std::string& path, std::string text, int64_t version, std::optional<Options> options = std::nullopt);
    std::vector<std::string> change(const std::string& path, std::string text, int64_t version);
    std::vector<std::string> close(const std::string& path);
    bool isOpen(const std::string& path) const;
    // As they were given to `open`, sorted by `keyOf`.
    std::vector<std::string> openPaths() const;

    // These analyze the document, and the open modules it imports, when that's needed; the path must be open (else
    // std::out_of_range). The answers don't depend on the order documents were opened or asked about in.
    int64_t version(const std::string& path) const;
    std::vector<Problem> diagnostics(const std::string& path);
    // The document doesn't parse, so nothing was checked and `classes` comes from the syntax only.
    bool hasSyntaxError(const std::string& path);
    std::vector<OutlineItem> outline(const std::string& path);
    // Every class, protocol, record and enum the document declares, in source order, for a class view.
    std::vector<TypeItem> classes(const std::string& path);
    // What each identifier in the text is, for colouring it, in order and apart. Keywords, `self`, operators, literals and
    // the built-in types that aren't classes, records or enums (`int32`, `string`, `array`) have none. With a syntax error, the
    // lines that are still as in the document's last text without one, as they were there; none if it never had one.
    std::vector<SemanticToken> semanticTokens(const std::string& path);
    // The messages of `int32` and the other scalar types are declared in bob's core, which is no file: their path is
    // `bob:core/scalar.bob`, and `builtinSource` has its text.
    std::vector<Location> definition(const std::string& path, Position position);
    // The text behind a path that starts with `bob:`, for a read-only view; none for any other path.
    static std::optional<std::string> builtinSource(const std::string& path);
    // Every use, in the open documents, of what the name at the position stands for. A message stands for its whole
    // family: what it overrides, what overrides it, the protocol messages it implements and their other
    // implementations, and the fields whose accessors take part. Without `includeDeclaration`, those of kind
    // `declaration` are left out.
    References references(const std::string& path, Position position, bool includeDeclaration);
    // The name at the position, as something `rename` can change.
    PrepareRename prepareRename(const std::string& path, Position position);
    // What to change so that everything `references` lists has `newName`, and every name still means what it did: the
    // result is analyzed before it's given. A keyword message's name is all of it, `at:put:`. Changes no document.
    Rename rename(const std::string& path, Position position, const std::string& newName);
    std::optional<Hover> hover(const std::string& path, Position position);
    // After a receiver and a space (`item |`, `item co|`): the selectors of the receiver's static type (a class and
    // its superclasses and protocols, extensions, an enum's members on the type); otherwise the names in scope.
    // Filtered by the word typed so far.
    Completions complete(const std::string& path, Position position);

    // The analysis behind the answers. To use it, link bob::semantic and include its query.h.
    std::shared_ptr<const query::Session> session(const std::string& path);

    // Paths name one document whatever the case of their ASCII letters or their slashes.
    static std::string keyOf(const std::string& path);

private:
    friend struct WorkspaceInternals;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
