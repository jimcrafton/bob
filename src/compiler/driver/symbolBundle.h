#pragma once

#include <optional>
#include <string>

namespace bob::driver {

// `bobc -g` for macOS: `<image>.dSYM`, with the DWARF of the objects and libraries linked into the image, which dsymutil
// collects, and the lldb script that shows bob's types (lldbScript.py). `linker`: dsymutil may be beside it.
// Answers an error message on failure.
std::optional<std::string> writeSymbolBundle(const std::string& imagePath, const std::string& linker);

}
