#pragma once

#include <llvm/IR/Module.h>

#include <string>
#include <vector>

namespace bob::codegen {

// Where an object compiled with -g keeps the Natvis of its types, for the link that needs it
// (driver/natvisFile.h). The linker leaves the section out of the image.
inline constexpr const char* natvisSection = ".natvis";

namespace detail {

// `bobc -g`: how a debugger shows the module's types (docs/debugging.md). Natvis finds a type by the name
// debug info gives it, and reads it as C++: a name it can't read gets no entry.
class Natvis {
public:
    // "(w = 3, h = 4)"
    void record(const std::string& name, const std::vector<std::string>& fields);
    // An object of a class: its name.
    void object(const std::string& name);

    void emit(llvm::Module& module) const;

private:
    void add(const std::string& name, const std::string& body);

    // Whole <Type> elements, in the order the types were described.
    std::vector<std::string> entries_;
};

}

}
