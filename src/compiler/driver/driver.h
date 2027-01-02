#pragma once

#include "diagnostics/diagnostics.h"
#include "driver/driverOptions.h"
#include "driver/phaseTimes.h"
#include "driver/programRecord.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
class raw_ostream;
}

namespace bob::ast {
struct Unit;
}

namespace bob::sema {
class InterfaceCache;
class SemanticModel;
struct AnalyzeOptions;
}

namespace bob::driver {

// ---------------------------------------------------------------------------
// Make mode (`bobc --make`, docs/building.md "Make mode")

// What `bobc --make` did before the input's own compile.
struct MakeResult {
    bool ok = true;
    // Each module found, and the interface `import` must read for it (--module-interface).
    std::vector<std::pair<std::string, std::string>> interfaces;
    // The files the modules' builds read: sources, .def files, prebuilt interfaces and libraries (--depfile).
    std::vector<std::string> readFiles;
};

// Compiles one module in this process (the driver's own pipeline); answers its exit code.
using CompileHere = std::function<int(const DriverOptions&)>;

// Delphi's make mode: builds the modules `options.inputPath` imports, directly or not, whose
// source is found and that are out of date (every one with `buildAll`), each once the
// interfaces of the modules it imports are written. Up to `options.jobs` compile at once in child `bobc` processes
// (`options.compilerPath`); with one job, or no compiler path, they compile one after
// another through `compileHere`. Diagnostics go to `err`, each module's together.
MakeResult makeModules(const DriverOptions& options, const CompileHere& compileHere, llvm::raw_ostream& err);

// The options one module's compile gets in `options`' build: its source and library, the
// interfaces it must read, the options its code depends on (buildStamp) and the toolchain's.
DriverOptions moduleOptions(const DriverOptions& options, const std::string& source, const std::string& library,
                            std::vector<std::pair<std::string, std::string>> interfaces);

// The command line (without the program) that gives a child bobc those options. `interfaceList` is the file that has
// moduleInterfaceList(module), for --module-interface-list=.
std::vector<std::string> moduleArguments(const DriverOptions& module, const std::string& interfaceList);
std::string moduleInterfaceList(const DriverOptions& module);

// An interface's header line (`@[interface: "…", depends: "…", …] module name, version`), as
// sema::writeInterface writes it; `found` is false when the file can't be read or has none.
struct InterfaceHeader {
    bool found = false;
    std::string fingerprint;
    std::string built;
    std::string source;
    std::string dll;
    std::string version;
    std::vector<std::pair<std::string, std::string>> depends;
    std::vector<std::string> links;
    // Modules whose code its compile-time code ran (SemanticModel::modulesRun).
    std::vector<std::string> runs;
};

InterfaceHeader readInterfaceHeader(const std::string& path);

// How `options` say to analyze the unit in `file`, `options.inputPath`.
sema::AnalyzeOptions analyzeOptionsFor(const DriverOptions& options, const SourceFile& file);

// ---------------------------------------------------------------------------

// What a unit's link takes besides its own object: `@[links:]`, and each imported module's.
struct LinkNeeds {
    struct Module {
        std::string name;
        std::string interfacePath;
        std::string dll;
        std::vector<std::string> links;
    };

    std::vector<std::string> links;
    std::vector<Module> modules;
};

class Driver {
public:
    Driver(llvm::raw_ostream& out, llvm::raw_ostream& err);

    int run(const DriverOptions& options);

private:
    int fail(const std::string& message);
    int reportDiagnostics(const DiagnosticEngine& diagnostics, const SourceFile& file);
    int applyFixIts(const DriverOptions& options, const DiagnosticEngine& diagnostics, const SourceFile& file);
    // A .bob input: with --make, its modules first; then runBobSource.
    int buildBobInput(const DriverOptions& options);
    int runIrInput(const DriverOptions& options);
    int runBobSource(const DriverOptions& options);
    // `--check-targets=`
    int reportTargetCheck(const DriverOptions& options);
    // Why --make must compile the program again, or nothing when its kept object still fits.
    std::optional<std::string> staleProgram(const DriverOptions& options, const std::optional<ProgramRecord>& record) const;
    int linkKeptProgram(const DriverOptions& options, const ProgramRecord& record);
    // `--depfile`: `primaryOutput_` and every file in `readFiles_`.
    int writeDepFile(const DriverOptions& options);
    int produceOutput(const DriverOptions& options, const std::function<std::optional<std::string>(const std::string&)>& emitObject,
                      const std::vector<std::string>& libraries = {}, const std::function<void(struct LinkJob&)>& configure = {});
    // Writes a module's interface before its code, for --make (DriverOptions::interfaceReady).
    std::optional<std::string> writeInterfaceFirst(const DriverOptions& options, const ast::Unit* unit, const sema::SemanticModel& model,
                                                   const std::string& libraryPath);
    int buildModule(const DriverOptions& options, const ast::Unit* unit, const sema::SemanticModel& model,
                    const std::function<std::optional<std::string>(const std::string&)>& emitObject);
    // A bob DLL's new interface against the one it replaces, or --compare-interface's (sema.breakingChange).
    int compareInterfaces(const DriverOptions& options, const sema::AnalyzeOptions& analyzeOptions, const ast::Unit& unit, const SourceFile& file,
                          const std::string& interfaceText);
    // Copies bobrt.dll and the imported bob DLLs next to an image that shares the runtime.
    int copySharedDlls(const DriverOptions& options, const LinkNeeds& needs, const std::string& outputPath);
    // The `.def` inputs and every `@[links:]` (the unit's, and for a program each imported
    // module's): import libraries made next to `outputPath` or found, in `libraries`.
    // A module's `.def` inputs join `needs->links`, for its interface.
    std::optional<std::string> resolveLinks(const DriverOptions& options, const std::string& outputPath, bool isModule,
                                            LinkNeeds* needs, std::vector<std::string>& libraries);

    llvm::raw_ostream& out_;
    llvm::raw_ostream& err_;
    bool diagnosticsJson_ = false;
    bool warningsAsErrors_ = false;
    PhaseTimes phases_;
    // For --depfile: what this run wrote, and every file it read.
    std::string primaryOutput_;
    std::vector<std::string> readFiles_;
    // With --make, where the program's object is kept; else empty.
    std::string keptObject_;
    std::string keptRecord_;
    // With --make: what the modules' analyses in this process read, and the program's.
    std::shared_ptr<sema::InterfaceCache> interfaces_;
};

}
