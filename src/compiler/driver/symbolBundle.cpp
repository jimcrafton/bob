#include "driver/symbolBundle.h"

#include "source/pathText.h"

#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Program.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace bob::driver {

namespace {

constexpr char debugScript[] =
#include "bobDebugScript.inc"
    ;

// lldb runs the script named after the image, where these characters are underscores.
std::string scriptName(const std::filesystem::path& image)
{
    std::string name = utf8FromPath(image.stem());
    std::replace_if(name.begin(), name.end(), [](char c) { return c == '.' || c == '-' || c == ' '; }, '_');
    return name + ".py";
}

}

std::optional<std::string> writeSymbolBundle(const std::string& imagePath, const std::string& linker)
{
    llvm::ErrorOr<std::string> tool = llvm::sys::findProgramByName("dsymutil");
    if (!tool) {
        const std::string folder = utf8FromPath(pathFromUtf8(linker).parent_path());
        tool = llvm::sys::findProgramByName("dsymutil", {folder});
    }
    if (!tool) {
        return "-g needs dsymutil, which comes with Xcode's command line tools: xcode-select --install";
    }
    const std::string bundle = imagePath + ".dSYM";
    std::string error;
    const int result = llvm::sys::ExecuteAndWait(*tool, {*tool, imagePath, "-o", bundle}, std::nullopt, {}, 0, 0, &error);
    if (result != 0) {
        return "dsymutil failed for '" + imagePath + "'" + (error.empty() ? "" : ": " + error);
    }
    const std::filesystem::path folder = pathFromUtf8(bundle) / "Contents" / "Resources" / "Python";
    std::error_code failed;
    std::filesystem::create_directories(folder, failed);
    const std::filesystem::path path = folder / scriptName(pathFromUtf8(imagePath));
    std::ofstream file(path, std::ios::binary);
    file << debugScript;
    file.close();
    if (!file) {
        return "cannot write '" + utf8FromPath(path) + "'";
    }
    return std::nullopt;
}

}
