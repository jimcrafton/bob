#pragma once

#include <string>
#include <vector>

// How bobimport names things in bob (docs/bobimport.md), shared by the header and
// metadata front ends.
namespace bob::import {

// As interfaces write it: a type message is grouped when it's another type's argument.
std::string grouped(const std::string& type);

bool startsUpper(const std::string& name);
std::string capitalized(std::string name);
std::string lowerFirst(std::string name);

// A field or parameter name bob accepts: starts lower case, isn't reserved or a built-in type name.
std::string bobName(std::string name, size_t index);

// Hungarian prefixes dropped from parameter labels (lpClassName -> className).
std::string withoutPrefix(const std::string& name);

// Keyword labels for C parameter names: without their Hungarian prefixes unless that
// makes two alike, and never two the same.
std::vector<std::string> parameterLabels(const std::vector<std::string>& names);

// The class that owns a COM interface's objects: ID2D1Factory -> D2D1Factory. Keeps clear
// of bob's own type names (IFile -> FileObject).
std::string interfaceClassName(const std::string& interfaceName);

}
