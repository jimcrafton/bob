#pragma once

#include "semanticModel.h"
#include "source/sourceFile.h"

#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/DebugLoc.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/Error.h>

#include <cstdint>
#include <string>

namespace bob::codegen::detail {

// `bobc -g`: the module's debug metadata, which LLVM writes as CodeView, or for macOS as DWARF (docs/debugging.md).
class DebugInfo {
public:
    DebugInfo(llvm::Module& module, const sema::SemanticModel& model, const SourceFile& source, bool optimized, bool dwarf);

    // Describes `function` as compiled from the source at `at`, under the name a debugger shows.
    // `artificial`: bobc made it, but it has source lines worth showing. `signature`: null for none.
    void describe(llvm::Function* function, const std::string& name, SourceRange at, bool artificial, llvm::DISubroutineType* signature);

    // For code a debugger never stops in. MSVC writes this line for that, and LLVM leaves it out of the line
    // table. But at a function's start it has to be there: stepping into code without a line stops on its first
    // instruction. So a prologue has a line of its own, which hidePrologues replaces in the object.
    static constexpr unsigned hiddenLine = 0xFEEFEE;
    static constexpr unsigned prologueLine = hiddenLine - 1;
    // DWARF has line 0 for both, and marks where a function's prologue ends.
    unsigned hidden() const { return dwarf_ ? 0 : hiddenLine; }
    unsigned prologue() const { return dwarf_ ? 0 : optimized_ ? hiddenLine : prologueLine; }

    // The location of the start of `at` in `function`, or in `scope` inside it; none when the function isn't described.
    llvm::DebugLoc at(const llvm::Function* function, SourceRange at, llvm::DIScope* scope = nullptr) const;

    // A variable of `scope`; `argument` is its position from 1 for a parameter, else 0.
    llvm::DILocalVariable* variable(llvm::DIScope* scope, const std::string& name, uint32_t line, llvm::DIType* type, unsigned argument, bool artificial);

    // An instruction went into `block`. Unoptimized code is laid out in the order blocks were filled,
    // which keeps each scope in one piece: LLVM drops a CodeView scope that isn't. Noting an empty
    // block claims its place before it's filled.
    void noteBlock(const llvm::BasicBlock* block);

    llvm::DIBuilder& builder() { return builder_; }
    llvm::DIFile* file() const { return file_; }
    // The file `at` is in: another module's for the code of its generic classes.
    llvm::DIFile* file(SourceRange at);
    uint32_t line(SourceRange at) const { return sema::placeOf(model_, &source_, at).at.line; }
    bool optimized() const { return optimized_; }
    bool dwarf() const { return dwarf_; }

    // Once every function is emitted: a function that isn't described (glue) keeps no locations,
    // so a debugger steps over it, and every instruction of a described one has a location.
    void finish();

private:
    void orderBlocks(llvm::Function& function);

    llvm::Module& module_;
    const sema::SemanticModel& model_;
    const SourceFile& source_;
    llvm::DIBuilder builder_;
    llvm::DIFile* file_ = nullptr;
    llvm::DenseMap<const SourceFile*, llvm::DIFile*> otherFiles_;
    bool optimized_ = false;
    bool dwarf_ = false;
    llvm::DenseMap<const llvm::BasicBlock*, size_t> blockOrder_;
};

// Makes every prologueLine in the CodeView line tables of a COFF object hiddenLine.
llvm::Error hidePrologues(llvm::MutableArrayRef<char> object);

}
