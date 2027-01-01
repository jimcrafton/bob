#pragma once

#include "diagnostics/diagnostics.h"
#include "driver/driverOptions.h"
#include "source/sourceFile.h"

#include <memory>
#include <string>
#include <vector>

namespace bob::driver {

// `bobc --check-targets=` (docs/semantics.md "Checking for several systems"): the input and every module it imports,
// checked from source for each of `options.checkTargets`, and the versions of a platform module compared.
struct TargetCheck {
    struct File {
        std::shared_ptr<const SourceFile> file;
        // Each message ends with the systems it was found for.
        DiagnosticEngine diagnostics;
    };

    std::vector<File> files;             // those with something to report, modules before what imports them
    std::vector<std::string> notChecked;   // "'app.bob' for linux: 'clipboard' has errors"
    std::vector<std::string> steps;      // for `--verbose`
};

TargetCheck checkTargets(const DriverOptions& options);

}
