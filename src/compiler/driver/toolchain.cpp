#include "driver/toolchain.h"

#include "abi.h"
#include "driver/driverOptions.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Process.h>
#include <llvm/Support/Program.h>

#include <vector>

namespace bob::driver {

namespace {

std::string joinPath(const std::string& dir, const char* file)
{
    llvm::SmallString<260> path(dir);
    llvm::sys::path::append(path, file);
    return std::string(path);
}

bool isFile(const std::string& path)
{
    return !path.empty() && llvm::sys::fs::is_regular_file(path);
}

int compareVersionNames(const std::string& a, const std::string& b)
{
    size_t i = 0;
    size_t j = 0;
    while (i < a.size() || j < b.size()) {
        unsigned long long va = 0;
        unsigned long long vb = 0;
        while (i < a.size() && a[i] != '.') {
            va = va * 10 + static_cast<unsigned long long>(a[i] - '0');
            ++i;
        }
        while (j < b.size() && b[j] != '.') {
            vb = vb * 10 + static_cast<unsigned long long>(b[j] - '0');
            ++j;
        }
        if (va != vb) {
            return va < vb ? -1 : 1;
        }
        ++i;
        ++j;
    }
    return 0;
}

bool isVersionName(const std::string& name)
{
    if (name.empty()) {
        return false;
    }
    for (char c : name) {
        if (!(c == '.' || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return true;
}

}

Toolchain::Toolchain(const DriverOptions& options) : options_(options)
{
}

std::optional<std::string> Toolchain::findLinker() const
{
    if (!options_.linkerPath.empty()) {
        if (isFile(options_.linkerPath)) {
            return options_.linkerPath;
        }
        return std::nullopt;
    }
    if (options_.target == TargetSystem::macos) {
#ifdef BOB_DEFAULT_MACHO_LINKER
        if (isFile(BOB_DEFAULT_MACHO_LINKER)) {
            return std::string(BOB_DEFAULT_MACHO_LINKER);
        }
#endif
        // Beside Homebrew's too, whose folder a program started from the Finder hasn't in its PATH.
        if (llvm::ErrorOr<std::string> found = llvm::sys::findProgramByName("ld64.lld")) {
            return *found;
        }
        const std::string homebrew = "/opt/homebrew/bin/ld64.lld";
        return isFile(homebrew) ? std::optional<std::string>(homebrew) : std::nullopt;
    }
    if (options_.target == TargetSystem::linuxGnu) {
#ifdef BOB_DEFAULT_ELF_LINKER
        if (isFile(BOB_DEFAULT_ELF_LINKER)) {
            return std::string(BOB_DEFAULT_ELF_LINKER);
        }
#endif
        if (llvm::ErrorOr<std::string> found = llvm::sys::findProgramByName("ld.lld")) {
            return *found;
        }
        const std::string programFiles = "C:/Program Files/LLVM/bin/ld.lld.exe";
        return isFile(programFiles) ? std::optional<std::string>(programFiles) : std::nullopt;
    }
#ifdef BOB_DEFAULT_LINKER
    if (isFile(BOB_DEFAULT_LINKER)) {
        return std::string(BOB_DEFAULT_LINKER);
    }
#endif
    llvm::ErrorOr<std::string> found = llvm::sys::findProgramByName("lld-link");
    if (found) {
        return *found;
    }
    std::string programFiles = "C:/Program Files/LLVM/bin/lld-link.exe";
    if (isFile(programFiles)) {
        return programFiles;
    }
    return std::nullopt;
}

std::optional<std::string> Toolchain::findSdkKernel32(const std::string& sdkLibPath)
{
    return findSdkLibrary(abi::kernel32LibraryName, sdkLibPath);
}

std::optional<std::string> Toolchain::findSdkLibrary(const std::string& fileName, const std::string& sdkLibPath)
{
    if (!sdkLibPath.empty()) {
        std::string candidate = joinPath(sdkLibPath, fileName.c_str());
        if (isFile(candidate)) {
            return candidate;
        }
    }

    const std::string kitsLib = "C:/Program Files (x86)/Windows Kits/10/Lib";
    std::error_code ec;
    std::string bestVersion;
    for (llvm::sys::fs::directory_iterator it(kitsLib, ec), end; it != end && !ec; it.increment(ec)) {
        std::string name = std::string(llvm::sys::path::filename(it->path()));
        if (!isVersionName(name)) {
            continue;
        }
        std::string candidate = kitsLib + "/" + name + "/um/x64/" + fileName;
        if (isFile(candidate) && (bestVersion.empty() || compareVersionNames(name, bestVersion) > 0)) {
            bestVersion = name;
        }
    }
    if (bestVersion.empty()) {
        return std::nullopt;
    }
    return kitsLib + "/" + bestVersion + "/um/x64/" + fileName;
}

std::optional<std::string> Toolchain::findMacosSdkLibrary(const std::string& fileName, const std::string& sdkLibPath)
{
    std::vector<std::string> directories;
    if (!sdkLibPath.empty()) {
        directories.push_back(sdkLibPath);
    }
    if (std::optional<std::string> root = llvm::sys::Process::GetEnv("SDKROOT"); root && !root->empty()) {
        directories.push_back(*root + "/usr/lib");
    }
    // Where xcode-select leads, to an Xcode or to the command line tools.
    directories.push_back("/var/db/xcode_select_link/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk/usr/lib");
    directories.push_back("/var/db/xcode_select_link/SDKs/MacOSX.sdk/usr/lib");
    directories.push_back("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/lib");
    for (const std::string& directory : directories) {
        std::string candidate = joinPath(directory, fileName.c_str());
        if (isFile(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::vector<std::string> Toolchain::linuxLibraryFolders(const std::string& sdkLibPath)
{
    std::vector<std::string> folders;
    if (!sdkLibPath.empty()) {
        folders.push_back(sdkLibPath);
    }
    if (hostSystem == TargetSystem::linuxGnu) {
        // Debian's first, then Fedora's, whose /usr/lib is for 32 bits.
        for (const char* folder : {"/usr/local/lib/x86_64-linux-gnu", "/usr/lib/x86_64-linux-gnu", "/usr/local/lib64", "/usr/lib64", "/usr/local/lib", "/usr/lib"}) {
            if (llvm::sys::fs::is_directory(folder)) {
                folders.push_back(folder);
            }
        }
    }
    return folders;
}

std::optional<std::string> Toolchain::resolve(ToolchainPaths& paths) const
{
    std::optional<std::string> linker = findLinker();
    if (!linker) {
        if (!options_.linkerPath.empty()) {
            return "linker not found at '" + options_.linkerPath + "'";
        }
        return std::string(options_.target == TargetSystem::linuxGnu ? "ld.lld" : options_.target == TargetSystem::macos ? "ld64.lld" : "lld-link") + " not found; install LLVM or pass --linker=<path>";
    }
    paths.linker = *linker;

    if (options_.target != TargetSystem::windows) {
        const bool isMacos = options_.target == TargetSystem::macos;
        paths.runtimeLibrary = joinPath(options_.runtimeDir, isMacos ? abi::macosRuntimeLibraryName : abi::linuxRuntimeLibraryName);
        paths.libcStub = joinPath(options_.runtimeDir, isMacos ? abi::macosSystemStubName : abi::linuxLibcStubName);
        std::vector<std::string> needed = {paths.runtimeLibrary, paths.libcStub};
        if (isMacos) {
            paths.sharedRuntimeLibrary = joinPath(options_.runtimeDir, abi::macosSharedRuntimeName);
            paths.sharedRuntimeDll = paths.sharedRuntimeLibrary;
            paths.imageRuntimeLibrary = joinPath(options_.runtimeDir, abi::macosImageRuntimeName);
            needed.insert(needed.end(), {paths.sharedRuntimeLibrary, paths.imageRuntimeLibrary});
        }
        for (const std::string& path : needed) {
            if (!isFile(path)) {
                return "no bob runtime for " + std::string(targetName(options_.target)) + ": '" + path + "' not found (use --runtime-dir=<dir>; -c compiles without linking)";
            }
        }
        return std::nullopt;
    }

    bool freestanding = isFreestanding(options_);
    paths.runtimeLibrary = joinPath(options_.runtimeDir, freestanding ? abi::freestandingRuntimeLibraryName : abi::runtimeLibraryName);
    paths.sharedRuntimeLibrary = joinPath(options_.runtimeDir, abi::sharedRuntimeLibraryName);
    paths.imageRuntimeLibrary = joinPath(options_.runtimeDir, abi::imageRuntimeLibraryName);
    paths.sharedRuntimeDll = joinPath(options_.runtimeDir, abi::sharedRuntimeDllName);
    if (!isFile(paths.runtimeLibrary)) {
        return "runtime library not found at '" + paths.runtimeLibrary + "' (use --runtime-dir=<dir>)";
    }
    if (freestanding) {
        return std::nullopt;
    }

    std::string generated = joinPath(options_.runtimeDir, abi::kernel32LibraryName);
    if (isFile(generated)) {
        paths.kernel32Library = generated;
        paths.kernel32FromSdk = false;
        return std::nullopt;
    }

    std::optional<std::string> sdk = findSdkKernel32(options_.sdkLibPath);
    if (!sdk) {
        return "kernel32.lib not found in '" + options_.runtimeDir + "' and no Windows SDK fallback was found (use --sdk-lib-path=<dir>)";
    }
    paths.kernel32Library = *sdk;
    paths.kernel32FromSdk = true;
    return std::nullopt;
}

}
