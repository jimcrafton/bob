#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace bob::driver {

// A file in the system's folder for them, gone when this goes: what bobc tells another program, however much it is.
class TemporaryFile {
public:
    TemporaryFile() = default;
    TemporaryFile(const TemporaryFile&) = delete;
    TemporaryFile& operator=(const TemporaryFile&) = delete;
    ~TemporaryFile();

    // Once. The error, or nothing.
    std::optional<std::string> write(std::string_view text, const char* extension);
    const std::string& path() const { return path_; }

private:
    std::string path_;
};

}
