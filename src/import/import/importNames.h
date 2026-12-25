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
// The first word in lower case, a leading acronym whole: SHCreateItem -> shCreateItem.
std::string lowerWord(std::string name);

// A field or parameter name bob accepts: starts lower case, isn't reserved or a built-in type name.
std::string bobName(std::string name, size_t index);

// The first keyword for a C function or COM method: GetMessageW -> getMessageW.
std::string messageName(const std::string& cName);

// Hungarian prefixes dropped from parameter labels (lpClassName -> className, ppIFactory -> factory).
std::string withoutPrefix(const std::string& name);

// Keyword labels for C parameter names, never two the same: without their Hungarian
// prefixes, except on those that would then be alike.
std::vector<std::string> parameterLabels(const std::vector<std::string>& names);

// The class that owns a COM interface's objects: ID2D1Factory -> D2D1Factory. Keeps clear
// of bob's own type names (IFile -> FileObject).
std::string interfaceClassName(const std::string& interfaceName);

}
