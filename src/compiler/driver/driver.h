#pragma once

#include "diagnostics/diagnostics.h"
#include "driver/driverOptions.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace llvm {
class raw_ostream;
}

namespace bob::ast {
struct Unit;
}

namespace bob::sema {
class SemanticModel;
}

namespace bob::driver {

class Driver {
public:
    Driver(llvm::raw_ostream& out, llvm::raw_ostream& err);

    int run(const DriverOptions& options);

private:
    int fail(const std::string& message);
    int reportDiagnostics(const DiagnosticEngine& diagnostics, const SourceFile& file);
    int applyFixIts(const DriverOptions& options, const DiagnosticEngine& diagnostics, const SourceFile& file);
    int runBobSource(const DriverOptions& options);
    int produceOutput(const DriverOptions& options, const std::function<std::optional<std::string>(const std::string&)>& emitObject,
                      const std::vector<std::string>& libraries = {}, const std::function<void(struct LinkJob&)>& configure = {});
    int buildModule(const DriverOptions& options, const ast::Unit* unit, const sema::SemanticModel& model,
                    const std::function<std::optional<std::string>(const std::string&)>& emitObject);
    // Copies bobrt.dll and the imported bob DLLs next to an image that shares the runtime.
    int copySharedDlls(const DriverOptions& options, const sema::SemanticModel& model, const std::string& outputPath);
    // The `.def` inputs and every `@[links:]` (the unit's, and for a program each imported
    // module's): import libraries made next to `outputPath` or found, in `libraries`.
    // A module records its `.def` inputs in `model->links` for its interface.
    std::optional<std::string> resolveLinks(const DriverOptions& options, const std::string& outputPath, bool isModule,
                                            sema::SemanticModel* model, std::vector<std::string>& libraries);

    llvm::raw_ostream& out_;
    llvm::raw_ostream& err_;
    bool diagnosticsJson_ = false;
};

}
