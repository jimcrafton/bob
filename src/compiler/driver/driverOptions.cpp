#include "driver/driverOptions.h"

#include "driver/objectEmitter.h"
#include "moduleSearch.h"
#include "source/pathText.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <functional>
#include <iterator>
#include <string_view>

namespace bob::driver {

namespace {

bool takeValue(std::string_view arg, std::string_view prefix, std::string& out)
{
    if (!arg.starts_with(prefix)) {
        return false;
    }
    out = std::string(arg.substr(prefix.size()));
    return true;
}

// `-j 4`, `-j4`, `--jobs=4`: a count of at least 1.
std::optional<std::string> parseJobs(std::string_view text, unsigned& jobs)
{
    unsigned value = 0;
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size() || value == 0) {
        return "-j takes how many modules to compile at once, at least 1, not '" + std::string(text) + "'";
    }
    jobs = value;
    return std::nullopt;
}

std::optional<TargetSystem> targetNamed(std::string_view name)
{
    for (TargetSystem target : {TargetSystem::windows, TargetSystem::linuxGnu, TargetSystem::macos}) {
        if (name == targetName(target)) {
            return target;
        }
    }
    return std::nullopt;
}

// `windows,linux`
std::optional<std::string> parseCheckTargets(std::string_view text, std::vector<TargetSystem>& targets)
{
    targets.clear();
    for (size_t begin = 0; begin <= text.size();) {
        const size_t end = std::min(text.find(',', begin), text.size());
        const std::string_view name = text.substr(begin, end - begin);
        const std::optional<TargetSystem> target = targetNamed(name);
        if (!target) {
            return "--check-targets takes windows, linux and macos, with commas between them, not '" + std::string(name) + "'";
        }
        if (std::find(targets.begin(), targets.end(), *target) == targets.end()) {
            targets.push_back(*target);
        }
        begin = end + 1;
    }
    return std::nullopt;
}

std::optional<std::string> checkCpu(const DriverOptions& options, TargetSystem target)
{
    // `native` is the processor bobc runs on, and v2 to v4 are levels of x86-64.
    if (options.cpu != "baseline" && (options.cpu == "native" ? isX64(target) != isX64(hostSystem) : !isX64(target))) {
        return "--cpu=" + options.cpu + " isn't a processor that --target=" + targetName(target) + " runs on";
    }
    return std::nullopt;
}

// `.obj`, `.lib`, `.def` …: false for a file that isn't linked.
bool addLinkInput(DriverOptions& options, std::string_view path)
{
    if (hasExtension(path, ".def")) {
        options.defInputs.emplace_back(path);
        return true;
    }
    if (!hasExtension(path, ".obj") && !hasExtension(path, ".lib") && !hasExtension(path, ".o") && !hasExtension(path, ".a")) {
        return false;
    }
    options.linkInputs.emplace_back(path);
    return true;
}

// `geometry=out/geometry.bobi`: false for anything else.
bool addModuleInterface(DriverOptions& options, std::string_view value)
{
    const size_t equals = value.find('=');
    if (equals == std::string_view::npos || equals == 0 || equals + 1 == value.size()) {
        return false;
    }
    options.moduleInterfaces.emplace_back(std::string(value.substr(0, equals)), std::string(value.substr(equals + 1)));
    return true;
}

// Gives `add` each line of the file `path` but the empty ones. `add` answers false for one that isn't `entry`.
std::optional<std::string> readList(DriverOptions& options, const std::string& option, const std::string& path, const char* entry,
                                    const std::function<bool(std::string_view)>& add)
{
    if (path.empty()) {
        return option + " needs a file with " + entry + " on each line";
    }
    std::ifstream file(pathFromUtf8(path), std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (!file) {
        return option + ": cannot read '" + path + "'";
    }
    if (text.find('\0') != std::string::npos) {
        return option + ": '" + path + "' isn't UTF-8 text";   // UTF-16, as some Windows tools write
    }
    options.listFiles.push_back(path);
    size_t number = 0;
    for (size_t begin = text.starts_with("\xEF\xBB\xBF") ? 3 : 0; begin < text.size();) {
        const size_t end = std::min(text.find('\n', begin), text.size());
        std::string_view line = std::string_view(text).substr(begin, end - begin);
        begin = end + 1;
        ++number;
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (!line.empty() && !add(line)) {
            return path + ":" + std::to_string(number) + ": " + option + " takes " + entry + " on each line, not '" + std::string(line) + "'";
        }
    }
    return std::nullopt;
}

// The option given that asks for something else than a check, or empty.
std::string notWithCheckTargets(const DriverOptions& options, bool targetGiven)
{
    const std::pair<bool, const char*> others[] = {
        {targetGiven, "--target"},
        {options.profile != Profile::hosted, "--profile"},
        {options.make, options.buildAll ? "--build-all" : "--make"},
        {options.compileOnly, "-c"},
        {!options.outputPath.empty(), "-o"},
        {options.dll, "--dll"},
        {options.serve, "--serve"},
        {options.syntaxOnly, "--syntax-only"},
        {options.lint != LintMode::off, "--lint"},
        {options.fix, "--fix"},
        {options.dumpTokens || options.dumpLlvm || options.dumpAst != AstDumpFormat::none, "--dump-tokens, --dump-ast or --dump-llvm"},
        {options.explainDispatch || options.explainEffects || options.explainGenerics, "--explain-dispatch, --explain-effects or --explain-generics"},
        {options.timePhases, "--time-phases"},
        {!options.unitOutputDir.empty(), "--unit-output-dir"},
        {!options.depFile.empty(), "--depfile"},
        {!options.moduleInterfaces.empty(), "--module-interface"},
        {!options.interfaceReady.empty(), "--interface-ready"},
        {!options.compareInterface.empty(), "--compare-interface"},
        {!options.entrySymbol.empty(), "--entry"},
        {!options.linkInputs.empty() || !options.defInputs.empty(), "files to link"},
    };
    for (const auto& [isGiven, name] : others) {
        if (isGiven) {
            return name;
        }
    }
    return {};
}

}

bool hasExtension(std::string_view path, std::string_view extension)
{
    if (path.size() <= extension.size()) {
        return false;
    }
    std::string_view tail = path.substr(path.size() - extension.size());
    for (size_t i = 0; i < tail.size(); ++i) {
        char c = tail[i] >= 'A' && tail[i] <= 'Z' ? static_cast<char>(tail[i] - 'A' + 'a') : tail[i];
        if (c != extension[i]) {
            return false;
        }
    }
    return true;
}

std::string replaceExtension(const std::string& path, const char* extension)
{
    size_t slash = path.find_last_of("/\\");
    size_t dot = path.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        return path.substr(0, dot) + extension;
    }
    return path + extension;
}

std::optional<std::string> parseDriverArguments(std::span<const std::string> args, DriverOptions& options)
{
    bool targetGiven = false;
#ifdef NDEBUG
    options.verifyIr = false;
#endif
    for (size_t i = 0; i < args.size(); ++i) {
        std::string_view arg = args[i];
        std::string list;
        if (arg == "-h" || arg == "--help") {
            options.showHelp = true;
        }
        else if (arg == "--version") {
            options.showVersion = true;
        }
        else if (arg == "-c") {
            options.compileOnly = true;
        }
        else if (arg == "--dll" || arg == "--dll=c") {
            options.dll = true;
        }
        else if (arg == "--dll=bob") {
            options.dll = true;
            options.bobDll = true;
        }
        else if (arg == "-v" || arg == "--verbose") {
            options.verbose = true;
        }
        else if (arg == "--dump-ast" || arg == "--dump-ast=text") {
            options.dumpAst = AstDumpFormat::text;
        }
        else if (arg == "--dump-ast=json") {
            options.dumpAst = AstDumpFormat::json;
        }
        else if (arg == "--dump-tokens") {
            options.dumpTokens = true;
        }
        else if (arg == "--dump-llvm") {
            options.dumpLlvm = true;
        }
        else if (arg == "--explain-dispatch") {
            options.explainDispatch = true;
        }
        else if (arg == "--explain-effects") {
            options.explainEffects = true;
        }
        else if (arg == "--explain-generics") {
            options.explainGenerics = true;
        }
        else if (arg == "--verify-ir") {
            options.verifyIr = true;
        }
        else if (arg == "--warnings-as-errors") {
            options.warningsAsErrors = true;
        }
        else if (arg == "--time-phases") {
            options.timePhases = true;
        }
        else if (arg.size() == 3 && arg.starts_with("-O") && arg[2] >= '0' && arg[2] <= '3') {
            options.optLevel = arg[2] - '0';
        }
        else if (arg == "-g") {
            options.debugInfo = true;
        }
        else if (arg == "--syntax-only") {
            options.syntaxOnly = true;
        }
        else if (arg == "--lint") {
            options.lint = LintMode::warn;
        }
        else if (arg == "--lint=fix") {
            options.lint = LintMode::fix;
        }
        else if (arg == "--fix") {
            options.fix = true;
        }
        else if (arg == "--serve") {
            options.serve = true;
        }
        else if (arg == "--diagnostics=json") {
            options.diagnosticsJson = true;
        }
        else if (arg == "--diagnostics=text") {
            options.diagnosticsJson = false;
        }
        else if (arg == "-o") {
            if (i + 1 >= args.size()) {
                return std::string("-o requires a path");
            }
            options.outputPath = args[++i];
        }
        else if (takeValue(arg, "--linker=", options.linkerPath)) {
        }
        else if (takeValue(arg, "--runtime-dir=", options.runtimeDir)) {
        }
        else if (takeValue(arg, "--sdk-lib-path=", options.sdkLibPath)) {
        }
        else if (arg.starts_with("--module-path=")) {
            options.modulePaths.push_back(std::string(arg.substr(14)));
        }
        else if (arg.starts_with("--module-interface=")) {
            std::string_view value = arg.substr(std::string_view("--module-interface=").size());
            if (!addModuleInterface(options, value)) {
                return "--module-interface takes a module and its interface, as in --module-interface=geometry=out/geometry.bobi, not '" +
                       std::string(value) + "'";
            }
        }
        else if (takeValue(arg, "--link-list=", list)) {
            if (std::optional<std::string> error = readList(options, "--link-list", list, "an .obj, .lib, .def, .o or .a file",
                                                            [&](std::string_view line) { return addLinkInput(options, line); })) {
                return error;
            }
        }
        else if (takeValue(arg, "--module-path-list=", list)) {
            if (std::optional<std::string> error = readList(options, "--module-path-list", list, "a folder", [&](std::string_view line) {
                    options.modulePaths.emplace_back(line);
                    return true;
                })) {
                return error;
            }
        }
        else if (takeValue(arg, "--module-interface-list=", list)) {
            if (std::optional<std::string> error = readList(options, "--module-interface-list", list, "a module and its interface, as in geometry=out/geometry.bobi,",
                                                            [&](std::string_view line) { return addModuleInterface(options, line); })) {
                return error;
            }
        }
        else if (takeValue(arg, "--interface-ready=", options.interfaceReady)) {
        }
        else if (takeValue(arg, "--compare-interface=", options.compareInterface)) {
        }
        else if (arg == "--make") {
            options.make = true;
        }
        else if (arg == "--build-all") {
            options.make = true;
            options.buildAll = true;
        }
        else if (arg == "-j") {
            if (i + 1 >= args.size()) {
                return std::string("-j requires how many modules to compile at once");
            }
            if (std::optional<std::string> error = parseJobs(args[++i], options.jobs)) {
                return error;
            }
        }
        else if (arg.starts_with("-j") || arg.starts_with("--jobs=")) {
            if (std::optional<std::string> error = parseJobs(arg.substr(arg.starts_with("-j") ? 2 : 7), options.jobs)) {
                return error;
            }
        }
        else if (takeValue(arg, "--unit-output-dir=", options.unitOutputDir)) {
            if (options.unitOutputDir.empty()) {
                return std::string("--unit-output-dir needs a directory");
            }
        }
        else if (takeValue(arg, "--depfile=", options.depFile)) {
            if (options.depFile.empty()) {
                return std::string("--depfile needs a file name");
            }
        }
        else if (arg.starts_with("--profile=")) {
            std::string_view name = arg.substr(10);
            if (name == "hosted") {
                options.profile = Profile::hosted;
            }
            else if (name == "freestanding") {
                options.profile = Profile::freestanding;
            }
            else if (name == "uefi") {
                options.profile = Profile::uefi;
            }
            else {
                return "--profile takes hosted, freestanding or uefi, not '" + std::string(name) + "'";
            }
        }
        else if (arg.starts_with("--target=")) {
            std::string_view name = arg.substr(std::string_view("--target=").size());
            const std::optional<TargetSystem> target = targetNamed(name);
            if (!target) {
                return "--target takes windows, linux or macos, not '" + std::string(name) + "'";
            }
            options.target = *target;
            targetGiven = true;
        }
        else if (arg.starts_with("--check-targets=")) {
            if (std::optional<std::string> error = parseCheckTargets(arg.substr(std::string_view("--check-targets=").size()), options.checkTargets)) {
                return error;
            }
        }
        else if (takeValue(arg, "--cpu=", options.cpu)) {
            if (!isTargetCpu(options.cpu)) {
                return "--cpu takes baseline, v2, v3, v4 or native, not '" + options.cpu + "'";
            }
        }
        else if (takeValue(arg, "--entry=", options.entrySymbol)) {
            if (options.entrySymbol.empty()) {
                return std::string("--entry needs a symbol, as in --entry=kernelStart");
            }
        }
        else if (arg.starts_with("--subsystem=")) {
            std::string_view name = arg.substr(std::string_view("--subsystem=").size());
            if (name != "console" && name != "windows") {
                return "--subsystem takes console or windows, not '" + std::string(name) + "'";
            }
            options.windowsSubsystem = name == "windows";
        }
        else if (takeValue(arg, "--reflect-max=", options.reflectMax)) {
            if (options.reflectMax != "none" && options.reflectMax != "identity" && options.reflectMax != "introspect" &&
                options.reflectMax != "invoke") {
                return "--reflect-max takes none, identity, introspect or invoke, not '" + options.reflectMax + "'";
            }
        }
        else if (arg.starts_with("--contracts=")) {
            std::string_view value = arg.substr(std::string_view("--contracts=").size());
            if (value != "off" && value != "on") {
                return "--contracts takes off or on, not '" + std::string(value) + "'";
            }
            options.contractsOff = value == "off";
        }
        else if (arg.starts_with("--error-traces=")) {
            std::string_view value = arg.substr(std::string_view("--error-traces=").size());
            if (value != "off" && value != "on") {
                return "--error-traces takes off or on, not '" + std::string(value) + "'";
            }
            options.errorTraces = value == "on";
        }
        else if (arg.starts_with("-")) {
            return "unknown option '" + std::string(arg) + "'";
        }
        else if (addLinkInput(options, arg)) {
        }
        else if (options.inputPath.empty()) {
            options.inputPath = std::string(arg);
        }
        else {
            return "only one input file is supported, got '" + options.inputPath + "' and '" + std::string(arg) + "'";
        }
    }

    if (options.showHelp || options.showVersion) {
        return std::nullopt;
    }
    if (!options.checkTargets.empty()) {
        if (const std::string other = notWithCheckTargets(options, targetGiven); !other.empty()) {
            return "--check-targets only checks a program, for each system it names, so it can't be combined with " + other;
        }
        if (!hasExtension(options.inputPath, ".bob")) {
            return "--check-targets needs a .bob input" + (options.inputPath.empty() ? "" : ", not '" + options.inputPath + "'");
        }
        for (TargetSystem target : options.checkTargets) {
            if (std::optional<std::string> error = checkCpu(options, target)) {
                return error;
            }
            if (!sema::platformRank(options.inputPath, {target, true})) {
                return "'" + options.inputPath + "' is in " + sema::platformPartOf(options.inputPath) + ", which isn't for " + targetName(target) +
                       "; check a program that imports it";
            }
        }
        return std::nullopt;
    }
    if (options.profile != Profile::hosted) {
        if (targetGiven && options.target != TargetSystem::windows) {
            return "--target=" + std::string(targetName(options.target)) + std::string(" is for hosted programs; a freestanding image runs without a system, so leave --target out");
        }
        options.target = TargetSystem::windows;
    }
    if (options.serve) {
        if (!options.inputPath.empty() || !options.linkInputs.empty() || !options.defInputs.empty()) {
            return std::string("--serve takes no input files: the editor opens documents over stdin (docs/serve.md)");
        }
        if (options.profile == Profile::uefi && options.entrySymbol.empty()) {
            options.entrySymbol = "efi_main";
        }
        return std::nullopt;
    }
    if (options.inputPath.empty()) {
        return std::string(options.linkInputs.empty() && options.defInputs.empty() ? "no input file"
                                                                                 : "no .bob or .ll input file to go with the .obj/.lib/.def inputs");
    }
    if (options.make && !hasExtension(options.inputPath, ".bob")) {
        return "--make builds the modules a .bob file imports, so it needs a .bob input, not '" + options.inputPath + "'";
    }
    if (!options.unitOutputDir.empty() && !options.make) {
        return std::string("--unit-output-dir is where --make writes the modules it builds; add --make");
    }
    for (const std::string& input : options.linkInputs) {
        const bool isForWindows = hasExtension(input, ".obj") || hasExtension(input, ".lib");
        if (isForWindows != (options.target == TargetSystem::windows)) {
            return "'" + input + "' isn't for --target=" + targetName(options.target) + ", which links " + objectExtension(options.target) + " and " +
                   libraryExtension(options.target) + " files";
        }
    }
    if (std::optional<std::string> error = checkCpu(options, options.target)) {
        return error;
    }
    if (options.target != TargetSystem::windows) {
        const std::string target = "--target=" + std::string(targetName(options.target));
        if (!options.defInputs.empty()) {
            return "'" + options.defInputs.front() + "' lists a Windows DLL's exports, so it can't be used with " + target;
        }
        if (options.windowsSubsystem) {
            return "--subsystem=windows is for Windows programs, not " + target;
        }
        if (options.dll && options.target != TargetSystem::macos) {
            return "--dll isn't supported for " + target + " yet (roadmap LX-21)";
        }
    }
    if (options.compileOnly && !options.linkInputs.empty()) {
        return "-c doesn't link, so it takes no " + std::string(objectExtension(options.target)) + " or " + libraryExtension(options.target) + " inputs (got '" + options.linkInputs.front() + "')";
    }
    if (options.dll && (options.profile != Profile::hosted || options.compileOnly)) {
        return std::string(options.compileOnly ? "--dll links a DLL, so it can't be combined with -c"
                                               : "--dll is for hosted code; a freestanding image isn't a Windows DLL");
    }
    if (!options.compareInterface.empty() && !options.bobDll) {
        return std::string("--compare-interface is for a bob DLL, which programs built with an earlier version load; add --dll=bob");
    }
    if (options.profile != Profile::hosted && options.windowsSubsystem) {
        return std::string("--subsystem=windows is for hosted programs; a freestanding image has no Windows subsystem");
    }
    if (options.profile == Profile::hosted && !options.entrySymbol.empty()) {
        return std::string("--entry is for --profile=freestanding; a hosted program starts at its 'main'");
    }
    if (options.profile == Profile::uefi && options.entrySymbol.empty()) {
        options.entrySymbol = "efi_main";
    }
    if (options.profile == Profile::freestanding && options.entrySymbol.empty() && !options.compileOnly) {
        return std::string("--profile=freestanding needs --entry=<symbol>, the C export the image starts at");
    }
    return std::nullopt;
}

bool isFreestanding(const DriverOptions& options)
{
    return options.profile != Profile::hosted;
}

std::string buildStamp(const DriverOptions& options)
{
    const char* profile = options.profile == Profile::hosted ? "hosted" : options.profile == Profile::uefi ? "uefi" : "freestanding";
    bool traces = options.errorTraces.value_or(options.optLevel == 0);
    return "O" + std::to_string(options.optLevel) + " cpu=" + options.cpu + " profile=" + profile +
           (options.target == TargetSystem::windows ? "" : " target=" + std::string(targetName(options.target))) + " reflect=" + options.reflectMax +
           " contracts=" + (options.contractsOff ? "off" : "on") + " traces=" + (traces ? "on" : "off") + (options.debugInfo ? " debug=on" : "") +
           (options.warningsAsErrors ? " warnings=errors" : "");   // so --make compiles again what may have some
}

std::string moduleStamp(const DriverOptions& options)
{
    return buildStamp(options) + " compiler=" + compilerId();
}

namespace {

size_t folderLength(const std::string& path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? 0 : slash + 1;
}

std::string inFolderOf(const std::string& path, const std::string& file)
{
    return path.substr(0, folderLength(path)) + file;
}

std::string stemOf(const std::string& path)
{
    return replaceExtension(path.substr(folderLength(path)), "");
}

}

std::string defaultOutputPath(const DriverOptions& options)
{
    if (!options.outputPath.empty()) {
        return options.outputPath;
    }
    if (options.compileOnly) {
        return replaceExtension(options.inputPath, objectExtension(options.target));
    }
    if (options.dll) {
        return inFolderOf(options.inputPath, sharedLibraryName(options.target, stemOf(options.inputPath)));
    }
    if (options.target != TargetSystem::windows) {
        return replaceExtension(options.inputPath, "");
    }
    return replaceExtension(options.inputPath, options.profile == Profile::uefi ? ".efi" : ".exe");
}

std::string defaultModulePath(const DriverOptions& options)
{
    if (!options.outputPath.empty()) {
        return options.outputPath;
    }
    if (options.compileOnly) {
        return replaceExtension(options.inputPath, objectExtension(options.target));
    }
    return inFolderOf(options.inputPath, staticLibraryName(options.target, stemOf(options.inputPath)));
}

std::string interfacePathFor(const DriverOptions& options, const std::string& outputPath, const std::string& module, const std::string& extension)
{
    const std::string file = outputPath.substr(folderLength(outputPath));
    if (file == staticLibraryName(options.target, module) || file == sharedLibraryName(options.target, module)) {
        return inFolderOf(outputPath, module + extension);
    }
    return replaceExtension(outputPath, extension.c_str());
}

const char* driverUsage()
{
    return "usage: bobc [options] <input> [<file>.obj|<file>.lib|<file>.def ...]\n"
           "\n"
           "inputs:\n"
           "  <file>.bob              bob source: a 'program' is compiled and linked into an executable;\n"
           "                          a 'module' or 'lib' into a static library (.lib) and its interface (.bobi)\n"
           "  <file>.ll               LLVM IR, compiled and linked against the bob runtime\n"
           "  <file>.obj, <file>.lib  more code to link into a program (assembled .asm, import libraries);\n"
           "                          a module's static library takes .obj files only\n"
           "  <file>.def              a DLL's exports (bobimport writes these): bobc makes <file>.lib from it next to the\n"
           "                          output, and links it into a program or records it in a module's interface\n"
           "\n"
           "options:\n"
           "  -o <path>               output file (default: input name with .exe/.efi/.obj;\n"
           "                          for Linux and macOS without an extension, or .o)\n"
           "  -c                      compile to an object file only, do not link\n"
           "  --dll                   build a 'lib' or 'module' as a DLL: <name>.dll exporting its @[extern: \"C\"]\n"
           "                          messages, <name>.lib to link against it, and <name>.h declaring them for C\n"
           "  --dll=bob               the same, for bob code to import or load (Library load:): it shares bobrt.dll\n"
           "                          with them and also writes <name>.bobi\n"
           "                          (for macOS lib<name>.dylib, which is linked itself, and libbobrt.dylib)\n"
           "  --profile=<profile>     hosted (default): a program for --target's system;\n"
           "                          freestanding: no OS, the program supplies 'extends Platform' hooks;\n"
           "                          uefi: freestanding, linked as an EFI application entered at efi_main\n"
           "  --target=<system>       windows, linux (x86-64, glibc 2.34 or later) or macos (arm64, 14.4 or later): where a\n"
           "                          hosted program runs\n"
           "                          (default: the system bobc runs on). Linux and macOS take .o and .a inputs, and write a\n"
           "                          module as lib<name>.a; --dll isn't supported for Linux yet\n"
           "  --check-targets=<list>  only check, building nothing: the input and the modules it imports, from their source, for\n"
           "                          each system in the list (--check-targets=windows,linux), and that the versions of a\n"
           "                          module in platform/ folders offer the same\n"
           "  --entry=<symbol>        the C export a freestanding image starts at (uefi: efi_main)\n"
           "  --subsystem=<kind>      console (default) or windows: a GUI program, started without a console window\n"
           "  --module-path=<dir>     also look for imported modules here (repeatable): their interfaces (.bobi),\n"
           "                          and with --make their source (.bob); each folder's platform/<os>/ and the like\n"
           "                          come before the folder itself\n"
           "  --module-path-list=<file>\n"
           "                          the same, for each line of a file\n"
           "  --link-list=<file>      also link the .obj, .lib and .def files (.o and .a) that a file names, one on each line\n"
           "  --make                  first build the imported modules whose source is found and that are out of date\n"
           "                          (source, interface they import, or build options changed), then the input\n"
           "  --build-all             like --make, but rebuild every imported module that has source\n"
           "  -j <n>, --jobs=<n>      compile up to n modules at once with --make (default: one per processor)\n"
           "  --unit-output-dir=<dir> where --make writes modules' .lib and .bobi (default: beside their source)\n"
           "  --depfile=<file>        write a Makefile rule naming every file the build read (for Ninja/CMake)\n"
           "  --module-interface=<module>=<file>\n"
           "                          the interface 'import <module>' reads, ahead of any search\n"
           "  --module-interface-list=<file>\n"
           "                          the same, with a <module>=<file> on each line of a file (--make passes one)\n"
           "  --compare-interface=<file>\n"
           "                          with --dll=bob: the .bobi of a released version; a change that breaks programs built\n"
           "                          with it is an error, unless the major version is new\n"
           "  -O0 .. -O3              optimization level (default -O0)\n"
           "  -g                      debug info for debuggers: a .pdb beside the image\n"
           "                          (DWARF in it for Linux, a .dSYM beside it for macOS)\n"
           "  --cpu=<level>           instructions the code may use: baseline (default, x86-64 with SSE2),\n"
           "                          v2 (SSE4.2), v3 (AVX2, FMA), v4 (AVX-512) or native (this machine's)\n"
           "  --reflect-max=<level>   most reflection metadata a class emits: none, identity, introspect, invoke (default)\n"
           "  --contracts=off|on      off removes plain pre/post checks (guards stay); on (default) keeps them\n"
           "  --error-traces=on|off   record where each failure starts and passes on, for 'Console writeTrace'\n"
           "                          and 'Console trace' (default: on at -O0, off at -O1 and above)\n"
           "  --syntax-only           parse a .bob file and report errors, nothing else\n"
           "  --lint                  also warn about style: attribute groups and order, parentheses around conditions\n"
           "  --lint=fix              rewrite the .bob file with those fixes, then stop\n"
           "  --fix                   rewrite the .bob file with the fixes errors suggest (such as 'p count := v'), then stop\n"
           "  --diagnostics=json      write errors and warnings as JSON lines (path, range, code, message, fixes;\n"
           "                          docs/serve.md) instead of text; the error count line stays\n"
           "  --serve                 answer an editor's requests on stdin, JSON lines (docs/serve.md); takes\n"
           "                          --module-path, --profile, --entry, --reflect-max and --contracts as defaults\n"
           "  --dump-tokens           print the token stream of a .bob file\n"
           "  --dump-ast[=text|json]  print the syntax tree of a .bob file\n"
           "  --dump-llvm             print the generated LLVM IR of a .bob file instead of compiling it\n"
           "  --explain-dispatch      report how each message send is compiled (intrinsic, inlined, direct, block call)\n"
           "  --explain-effects       report whether each message may allocate, and why (@[noalloc])\n"
           "  --explain-generics      report how much code each filled-in generic class adds to this unit\n"
           "  --time-phases           report how long parsing, the core, analysis, LLVM and the link took\n"
           "  --verify-ir             check the generated LLVM IR, for work on bobc itself; a debug build of bobc always does\n"
           "  --warnings-as-errors    report warnings as errors, and build nothing if there are any\n"
           "  -v, --verbose           print the link command\n"
           "  --linker=<path>         lld-link to use, or ld.lld for Linux (default: found at build time, then PATH)\n"
           "  --runtime-dir=<dir>     directory holding bobrt.lib and kernel32.lib, or libbobrt.a and libc.so.6 for\n"
           "                          Linux (default: bobc's directory)\n"
           "  --sdk-lib-path=<dir>    fallback directory holding the Windows SDK kernel32.lib;\n"
           "                          for macOS and Linux, the libraries that @[links:] names\n"
           "  --version               print version and front end id\n"
           "  -h, --help              print this help\n";
}

}
