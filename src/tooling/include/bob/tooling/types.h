#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// What a Workspace takes and answers. Plain structs only, so the JSON server and (later) Python can both wrap them.
namespace bob::tooling {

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

enum class Severity {
    error,
    warning,
    note,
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

enum class ReferenceKind {
    declaration,
    read,         // of a variable, field, constant or enum member
    write,
    send,         // of a message, or of what a field generates: its getter, its setter, its part of `Point x: 1 y: 2`
    override,     // the declaration of a message that replaces a superclass's, a protocol's default or a field's accessor
    implements,   // the declaration of a message or field that meets a protocol's requirement
    typeUse,
    import,       // in a `use x { A, B };` list
};

// `location.range` is the first of `parts`, the pieces the name is written in: `at: 1 put: x` has two.
struct Reference {
    Location location;
    ReferenceKind kind = ReferenceKind::read;
    std::vector<Range> parts;
    // The name isn't written there: `for x in list` sends `do:`, and the range is that of `list`.
    bool implied = false;
};

struct References {
    std::vector<Reference> references;        // by path, then position
    std::vector<std::string> notSearched;     // modules read from a `.bobi` that may have more
    std::vector<std::string> notAnalyzed;     // open documents that may have more: they don't parse, or can't import it
};

// Why a name can't be changed (docs/tooling.md, "Rename", has the codes), and what stands in the way.
struct RenameRefusal {
    std::string code;
    std::string message;
    std::optional<Location> location;
};

// `range` is the piece of the name at the position; `placeholder` the whole of it, as `rename` takes it (`at:put:`).
struct RenameTarget {
    Range range;
    std::string placeholder;
};

// One of the two is set.
struct PrepareRename {
    std::optional<RenameTarget> target;
    std::optional<RenameRefusal> refusal;
};

struct TextEdit {
    Range range;
    std::string newText;
};

// `version` is that of the text the edits are for. They're sorted, don't overlap, and all count from that text.
struct FileEdits {
    std::string path;
    int64_t version = 0;
    std::vector<TextEdit> edits;
};

// Every edit, or a refusal and none.
struct Rename {
    std::vector<FileEdits> files;
    std::optional<RenameRefusal> refusal;
};

struct Hover {
    Range range;
    std::string text;
};

enum class SemanticKind {
    classType,
    protocol,
    record,
    enumType,
    enumCase,
    alias,
    distinctType,     // `type Meters := int32;`, a range or an opaque handle too
    message,          // an object's or value's, or the unit's own
    classMessage,     // sent to a type
    field,            // of a class, record or tuple, and a @[threadLocal] variable
    local,
    parameter,
    blockParameter,
    constant,
    module,           // and a program's own name
    nameSpace,
};

// One identifier, or one keyword of a selector (`at:`), on one line.
struct SemanticToken {
    Range range;
    SemanticKind kind = SemanticKind::local;
    bool isDeclaration = false;
    bool isReadonly = false;    // a constant, a `readable` field, or a variable that can't be assigned
    bool isMutating = false;    // a message that changes the value it's sent to
    bool isAbstract = false;    // a message without a body, or a class that has one it doesn't define
};

// A type where it's used. Either a container (`container` set, its parts in `key` and `value`) or a name; `optional`
// (`T?`) goes with both.
struct TypeUse {
    std::string text;                  // as written; the compiler's name for a part an alias stands for
    std::optional<Range> range;        // none for such a part
    bool resolved = false;
    bool optional = false;
    std::string container;             // array, fixedArray, dictionary, hashtable, set, pointer, slice, port, task, class (`Class of: T`)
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
    std::string access;                // public, readable (a field only), private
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
    bool isAbstract = false;           // no body: a protocol message without a default, or an abstract one
    bool overrides = false;            // replaces a superclass's message or a protocol's default
    bool implements = false;           // a protocol it conforms to, or a superclass, declares it without a body
    bool isExtension = false;          // written in an `extends`, so outside the type's range
    Range range;
    Range nameRange;
    std::vector<ParameterItem> parameters;
    std::optional<TypeUse> returnType;
    bool isOpen = false;               // subclasses in other modules may override it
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
    std::vector<std::string> blanks;   // of a class in a generic block, as written: "T: type", "size: int32"
    bool isOpen = false;               // a class other modules may inherit
};

}
