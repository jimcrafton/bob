#pragma once

#include <optional>
#include <string>

namespace bob::driver {

// `llvm-dlltool -m i386:x86-64 -d user32.def -l user32.lib`, in process: an x64 import
// library for the DLL the module-definition file names. Answers an error message on failure.
std::optional<std::string> writeImportLibrary(const std::string& defPath, const std::string& libPath);

}
