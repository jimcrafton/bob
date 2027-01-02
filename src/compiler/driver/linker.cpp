#include "driver/linker.h"

#include "abi.h"
#include "driver/driverOptions.h"
#include "driver/temporaryFile.h"
#include "driver/toolchain.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Object/ELFObjectFile.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>

#include <algorithm>

namespace bob::driver {

namespace {

// What a `.so` is to the linker. Its run-time name (DT_SONAME) is what a program records and the dynamic linker looks for.
enum class SharedFile {
    named,
    unnamed,
    script,   // a text, as development packages have, that names the libraries
};

SharedFile sharedFileAt(const std::string& path)
{
    llvm::Expected<llvm::object::OwningBinary<llvm::object::ObjectFile>> file = llvm::object::ObjectFile::createObjectFile(path);
    if (!file) {
        llvm::consumeError(file.takeError());
        return SharedFile::script;
    }
    const auto* library = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(file->getBinary());
    if (library == nullptr) {
        return SharedFile::named;   // for another processor: the linker says so
    }
    auto entries = library->getELFFile().dynamicEntries();
    if (!entries) {
        llvm::consumeError(entries.takeError());
        return SharedFile::named;
    }
    const bool isNamed = std::any_of(entries->begin(), entries->end(), [](const auto& entry) { return entry.getTag() == llvm::ELF::DT_SONAME; });
    return isNamed ? SharedFile::named : SharedFile::unnamed;
}

}

// Position-independent, with every address resolved at start and then read-only. Its one library is the
// system's libc, which the stub stands in for here (docs/bob-proposal-linux-port.md §3.1).
std::vector<std::string> LinkJob::buildElfArguments(const ToolchainPaths& paths) const
{
    std::vector<std::string> args = {paths.linker, "-m", "elf_x86_64", "-pie", "--dynamic-linker", abi::linuxDynamicLinker,
                                     "-z", "relro", "-z", "now", "-z", "noexecstack", "--gc-sections", "--no-undefined",
                                     "--entry", abi::linuxEntrySymbol,
                                     "--defsym=bobCompilerDiagnostic=bobRuntimeTrap",   // as /alternatename below
                                     "-o", outputPath};
    if (!debugInfo) {
        args.push_back("--strip-debug");   // the runtime's own: lld-link leaves it out too, without /debug
    }
    bool isShared = false;
    for (const std::string& object : objects) {
        if (!llvm::StringRef(object).ends_with(".so")) {
            args.push_back(object);
            continue;
        }
        isShared = true;
        const SharedFile kind = sharedFileAt(object);
        if (kind == SharedFile::unnamed) {
            // ld.lld records the path of one given by its path, and the file's name of one it looked for. The name here
            // is all of the path below the root, so that no other folder has it.
            llvm::SmallString<260> path(object);
            llvm::sys::fs::make_absolute(path);
            args.insert(args.end(), {"-L" + std::string(llvm::sys::path::root_path(path)), "-l:" + std::string(llvm::sys::path::relative_path(path))});
            continue;
        }
        if (kind == SharedFile::script) {
            args.push_back("-L" + std::string(llvm::sys::path::parent_path(object)));   // for those it names, beside it
        }
        args.push_back(object);
    }
    if (isShared) {
        // They may be beside the program. And they use more of libc than the stub has.
        args.insert(args.end(), {"-rpath", "$ORIGIN", "--allow-shlib-undefined"});
    }
    args.push_back(paths.runtimeLibrary);
    args.push_back(paths.libcStub);
    return args;
}

// dyld starts it at the runtime's `main`. Its one library is libSystem, for which the stub stands in. The linker
// signs it (ad hoc), without which arm64 runs nothing (docs/bob-proposal-macos-port.md).
std::vector<std::string> LinkJob::buildMachOArguments(const ToolchainPaths& paths) const
{
    std::vector<std::string> args = {paths.linker, "-arch", "arm64", "-platform_version", "macos", abi::macosVersion, abi::macosVersion,
                                     "-dead_strip", "-o", outputPath};
    auto add = [&](std::initializer_list<std::string> more) { args.insert(args.end(), more); };
    if (dll) {
        // Programs look for it where they are, or where their own `-rpath` says.
        add({"-dylib", "-install_name", "@rpath/" + std::string(llvm::sys::path::filename(outputPath))});
    }
    if (dll && !sharedRuntime) {
        add({"-u", "_bobLibraryStart"});   // platform/macos/macosLibrary.cpp
        for (const std::string& symbol : exports) {
            add({"-exported_symbol", "_" + symbol});
        }
    }
    if (!sharedRuntime) {
        add({"-alias", "_bobRuntimeTrap", "_bobCompilerDiagnostic"});   // as /alternatename below
    }
    if (sharedRuntime || std::any_of(objects.begin(), objects.end(), [](llvm::StringRef object) { return object.ends_with(".dylib"); })) {
        add({"-rpath", "@loader_path"});
    }
    if (!debugInfo) {
        args.push_back("-S");   // the runtime's own
    }
    for (const std::string& object : objects) {
        // A bob library exports its own unit; what's linked into it stays inside, as each image has its own.
        if (dll && sharedRuntime && llvm::StringRef(object).ends_with(".a")) {
            args.push_back("-load_hidden");
        }
        args.push_back(object);
        // A library of the SDK's names others that are there too (Toolchain::findMacosSdkLibrary).
        if (const size_t inSdk = object.find(".sdk/usr/lib/"); inSdk != std::string::npos && std::find(args.begin(), args.end(), "-syslibroot") == args.end()) {
            args.push_back("-syslibroot");
            args.push_back(object.substr(0, inSdk + 4));
        }
    }
    if (sharedRuntime) {
        add({"-load_hidden", paths.imageRuntimeLibrary, paths.sharedRuntimeLibrary});
    }
    else {
        args.push_back(paths.runtimeLibrary);
    }
    args.push_back(paths.libcStub);
    return args;
}

std::vector<std::string> LinkJob::buildArguments(const ToolchainPaths& paths) const
{
    if (target == TargetSystem::macos) {
        return buildMachOArguments(paths);
    }
    if (target == TargetSystem::linuxGnu) {
        return buildElfArguments(paths);
    }
    std::vector<std::string> args;
    args.push_back(paths.linker);
    args.push_back("/nologo");
    args.push_back("/machine:x64");
    bool freestanding = !entrySymbol.empty();
    args.push_back(freestanding ? (uefi ? "/subsystem:efi_application" : "/subsystem:native")
                                : (windowsSubsystem ? "/subsystem:windows" : "/subsystem:console"));
    args.push_back("/nodefaultlib");
    // A module's @[compiletime] messages are in its library for importers to run while
    // compiling. A program never calls them, but the link still has to resolve this.
    args.push_back("/alternatename:bobCompilerDiagnostic=bobRuntimeTrap");
    if (dll) {
        args.push_back("/dll");
        args.push_back("/entry:" + std::string(sharedRuntime ? abi::sharedDllEntrySymbol : abi::dllEntrySymbol));
        args.push_back("/implib:" + importLibrary);
        for (const std::string& symbol : exports) {
            args.push_back("/export:" + symbol);
        }
    }
    else {
        args.push_back("/entry:" + (freestanding ? entrySymbol : std::string(abi::entrySymbol)));
    }
    args.push_back("/out:" + outputPath);
    if (debugInfo) {
        args.push_back("/debug:full");
        args.push_back("/pdb:" + replaceExtension(outputPath, ".pdb"));
        args.push_back("/natvis:" + natvisPath);
        // /debug keeps code nothing uses; without -g it goes, so it goes here too. Identical
        // functions stay apart, so each address has one name.
        args.push_back("/opt:ref");
        args.push_back("/opt:noicf");
    }
    for (const std::string& object : objects) {
        args.push_back(object);
    }
    if (sharedRuntime) {
        args.push_back(paths.imageRuntimeLibrary);
        args.push_back(paths.sharedRuntimeLibrary);
    }
    else {
        args.push_back(paths.runtimeLibrary);
    }
    if (!freestanding) {
        args.push_back(paths.kernel32Library);
    }
    return args;
}

// As LLVM's linkers read it: by Windows' rules there, where `\` is only itself, and by the shell's elsewhere.
static std::string quotedForResponseFile(const std::string& argument)
{
    std::string quoted = "\"";
    for (char c : argument) {
        if (hostSystem != TargetSystem::windows && (c == '"' || c == '\\')) {
            quoted += '\\';
        }
        quoted += c;
    }
    if (hostSystem == TargetSystem::windows) {
        quoted.append(argument.size() - llvm::StringRef(argument).rtrim('\\').size(), '\\');   // at the end they'd escape the quote
    }
    return quoted + "\"";
}

std::optional<std::string> runLink(const LinkJob& job, const ToolchainPaths& paths, std::string* commandLine)
{
    std::vector<std::string> args = job.buildArguments(paths);
    if (commandLine != nullptr) {
        commandLine->clear();
        for (const std::string& arg : args) {
            if (!commandLine->empty()) {
                *commandLine += ' ';
            }
            *commandLine += arg.find(' ') != std::string::npos ? "\"" + arg + "\"" : arg;
        }
    }

    std::string error;
    // Its arguments are in a file, as the libraries of many modules are more than a command line takes.
    std::string text;
    for (size_t i = 1; i < args.size(); ++i) {
        text += quotedForResponseFile(args[i]) + "\n";
    }
    TemporaryFile file;
    if (std::optional<std::string> failed = file.write(text, "rsp")) {
        return failed;
    }
    const std::string fromFile = "@" + file.path();
    bool executionFailed = false;
    int result = llvm::sys::ExecuteAndWait(paths.linker, {paths.linker, fromFile}, std::nullopt, {}, 0, 0, &error, &executionFailed);
    if (executionFailed) {
        return "could not run linker '" + paths.linker + "': " + error;
    }
    if (result != 0) {
        return "linker failed with exit code " + std::to_string(result);
    }
    return std::nullopt;
}

}
