#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace bob {

// bob's strings are UTF-8, paths included, but on Windows std::filesystem::path reads and writes a std::string in the
// ANSI code page. Text that isn't UTF-8 gives a path no file can have.
std::filesystem::path pathFromUtf8(std::string_view text);
std::string utf8FromPath(const std::filesystem::path& path);

// False too when the file system can't say (a folder that can't be read); std::filesystem::exists throws then.
bool fileExists(const std::filesystem::path& path);

}
