#pragma once

#include "target.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bob::driver {

enum class AstDumpFormat {
    none,
    text,
    json,
};

enum class LintMode {
    off,
    warn,
    fix,
};

// `--profile=` (design §6.4): hosted is a program for `--target=`'s system; freestanding
// has no OS layer (the program supplies `extends Platform` hooks and its own
// entry); uefi is freestanding linked as an EFI application entered at efi_main.
enum class Profile {
    hosted,
    freestanding,
    uefi,
};

struct DriverOptions {
    std::string inputPath;
    Profile profile = Profile::hosted;
    // `--target=`: the system a hosted program runs on; by default the one bobc runs on. Always
    // windows for the other profiles (target.h).
    TargetSystem target = hostSystem;
    // `--check-targets=windows,linux`: only check the input and its modules, for each of these (targetCheck.h).
    std::vector<TargetSystem> checkTargets;
    // `--entry=`: the C symbol a freestanding image starts at (uefi: efi_main).
    std::string entrySymbol;
    // `--subsystem=windows`: a hosted GUI program, linked /subsystem:windows so Windows
    // opens no console for it. The entry stays the runtime's bobStart.
    bool windowsSubsystem = false;
    // `--dll`: a lib or module unit linked as a DLL with C exports (design §6.9).
    bool dll = false;
    // `--dll=bob`: a DLL other bob code imports or loads, sharing bobrt.dll with them;
    // it also writes the unit's interface (.bobi). Sets `dll` too.
    bool bobDll = false;
    // `.obj` and `.lib` inputs, or `.o` and `.a` for Linux (assembled code, import libraries): linked into a
    // program, or (objects only) added to a module's static library.
    std::vector<std::string> linkInputs;
    // `.def` inputs (module-definition files, as bobimport writes): each becomes an import
    // library next to the output, linked into a program or recorded in a module's interface.
    std::vector<std::string> defInputs;
    AstDumpFormat dumpAst = AstDumpFormat::none;
    bool dumpTokens = false;
    bool dumpLlvm = false;
    bool explainDispatch = false;
    bool explainEffects = false;
    bool explainGenerics = false;
    // `--time-phases`: how long each phase of the input's own compile took (not the modules --make builds).
    bool timePhases = false;
    // `--verify-ir`: LLVM's check of the code generator's IR. Without it a mistake there may crash bobc. On the command
    // line it's off unless bobc is a debug build; whoever fills these in, as the tests do, gets it.
    bool verifyIr = true;
    // `--warnings-as-errors`: a warning is reported as an error, and nothing is built.
    bool warningsAsErrors = false;
    bool syntaxOnly = false;
    // `--lint` reports style findings as warnings and compiles on; `--lint=fix` rewrites
    // the source with their fixes and stops (docs/tooling.md "Lint").
    LintMode lint = LintMode::off;
    // `--fix`: analyze, rewrite the source with the diagnostics' fix-its, and stop.
    bool fix = false;
    // `--serve`: no input; answer an editor's requests on stdin (docs/serve.md).
    bool serve = false;
    // `--diagnostics=json`: the front end's diagnostics as JSON lines on stderr, as --serve reports them.
    bool diagnosticsJson = false;
    int optLevel = 0;
    // `-g`: CodeView in the objects, and a PDB beside the image; for macOS DWARF, and a .dSYM (docs/debugging.md).
    bool debugInfo = false;
    // `--cpu=`: the processor whose instructions the code may use (objectEmitter.h).
    std::string cpu = "baseline";
    std::string outputPath;
    std::string linkerPath;
    std::string runtimeDir;
    std::string sdkLibPath;
    // Where `import` looks for interfaces (after the source file's own directory).
    std::vector<std::string> modulePaths;
    // `--module-interface=name=path`: the interface `import name` reads, ahead of any search.
    // `--make` passes them, in a list, so each compile reads exactly the interfaces it built.
    std::vector<std::pair<std::string, std::string>> moduleInterfaces;
    // The files of `--link-list=`, `--module-path-list=` and `--module-interface-list=`. Each line is one more link input,
    // `modulePaths` or `moduleInterfaces`, in its option's place on the command line.
    std::vector<std::string> listFiles;
    // `--interface-ready=<file>`, which `--make` passes: write the interface as soon as it's known, before
    // the code, and then make this empty file. An import may have no compiled code yet.
    std::string interfaceReady;
    // Not on the command line: `--make` writes a module's interface in its own process. Fails for a module with
    // compile-time code, which needs a process of its own; reports nothing.
    bool interfaceOnly = false;
    // `--compare-interface=`: a released version's .bobi, which this bob DLL must stay compatible with.
    std::string compareInterface;
    // `--make` (Delphi's make mode): first build the imported modules whose source is found
    // and that are out of date (docs/building.md "Make mode"). `--build-all` rebuilds them all.
    bool make = false;
    bool buildAll = false;
    // `-j N`, `--jobs=N`: how many modules `--make` compiles at once, each in its own bobc
    // process (0: one per processor; 1: one after another, in this process).
    unsigned jobs = 0;
    // `--unit-output-dir=`: where `--make` writes modules' .lib and .bobi (default: beside their source).
    std::string unitOutputDir;
    // `--depfile=`: a Makefile rule naming the files the build read, for Ninja and CMake.
    std::string depFile;
    // The bobc that `--make` starts for modules it compiles in parallel; main sets it.
    // Empty: modules are compiled one after another in this process.
    std::string compilerPath;
    // `--reflect-max=`: none, identity, introspect or invoke (design §9).
    std::string reflectMax = "invoke";
    // `--contracts=off` (design §5.6 item 3): removes plain pre/post checks; guards stay.
    bool contractsOff = false;
    // `--error-traces=on|off` (design §5.6 item 4); unset: on at -O0, off otherwise.
    std::optional<bool> errorTraces;
    bool compileOnly = false;
    bool verbose = false;
    bool showHelp = false;
    bool showVersion = false;
};

std::optional<std::string> parseDriverArguments(std::span<const std::string> args, DriverOptions& options);

std::string defaultOutputPath(const DriverOptions& options);

bool isFreestanding(const DriverOptions& options);

// The options a module's code depends on.
std::string buildStamp(const DriverOptions& options);

// A hash of the sources bobc was built from (cmake/compilerId.cmake).
const char* compilerId();

// What an interface records as `built:`, the options and the compiler: `--make` rebuilds a
// module built with others.
std::string moduleStamp(const DriverOptions& options);

// Where a module's static library or object goes without -o: beside its source.
std::string defaultModulePath(const DriverOptions& options);

// The interface that goes with a module's library or object: `geometry.bobi` for `geometry.lib`,
// and for `libgeometry.a`.
std::string interfacePathFor(const DriverOptions& options, const std::string& outputPath, const std::string& module, const std::string& extension = ".bobi");

std::string replaceExtension(const std::string& path, const char* extension);

// Whether `path` ends in `extension` (lower case, with the dot), ignoring case.
bool hasExtension(std::string_view path, std::string_view extension);

const char* driverUsage();

}
