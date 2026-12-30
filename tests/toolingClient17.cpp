#include "bob/tooling/internalError.h"
#include "bob/tooling/types.h"
#include "bob/tooling/version.h"
#include "bob/tooling/workspace.h"

#if (defined(_MSVC_LANG) ? _MSVC_LANG : __cplusplus) != 201703L
#error "this file stands for a C++17 client"
#endif
// Not query.h: the Windows SDK has one too.
static_assert(bob::tooling::kApiVersion == 1, "raised only when the public headers change incompatibly");

#if __has_include("workspaceImpl.h") || __has_include("analyzer.h") || __has_include("ast/ast.h")
#error "bob::tooling lets a client see bob's private headers"
#endif

// What a client does with the library (toolingTests.cpp calls it).
std::string toolingClient17(const std::string& path, const std::string& text)
{
    bob::tooling::Workspace first;
    first.open(path, text, 1);
    bob::tooling::Workspace workspace(std::move(first));
    std::string result;
    for (const bob::tooling::Problem& problem : workspace.diagnostics(path)) {
        result += problem.severity == bob::tooling::Severity::error ? "error " : "other ";
        result += problem.code + "\n";
    }
    for (const bob::tooling::TypeItem& type : workspace.classes(path)) {
        result += type.kind + " " + type.name + "\n";
    }
    if (workspace.session(path) == nullptr) {
        result += "no session\n";
    }
    return result;
}
