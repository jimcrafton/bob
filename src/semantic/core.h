#pragma once

#include "semanticModel.h"
#include "source/sourceFile.h"

#include <string_view>

namespace bob::sema {

// The text of src/core/scalar.bob: the scalar types' messages, declared in bob (docs/semantics.md, "The core").
std::string_view coreSource();
// The same, under the path tools know it by: `bob:core/scalar.bob`, which is no file.
const SourceFile& coreFile();
// And of src/core/containers.bob, `bob:core/containers.bob`: the arrays' messages that are written in bob.
std::string_view containersSource();
const SourceFile& containersFile();

// What `@[intrinsic: "int.add"]` stands for: how codegen makes such a send.
struct Intrinsic {
    const char* name;
    SendKind kind;
    const char* op;
};

const Intrinsic* intrinsicNamed(std::string_view name);

}
