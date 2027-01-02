#pragma once

#include <optional>
#include <string>
#include <vector>

namespace bob::driver {

struct DriverOptions;

struct ToolchainPaths {
    std::string linker;
    std::string runtimeLibrary;
    std::string kernel32Library;
    bool kernel32FromSdk = false;
    // Linux and macOS: what a program is linked against in place of the system's libc or libSystem.
    std::string libcStub;
    // Images that share the runtime (design §6.9): bobrt.dll's import library, the
    // static pieces each image needs, and the DLL itself (copied next to the output).
    std::string sharedRuntimeLibrary;
    std::string imageRuntimeLibrary;
    std::string sharedRuntimeDll;
};

class Toolchain {
public:
    explicit Toolchain(const DriverOptions& options);

    std::optional<std::string> resolve(ToolchainPaths& paths) const;

    static std::optional<std::string> findSdkKernel32(const std::string& sdkLibPath);
    // `user32.lib` …: in --sdk-lib-path, else the newest Windows SDK's um/x64.
    // For macOS `libz.tbd` …: in --sdk-lib-path, else usr/lib of $SDKROOT, of the SDK that xcode-select chose, or of
    // the command line tools'.
    static std::optional<std::string> findMacosSdkLibrary(const std::string& fileName, const std::string& sdkLibPath);
    static std::optional<std::string> findSdkLibrary(const std::string& fileName, const std::string& sdkLibPath);
    // Where `libz.so` … is looked for last: --sdk-lib-path, then this system's own folders, if it's Linux.
    static std::vector<std::string> linuxLibraryFolders(const std::string& sdkLibPath);

private:
    std::optional<std::string> findLinker() const;

    const DriverOptions& options_;
};

}
