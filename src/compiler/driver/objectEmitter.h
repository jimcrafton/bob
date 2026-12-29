#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
class Module;
}

namespace bob::driver {

class PhaseTimes;

inline constexpr const char* windowsTargetTriple = "x86_64-pc-windows-msvc";

// `--cpu=` (docs/semantics.md "Vectors"): baseline, v2, v3, v4 or native. Whether a name
// is one is `isTargetCpu`.
bool isTargetCpu(const std::string& cpu);

// Sets the target triple and data layout, verifies the module, runs the
// optimization pipeline for `optLevel` (0-3) and writes a COFF object for `cpu`.
std::optional<std::string> emitObjectFile(llvm::Module& module, const std::string& objectPath, int optLevel,
                                          const std::string& cpu = "baseline", bool debugInfo = false, PhaseTimes* phases = nullptr);

std::optional<std::string> emitObjectFromIrFile(const std::string& irPath, const std::string& objectPath, int optLevel,
                                                const std::string& cpu = "baseline", bool debugInfo = false);

// Sets triple and data layout only (for --dump-llvm).
std::optional<std::string> prepareModule(llvm::Module& module);

// The x86-64 Windows data layout string; empty on failure with `error` set.
std::string targetDataLayout(std::string& error);

// Writes a COFF static library holding the object files, each a (path, member name) pair.
std::optional<std::string> writeStaticLibrary(const std::string& libraryPath, const std::vector<std::pair<std::string, std::string>>& objects);

}
