#pragma once

#include <optional>
#include <string>
#include <vector>

namespace bob::driver {

// Writes the Natvis file of an image from what the objects and libraries linked into it carry
// (codegen/natvis.h). One that can't be read is left to the linker to report. Answers an error
// message on failure.
std::optional<std::string> writeNatvis(const std::vector<std::string>& inputs, const std::string& path);

}
