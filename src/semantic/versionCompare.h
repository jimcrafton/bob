#pragma once

#include "semanticModel.h"

#include <string>
#include <string_view>
#include <vector>

// Whether two versions of a platform module offer the same (docs/semantics.md "Checking for several systems").
namespace bob::sema {

// A version, analyzed for a system that uses it. With AnalyzeOptions::forTools, or its generic blocks aren't compared.
struct ModuleVersion {
    std::string path;
    std::string systems;   // whose version it is: "linux and macos"
    const ast::Unit* unit = nullptr;
    const SemanticModel* model = nullptr;
    std::string_view text;
};

struct VersionDifference {
    bool isInFirst = false;   // whose source `range` is in
    SourceRange range;
    std::string message;
};

// What a caller can write with one version and not with the other (TD6): exported names, signatures as written, public
// fields, promises, the version number. Not what a type name stands for, what a constant is worth, or private fields.
std::vector<VersionDifference> versionDifferences(const ModuleVersion& first, const ModuleVersion& other);

}
