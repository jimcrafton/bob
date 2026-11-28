#pragma once

#include <optional>
#include <string>
#include <vector>

namespace bob::driver {

struct ToolchainPaths;

struct LinkJob {
    std::vector<std::string> objects;
    std::string outputPath;
    // Empty: a hosted console program entered at the runtime's bobStart.
    // Otherwise a freestanding image entered at this symbol.
    std::string entrySymbol;
    bool uefi = false;

    std::vector<std::string> buildArguments(const ToolchainPaths& paths) const;
};

std::optional<std::string> runLink(const LinkJob& job, const ToolchainPaths& paths, std::string* commandLine);

}
