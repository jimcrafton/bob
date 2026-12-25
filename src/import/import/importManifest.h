#pragma once

#include <string>
#include <vector>

// What bobimport reads (design §6.9, docs/bobimport.md): the headers to parse and
// the names to bind. Plain data, so tools and the Python layer can build one too.
namespace bob::import {

// `function CoCreateInstance makes IShellItem, IFileOpenDialog`: a message per interface
// that calls the function and answers the object it makes.
struct ImportFactory {
    std::string function;
    std::vector<std::string> interfaces;
};

// One DLL and the functions to bind from it (names, or patterns with `*`).
struct ImportLibrary {
    std::string name;  // "user32": the DLL user32.dll, the class User32
    std::vector<std::string> functions;
    std::vector<ImportFactory> factories;  // their functions are in `functions` too
    std::vector<std::string> owned;        // functions whose handle the caller must free; in `functions` too
};

struct ImportManifest {
    std::string module;
    std::string version = "1.0.0";
    std::vector<std::string> headers;    // `#include <…>`, in order
    // Windows.Win32.winmd: bind from Microsoft's Win32 metadata instead of headers.
    // Relative paths are relative to the manifest (bobimport resolves them).
    std::string metadata;
    std::vector<std::string> defines;    // NAME or NAME=VALUE
    std::vector<std::string> arguments;  // extra clang arguments, as written
    std::vector<ImportLibrary> libraries;
    std::vector<std::string> constants;  // macro and enum constant names or patterns
    std::vector<std::string> types;      // records and typedefs to bind even if no function needs them
    std::vector<std::string> rawStrings; // functions whose C string parameters stay pointers (MAKEINTRESOURCE ones)
    std::vector<std::string> anyThread;  // COM interfaces whose objects any thread may use and release
};

// `line: message` for each problem; the manifest is usable when there are none.
struct ManifestProblem {
    int line = 0;
    std::string message;
};

ImportManifest parseManifest(const std::string& text, std::vector<ManifestProblem>& problems);

// `*` matches any run of characters (including none); everything else matches itself.
bool matchesPattern(const std::string& pattern, const std::string& name);

}
