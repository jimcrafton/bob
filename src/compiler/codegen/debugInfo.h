#pragma once

#include "source/sourceFile.h"

#include <llvm/ADT/DenseMap.h>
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
    // `artificial`: bobc made it, but it has source lines worth showing. `signature`: null for none.
    void describe(llvm::Function* function, const std::string& name, uint32_t offset, bool artificial, llvm::DISubroutineType* signature);

    // The location of `offset` in `function`, or in `scope` inside it; none when the function isn't described.
    llvm::DebugLoc at(const llvm::Function* function, uint32_t offset, llvm::DIScope* scope = nullptr) const;

    // A variable of `scope`; `argument` is its position from 1 for a parameter, else 0.
    llvm::DILocalVariable* variable(llvm::DIScope* scope, const std::string& name, uint32_t line, llvm::DIType* type, unsigned argument, bool artificial);

    // An instruction went into `block`. Unoptimized code is laid out in the order blocks were filled,
    // which keeps each scope in one piece: LLVM drops a CodeView scope that isn't.
    void noteBlock(const llvm::BasicBlock* block);

    llvm::DIBuilder& builder() { return builder_; }
    llvm::DIFile* file() const { return file_; }
    uint32_t line(uint32_t offset) const { return source_.lineColumn(offset).line; }
    bool optimized() const { return optimized_; }

    // Once every function is emitted: a function that isn't described (glue) keeps no locations,
    // so a debugger steps over it, and every instruction of a described one has a location.
    void finish();

private:
    void orderBlocks(llvm::Function& function);

    llvm::Module& module_;
    const SourceFile& source_;
    llvm::DIBuilder builder_;
    llvm::DIFile* file_ = nullptr;
    bool optimized_ = false;
    llvm::DenseMap<const llvm::BasicBlock*, size_t> blockOrder_;
};

}
