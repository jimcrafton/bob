#pragma once

#include "import/importManifest.h"

#include <string>
#include <vector>

// bobimport (design §6.9, docs/bobimport.md): C headers in, a bob module out.
// libclang parses the headers as the C compiler would for x64 Windows; the
// functions, constants and types the manifest names, and every type they need,
// become bob declarations: records, named types, constants, and C imports
// grouped in one class per DLL.
namespace bob::import {

struct ImportedLibrary {
    std::string name;                    // "user32"
    std::string className;               // "User32": what bob code sends the functions to
    std::vector<std::string> functions;  // the C names bound
    std::string defText;                 // a .def file for llvm-dlltool: LIBRARY user32.dll, EXPORTS …
};

struct ImportResult {
    std::string moduleSource;  // the generated `module` unit
    std::vector<ImportedLibrary> libraries;
    // Declarations left out, and why ("'INPUT' has a union field: unions aren't bound yet").
    std::vector<std::string> notes;
    // Problems that stop the import: clang errors in the headers, manifest names that matched nothing.
    std::vector<std::string> errors;
    int functionCount = 0;
    int recordCount = 0;
    int typeCount = 0;
    int constantCount = 0;
    int interfaceCount = 0;  // COM interfaces (the metadata front end)
};

// `manifestName` appears in the generated file's header comment.
ImportResult importHeaders(const ImportManifest& manifest, const std::string& manifestName);

}
