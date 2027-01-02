#include "driver/temporaryFile.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>

namespace bob::driver {

TemporaryFile::~TemporaryFile()
{
    if (!path_.empty()) {
        llvm::sys::fs::remove(path_);
    }
}

std::optional<std::string> TemporaryFile::write(std::string_view text, const char* extension)
{
    llvm::SmallString<260> path;
    int file = -1;
    if (std::error_code error = llvm::sys::fs::createTemporaryFile("bobc", extension, file, path)) {
        return "cannot create a temporary file: " + error.message();
    }
    path_ = std::string(path);
    llvm::raw_fd_ostream out(file, true);
    out << llvm::StringRef(text);
    out.close();
    if (out.has_error()) {
        const std::string message = out.error().message();
        out.clear_error();
        return "cannot write '" + path_ + "': " + message;
    }
    return std::nullopt;
}

}
