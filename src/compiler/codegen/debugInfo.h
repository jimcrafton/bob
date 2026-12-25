#pragma once

#include "source/sourceFile.h"

#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/DebugLoc.h>
#include <llvm/IR/Module.h>

#include <cstdint>
#include <string>

namespace bob::codegen::detail {

// `bobc -g`: the module's debug metadata, which LLVM writes as CodeView (docs/debugging.md).
class DebugInfo {
public:
    DebugInfo(llvm::Module& module, const SourceFile& source, bool optimized);

    // Describes `function` as compiled from the source at `offset`, under the name a debugger shows.
    // `artificial`: bobc made it, but it has source lines worth showing.
    void describe(llvm::Function* function, const std::string& name, uint32_t offset, bool artificial);

    // The location of `offset` in `function`; none when the function isn't described.
    llvm::DebugLoc at(const llvm::Function* function, uint32_t offset) const;

    // Once every function is emitted: a function that isn't described (glue) keeps no locations,
    // so a debugger steps over it, and every instruction of a described one has a location.
    void finish();

private:
    llvm::Module& module_;
    const SourceFile& source_;
    llvm::DIBuilder builder_;
    llvm::DIFile* file_ = nullptr;
    bool optimized_ = false;
};

}
