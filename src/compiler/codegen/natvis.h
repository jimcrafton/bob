#pragma once

#include <llvm/IR/Module.h>

#include <set>
#include <string>
#include <vector>

namespace bob::codegen {

// Where an object compiled with -g keeps the Natvis of its types, for the link that needs it
// (driver/natvisFile.h). The linker leaves the section out of the image.
inline constexpr const char* natvisSection = ".natvis";

// The Natvis file of an image, from the entries in its objects' sections. What an object shows as depends on every
// class in the image, so those entries are written here.
std::string natvisDocument(const std::vector<std::string>& entries);

namespace detail {

// `bobc -g`: how a debugger shows the module's types (docs/debugging.md). Natvis finds a type by the name
// debug info gives it, and reads it as C++: a name it can't read gets no entry.
class Natvis {
public:
    // A part of a value: its bob name ("" shows the value alone), and the C++ expression for it ("" when there is none).
    struct Part {
        std::string name;
        std::string value;
    };

    // "(w = 3, h = 4)"
    void record(const std::string& name, const std::vector<Part>& fields);
    // "number: 42", "open". By tag.
    struct Case {
        uint64_t tag;
        std::string name;
        bool hasPayload;
        std::string value;
    };
    void payloadEnum(const std::string& name, const std::vector<Case>& cases);

    void string();
    void array();
    void slice();
    void optional();
    void block();
    // Dictionaries and hashtables, and sets, whose entries have no value.
    void table(const std::string& kind, bool hasValues);

    // `key` is its name in C++ identifiers: debug info has the class itself as `class_<key>`, the fields it declares as the
    // struct `<key>__fields`, and an object seen as one as `<key>__object`.
    struct Class {
        std::string type;
        std::string key;
        // Compiled here, so objects of exactly this class can be told by its address.
        bool isDefined = false;
        // The runtime has no name for it (reflection level `none`).
        bool isNameless = false;
        // The classes whose fields it has, by key, from the root.
        std::vector<std::string> fields;
        // The keys of every superclass and protocol.
        std::vector<std::string> ancestors;
    };
    void object(const Class& described);

    void emit(llvm::Module& module) const;

private:
    void add(const std::string& name, const std::string& body);

    // Whole <Type> elements and classes, in the order they were described.
    std::vector<std::string> entries_;
    std::set<std::string> seen_;
};

}

}
