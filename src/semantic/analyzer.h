#pragma once

#include "diagnostics/diagnostics.h"
#include "semanticModel.h"
#include "target.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bob::sema {

// Name resolution and type checking for a parsed unit. Fills `model` and
// reports problems to `diagnostics`; it always completes, so tools get a
// partial model even for code with errors. Constructs that later phases
// implement are reported as `sema.unsupported`.
void analyze(const ast::Unit* unit, SemanticModel& model, DiagnosticEngine& diagnostics);

// A module's interface given as text instead of a `.bobi` on disk (an editor's unsaved module, bobc --serve).
struct InterfaceText {
    std::string path;     // what the interface is called in locations (the .bobi it would be)
    std::string text;     // as writeInterface writes it
    std::string source;   // the module's source file
};

struct AnalyzeOptions {
    // Where `import name;` looks for `name.bobi`, in order (design §11.5).
    std::vector<std::string> modulePaths;
    // Module name -> the `.bobi` `import name;` reads, ahead of `modulePaths` (after
    // `interfaces`): `bobc --module-interface=`, which `--make` passes.
    std::map<std::string, std::string> interfacePaths;
    // `--reflect-max=`: the most reflection metadata the unit's classes emit (design §9).
    ReflectLevel reflectMax = ReflectLevel::invoke;
    // `--profile=freestanding|uefi` (design §6.4): no `main`, `extends Platform`
    // hooks allowed, and `entrySymbol` must be one of the program's C exports.
    bool freestanding = false;
    std::string entrySymbol;
    // `--contracts=off` (design §5.6 item 3): removes plain `pre`/`post` checks; guards stay.
    bool contractsOff = false;
    // `--error-traces` (design §5.6 item 4): record where each failure starts and passes on.
    bool errorTraces = false;
    // The unit's source, for contract reports (the condition's text, file, line); optional.
    const SourceFile* source = nullptr;
    // The unit is built as a bob DLL (design §6.9): its interface can't have a filled-in generic class.
    bool bobDll = false;
    // The compiler's id (driver::compilerId): an import whose code another one made is
    // `sema.otherCompiler`. Empty, as in tools: not checked.
    std::string compilerId;
    // The system the unit is compiled for (`bobc --target=`): an import compiled for another one is
    // `sema.otherTarget`, and Linux C signatures that bob can't pass yet are refused. Empty, as in
    // tools: neither is checked.
    std::optional<TargetSystem> target;
    // Interfaces by module name, used before any `.bobi` on disk.
    std::map<std::string, InterfaceText> interfaces;
    // Keeps what only tools ask for: SemanticModel::blockModel and genericOffers.
    bool forTools = false;
};

void analyze(const ast::Unit* unit, SemanticModel& model, DiagnosticEngine& diagnostics, const AnalyzeOptions& options);

// Errors in the code of a filled-in generic class become errors where the unit fills it in, one for each class.
// `analyze` ends with it; a later phase that reports errors does too.
void reportCopiesAtUses(const SemanticModel& model, DiagnosticEngine& diagnostics);

// The interface file of an analyzed (and, for constants, evaluated) module or lib:
// its `interface { }` declarations in bob syntax without bodies, inferred types
// written out, constant values as literals, escape summaries, and the
// fingerprints of the interfaces it imported. `fingerprint` receives its own.
// sourcePath (absolute) is recorded as `source:` so tools can go from the interface to the module's code; it isn't
// part of the fingerprint.
std::string writeInterface(const ast::Unit* unit, const SemanticModel& model, std::string& fingerprint, const std::string& sourcePath = {});

// What a program built with the first of two versions of a bob DLL's interface, and not built
// again, can't cope with in the second: a sentence each. Nothing if either can't be read.
std::optional<std::vector<std::string>> breakingChanges(const std::string& name, const std::string& before, const std::string& after, const AnalyzeOptions& options);

// `import x, 1.4;` accepts 1.4.0 and later with the same major version.
bool versionSatisfies(const std::string& available, const std::string& requested);

// The C header of a unit built as a DLL (`bobc --dll`, design §6.9): a prototype for each
// `@[extern: "C"]` message with a body (its exports), and the C types they use (records,
// unions, enums, function pointers, handles) laid out as bob lays them out.
std::string writeCHeader(const ast::Unit* unit, const SemanticModel& model);

// The C symbols a unit exports: its own `@[extern: "C"]` messages with bodies.
std::vector<std::string> cExports(const SemanticModel& model);

}
