#pragma once

#include "bob/tooling/types.h"
#include "diagnostics/diagnostics.h"

#include <vector>

namespace bob::tooling {

// A front end's diagnostics as the workspace reports them (bobc --diagnostics=json uses it too).
std::vector<Problem> problemsOf(const SourceFile& file, const DiagnosticEngine& diagnostics);

}
