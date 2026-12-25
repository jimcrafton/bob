#pragma once

#include <stdexcept>
#include <string>

namespace bob::tooling {

// A broken invariant in the front end: a bug in bob, not in the source it was given (docs/tooling.md).
class InternalError : public std::logic_error {
public:
    InternalError(const std::string& what, const char* file, int line)
        : std::logic_error(what + " (" + file + ":" + std::to_string(line) + ")"), file_(file), line_(line)
    {
    }

    const char* file() const { return file_; }
    int line() const { return line_; }

private:
    const char* file_;   // a string literal (__FILE__)
    int line_;
};

}

// In place of assert: a front end that lives in an IDE must not end the process.
#define BOB_INVARIANT(condition, what) \
    ((condition) ? static_cast<void>(0) : throw ::bob::tooling::InternalError((what), __FILE__, __LINE__))
