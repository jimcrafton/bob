#include "problems.h"

#include "sourceText.h"

namespace bob::tooling {

namespace {

Severity severityOf(bob::Severity severity)
{
    switch (severity) {
    case bob::Severity::warning:
        return Severity::warning;
    case bob::Severity::note:
        return Severity::note;
    default:
        return Severity::error;
    }
}

}

std::vector<Problem> problemsOf(const SourceFile& file, const DiagnosticEngine& diagnostics)
{
    std::vector<Problem> result;
    for (const Diagnostic& diagnostic : diagnostics.diagnostics()) {
        Problem problem;
        problem.range = rangeIn(file, diagnostic.range);
        problem.severity = severityOf(diagnostic.severity);
        problem.code = diagnostic.code;
        problem.message = diagnostic.message;
        for (const FixIt& fix : diagnostic.fixIts) {
            problem.fixes.push_back(Fix{rangeIn(file, fix.range), fix.replacement});
        }
        result.push_back(std::move(problem));
    }
    return result;
}

}
