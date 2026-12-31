#include "diagnostics/diagnostics.h"

namespace bob {

const char* severityName(Severity severity)
{
    switch (severity) {
    case Severity::error:
        return "error";
    case Severity::warning:
        return "warning";
    case Severity::note:
        return "note";
    }
    return "error";
}

void DiagnosticEngine::report(Severity severity, SourceRange range, std::string code, std::string message)
{
    if (severity == Severity::error) {
        ++errorCount_;
        mutedErrors_ += isMuted_ ? 1 : 0;
    }
    if (!isMuted_) {
        diagnostics_.push_back({severity, range, std::move(code), std::move(message)});
    }
}

void DiagnosticEngine::error(SourceRange range, std::string code, std::string message)
{
    report(Severity::error, range, std::move(code), std::move(message));
}

void DiagnosticEngine::error(SourceRange range, std::string code, std::string message, std::vector<FixIt> fixIts)
{
    report(Severity::error, range, std::move(code), std::move(message));
    if (!isMuted_) {
        diagnostics_.back().fixIts = std::move(fixIts);
    }
}

void DiagnosticEngine::warning(SourceRange range, std::string code, std::string message, std::vector<FixIt> fixIts)
{
    report(Severity::warning, range, std::move(code), std::move(message));
    if (!isMuted_) {
        diagnostics_.back().fixIts = std::move(fixIts);
    }
}

void DiagnosticEngine::clear()
{
    diagnostics_.clear();
    errorCount_ = 0;
    mutedErrors_ = 0;
}

void DiagnosticEngine::replace(std::vector<Diagnostic> diagnostics)
{
    diagnostics_ = std::move(diagnostics);
    errorCount_ = 0;
    for (const Diagnostic& diagnostic : diagnostics_) {
        errorCount_ += diagnostic.severity == Severity::error ? 1 : 0;
    }
}

std::string DiagnosticEngine::format(const SourceFile& file) const
{
    std::string out;
    for (const Diagnostic& diagnostic : diagnostics_) {
        LineColumn begin = file.lineColumn(diagnostic.range.begin);
        out += file.path() + ":" + std::to_string(begin.line) + ":" + std::to_string(begin.column) + ": " +
               severityName(diagnostic.severity) + ": " + diagnostic.message + " [" + diagnostic.code + "]\n";

        std::string_view line = file.lineText(begin.line);
        out += "    ";
        out += line;
        out += "\n    ";
        out += std::string(begin.column - 1, ' ');
        LineColumn end = file.lineColumn(diagnostic.range.end);
        uint32_t width = 1;
        if (end.line == begin.line && end.column > begin.column) {
            width = end.column - begin.column;
        }
        out += "^";
        out += std::string(width - 1, '~');
        out += "\n";
        for (const FixIt& fix : diagnostic.fixIts) {
            out += "    fix: replace '" + std::string(file.text().substr(fix.range.begin, fix.range.end - fix.range.begin)) + "' with '" +
                   fix.replacement + "'\n";
        }
    }
    return out;
}

}
