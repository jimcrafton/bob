#pragma once

#include "target.h"
#include "targetFeatures.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
class Module;
}

namespace bob::driver {

class PhaseTimes;

// `--cpu=` (docs/semantics.md "Vectors"): baseline, v2, v3, v4 or native. Whether a name
// is one is `isTargetCpu`.
bool isTargetCpu(const std::string& cpu);

// What LLVM may use on `cpu`, for `Target` (docs/semantics.md "Target"). The default when this LLVM can't make code for
// `target`, which is reported when code is made.
TargetProcessor targetProcessor(TargetSystem target, const std::string& cpu);

// Sets the target triple and data layout, verifies the module if asked, runs the
// optimization pipeline for `optLevel` (0-3) and writes an object for `cpu` in
// the target's format (COFF or ELF).
std::optional<std::string> emitObjectFile(llvm::Module& module, TargetSystem target, const std::string& objectPath, int optLevel,
                                          const std::string& cpu = "baseline", bool debugInfo = false, bool verifyIr = true, PhaseTimes* phases = nullptr);

// Always verifies it: LLVM's parser accepts IR its back end can't take.
std::optional<std::string> emitObjectFromIrFile(const std::string& irPath, TargetSystem target, const std::string& objectPath, int optLevel,
                                                const std::string& cpu = "baseline", bool debugInfo = false);

// Sets triple and data layout only (for --dump-llvm).
std::optional<std::string> prepareModule(llvm::Module& module, TargetSystem target);

// The target's data layout string; empty on failure with `error` set.
std::string targetDataLayout(TargetSystem target, std::string& error);

// Writes a static library in the target's format, holding the object files, each a (path, member name) pair.
std::optional<std::string> writeStaticLibrary(TargetSystem target, const std::string& libraryPath,
                                              const std::vector<std::pair<std::string, std::string>>& objects);

}
