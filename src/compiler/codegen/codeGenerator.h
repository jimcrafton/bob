#pragma once

#include "semanticModel.h"
#include "target.h"

#include <memory>
#include <set>
#include <string>

namespace llvm {
class LLVMContext;
class Module;
}

namespace bob::codegen {

// How the image this unit starts shares the runtime (design §6.9). With `none` it links
// the static runtime, whose entry and class registry cover the whole image. Otherwise the
// image links bobrt.dll and brings its own entry, which registers its classes: `program`
// defines bobStart, `dll` the DLL entry (abi::sharedDllEntrySymbol).
struct GenerateOptions {
    // The object format decides which section lists the classes (abi::classRegistrySection).
    TargetSystem target = hostSystem;
    enum class SharedEntry { none, program, dll };
    SharedEntry sharedEntry = SharedEntry::none;
    // Imported units whose code is in a DLL: their data (class objects) is reached
    // through the import table.
    std::set<std::string> dllUnits;
    // A bob DLL: the unit's own symbols are exported.
    bool exportUnit = false;
    // `bobc -g`: the unit's source, for debug info. Null: none.
    const SourceFile* debugSource = nullptr;
    bool optimized = false;
    // The widest vector register (TargetProcessor), which decides how C on Linux passes a record of one vector.
    uint64_t vectorSize = 16;
};

// Lowers an analyzed unit (no semantic errors) to an LLVM module. The module
// defines `bobMain`, which the runtime's entry point calls. `dataLayout` is the
// target's layout string (object sizes for class infos depend on it).
std::unique_ptr<llvm::Module> generateModule(const ast::Unit* unit, const sema::SemanticModel& model, llvm::LLVMContext& context,
                                             const std::string& dataLayout, const GenerateOptions& options = {});

// The module that evaluates one compile-time item: the whole program (compile-time
// messages included, no `bobMain`) plus `void thunk(ptr out)`, which runs the
// item and stores its value (as laid out in memory) at `out`. Constants it
// depends on must already be evaluated.
std::unique_ptr<llvm::Module> generateEvaluationModule(const ast::Unit* unit, const sema::SemanticModel& model, llvm::LLVMContext& context,
                                                       const std::string& dataLayout, const std::string& triple,
                                                       const sema::CompileTimeItem* item, const std::string& thunk);

// The allocation size LLVM gives a type, to check the semantic library's layout rules.
uint64_t llvmSizeOf(const sema::Type* type, const sema::SemanticModel& model, const std::string& dataLayout);

// Non-atomic loads, stores and copies claim at most 8-byte alignment (codegenVectors.cpp):
// after generating, and again after optimizing, which can raise it.
void capMemoryAlignment(llvm::Module& module);

// Mach-O has no COMDATs: its linker keeps one of each weak symbol, which is what link-once linkage makes there.
void dropComdats(llvm::Module& module);

// For macOS, last before machine code (arm64Workarounds.cpp). The first keeps LLVM from losing fields of a 4-byte
// record; the second, for -O0, keeps it from failing on a large frame with a variable aligned past 16 bytes.
void splitSmallArguments(llvm::Module& module);
void alignLocalsInCode(llvm::Module& module);

// Last before machine code, for a target whose code probes its own stack (probesStackInCode).
void probeStacks(llvm::Module& module, TargetSystem target);

// Before optimizing: checks once, not for each element written, that an array isn't shared (uniqueArrays.cpp).
void checkArraysOnce(llvm::Module& module);

// Marks a retain or release of a string's buffer, which runs no code of the program's and is never an array.
inline constexpr const char* stringCountKind = "bob.string";

}
