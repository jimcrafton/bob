#pragma once

#include "source/sourceFile.h"

#include <string>
#include <vector>

namespace bob {

enum class Severity {
    error,
    warning,
    note,
};

// Replace the text at `range` with `replacement` (an empty range inserts it).
struct FixIt {
    SourceRange range;
    std::string replacement;
};

// `code` is a stable, machine-readable id ("lex.unterminatedString", "parse.expected")
// so tools can filter diagnostics or offer fixes without matching message text.
struct Diagnostic {
    Severity severity = Severity::error;
    SourceRange range;
    std::string code;
    std::string message;
    std::vector<FixIt> fixIts;
};

class DiagnosticEngine {
public:
    void report(Severity severity, SourceRange range, std::string code, std::string message);
    void error(SourceRange range, std::string code, std::string message);
    void error(SourceRange range, std::string code, std::string message, std::vector<FixIt> fixIts);
    void warning(SourceRange range, std::string code, std::string message, std::vector<FixIt> fixIts = {});

    const std::vector<Diagnostic>& diagnostics() const { return diagnostics_; }
    size_t errorCount() const { return errorCount_; }
    // While muted, errors are counted but not kept.
    void mute(bool isMuted) { isMuted_ = isMuted; }
    bool isMuted() const { return isMuted_; }
    // The errors counted while muted were only a question.
    void forgetMuted()
    {
        errorCount_ -= mutedErrors_;
        mutedErrors_ = 0;
    }
    // What was reported so far, to go back to when something was only tried.
    struct Mark {
        size_t count = 0;
        size_t errorCount = 0;
    };
    Mark mark() const { return {diagnostics_.size(), errorCount_}; }
    void rewind(const Mark& mark)
    {
        diagnostics_.erase(diagnostics_.begin() + static_cast<std::ptrdiff_t>(mark.count), diagnostics_.end());
        errorCount_ = mark.errorCount;
    }
    void clear();
    void replace(std::vector<Diagnostic> diagnostics);

    std::string format(const SourceFile& file) const;

private:
    std::vector<Diagnostic> diagnostics_;
    size_t errorCount_ = 0;
    size_t mutedErrors_ = 0;   // of those
    bool isMuted_ = false;
};

const char* severityName(Severity severity);

}
