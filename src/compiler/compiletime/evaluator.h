#pragma once

#include "diagnostics/diagnostics.h"
#include "semanticModel.h"
#include "target.h"

namespace bob::compiletime {

// Runs every compile-time item of an analyzed unit (unit-level constants,
// @[compiletime] expressions and blocks), each once, constants before the code
// that needs them, and stores the results in the model for the code generator
// to embed (design §8.2). Compile-time code is JIT compiled with the program's
// own code generator and runs in this process against the hosted runtime.
// Returns false (with diagnostics) when compile-time code fails or reports an
// error with `compiler error:`. `target` is what the unit's imports were compiled for: when that
// isn't the system bobc runs on, reaching their code is `compiletime.otherTarget`. `verifyIr`: DriverOptions::verifyIr.
bool evaluate(const ast::Unit* unit, sema::SemanticModel& model, DiagnosticEngine& diagnostics, TargetSystem target = hostSystem,
              bool verifyIr = true);

// Whether compile-time code ran, or would have run, a module with no compiled code next to its interface.
bool needsMissingLibrary(const sema::SemanticModel& model, TargetSystem target);

}
