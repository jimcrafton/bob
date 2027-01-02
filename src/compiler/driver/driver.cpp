#include "driver/driver.h"

#include "abi.h"
#include "analyzer.h"
#include "ast/astDump.h"
#include "bob/tooling/version.h"
#include "codegen/codeGenerator.h"
#include "compiletime/evaluator.h"
#include "driver/explainGenerics.h"
#include "explainDispatch.h"
#include "lint/lint.h"
#include "moduleSearch.h"
#include "driver/importLibrary.h"
#include "driver/linker.h"
#include "driver/natvisFile.h"
#include "driver/symbolBundle.h"
#include "driver/targetCheck.h"
#include "driver/objectEmitter.h"
#include "driver/temporaryFile.h"
#include "driver/toolchain.h"
#include "parser/parser.h"
#include "problems.h"
#include "server.h"
#include "source/pathText.h"
#include "source/sourceFile.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace bob::driver {

namespace {

std::string directoryOf(const std::string& path)
{
    llvm::SmallString<260> directory(path);
    llvm::sys::path::remove_filename(directory);
    return directory.empty() ? "." : std::string(directory);
}

std::string absolutePath(const std::string& path)
{
    llvm::SmallString<260> absolute(path);
    llvm::sys::fs::make_absolute(absolute);
    llvm::sys::path::remove_dots(absolute, true);
    return std::string(absolute);
}

std::string joined(const std::string& directory, const std::string& file)
{
    llvm::SmallString<260> path(directory);
    llvm::sys::path::append(path, file);
    return std::string(path);
}

std::optional<llvm::sys::TimePoint<>> modifiedTime(const std::string& path)
{
    llvm::sys::fs::file_status status;
    if (llvm::sys::fs::status(path, status) || !llvm::sys::fs::exists(status)) {
        return std::nullopt;
    }
    return status.getLastModificationTime();
}

// The exit code of a compile that --make started before its imports' code was built, and whose
// compile-time code runs some of that.
constexpr int missingLibraryExit = 75;

// The whole file, read rather than mapped, so it isn't held open (it may be rewritten next).
std::optional<std::string> readWhole(const std::string& path)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path, false, false, true);
    if (!buffer) {
        return std::nullopt;
    }
    return std::string((*buffer)->getBuffer());
}

// Leaves the file alone when it already holds `text`, so its time stays: an interface
// rewritten unchanged would make Ninja rebuild everything that reads it.
std::optional<std::string> writeIfChanged(const std::string& path, const std::string& text)
{
    if (std::optional<std::string> existing = readWhole(path); existing && *existing == text) {
        return std::nullopt;
    }
    std::error_code ec;
    llvm::raw_fd_ostream file(path, ec);
    if (ec) {
        return "cannot write '" + path + "': " + ec.message();
    }
    file << text;
    return std::nullopt;
}

}

std::optional<std::string> Driver::resolveLinks(const DriverOptions& options, const std::string& outputPath, bool isModule,
                                                LinkNeeds* needs, std::vector<std::string>& libraries)
{
    std::string outputDirectory = directoryOf(outputPath);
    std::string sourceDirectory = directoryOf(options.inputPath);
    std::map<std::string, std::string> made;  // library name -> the .lib made this run
    auto make = [&](const std::string& def, const std::string& name) -> std::optional<std::string> {
        std::string lib = joined(outputDirectory, name + ".lib");
        if (std::optional<std::string> error = writeImportLibrary(def, lib)) {
            return error;
        }
        if (options.verbose) {
            err_ << "bobc: wrote the import library " << lib << " from " << def << "\n";
        }
        made[name] = lib;
        readFiles_.push_back(def);
        return std::nullopt;
    };
    auto add = [&](const std::string& lib) {
        if (std::find(libraries.begin(), libraries.end(), lib) == libraries.end()) {
            libraries.push_back(lib);
            readFiles_.push_back(lib);
        }
    };

    for (const std::string& def : options.defInputs) {
        std::string name = std::string(llvm::sys::path::stem(def));
        if (std::optional<std::string> error = make(def, name)) {
            return error;
        }
        add(made[name]);
        if (isModule && needs != nullptr && std::find(needs->links.begin(), needs->links.end(), name) == needs->links.end()) {
            needs->links.push_back(name);
        }
    }
    const bool isMacos = options.target == TargetSystem::macos;
    const bool isLinux = options.target == TargetSystem::linuxGnu;
    if (needs == nullptr || (isModule && options.target != TargetSystem::windows)) {
        return std::nullopt;   // a module there makes no import library: the program finds what it links
    }

    // What `name` may be called in a folder: the kinds the system's linker takes, in its order.
    auto fileNames = [&](const std::string& name) {
        return isLinux   ? std::vector<std::string>{"lib" + name + ".so", "lib" + name + ".a"}
               : isMacos ? std::vector<std::string>{"lib" + name + ".tbd", "lib" + name + ".dylib", "lib" + name + ".a"} : std::vector<std::string>{name + ".lib"};
    };
    // A name's library: made this run; a .def beside the source, made fresh; else a .lib in
    // `directories` (an imported module's own directory first), then the Windows SDK.
    auto find = [&](const std::string& name, const std::vector<std::string>& directories, const std::string& who) -> std::optional<std::string> {
        if (auto it = made.find(name); it != made.end()) {
            add(it->second);
            return std::nullopt;
        }
        std::string def = joined(sourceDirectory, name + ".def");
        if (options.target == TargetSystem::windows && who.empty() && llvm::sys::fs::exists(def)) {
            if (std::optional<std::string> error = make(def, name)) {
                return error;
            }
            add(made[name]);
            return std::nullopt;
        }
        std::string searched;
        for (const std::string& directory : directories) {
            for (const std::string& fileName : fileNames(name)) {
                std::string lib = joined(directory, fileName);
                if (llvm::sys::fs::exists(lib)) {
                    add(lib);
                    return std::nullopt;
                }
            }
            searched += (searched.empty() ? "" : ", ") + directory;
        }
        if (isLinux) {
            return (who.empty() ? std::string("this unit") : "module '" + who + "'") + " links '" + name + "', but there's no lib" + name + ".so or .a in " + searched +
                   " (pass the .a, or the library's folder with --sdk-lib-path=)";
        }
        if (std::optional<std::string> sdk = isMacos ? Toolchain::findMacosSdkLibrary("lib" + name + ".tbd", options.sdkLibPath)
                                                     : Toolchain::findSdkLibrary(name + ".lib", options.sdkLibPath)) {
            add(*sdk);
            return std::nullopt;
        }
        if (isMacos) {
            return (who.empty() ? std::string("this unit") : "module '" + who + "'") + " links '" + name + "', but there's no lib" + name + ".tbd, .dylib or .a in " +
                   searched + ", and no lib" + name + ".tbd in the macOS SDK (pass the .a, or --sdk-lib-path=)";
        }
        return (who.empty() ? std::string("this unit") : "module '" + who + "'") + " links '" + name + "', but there's no " + name + ".def next to " +
               (who.empty() ? options.inputPath : "it") + ", no " + name + ".lib in " + searched +
               ", and none in the Windows SDK (pass the .def or .lib, or --sdk-lib-path=)";
    };
    std::vector<std::string> directories = {sourceDirectory};
    directories.insert(directories.end(), options.modulePaths.begin(), options.modulePaths.end());
    if (isLinux) {
        const std::vector<std::string> last = Toolchain::linuxLibraryFolders(options.sdkLibPath);
        directories.insert(directories.end(), last.begin(), last.end());
    }
    for (const std::string& name : needs->links) {
        if (std::optional<std::string> error = find(name, directories, "")) {
            return error;
        }
    }
    if (isModule) {
        return std::nullopt;
    }
    for (const LinkNeeds::Module& imported : needs->modules) {
        std::vector<std::string> moduleDirectories = {directoryOf(imported.interfacePath)};
        moduleDirectories.insert(moduleDirectories.end(), directories.begin(), directories.end());
        for (const std::string& name : imported.links) {
            if (std::optional<std::string> error = find(name, moduleDirectories, imported.name)) {
                return error;
            }
        }
    }
    return std::nullopt;
}

Driver::Driver(llvm::raw_ostream& out, llvm::raw_ostream& err) : out_(out), err_(err)
{
}

int Driver::fail(const std::string& message)
{
    err_ << "bobc: error: " << message << "\n";
    return 1;
}

int Driver::run(const DriverOptions& options)
{
    diagnosticsJson_ = options.diagnosticsJson;
    warningsAsErrors_ = options.warningsAsErrors;
    if (options.showHelp) {
        out_ << driverUsage();
        return 0;
    }
    if (options.showVersion) {
        out_ << "bobc " << tooling::bobVersion() << "\nfront end " << tooling::frontEndId() << "\n";
        return 0;
    }
    if (!llvm::sys::fs::exists(options.inputPath)) {
        return fail("input file '" + options.inputPath + "' not found");
    }

    if (!options.checkTargets.empty()) {
        return reportTargetCheck(options);
    }

    primaryOutput_.clear();
    readFiles_ = options.listFiles;
    keptObject_.clear();
    keptRecord_.clear();
    phases_ = {};
    llvm::StringRef input(options.inputPath);
    int result = 0;
    if (input.ends_with(".bob")) {
        result = buildBobInput(options);
    }
    else if (input.ends_with(".ll")) {
        result = runIrInput(options);
    }
    else {
        return fail("unsupported input '" + options.inputPath + "' (expected a .bob or .ll file)");
    }
    if (options.timePhases) {
        phases_.print(err_);
    }
    if (result == 0 && !options.depFile.empty()) {
        return writeDepFile(options);
    }
    return result;
}

int Driver::buildBobInput(const DriverOptions& options)
{
    // Dumps, --syntax-only and --lint=fix never read an interface: nothing to build first.
    bool analyzes = !options.syntaxOnly && !options.dumpTokens && options.dumpAst == AstDumpFormat::none && options.lint != LintMode::fix;
    if (!options.make || !analyzes) {
        return runBobSource(options);
    }
    interfaces_ = std::make_shared<sema::InterfaceCache>();
    MakeResult made = makeModules(
        options,
        [this](const DriverOptions& module) {
            Driver driver(module.interfaceOnly ? llvm::nulls() : out_, module.interfaceOnly ? llvm::nulls() : err_);
            driver.interfaces_ = interfaces_;
            return driver.run(module);
        },
        err_);
    readFiles_.insert(readFiles_.end(), made.readFiles.begin(), made.readFiles.end());
    if (!made.ok) {
        return 1;
    }
    // The input reads exactly the interfaces just built (ones given on the command line win).
    DriverOptions input = options;
    input.moduleInterfaces.insert(input.moduleInterfaces.end(), made.interfaces.begin(), made.interfaces.end());
    const bool links = !options.compileOnly && !options.dll && !options.dumpLlvm;
    const bool reports = options.explainDispatch || options.explainEffects || options.explainGenerics || options.lint != LintMode::off || options.fix;
    if (!links || reports) {
        return runBobSource(input);
    }
    const std::string output = defaultOutputPath(options);
    const std::string directory = options.unitOutputDir.empty() ? directoryOf(output) : options.unitOutputDir;
    keptObject_ = programObjectPath(directory, output);
    keptRecord_ = programRecordPath(directory, output);
    const std::optional<std::string> kept = readWhole(keptRecord_);
    const std::optional<ProgramRecord> record = kept ? parseProgramRecord(*kept) : std::nullopt;
    const std::optional<std::string> reason = staleProgram(input, record);
    if (options.verbose) {
        const std::string name = std::string(llvm::sys::path::stem(options.inputPath));
        err_ << "bobc: " << (reason ? "compiling '" + name + "' (" + *reason + ")" : "'" + name + "' is up to date") << "\n";
    }
    return reason ? runBobSource(input) : linkKeptProgram(input, *record);
}

std::optional<std::string> Driver::staleProgram(const DriverOptions& options, const std::optional<ProgramRecord>& record) const
{
    if (options.buildAll) {
        return "--build-all";
    }
    const std::optional<llvm::sys::TimePoint<>> compiled = modifiedTime(keptObject_);
    if (!record || !compiled || record->source != absolutePath(options.inputPath)) {
        return "not built yet";
    }
    const std::optional<llvm::sys::TimePoint<>> edited = modifiedTime(options.inputPath);
    if (!edited || edited->time_since_epoch().count() != record->edited) {
        return "its source changed";
    }
    if (record->built != moduleStamp(options)) {
        return "it was built with other options or by another bobc";
    }
    std::map<std::string, std::string> interfaces(options.moduleInterfaces.begin(), options.moduleInterfaces.end());
    auto recorded = [&](const std::string& name) {
        return std::any_of(record->modules.begin(), record->modules.end(), [&](const ProgramRecord::Module& module) { return module.name == name; });
    };
    for (const ProgramRecord::Module& module : record->modules) {
        const InterfaceHeader header = readInterfaceHeader(interfaces[module.name]);
        if (header.fingerprint != module.fingerprint || header.version != module.version || header.dll != module.dll) {
            return "the interface of '" + module.name + "' changed";
        }
        // Its compile warns about that (sema.otherCompiler).
        if (!llvm::StringRef(header.built).ends_with(std::string(" compiler=") + compilerId())) {
            return "'" + module.name + "' was built by another bobc";
        }
        for (const auto& [name, fingerprint] : header.depends) {
            if (!recorded(name)) {
                return "'" + module.name + "' now imports '" + name + "'";
            }
        }
    }
    for (const std::string& name : record->runs) {
        if (std::optional<llvm::sys::TimePoint<>> built = modifiedTime(joined(directoryOf(interfaces[name]), staticLibraryName(options.target, name))); !built || *built > *compiled) {
            return "its compile-time code runs '" + name + "', which was built again";
        }
    }
    return std::nullopt;
}

int Driver::linkKeptProgram(const DriverOptions& options, const ProgramRecord& record)
{
    const std::string outputPath = defaultOutputPath(options);
    primaryOutput_ = outputPath;
    std::map<std::string, std::string> interfaces(options.moduleInterfaces.begin(), options.moduleInterfaces.end());
    LinkNeeds needs;
    needs.links = record.links;
    std::vector<std::string> libraries;
    for (const ProgramRecord::Module& module : record.modules) {
        const std::string& interfacePath = interfaces[module.name];
        needs.modules.push_back({module.name, interfacePath, module.dll, readInterfaceHeader(interfacePath).links});
        std::string library = joined(directoryOf(interfacePath), linkedLibraryName(options.target, module.name, module.dll));
        if (!llvm::sys::fs::exists(library)) {
            library = replaceExtension(interfacePath, objectExtension(options.target));
        }
        if (!llvm::sys::fs::exists(library)) {
            return fail("module '" + module.name + "' has an interface (" + interfacePath + ") but no compiled code next to it; rebuild it with 'bobc'");
        }
        readFiles_.push_back(interfacePath);
        readFiles_.push_back(library);
        libraries.push_back(library);
    }
    std::vector<std::string> linkLibraries;
    if (std::optional<std::string> error = resolveLinks(options, outputPath, false, &needs, linkLibraries)) {
        return fail(*error);
    }
    libraries.insert(libraries.end(), linkLibraries.begin(), linkLibraries.end());
    const int result = produceOutput(options, {}, libraries, [&](LinkJob& job) { job.sharedRuntime = record.sharesRuntime; });
    if (result == 0 && record.sharesRuntime) {
        return copySharedDlls(options, needs, outputPath);
    }
    return result;
}

int Driver::writeDepFile(const DriverOptions& options)
{
    if (primaryOutput_.empty()) {
        return 0;
    }
    // Absolute paths, so Ninja matches them whatever directory bobc ran in; Makefile escapes.
    auto escaped = [](const std::string& path) {
        std::error_code ec;
        std::filesystem::path absolute = std::filesystem::absolute(pathFromUtf8(path), ec);
        std::string text;
        for (char c : ec ? path : utf8FromPath(absolute.lexically_normal())) {
            if (c == ' ' || c == '#') {
                text += '\\';
            }
            else if (c == '$') {
                text += '$';
            }
            text += c;
        }
        return text;
    };
    std::vector<std::string> files = {options.inputPath};
    files.insert(files.end(), options.linkInputs.begin(), options.linkInputs.end());
    files.insert(files.end(), options.defInputs.begin(), options.defInputs.end());
    files.insert(files.end(), readFiles_.begin(), readFiles_.end());
    std::string rule = escaped(primaryOutput_) + ":";
    std::set<std::string> seen;
    for (const std::string& file : files) {
        std::string text = escaped(file);
        if (seen.insert(text).second) {
            rule += " \\\n  " + text;
        }
    }
    rule += "\n";
    std::error_code ec;
    llvm::raw_fd_ostream out(options.depFile, ec);
    if (ec) {
        return fail("cannot write '" + options.depFile + "': " + ec.message());
    }
    out << rule;
    return 0;
}

int Driver::runIrInput(const DriverOptions& options)
{
    primaryOutput_ = defaultOutputPath(options);
    if (options.dumpAst != AstDumpFormat::none || options.dumpTokens || options.syntaxOnly || options.dumpLlvm || options.explainDispatch ||
        options.explainEffects || options.explainGenerics) {
        return fail("--dump-ast, --dump-tokens, --dump-llvm, --explain-dispatch, --explain-effects, --explain-generics and --syntax-only apply to .bob input only");
    }
    std::vector<std::string> libraries;
    if (!options.compileOnly) {
        if (std::optional<std::string> error = resolveLinks(options, defaultOutputPath(options), false, nullptr, libraries)) {
            return fail(*error);
        }
    }
    return produceOutput(
        options, [&](const std::string& objectPath) { return emitObjectFromIrFile(options.inputPath, options.target, objectPath, options.optLevel, options.cpu, options.debugInfo); }, libraries);
}

int Driver::reportDiagnostics(const DiagnosticEngine& found, const SourceFile& file)
{
    // Only here: an error stops the analysis early, and a warning mustn't.
    DiagnosticEngine diagnostics = found;
    if (warningsAsErrors_) {
        std::vector<Diagnostic> all = found.diagnostics();
        for (Diagnostic& each : all) {
            each.severity = each.severity == Severity::warning ? Severity::error : each.severity;
        }
        diagnostics.replace(std::move(all));
    }
    if (diagnosticsJson_) {
        err_ << serve::diagnosticLines(file.path(), tooling::problemsOf(file, diagnostics));
    }
    else {
        err_ << diagnostics.format(file);
    }
    if (diagnostics.errorCount() > 0) {
        err_ << diagnostics.errorCount() << (diagnostics.errorCount() == 1 ? " error" : " errors") << "\n";
        return 1;
    }
    return 0;
}

// `--fix`: rewrite the source with every fix-it, report the diagnostics that had none.
int Driver::applyFixIts(const DriverOptions& options, const DiagnosticEngine& diagnostics, const SourceFile& file)
{
    std::vector<lint::Edit> edits;
    DiagnosticEngine remaining;
    for (const Diagnostic& diagnostic : diagnostics.diagnostics()) {
        for (const FixIt& fix : diagnostic.fixIts) {
            edits.push_back({fix.range, fix.replacement});
        }
        if (diagnostic.fixIts.empty()) {
            remaining.report(diagnostic.severity, diagnostic.range, diagnostic.code, diagnostic.message);
        }
    }
    size_t fixed = edits.size();
    if (!edits.empty()) {
        std::string text = lint::applyEdits(file.text(), std::move(edits));
        std::error_code error;
        llvm::raw_fd_ostream rewritten(options.inputPath, error);
        if (error) {
            return fail("cannot write '" + options.inputPath + "': " + error.message());
        }
        rewritten << text;
    }
    out_ << options.inputPath << ": " << fixed << " fixed\n";
    return reportDiagnostics(remaining, file);
}

sema::AnalyzeOptions analyzeOptionsFor(const DriverOptions& options, const SourceFile& file)
{
    sema::AnalyzeOptions analyzeOptions;
    analyzeOptions.modulePaths = sema::importFolders(directoryOf(options.inputPath));
    analyzeOptions.modulePaths.insert(analyzeOptions.modulePaths.end(), options.modulePaths.begin(), options.modulePaths.end());
    for (const auto& [name, interfacePath] : options.moduleInterfaces) {
        analyzeOptions.interfacePaths.emplace(name, interfacePath);
    }
    sema::parseReflectLevel(options.reflectMax, analyzeOptions.reflectMax);
    analyzeOptions.freestanding = isFreestanding(options);
    analyzeOptions.entrySymbol = options.entrySymbol;
    analyzeOptions.contractsOff = options.contractsOff;
    analyzeOptions.errorTraces = options.errorTraces.value_or(options.optLevel == 0);
    analyzeOptions.source = &file;
    analyzeOptions.bobDll = options.bobDll;
    analyzeOptions.compilerId = compilerId();
    analyzeOptions.target = options.target;
    analyzeOptions.uefi = options.profile == Profile::uefi;
    analyzeOptions.processor = targetProcessor(options.target, options.cpu);
    return analyzeOptions;
}

int Driver::reportTargetCheck(const DriverOptions& options)
{
    const TargetCheck check = checkTargets(options);
    if (options.verbose) {
        for (const std::string& step : check.steps) {
            err_ << "bobc: " << step << "\n";
        }
    }
    int result = 0;
    for (const TargetCheck::File& each : check.files) {
        result = std::max(result, reportDiagnostics(each.diagnostics, *each.file));
    }
    for (const std::string& unit : check.notChecked) {
        err_ << "bobc: didn't check " << unit << "\n";
        result = 1;
    }
    return result;
}

int Driver::runBobSource(const DriverOptions& options)
{
    phases_.begin("parsing");
    const std::optional<llvm::sys::TimePoint<>> edited = modifiedTime(options.inputPath);
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(options.inputPath, true);
    if (!buffer) {
        return fail("cannot read '" + options.inputPath + "': " + buffer.getError().message());
    }
    SourceFile file(options.inputPath, std::string((*buffer)->getBuffer()));
    // The text is copied: let go of the file, which may be mapped, so --lint=fix can rewrite it.
    buffer->reset();
    DiagnosticEngine diagnostics;
    parser::ParsedUnit parsed = parser::parseSource(file.text(), diagnostics);

    if (options.dumpTokens) {
        out_ << ast::dumpTokens(parsed.tokens, file);
    }
    if (options.dumpAst == AstDumpFormat::text) {
        out_ << ast::dumpAstText(parsed.unit);
    }
    else if (options.dumpAst == AstDumpFormat::json) {
        out_ << ast::dumpAstJson(parsed.unit, &file);
    }
    if (options.lint != LintMode::off && diagnostics.errorCount() == 0) {
        std::vector<lint::Finding> findings = lint::lintUnit(parsed, file.text());
        if (options.lint == LintMode::fix) {
            std::vector<lint::Edit> edits;
            size_t unfixable = 0;
            for (const lint::Finding& finding : findings) {
                edits.insert(edits.end(), finding.edits.begin(), finding.edits.end());
                if (finding.edits.empty()) {
                    diagnostics.warning(finding.range, finding.code, finding.message + " (not fixed: a comment is in the way)");
                    ++unfixable;
                }
            }
            if (!edits.empty()) {
                // The text holds the file's bytes as read (CRLF stays CRLF), so this keeps line endings.
                std::string fixed = lint::applyEdits(file.text(), std::move(edits));
                std::error_code error;
                llvm::raw_fd_ostream rewritten(options.inputPath, error);
                if (error) {
                    return fail("cannot write '" + options.inputPath + "': " + error.message());
                }
                rewritten << fixed;
            }
            out_ << options.inputPath << ": " << (findings.size() - unfixable) << " fixed\n";
            reportDiagnostics(diagnostics, file);
            return 0;
        }
        for (const lint::Finding& finding : findings) {
            diagnostics.warning(finding.range, finding.code, finding.message);
        }
    }
    if (options.fix && diagnostics.errorCount() > 0) {
        return applyFixIts(options, diagnostics, file);
    }
    if (diagnostics.errorCount() > 0 || options.syntaxOnly || options.dumpTokens || options.dumpAst != AstDumpFormat::none) {
        return reportDiagnostics(diagnostics, file);
    }

    sema::SemanticModel model;
    sema::AnalyzeOptions analyzeOptions = analyzeOptionsFor(options, file);
    analyzeOptions.cache = interfaces_.get();
    phases_.begin("analysis");
    sema::analyze(parsed.unit, model, diagnostics, analyzeOptions);
    phases_.split("the core", static_cast<double>(model.coreNanoseconds) / 1e6);
    for (const auto& imported : model.modules) {
        readFiles_.push_back(imported->interfacePath);
        if (!imported->libraryPath.empty()) {
            readFiles_.push_back(imported->libraryPath);
        }
    }
    if (options.fix) {
        return applyFixIts(options, diagnostics, file);
    }
    if (reportDiagnostics(diagnostics, file) != 0) {
        return 1;
    }
    if (options.interfaceOnly && !model.compileTimeItems.empty()) {
        return 1;
    }
    model.buildStamp = moduleStamp(options);
    if (options.explainDispatch) {
        out_ << sema::explainDispatch(model, *parsed.arena, file);
    }
    if (options.explainEffects) {
        out_ << sema::explainEffects(model, file);
    }
    // Compile-time code (constants, @[compiletime] expressions and blocks) runs
    // now, so the code generator can embed its results.
    phases_.begin("compile-time code");
    DiagnosticEngine compileTime;
    bool evaluated = compiletime::evaluate(parsed.unit, model, compileTime, options.target, options.verifyIr);
    if (!options.interfaceReady.empty() && compiletime::needsMissingLibrary(model, options.target)) {
        return missingLibraryExit;
    }
    if (reportDiagnostics(compileTime, file) != 0 || !evaluated) {
        return 1;
    }
    bool isModule = parsed.unit->unitKind == ast::UnitKind::module || parsed.unit->unitKind == ast::UnitKind::library;
    if (!isModule && parsed.unit->unitKind != ast::UnitKind::program && !options.compileOnly && !options.dumpLlvm) {
        return fail("only a 'program', 'module' or 'lib' unit can be built; compile fragments with -c");
    }
    if (options.dll && !isModule) {
        return fail("--dll builds a 'lib' or 'module' unit into a DLL; '" + parsed.unit->name + "' is a program");
    }
    // A DLL links like a program: its own libraries and its imports' (design §6.9).
    bool linksLikeProgram = !isModule || options.dll;
    std::vector<std::string> linkLibraries;
    LinkNeeds needs;
    needs.links = model.links;
    for (const auto& imported : model.modules) {
        needs.modules.push_back({imported->name, imported->interfacePath, imported->dll, imported->links});
    }
    std::string outputPath = linksLikeProgram ? defaultOutputPath(options) : defaultModulePath(options);
    if (!options.dumpLlvm) {
        primaryOutput_ = outputPath;
    }
    if (!options.dumpLlvm && (isModule || !options.compileOnly)) {
        if (std::optional<std::string> error = resolveLinks(options, outputPath, !linksLikeProgram, &needs, linkLibraries)) {
            return fail(*error);
        }
        model.links = needs.links;
    }
    if (isModule && (options.interfaceOnly || !options.interfaceReady.empty())) {
        if (std::optional<std::string> error = writeInterfaceFirst(options, parsed.unit, model, outputPath)) {
            return fail(*error);
        }
        if (options.interfaceOnly) {
            return 0;
        }
    }

    std::string layoutError;
    std::string dataLayout = targetDataLayout(options.target, layoutError);
    if (dataLayout.empty()) {
        return fail(layoutError);
    }
    llvm::LLVMContext context;
    // Sharing bobrt.dll (design §6.9): a bob DLL does, and so does an image that imports one
    // or loads DLLs at run time (`Library load:`). A freestanding image that loads DLLs
    // (`Library loadImage:`) is the runtime they share.
    codegen::GenerateOptions generate;
    generate.target = options.target;
    generate.debugSource = options.debugInfo ? &file : nullptr;
    generate.optimized = options.optLevel > 0;
    generate.vectorSize = static_cast<uint64_t>(targetProcessor(options.target, options.cpu).vectorSize);
    for (const auto& imported : model.modules) {
        if (!imported->dll.empty()) {
            generate.dllUnits.insert(imported->name);
        }
    }
    bool sharesRuntime = options.bobDll || (model.loadsLibraries && !isFreestanding(options)) || !generate.dllUnits.empty();
    if (options.bobDll) {
        generate.sharedEntry = codegen::GenerateOptions::SharedEntry::dll;
        generate.exportUnit = true;
    }
    else if (sharesRuntime && !isModule) {
        generate.sharedEntry = codegen::GenerateOptions::SharedEntry::program;
    }
    if (sharesRuntime && options.target == TargetSystem::linuxGnu) {
        return fail("sharing the runtime with bob libraries ('Library load:', bob DLLs) isn't supported for --target=linux yet (roadmap LX-21)");
    }
    if (sharesRuntime && isFreestanding(options)) {
        return fail("a freestanding image can't share bobrt.dll, so it can't import bob DLLs; it loads them itself with 'Library loadImage:'");
    }
    phases_.begin("code generation");
    std::unique_ptr<llvm::Module> module = codegen::generateModule(parsed.unit, model, context, dataLayout, generate);
    if (options.dumpLlvm) {
        if (std::optional<std::string> error = prepareModule(*module, options.target)) {
            return fail(*error);
        }
        module->print(out_, nullptr);
        return 0;
    }
    auto emit = [&](const std::string& objectPath) -> std::optional<std::string> {
        std::optional<std::string> error = emitObjectFile(*module, options.target, objectPath, options.optLevel, options.cpu, options.debugInfo, options.verifyIr, &phases_);
        phases_.end();
        if (!error && options.explainGenerics) {
            std::string report;
            if (!explainGenerics(model, file, objectPath, report)) {
                return report;
            }
            out_ << report;
        }
        return error;
    };
    if (isModule && !options.dll) {
        return buildModule(options, parsed.unit, model, emit);
    }
    // A program (or DLL) links the code of every module it imported (directly or not).
    std::vector<std::string> libraries;
    for (const auto& imported : model.modules) {
        if (imported->libraryPath.empty()) {
            return fail("module '" + imported->name + "' has an interface (" + imported->interfacePath +
                        ") but no compiled code next to it; rebuild it with 'bobc'");
        }
        libraries.push_back(imported->libraryPath);
    }
    libraries.insert(libraries.end(), linkLibraries.begin(), linkLibraries.end());
    if (!options.dll) {
        if (!keptObject_.empty()) {
            ProgramRecord record;
            record.built = model.buildStamp;
            record.source = absolutePath(options.inputPath);
            record.edited = edited ? edited->time_since_epoch().count() : 0;
            record.sharesRuntime = sharesRuntime;
            record.links = model.links;
            record.runs.assign(model.modulesRun.begin(), model.modulesRun.end());
            for (const auto& imported : model.modules) {
                record.modules.push_back({imported->name, imported->version, imported->fingerprint, imported->dll});
            }
            // The record goes first and comes back last, so an interrupted build leaves none.
            llvm::sys::fs::remove(keptRecord_);
            if (std::optional<std::string> error = emit(keptObject_)) {
                llvm::sys::fs::remove(keptObject_);
                return fail(*error);
            }
            if (std::optional<std::string> error = writeIfChanged(keptRecord_, formatProgramRecord(record))) {
                return fail(*error);
            }
        }
        int result = produceOutput(options, emit, libraries, [&](LinkJob& job) { job.sharedRuntime = sharesRuntime; });
        if (result == 0 && sharesRuntime) {
            return copySharedDlls(options, needs, defaultOutputPath(options));
        }
        return result;
    }

    std::vector<std::string> exports = sema::cExports(model);
    if (exports.empty() && !options.bobDll) {
        return fail("a DLL exports its @[extern: \"C\"] messages that have bodies, and '" + parsed.unit->name + "' has none");
    }
    std::string dllPath = defaultOutputPath(options);
    std::string headerPath = interfacePathFor(options, dllPath, parsed.unit->name, ".h");
    std::string interfaceText;
    if (options.bobDll) {
        // Its interface, for bob code that imports it (design §6.9): it names the DLL.
        model.dllName = std::string(llvm::sys::path::filename(dllPath));
        std::string fingerprint;
        interfaceText = sema::writeInterface(parsed.unit, model, fingerprint, absolutePath(options.inputPath));
        if (int broken = compareInterfaces(options, analyzeOptions, *parsed.unit, file, interfaceText); broken != 0) {
            return broken;
        }
    }
    {
        std::error_code ec;
        llvm::raw_fd_ostream header(headerPath, ec);
        if (ec) {
            return fail("cannot write '" + headerPath + "': " + ec.message());
        }
        header << sema::writeCHeader(parsed.unit, model, options.target);
    }
    int result = produceOutput(options, emit, libraries, [&](LinkJob& job) {
        job.dll = true;
        job.exports = exports;
        job.importLibrary = replaceExtension(dllPath, ".lib");
        job.sharedRuntime = options.bobDll;
    });
    if (result != 0) {
        return result;
    }
    if (options.bobDll) {
        std::string interfacePath = interfacePathFor(options, dllPath, parsed.unit->name);
        if (std::optional<std::string> error = writeIfChanged(interfacePath, interfaceText)) {
            return fail(*error);
        }
        if (int copied = copySharedDlls(options, needs, dllPath); copied != 0) {
            return copied;
        }
    }
    if (options.verbose) {
        err_ << "bobc: wrote " << dllPath << (options.target == TargetSystem::windows ? ", " + replaceExtension(dllPath, ".lib") : "") << " and " << headerPath << "\n";
    }
    return 0;
}

// Programs built with an earlier version load this one, unless its major version is another. What
// they can't cope with is an error against a version given with --compare-interface, and a
// warning against the one this build replaces, which may never have left this machine.
int Driver::compareInterfaces(const DriverOptions& options, const sema::AnalyzeOptions& analyzeOptions, const ast::Unit& unit, const SourceFile& file,
                              const std::string& interfaceText)
{
    const bool isGiven = !options.compareInterface.empty();
    const std::string path = isGiven ? options.compareInterface : interfacePathFor(options, defaultOutputPath(options), unit.name);
    std::optional<std::string> before = readWhole(path);
    if (isGiven && !before) {
        return fail("cannot read '" + path + "', which --compare-interface names");
    }
    if (isGiven) {
        readFiles_.push_back(path);
    }
    const InterfaceHeader header = before ? readInterfaceHeader(path) : InterfaceHeader();
    if (!isGiven && header.dll.empty()) {
        return 0;
    }
    const std::string now = unit.version.empty() ? "0.0.0" : unit.version;
    if (header.found && (!sema::versionSatisfies(now, header.version) || (!isGiven && llvm::StringRef(now).split('.').first == "0"))) {
        return 0;
    }
    const std::optional<std::vector<std::string>> changes = header.found ? sema::breakingChanges(unit.name, *before, interfaceText, analyzeOptions) : std::nullopt;
    if (!changes) {
        return isGiven ? fail("'" + path + "', which --compare-interface names, isn't an interface of '" + unit.name + "'") : 0;
    }
    unsigned major = 0;
    llvm::StringRef(now).split('.').first.getAsInteger(10, major);
    DiagnosticEngine diagnostics;
    for (const std::string& change : *changes) {
        const std::string message = "programs built with '" + unit.name + "' " + header.version + " may not work with this one: " + change + "; make it version " +
                                    std::to_string(major + 1) + ".0.0" + (isGiven ? ", or undo that" : ", or build them again");
        if (isGiven) {
            diagnostics.error(unit.nameRange, "sema.breakingChange", message);
        }
        else {
            diagnostics.warning(unit.nameRange, "sema.breakingChange", message);
        }
    }
    return reportDiagnostics(diagnostics, file);
}

// An image that shares the runtime needs bobrt.dll (libbobrt.dylib), and the bob DLLs it imports, where
// Windows looks first, and where bobc tells macOS to look: next to it.
int Driver::copySharedDlls(const DriverOptions& options, const LinkNeeds& needs, const std::string& outputPath)
{
    std::string directory = std::string(llvm::sys::path::parent_path(outputPath));
    if (directory.empty()) {
        directory = ".";
    }
    std::vector<std::string> sources = {joined(options.runtimeDir, options.target == TargetSystem::macos ? abi::macosSharedRuntimeName : abi::sharedRuntimeDllName)};
    for (const LinkNeeds::Module& imported : needs.modules) {
        if (!imported.dll.empty()) {
            sources.push_back(joined(directoryOf(imported.interfacePath), imported.dll));
        }
    }
    for (const std::string& source : sources) {
        llvm::SmallString<260> target(directory);
        llvm::sys::path::append(target, llvm::sys::path::filename(source));
        llvm::sys::fs::UniqueID from;
        llvm::sys::fs::UniqueID to;
        if (!llvm::sys::fs::getUniqueID(source, from) && !llvm::sys::fs::getUniqueID(target, to) && from == to) {
            continue;
        }
        std::error_code ec;
        if (options.target == TargetSystem::macos) {
            // As a new file: a running program may have the old one mapped, and macOS lets it be written over.
            llvm::SmallString<260> fresh;
            ec = llvm::sys::fs::getPotentiallyUniqueFileName(target + ".%%%%%%", fresh);
            ec = ec ? ec : llvm::sys::fs::copy_file(source, fresh);
            ec = ec ? ec : llvm::sys::fs::rename(fresh, target);
            if (ec && !fresh.empty()) {
                llvm::sys::fs::remove(fresh);
            }
        }
        else {
            ec = llvm::sys::fs::copy_file(source, target);
        }
        if (ec) {
            return fail("cannot copy '" + source + "' next to '" + outputPath + "': " + ec.message());
        }
    }
    return 0;
}

// Importers may start from the interface now. The old library goes first: --make reads what a module was built
// with from its interface, so with a library left from before, an interrupted build would look finished.
std::optional<std::string> Driver::writeInterfaceFirst(const DriverOptions& options, const ast::Unit* unit, const sema::SemanticModel& model,
                                                       const std::string& libraryPath)
{
    if (std::error_code ec = llvm::sys::fs::remove(libraryPath)) {
        return "cannot replace '" + libraryPath + "': " + ec.message();
    }
    std::string fingerprint;
    if (std::optional<std::string> error =
            writeIfChanged(interfacePathFor(options, libraryPath, unit->name), sema::writeInterface(unit, model, fingerprint, absolutePath(options.inputPath)))) {
        return error;
    }
    if (options.interfaceReady.empty()) {
        return std::nullopt;
    }
    std::error_code ec;
    llvm::raw_fd_ostream ready(options.interfaceReady, ec);
    return ec ? std::optional<std::string>("cannot write '" + options.interfaceReady + "': " + ec.message()) : std::nullopt;
}

// A module or lib: its code as a static library (or, with -c, an object file),
// and its interface file next to it (design §11.5).
int Driver::buildModule(const DriverOptions& options, const ast::Unit* unit, const sema::SemanticModel& model,
                        const std::function<std::optional<std::string>(const std::string&)>& emitObject)
{
    std::string outputPath = defaultModulePath(options);
    std::vector<std::pair<std::string, std::string>> members;
    for (const std::string& input : options.linkInputs) {
        if (hasExtension(input, libraryExtension(options.target))) {
            return fail("a module's static library takes " + std::string(objectExtension(options.target)) + " files only; link '" + input + "' into the program that imports '" + unit->name + "'");
        }
        members.emplace_back(input, std::string(llvm::sys::path::filename(input)));
    }
    std::string fingerprint;
    std::string interfaceText = sema::writeInterface(unit, model, fingerprint, absolutePath(options.inputPath));

    if (options.compileOnly) {
        if (std::optional<std::string> error = emitObject(outputPath)) {
            return fail(*error);
        }
    }
    else {
        llvm::SmallString<260> objectPath;
        if (std::error_code ec = llvm::sys::fs::createTemporaryFile("bobc", "obj", objectPath)) {
            return fail("cannot create a temporary object file: " + ec.message());
        }
        std::string object = std::string(objectPath);
        std::optional<std::string> error = emitObject(object);
        if (!error) {
            members.insert(members.begin(), {object, unit->name + objectExtension(options.target)});
            error = writeStaticLibrary(options.target, outputPath, members);
        }
        llvm::sys::fs::remove(object);
        if (error) {
            return fail(*error);
        }
    }

    std::string interfacePath = interfacePathFor(options, outputPath, unit->name);
    if (std::optional<std::string> error = writeIfChanged(interfacePath, interfaceText)) {
        return fail(*error);
    }
    if (options.verbose) {
        err_ << "bobc: wrote " << outputPath << " and " << interfacePath << " (interface " << fingerprint << ")\n";
    }
    return 0;
}

int Driver::produceOutput(const DriverOptions& options, const std::function<std::optional<std::string>(const std::string&)>& emitObject,
                          const std::vector<std::string>& libraries, const std::function<void(LinkJob&)>& configure)
{
    std::string outputPath = defaultOutputPath(options);
    if (options.compileOnly) {
        if (std::optional<std::string> error = emitObject(outputPath)) {
            return fail(*error);
        }
        return 0;
    }

    Toolchain toolchain(options);
    ToolchainPaths paths;
    if (std::optional<std::string> error = toolchain.resolve(paths)) {
        return fail(*error);
    }
    if (paths.kernel32FromSdk && options.verbose) {
        err_ << "bobc: note: using Windows SDK " << paths.kernel32Library << "\n";
    }

    std::string object = keptObject_;
    if (object.empty()) {
        llvm::SmallString<260> objectPath;
        if (std::error_code ec = llvm::sys::fs::createTemporaryFile("bobc", "obj", objectPath)) {
            return fail("cannot create a temporary object file: " + ec.message());
        }
        object = std::string(objectPath);
    }

    int result = 0;
    if (std::optional<std::string> error = keptObject_.empty() ? emitObject(object) : std::nullopt) {
        result = fail(*error);
    }
    else {
        LinkJob job;
        job.target = options.target;
        job.objects.push_back(object);
        job.objects.insert(job.objects.end(), options.linkInputs.begin(), options.linkInputs.end());
        job.objects.insert(job.objects.end(), libraries.begin(), libraries.end());
        job.outputPath = outputPath;
        job.entrySymbol = isFreestanding(options) ? options.entrySymbol : "";
        job.uefi = options.profile == Profile::uefi;
        job.windowsSubsystem = options.windowsSubsystem;
        job.debugInfo = options.debugInfo;
        if (configure) {
            configure(job);
        }
        std::string commandLine;
        std::optional<std::string> linkError;
        phases_.begin("link");
        if (job.debugInfo && job.target == TargetSystem::windows) {
            job.natvisPath = replaceExtension(outputPath, ".natvis");
            linkError = writeNatvis(job.objects, job.natvisPath);
        }
        if (!linkError) {
            linkError = runLink(job, paths, &commandLine);
        }
        // The DWARF is still in the objects, and one of them goes below.
        if (!linkError && job.debugInfo && job.target == TargetSystem::macos) {
            linkError = writeSymbolBundle(outputPath, paths.linker);
        }
        if (options.verbose) {
            err_ << commandLine << "\n";
        }
        if (linkError) {
            result = fail(*linkError);
        }
    }

    if (keptObject_.empty()) {
        llvm::sys::fs::remove(object);
    }
    return result;
}

// ---------------------------------------------------------------------------
// Make mode (`bobc --make`, docs/building.md "Make mode")

InterfaceHeader readInterfaceHeader(const std::string& path)
{
    InterfaceHeader header;
    std::optional<std::string> text = readWhole(path);
    if (!text) {
        return header;
    }
    llvm::StringRef rest(*text);
    while (!rest.empty()) {
        auto [line, after] = rest.split('\n');
        rest = after;
        line = line.trim();
        if (!line.starts_with("@[interface:")) {
            continue;
        }
        header.version = line.rsplit(", ").second.str();
        // `key: "value"` pairs up to the closing `]`; only `source` has escapes.
        llvm::StringRef attributes = line.drop_front(2);
        while (true) {
            attributes = attributes.ltrim(" ,");
            if (attributes.empty() || attributes.front() == ']') {
                break;
            }
            size_t colon = attributes.find(':');
            size_t open = colon == llvm::StringRef::npos ? colon : attributes.find('"', colon);
            size_t close = open == llvm::StringRef::npos ? open : attributes.find('"', open + 1);
            while (close != llvm::StringRef::npos && (close - attributes.take_front(close).rtrim('\\').size()) % 2 == 1) {
                close = attributes.find('"', close + 1);   // `\"`, in a path
            }
            if (close == llvm::StringRef::npos) {
                break;
            }
            llvm::StringRef key = attributes.take_front(colon).trim();
            llvm::StringRef value = attributes.slice(open + 1, close);
            attributes = attributes.drop_front(close + 1);
            if (key == "interface") {
                header.found = true;
                header.fingerprint = value.str();
            }
            else if (key == "built") {
                header.built = value.str();
            }
            else if (key == "source") {
                for (size_t i = 0; i < value.size(); ++i) {
                    i += value[i] == '\\' && i + 1 < value.size() ? 1 : 0;
                    header.source += value[i];
                }
            }
            else if (key == "dll") {
                header.dll = value.str();
            }
            else if (key == "links") {
                llvm::SmallVector<llvm::StringRef> names;
                value.split(names, ' ', -1, false);
                for (llvm::StringRef name : names) {
                    header.links.push_back(name.str());
                }
            }
            else if (key == "runs") {
                llvm::SmallVector<llvm::StringRef> names;
                value.split(names, ' ', -1, false);
                for (llvm::StringRef name : names) {
                    header.runs.push_back(name.str());
                }
            }
            else if (key == "depends") {
                llvm::SmallVector<llvm::StringRef> entries;
                value.split(entries, ';', -1, false);
                for (llvm::StringRef entry : entries) {
                    auto [name, fingerprint] = entry.split('=');
                    header.depends.emplace_back(name.str(), fingerprint.str());
                }
            }
        }
        break;
    }
    return header;
}

DriverOptions moduleOptions(const DriverOptions& options, const std::string& source, const std::string& library,
                            std::vector<std::pair<std::string, std::string>> interfaces)
{
    DriverOptions module;
    module.inputPath = source;
    module.outputPath = library;
    module.profile = options.profile;
    module.target = options.target;
    module.entrySymbol = options.entrySymbol;
    module.optLevel = options.optLevel;
    module.debugInfo = options.debugInfo;
    module.cpu = options.cpu;
    module.reflectMax = options.reflectMax;
    module.contractsOff = options.contractsOff;
    module.verifyIr = options.verifyIr;
    module.warningsAsErrors = options.warningsAsErrors;
    module.errorTraces = options.errorTraces;
    module.linkerPath = options.linkerPath;
    module.runtimeDir = options.runtimeDir;
    module.sdkLibPath = options.sdkLibPath;
    module.modulePaths = options.modulePaths;
    module.moduleInterfaces = std::move(interfaces);
    module.verbose = options.verbose;
    return module;
}

std::string moduleInterfaceList(const DriverOptions& module)
{
    std::string text;
    for (const auto& [name, interfacePath] : module.moduleInterfaces) {
        text += name + "=" + interfacePath + "\n";
    }
    return text;
}

std::vector<std::string> moduleArguments(const DriverOptions& module, const std::string& interfaceList)
{
    std::vector<std::string> arguments = {module.inputPath, "-o", module.outputPath, "-O" + std::to_string(module.optLevel), "--cpu=" + module.cpu};
    if (module.bobDll) {
        arguments.push_back("--dll=bob");
    }
    if (module.profile != Profile::hosted) {
        arguments.push_back(module.profile == Profile::uefi ? "--profile=uefi" : "--profile=freestanding");
        if (!module.entrySymbol.empty()) {
            arguments.push_back("--entry=" + module.entrySymbol);
        }
    }
    if (module.target != hostSystem && module.profile == Profile::hosted) {
        arguments.push_back("--target=" + std::string(targetName(module.target)));
    }
    if (module.debugInfo) {
        arguments.push_back("-g");
    }
    arguments.push_back("--reflect-max=" + module.reflectMax);
    if (module.contractsOff) {
        arguments.push_back("--contracts=off");
    }
    if (module.warningsAsErrors) {
        arguments.push_back("--warnings-as-errors");
    }
    if (module.verifyIr) {
        arguments.push_back("--verify-ir");
    }
    if (module.errorTraces) {
        arguments.push_back(*module.errorTraces ? "--error-traces=on" : "--error-traces=off");
    }
    for (const auto& [option, value] : {std::pair<const char*, const std::string*>{"--linker=", &module.linkerPath},
                                        {"--runtime-dir=", &module.runtimeDir},
                                        {"--sdk-lib-path=", &module.sdkLibPath}}) {
        if (!value->empty()) {
            arguments.push_back(option + *value);
        }
    }
    for (const std::string& path : module.modulePaths) {
        arguments.push_back("--module-path=" + path);
    }
    if (!module.moduleInterfaces.empty()) {
        arguments.push_back("--module-interface-list=" + interfaceList);
    }
    if (!module.interfaceReady.empty()) {
        arguments.push_back("--interface-ready=" + module.interfaceReady);
    }
    if (module.verbose) {
        arguments.push_back("-v");
    }
    return arguments;
}

namespace {

// Compiles `module` in a child bobc, its output (stdout and stderr) captured into `output`. `interfaceWritten`
// runs once the file `module.interfaceReady` is there, which the child makes when others can import the module.
int runCompiler(const std::string& compiler, const DriverOptions& module, std::mutex& starting, std::string& output,
                const std::function<void()>& interfaceWritten)
{
    TemporaryFile interfaces;
    if (std::optional<std::string> error = module.moduleInterfaces.empty() ? std::nullopt : interfaces.write(moduleInterfaceList(module), "txt")) {
        output = "bobc: error: " + *error + "\n";
        return 1;
    }
    const std::vector<std::string> arguments = moduleArguments(module, interfaces.path());
    const std::string& ready = module.interfaceReady;
    llvm::SmallString<260> capture;
    if (std::error_code ec = llvm::sys::fs::createTemporaryFile("bobc-module", "txt", capture)) {
        output = "bobc: error: cannot create a temporary file: " + ec.message() + "\n";
        return 1;
    }
    std::vector<llvm::StringRef> argv = {compiler};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    std::optional<llvm::StringRef> redirects[] = {llvm::StringRef(""), llvm::StringRef(capture), llvm::StringRef(capture)};
    std::string message;
    bool executionFailed = false;
    llvm::sys::ProcessInfo process;
    {
        // One start at a time: a child inherits the handles that are inheritable while it
        // starts, and those include the output files of children starting beside it.
        std::lock_guard<std::mutex> lock(starting);
        process = llvm::sys::ExecuteNoWait(compiler, argv, std::nullopt, redirects, 0, &message, &executionFailed);
    }
    int exitCode = 1;
    if (executionFailed) {
        output = "bobc: error: could not run '" + compiler + "': " + message + "\n";
    }
    else {
        llvm::sys::ProcessInfo ended;
        while (!ready.empty() && ended.Pid == 0) {
            if (llvm::sys::fs::exists(ready)) {
                interfaceWritten();
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ended = llvm::sys::Wait(process, 0, &message);
        }
        if (ended.Pid == 0) {
            ended = llvm::sys::Wait(process, std::nullopt, &message);
        }
        exitCode = ended.ReturnCode;
        output = readWhole(std::string(capture)).value_or("");
        if (exitCode < 0) {
            output += "bobc: error: the compiler stopped abnormally" + (message.empty() ? std::string() : ": " + message) + "\n";
        }
    }
    llvm::sys::fs::remove(capture);
    if (!ready.empty()) {
        llvm::sys::fs::remove(ready);
    }
    return exitCode;
}

class ModuleMaker {
public:
    ModuleMaker(const DriverOptions& options, const CompileHere& compileHere, llvm::raw_ostream& err)
        : options_(options), compileHere_(compileHere), err_(err), stamp_(moduleStamp(options))
    {
    }

    MakeResult run()
    {
        MakeResult result;
        if (!options_.unitOutputDir.empty()) {
            if (std::error_code ec = llvm::sys::fs::create_directories(options_.unitOutputDir)) {
                error("cannot create '" + options_.unitOutputDir + "': " + ec.message());
            }
        }
        if (!failed_) {
            scanInput();
        }
        if (!failed_) {
            build();
        }
        for (const Module& module : modules_) {
            result.interfaces.emplace_back(module.name, module.interfacePath);
        }
        result.readFiles = std::move(readFiles_);
        result.ok = !failed_;
        return result;
    }

private:
    enum class State {
        waiting,
        running,
        done,
        failed,
    };

    struct Module {
        std::string name;
        std::string source;  // empty: prebuilt, an interface without source
        std::string interfacePath;
        std::string libraryPath;
        std::string dllPath;  // built with --dll=bob: --make keeps it a DLL
        std::vector<size_t> imports;
        State state = State::waiting;
        bool hasInterface = false;     // written, though its code may still be compiling
        std::string fingerprint;       // once it has
        bool needsLibraries = false;   // compiles only once its imports' code is there
        bool isEarly = false;          // started before that
        bool isRepeated = false;       // it was, and has to start again
    };

    static constexpr size_t notFound = static_cast<size_t>(-1);

    void error(const std::string& message)
    {
        err_ << "bobc: error: " << message << "\n";
        failed_ = true;
    }

    // The module graph, from the input's imports. A module that isn't found is left for the
    // input's compile to report, with the directories it searched.
    void scanInput()
    {
        std::optional<std::string> text = readWhole(options_.inputPath);
        if (!text) {
            return;
        }
        DiagnosticEngine ignored;
        parser::ParsedUnit parsed = parser::parseSource(*text, ignored);
        if (parsed.unit == nullptr) {
            return;
        }
        scanning_.push_back(parsed.unit->name);
        for (const ast::Import* import : parsed.unit->imports) {
            visit(import->name, directoryOf(options_.inputPath));
        }
        scanning_.pop_back();
    }

    size_t visit(const std::string& name, const std::string& directory)
    {
        if (auto start = std::find(scanning_.begin(), scanning_.end(), name); start != scanning_.end()) {
            std::string cycle;
            for (auto it = start; it != scanning_.end(); ++it) {
                cycle += "'" + *it + "' imports ";
            }
            error("modules can't import each other in a circle: " + cycle + "'" + name + "'");
            return notFound;
        }
        if (auto it = byName_.find(name); it != byName_.end()) {
            return it->second;
        }

        // The importer's directory, then the module paths: its source, else its interface.
        std::vector<std::string> directories = sema::importFolders(directory);
        directories.insert(directories.end(), options_.modulePaths.begin(), options_.modulePaths.end());
        Module module;
        module.name = name;
        const sema::ModulePlatform platform{options_.target, !isFreestanding(options_)};
        const sema::FoundModule found = sema::findModule(name, directories, platform, sema::ModuleFiles::sourcesOrInterfaces);
        if (!found.rival.empty()) {
            error(sema::rivalText(name, found, platform));
            return notFound;
        }
        (llvm::sys::path::extension(found.path) == ".bob" ? module.source : module.interfacePath) = found.path;
        if (module.source.empty() && module.interfacePath.empty() && !options_.unitOutputDir.empty()) {
            if (std::string interfacePath = joined(options_.unitOutputDir, name + ".bobi"); llvm::sys::fs::exists(interfacePath)) {
                module.interfacePath = interfacePath;
            }
        }
        if (module.source.empty() && module.interfacePath.empty()) {
            return notFound;
        }
        if (options_.verbose) {
            err_ << "bobc: '" << name << "' is " << (module.source.empty() ? module.interfacePath : module.source) << "\n";
        }
        if (module.source.empty()) {
            module.libraryPath = joined(directoryOf(module.interfacePath), linkedLibraryName(options_.target, name, readInterfaceHeader(module.interfacePath).dll));
            module.state = State::done;
            module.hasInterface = true;
            module.fingerprint = readInterfaceHeader(module.interfacePath).fingerprint;
            readFiles_.push_back(module.interfacePath);
            if (llvm::sys::fs::exists(module.libraryPath)) {
                readFiles_.push_back(module.libraryPath);
            }
        }
        else {
            std::string output = options_.unitOutputDir.empty() ? directoryOf(module.source) : options_.unitOutputDir;
            module.libraryPath = joined(output, staticLibraryName(options_.target, name));
            module.interfacePath = joined(output, name + ".bobi");
            if (InterfaceHeader header = readInterfaceHeader(module.interfacePath); !header.dll.empty()) {
                module.dllPath = joined(output, header.dll);
                module.libraryPath = joined(output, linkedLibraryName(options_.target, name, header.dll));
            }
            readFiles_.push_back(module.source);
        }
        size_t index = modules_.size();
        std::string source = module.source;
        modules_.push_back(std::move(module));
        byName_[name] = index;
        if (source.empty()) {
            return index;
        }

        std::optional<std::string> text = readWhole(source);
        if (!text) {
            return index;  // its compile says why
        }
        DiagnosticEngine diagnostics;
        parser::ParsedUnit parsed = parser::parseSource(*text, diagnostics);
        if (parsed.unit == nullptr) {
            return index;
        }
        // With syntax errors, its compile reports them; without, it must be the module imported.
        if (diagnostics.errorCount() == 0) {
            if (parsed.unit->unitKind != ast::UnitKind::module && parsed.unit->unitKind != ast::UnitKind::library) {
                error("'" + source + "' is a " + (parsed.unit->unitKind == ast::UnitKind::program ? "program" : "fragment") +
                      ", not a module or lib, so 'import " + name + "' can't use it");
                return notFound;
            }
            if (parsed.unit->name != name) {
                error("'" + source + "' is '" + parsed.unit->name + "', not '" + name + "'; a module's file is named after it");
                return notFound;
            }
        }
        scanning_.push_back(name);
        std::vector<size_t> imports;
        for (const ast::Import* import : parsed.unit->imports) {
            size_t found = visit(import->name, directoryOf(source));
            if (found != notFound && std::find(imports.begin(), imports.end(), found) == imports.end()) {
                imports.push_back(found);
            }
        }
        scanning_.pop_back();
        modules_[index].imports = std::move(imports);
        return index;
    }

    // Why a module with source needs compiling, or nothing when it's up to date. Its imports
    // have their interfaces, so their fingerprints are the ones it will be compiled against.
    std::optional<std::string> staleReason(const Module& module) const
    {
        if (!module.dllPath.empty() && isFreestanding(options_)) {
            return std::nullopt;  // the input's compile says that it can't import a bob DLL
        }
        if (options_.buildAll) {
            return std::string("--build-all");
        }
        // The linker leaves an import library that wouldn't change as it is, so a DLL's own time counts.
        std::optional<llvm::sys::TimePoint<>> built = modifiedTime(module.dllPath.empty() ? module.libraryPath : module.dllPath);
        if (!built || !llvm::sys::fs::exists(module.libraryPath) || !llvm::sys::fs::exists(module.interfacePath)) {
            return std::string("not built yet");
        }
        if (std::optional<llvm::sys::TimePoint<>> edited = modifiedTime(module.source); edited && *edited > *built) {
            return std::string("its source changed");
        }
        InterfaceHeader header = readInterfaceHeader(module.interfacePath);
        if (!header.found) {
            return "'" + module.interfacePath + "' isn't an interface";
        }
        // With --unit-output-dir=, each platform's version of a module has the same `.lib`.
        if (!header.source.empty() && sema::platformPartOf(header.source) != sema::platformPartOf(module.source)) {
            return "it was built from '" + header.source + "'";
        }
        const auto [builtOptions, builtBy] = llvm::StringRef(header.built).split(" compiler=");
        if (builtBy != compilerId()) {
            return std::string("it was built by another bobc");
        }
        if (header.built != stamp_) {
            return "it was built with other options (" + builtOptions.str() + ")";
        }
        auto recorded = [&](const std::string& name) {
            return std::find_if(header.depends.begin(), header.depends.end(), [&](const auto& entry) { return entry.first == name; });
        };
        for (size_t imported : module.imports) {
            if (recorded(modules_[imported].name) == header.depends.end()) {
                return "it now imports '" + modules_[imported].name + "'";
            }
        }
        // Every interface it was compiled against, its imports' imports too: a program
        // that loads them all checks each one (sema.staleModule).
        for (const auto& [name, fingerprint] : header.depends) {
            if (auto it = byName_.find(name); it != byName_.end() && modules_[it->second].fingerprint != fingerprint) {
                return "the interface of '" + name + "' changed";
            }
        }
        for (const std::string& name : header.runs) {
            auto it = byName_.find(name);
            if (std::optional<llvm::sys::TimePoint<>> changed = it != byName_.end() ? modifiedTime(modules_[it->second].libraryPath) : std::nullopt;
                changed && *changed > *built) {
                return "its compile-time code runs '" + name + "', which was built again";
            }
        }
        for (const std::string& link : header.links) {
            std::string def = joined(directoryOf(module.source), link + ".def");
            if (std::optional<llvm::sys::TimePoint<>> edited = modifiedTime(def); edited && *edited > *built) {
                return "'" + def + "' changed";
            }
        }
        return std::nullopt;
    }

    // The interfaces a module's compile reads: every module it reaches.
    std::vector<std::pair<std::string, std::string>> interfacesFor(size_t index) const
    {
        std::vector<std::pair<std::string, std::string>> interfaces;
        std::set<size_t> seen;
        std::vector<size_t> pending = modules_[index].imports;
        while (!pending.empty()) {
            size_t next = pending.back();
            pending.pop_back();
            if (!seen.insert(next).second) {
                continue;
            }
            interfaces.emplace_back(modules_[next].name, modules_[next].interfacePath);
            pending.insert(pending.end(), modules_[next].imports.begin(), modules_[next].imports.end());
        }
        return interfaces;
    }

    // Whether everything the module reaches is compiled, not only its interface written.
    bool librariesReady(size_t index) const
    {
        std::set<size_t> seen;
        std::vector<size_t> pending = modules_[index].imports;
        while (!pending.empty()) {
            const size_t next = pending.back();
            pending.pop_back();
            if (!seen.insert(next).second) {
                continue;
            }
            if (modules_[next].state != State::done) {
                return false;
            }
            pending.insert(pending.end(), modules_[next].imports.begin(), modules_[next].imports.end());
        }
        return true;
    }

    // A module compiles against its imports' interfaces. One that links their code (a DLL), or whose
    // compile-time code runs some of it, as it did when last built, waits for that too.
    bool canStart(size_t index) const
    {
        const Module& module = modules_[index];
        const bool readable = std::all_of(module.imports.begin(), module.imports.end(), [&](size_t imported) { return modules_[imported].hasInterface; });
        return readable && ((module.dllPath.empty() && !module.needsLibraries) || librariesReady(index));
    }

    // Whether others wait for this module and nothing else can start, as in a chain of modules that each import the
    // one before. Its interface is then made in this process, which starts no other and has its imports' interfaces
    // in memory.
    bool isWaitedFor(size_t index) const
    {
        bool isImported = false;
        for (size_t i = 0; i < modules_.size(); ++i) {
            if (i == index || modules_[i].state != State::waiting) {
                continue;
            }
            if (canStart(i)) {
                return false;
            }
            const std::vector<size_t>& imports = modules_[i].imports;
            isImported = isImported || std::find(imports.begin(), imports.end(), index) != imports.end();
        }
        return isImported;
    }

    void takeInterface(size_t index)
    {
        Module& module = modules_[index];
        const InterfaceHeader header = readInterfaceHeader(module.interfacePath);
        module.hasInterface = true;
        module.fingerprint = header.fingerprint;
        for (const std::string& link : header.links) {
            if (std::string def = joined(directoryOf(module.source), link + ".def"); llvm::sys::fs::exists(def)) {
                readFiles_.push_back(def);
            }
        }
    }

    void finish(size_t index, bool ok)
    {
        Module& module = modules_[index];
        if (!ok) {
            module.state = State::failed;
            failed_ = true;
            return;
        }
        module.state = State::done;
        if (!module.hasInterface) {
            takeInterface(index);
        }
    }

    // What a child compile tells the scheduler: that its interface is written, or that it ended.
    struct Event {
        size_t index = 0;
        bool ended = false;
        int exitCode = 1;
        std::string output;
    };

    // Compiles each module once its imports' interfaces are written: up to `jobs` child processes
    // at once, or one after another in this process. After a failure, the running ones finish and
    // no more start.
    void build()
    {
        const unsigned jobs = options_.jobs != 0 ? options_.jobs : std::max(1u, std::thread::hardware_concurrency());
        const bool parallel = jobs > 1 && !options_.compilerPath.empty();
        std::mutex mutex;
        std::condition_variable changed;
        std::vector<Event> events;
        std::mutex starting;
        std::vector<std::thread> workers;
        size_t running = 0;
        bool dllRunning = false;  // one at a time: each copies bobrt.dll next to its output
        auto tell = [&](Event event) {
            std::lock_guard<std::mutex> lock(mutex);
            events.push_back(std::move(event));
            changed.notify_one();
        };

        for (Module& module : modules_) {
            module.needsLibraries = !module.source.empty() && !readInterfaceHeader(module.interfacePath).runs.empty();
        }
        bool progressed = true;
        while (true) {
            while (progressed) {
                progressed = false;
                for (size_t i = 0; i < modules_.size(); ++i) {
                    Module& next = modules_[i];
                    if (next.state != State::waiting) {
                        continue;
                    }
                    if (std::any_of(next.imports.begin(), next.imports.end(), [&](size_t imported) { return modules_[imported].state == State::failed; })) {
                        next.state = State::failed;  // its import didn't build: neither can it
                        progressed = true;
                        continue;
                    }
                    const bool isDll = !next.dllPath.empty();
                    if (failed_ || (parallel && running >= jobs) || (isDll && dllRunning) || !canStart(i)) {
                        continue;
                    }
                    const std::optional<std::string> reason = next.isRepeated ? "its compile-time code runs a module it imports" : staleReason(next);
                    progressed = true;
                    if (!reason) {
                        if (options_.verbose) {
                            err_ << "bobc: '" << next.name << "' is up to date\n";
                        }
                        finish(i, true);
                        continue;
                    }
                    if (options_.verbose) {
                        err_ << "bobc: compiling '" << next.name << "' (" << *reason << ")\n";
                    }
                    DriverOptions module = moduleOptions(options_, next.source, isDll ? next.dllPath : next.libraryPath, interfacesFor(i));
                    module.dll = isDll;
                    module.bobDll = isDll;
                    if (!parallel) {
                        finish(i, compileHere_(module) == 0);
                        continue;
                    }
                    if (!isDll && !next.needsLibraries && isWaitedFor(i)) {
                        DriverOptions interfaceOnly = module;
                        interfaceOnly.interfaceOnly = true;
                        if (compileHere_(interfaceOnly) == 0) {
                            takeInterface(i);
                        }
                    }
                    next.state = State::running;
                    next.isEarly = !librariesReady(i);
                    ++running;
                    dllRunning = dllRunning || isDll;
                    workers.emplace_back([&, i, module = std::move(module), hasInterface = next.hasInterface]() mutable {
                        llvm::SmallString<260> ready;
                        if (!module.dll && !hasInterface && !llvm::sys::fs::getPotentiallyUniqueTempFileName("bobc-interface", "", ready)) {
                            module.interfaceReady = std::string(ready);
                        }
                        Event ended{i, true, 1, {}};
                        ended.exitCode = runCompiler(options_.compilerPath, module, starting, ended.output,
                                                     [&]() { tell({i, false, 0, {}}); });
                        tell(std::move(ended));
                    });
                }
            }
            if (running == 0) {
                break;
            }
            std::vector<Event> taken;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [&] { return !events.empty(); });
                taken.swap(events);
            }
            for (Event& event : taken) {
                Module& module = modules_[event.index];
                if (!event.ended) {
                    takeInterface(event.index);
                    continue;
                }
                --running;
                dllRunning = dllRunning && module.dllPath.empty();
                if (module.isEarly && !module.hasInterface && (event.exitCode == missingLibraryExit || event.exitCode < 0)) {
                    module.state = State::waiting;
                    module.needsLibraries = true;
                    module.isRepeated = true;
                    continue;
                }
                err_ << event.output;
                finish(event.index, event.exitCode == 0);
            }
            progressed = true;
        }
        for (std::thread& worker : workers) {
            worker.join();
        }
        err_.flush();
    }

    const DriverOptions& options_;
    const CompileHere& compileHere_;
    llvm::raw_ostream& err_;
    std::string stamp_;
    std::vector<Module> modules_;
    std::map<std::string, size_t> byName_;
    std::vector<std::string> scanning_;  // the units being scanned, outermost first: finds cycles
    std::vector<std::string> readFiles_;
    bool failed_ = false;
};

}

MakeResult makeModules(const DriverOptions& options, const CompileHere& compileHere, llvm::raw_ostream& err)
{
    return ModuleMaker(options, compileHere, err).run();
}


}
