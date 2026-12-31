#pragma once

#include "target.h"

#include <optional>
#include <string>
#include <vector>

namespace bob::driver {

struct ToolchainPaths;

struct LinkJob {
    TargetSystem target = TargetSystem::windows;
    std::vector<std::string> objects;
    std::string outputPath;
    // Empty: a hosted console program entered at the runtime's bobStart.
    // Otherwise a freestanding image entered at this symbol.
    std::string entrySymbol;
    bool uefi = false;
    // A hosted program for the GUI subsystem (no console window).
    bool windowsSubsystem = false;
    // `bobc --dll`: a DLL entered at bobDllMain, exporting these C symbols, with its
    // import library written to `importLibrary`.
    bool dll = false;
    std::vector<std::string> exports;
    std::string importLibrary;
    // The image shares bobrt.dll (design §6.9): its own entry (bobStart, or the bob DLL
    // entry), and bobrt.dll's import library in place of the static runtime. On macOS that's libbobrt.dylib.
    bool sharedRuntime = false;
    // `bobc -g`: a PDB beside the image, which names it.
    bool debugInfo = false;
    // Goes into that PDB: how a debugger shows the types.
    std::string natvisPath;

    std::vector<std::string> buildArguments(const ToolchainPaths& paths) const;

private:
    // ld.lld's, for a hosted Linux program; the options above for Windows images don't apply.
    std::vector<std::string> buildElfArguments(const ToolchainPaths& paths) const;
    // ld64.lld's, for a hosted macOS program or library.
    std::vector<std::string> buildMachOArguments(const ToolchainPaths& paths) const;
};

std::optional<std::string> runLink(const LinkJob& job, const ToolchainPaths& paths, std::string* commandLine);

}
