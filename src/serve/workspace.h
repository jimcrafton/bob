#pragma once

#include "diagnostics/diagnostics.h"
#include "query.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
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

struct Completion {
    std::string name;     // what to put in place of the word typed so far (a whole selector: at:put:)
    std::string kind;     // message, local, parameter, field, class, protocol, record, enum, member, type, module
    std::string detail;   // the type, or Class>>selector -> result
};

// `range` is the word being typed (empty at a space), which a chosen item replaces.
struct Completions {
    Range range;
    std::string receiver;   // the receiver's type when the items are its selectors; empty for names in scope
    std::vector<Completion> items;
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
    // Set when the declaration was found in an imported module's interface and `path` is the module's source: where
    // it is in the interface, for a client that can't open the source.
    std::string interfacePath;
    std::optional<Range> interfaceRange;
};

struct Hover {
    Range range;
    std::string text;
};

// A type where it's used. Either a container (`container` set, its parts in `key` and `value`) or a name; `optional`
// (`T?`) goes with both.
struct TypeUse {
    std::string text;                  // as written; the compiler's name for a part an alias stands for
    std::optional<Range> range;        // none for such a part
    bool resolved = false;
    bool optional = false;
    std::string container;             // array, fixedArray, dictionary, hashtable, set, pointer, slice, port, task
    std::shared_ptr<const TypeUse> key;     // hashtable: the keys; fixedArray: the index type
    std::shared_ptr<const TypeUse> value;   // the elements or values
    std::string name;
    std::string kind;                  // class, protocol, record, enum, type, tuple, block, range, builtin
    std::string module;                // where the name is declared; empty when built in
    std::string space;                 // its namespace path there
    std::vector<std::string> attributes;    // the field's or parameter's, without the `@[ ]`
};

struct FieldItem {
    std::string name;
    std::string access;                // public, private
    Range range;
    Range nameRange;
    TypeUse type;
};

struct ParameterItem {
    std::string keyword;               // `at:`; empty for a binary message or a setter
    std::string name;
    Range range;
    Range nameRange;
    TypeUse type;
};

struct MessageItem {
    std::string selector;
    std::string access;
    bool classSide = false;
    bool isAbstract = false;           // a protocol message with no default
    bool overrides = false;            // replaces a superclass's message or a protocol's default
    bool implements = false;           // a protocol the type conforms to declares it
    bool isExtension = false;          // written in an `extends`, so outside the type's range
    Range range;
    Range nameRange;
    std::vector<ParameterItem> parameters;
    std::optional<TypeUse> returnType;
};

struct TypeItem {
    std::string kind;                  // class, protocol, record, enum
    std::string name;
    std::string module;
    std::string space;
    Range range;
    Range nameRange;
    std::optional<TypeUse> base;
    std::vector<TypeUse> protocols;
    std::vector<FieldItem> fields;
    std::vector<MessageItem> messages;
};

// A front end's diagnostics as the server reports them (bobc --diagnostics=json uses it too).
std::vector<Problem> problemsOf(const SourceFile& file, const DiagnosticEngine& diagnostics);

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
        // From the last analysis: the module or lib it is (empty for a program), the modules it imports, and its
        // interface as an importer sees it (made when one asks).
        std::string moduleName;
        std::set<std::string> imports;
        std::optional<std::string> interfaceText;
    };

    Document& document(const std::string& path);
    const Document& document(const std::string& path) const;
    query::Session& analyzed(Document& document);
    // Every other open module's interface, made from its text, for `document`'s imports.
    std::map<std::string, sema::InterfaceText> openInterfaces(const Document& document);
    // Where `decl` (in `module`'s interface `file`) is in the module's source, when the source can be found.
    std::optional<Location> inSource(const Document& document, const sema::ModuleInfo& module, const SourceFile& file, const ast::Node* decl);

    Options defaults_;
    std::map<std::string, Document> documents_;
    std::set<std::string> analyzing_;   // keys of documents being analyzed (an import cycle stops there)
};

}
