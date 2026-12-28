#pragma once

#include "semanticModel.h"

#include <string_view>

namespace bob::sema {

// The text of src/core/scalar.bob: the scalar types' messages, declared in bob (docs/semantics.md, "The core").
std::string_view coreSource();

// What `@[intrinsic: "int.add"]` stands for: how codegen makes such a send.
struct Intrinsic {
    const char* name;
    SendKind kind;
    const char* op;
};

const Intrinsic* intrinsicNamed(std::string_view name);

}
