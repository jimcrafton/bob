#include "driver/driver.h"

#include "abi.h"
#include "analyzer.h"
#include "ast/astDump.h"
#include "codegen/codeGenerator.h"
#include "compiletime/evaluator.h"
#include "explainDispatch.h"
#include "lint/lint.h"
#include "driver/importLibrary.h"
#include "driver/linker.h"
#include "driver/objectEmitter.h"
#include "driver/toolchain.h"
#include "parser/parser.h"
#include "server.h"
#include "source/sourceFile.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <functional>
#include <map>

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

}

std::optional<std::string> Driver::resolveLinks(const DriverOptions& options, const std::string& outputPath, bool isModule,
                                                sema::SemanticModel* model, std::vector<std::string>& libraries)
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
        return std::nullopt;
    };
    auto add = [&](const std::string& lib) {
        if (std::find(libraries.begin(), libraries.end(), lib) == libraries.end()) {
            libraries.push_back(lib);
        }
    };

    for (const std::string& def : options.defInputs) {
        std::string name = std::string(llvm::sys::path::stem(def));
        if (std::optional<std::string> error = make(def, name)) {
            return error;
        }
        add(made[name]);
        if (isModule && model != nullptr && std::find(model->links.begin(), model->links.end(), name) == model->links.end()) {
            model->links.push_back(name);
        }
    }
    if (model == nullptr) {
        return std::nullopt;
    }

    // A name's library: made this run; a .def beside the source, made fresh; else a .lib in
    // `directories` (an imported module's own directory first), then the Windows SDK.
    auto find = [&](const std::string& name, const std::vector<std::string>& directories, const std::string& who) -> std::optional<std::string> {
        if (auto it = made.find(name); it != made.end()) {
            add(it->second);
            return std::nullopt;
        }
        std::string def = joined(sourceDirectory, name + ".def");
        if (who.empty() && llvm::sys::fs::exists(def)) {
            if (std::optional<std::string> error = make(def, name)) {
                return error;
            }
            add(made[name]);
            return std::nullopt;
        }
        std::string searched;
        for (const std::string& directory : directories) {
            std::string lib = joined(directory, name + ".lib");
            if (llvm::sys::fs::exists(lib)) {
                add(lib);
                return std::nullopt;
            }
            searched += (searched.empty() ? "" : ", ") + directory;
        }
        if (std::optional<std::string> sdk = Toolchain::findSdkLibrary(name + ".lib", options.sdkLibPath)) {
            add(*sdk);
            return std::nullopt;
        }
        return (who.empty() ? std::string("this unit") : "module '" + who + "'") + " links '" + name + "', but there's no " + name + ".def next to " +
               (who.empty() ? options.inputPath : "it") + ", no " + name + ".lib in " + searched +
               ", and none in the Windows SDK (pass the .def or .lib, or --sdk-lib-path=)";
    };
    std::vector<std::string> directories = {sourceDirectory};
    directories.insert(directories.end(), options.modulePaths.begin(), options.modulePaths.end());
    for (const std::string& name : model->links) {
        if (std::optional<std::string> error = find(name, directories, "")) {
            return error;
        }
    }
    if (isModule) {
        return std::nullopt;
    }
    for (const auto& imported : model->modules) {
        std::vector<std::string> moduleDirectories = {directoryOf(imported->interfacePath)};
        moduleDirectories.insert(moduleDirectories.end(), directories.begin(), directories.end());
        for (const std::string& name : imported->links) {
            if (std::optional<std::string> error = find(name, moduleDirectories, imported->name)) {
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
    if (options.showHelp) {
        out_ << driverUsage();
        return 0;
    }
    if (options.showVersion) {
        out_ << "bobc " << BOB_VERSION_STRING << "\n";
        return 0;
    }
    if (!llvm::sys::fs::exists(options.inputPath)) {
        return fail("input file '" + options.inputPath + "' not found");
    }

    llvm::StringRef input(options.inputPath);
    if (input.ends_with(".bob")) {
        return runBobSource(options);
    }
    if (!input.ends_with(".ll")) {
        return fail("unsupported input '" + options.inputPath + "' (expected a .bob or .ll file)");
    }
    if (options.dumpAst != AstDumpFormat::none || options.dumpTokens || options.syntaxOnly || options.dumpLlvm || options.explainDispatch ||
        options.explainEffects) {
        return fail("--dump-ast, --dump-tokens, --dump-llvm, --explain-dispatch, --explain-effects and --syntax-only apply to .bob input only");
    }
    std::vector<std::string> libraries;
    if (!options.compileOnly) {
        if (std::optional<std::string> error = resolveLinks(options, defaultOutputPath(options), false, nullptr, libraries)) {
            return fail(*error);
        }
    }
    return produceOutput(
        options, [&](const std::string& objectPath) { return emitObjectFromIrFile(options.inputPath, objectPath, options.optLevel, options.cpu); }, libraries);
}

int Driver::reportDiagnostics(const DiagnosticEngine& diagnostics, const SourceFile& file)
{
    if (diagnosticsJson_) {
        err_ << serve::diagnosticLines(file.path(), serve::problemsOf(file, diagnostics));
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

int Driver::runBobSource(const DriverOptions& options)
{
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
    sema::AnalyzeOptions analyzeOptions;
    llvm::SmallString<260> sourceDirectory(options.inputPath);
    llvm::sys::path::remove_filename(sourceDirectory);
    analyzeOptions.modulePaths.push_back(sourceDirectory.empty() ? "." : std::string(sourceDirectory));
    analyzeOptions.modulePaths.insert(analyzeOptions.modulePaths.end(), options.modulePaths.begin(), options.modulePaths.end());
    sema::parseReflectLevel(options.reflectMax, analyzeOptions.reflectMax);
    analyzeOptions.freestanding = isFreestanding(options);
    analyzeOptions.entrySymbol = options.entrySymbol;
    analyzeOptions.contractsOff = options.contractsOff;
    analyzeOptions.errorTraces = options.errorTraces.value_or(options.optLevel == 0);
    analyzeOptions.source = &file;
    sema::analyze(parsed.unit, model, diagnostics, analyzeOptions);
    if (options.fix) {
        return applyFixIts(options, diagnostics, file);
    }
    if (reportDiagnostics(diagnostics, file) != 0) {
        return 1;
    }
    if (options.explainDispatch) {
        out_ << sema::explainDispatch(model, *parsed.arena, file);
    }
    if (options.explainEffects) {
        out_ << sema::explainEffects(model, file);
    }
    // Compile-time code (constants, @[compiletime] expressions and blocks) runs
    // now, so the code generator can embed its results.
    DiagnosticEngine compileTime;
    bool evaluated = compiletime::evaluate(parsed.unit, model, compileTime);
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
    if (!options.dumpLlvm && (isModule || !options.compileOnly)) {
        std::string outputPath = linksLikeProgram             ? defaultOutputPath(options)
                                 : !options.outputPath.empty() ? options.outputPath
                                                               : replaceExtension(options.inputPath, options.compileOnly ? ".obj" : ".lib");
        if (std::optional<std::string> error = resolveLinks(options, outputPath, !linksLikeProgram, &model, linkLibraries)) {
            return fail(*error);
        }
    }

    std::string layoutError;
    std::string dataLayout = targetDataLayout(layoutError);
    if (dataLayout.empty()) {
        return fail(layoutError);
    }
    llvm::LLVMContext context;
    // Sharing bobrt.dll (design §6.9): a bob DLL does, and so does an image that imports one
    // or loads DLLs at run time (`Library load:`). A freestanding image that loads DLLs
    // (`Library loadImage:`) is the runtime they share.
    codegen::GenerateOptions generate;
    for (const auto& imported : model.modules) {
        if (!imported->dll.empty()) {
            generate.dllUnits.insert(imported->name);
        }
    }
    bool sharesRuntime = options.bobDll || (model.libraryClass != nullptr && !isFreestanding(options)) || !generate.dllUnits.empty();
    if (options.bobDll) {
        generate.sharedEntry = codegen::GenerateOptions::SharedEntry::dll;
        generate.exportUnit = true;
    }
    else if (sharesRuntime && !isModule) {
        generate.sharedEntry = codegen::GenerateOptions::SharedEntry::program;
    }
    if (sharesRuntime && isFreestanding(options)) {
        return fail("a freestanding image can't share bobrt.dll, so it can't import bob DLLs; it loads them itself with 'Library loadImage:'");
    }
    std::unique_ptr<llvm::Module> module = codegen::generateModule(parsed.unit, model, context, dataLayout, generate);
    if (options.dumpLlvm) {
        if (std::optional<std::string> error = prepareModule(*module)) {
            return fail(*error);
        }
        module->print(out_, nullptr);
        return 0;
    }
    auto emit = [&](const std::string& objectPath) { return emitObjectFile(*module, objectPath, options.optLevel, options.cpu); };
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
        int result = produceOutput(options, emit, libraries, [&](LinkJob& job) { job.sharedRuntime = sharesRuntime; });
        if (result == 0 && sharesRuntime) {
            return copySharedDlls(options, model, defaultOutputPath(options));
        }
        return result;
    }

    std::vector<std::string> exports = sema::cExports(model);
    if (exports.empty() && !options.bobDll) {
        return fail("a DLL exports its @[extern: \"C\"] messages that have bodies, and '" + parsed.unit->name + "' has none");
    }
    std::string dllPath = defaultOutputPath(options);
    std::string headerPath = replaceExtension(dllPath, ".h");
    {
        std::error_code ec;
        llvm::raw_fd_ostream header(headerPath, ec);
        if (ec) {
            return fail("cannot write '" + headerPath + "': " + ec.message());
        }
        header << sema::writeCHeader(parsed.unit, model);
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
        // Its interface, for bob code that imports it (design §6.9): it names the DLL.
        model.dllName = std::string(llvm::sys::path::filename(dllPath));
        std::string fingerprint;
        std::string interfaceText = sema::writeInterface(parsed.unit, model, fingerprint, absolutePath(options.inputPath));
        std::string interfacePath = replaceExtension(dllPath, ".bobi");
        std::error_code ec;
        llvm::raw_fd_ostream file(interfacePath, ec);
        if (ec) {
            return fail("cannot write '" + interfacePath + "': " + ec.message());
        }
        file << interfaceText;
        if (int copied = copySharedDlls(options, model, dllPath); copied != 0) {
            return copied;
        }
    }
    if (options.verbose) {
        err_ << "bobc: wrote " << dllPath << ", " << replaceExtension(dllPath, ".lib") << " and " << headerPath << "\n";
    }
    return 0;
}

// An image that shares the runtime needs bobrt.dll, and the bob DLLs it imports, where
// Windows looks first: next to it.
int Driver::copySharedDlls(const DriverOptions& options, const sema::SemanticModel& model, const std::string& outputPath)
{
    std::string directory = std::string(llvm::sys::path::parent_path(outputPath));
    if (directory.empty()) {
        directory = ".";
    }
    std::vector<std::string> sources = {joined(options.runtimeDir, abi::sharedRuntimeDllName)};
    for (const auto& imported : model.modules) {
        if (!imported->dll.empty()) {
            sources.push_back(joined(directoryOf(imported->interfacePath), imported->dll));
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
        if (std::error_code ec = llvm::sys::fs::copy_file(source, target)) {
            return fail("cannot copy '" + source + "' next to '" + outputPath + "': " + ec.message());
        }
    }
    return 0;
}

// A module or lib: its code as a static library (or, with -c, an object file),
// and its interface file next to it (design §11.5).
int Driver::buildModule(const DriverOptions& options, const ast::Unit* unit, const sema::SemanticModel& model,
                        const std::function<std::optional<std::string>(const std::string&)>& emitObject)
{
    std::string outputPath = options.outputPath.empty() ? replaceExtension(options.inputPath, options.compileOnly ? ".obj" : ".lib") : options.outputPath;
    std::vector<std::pair<std::string, std::string>> members;
    for (const std::string& input : options.linkInputs) {
        if (hasExtension(input, ".lib")) {
            return fail("a module's static library takes .obj files only; link '" + input + "' into the program that imports '" + unit->name + "'");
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
            members.insert(members.begin(), {object, unit->name + ".obj"});
            error = writeStaticLibrary(outputPath, members);
        }
        llvm::sys::fs::remove(object);
        if (error) {
            return fail(*error);
        }
    }

    std::string interfacePath = replaceExtension(outputPath, ".bobi");
    std::error_code ec;
    llvm::raw_fd_ostream file(interfacePath, ec);
    if (ec) {
        return fail("cannot write '" + interfacePath + "': " + ec.message());
    }
    file << interfaceText;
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

    llvm::SmallString<260> objectPath;
    if (std::error_code ec = llvm::sys::fs::createTemporaryFile("bobc", "obj", objectPath)) {
        return fail("cannot create a temporary object file: " + ec.message());
    }
    std::string object = std::string(objectPath);

    int result = 0;
    if (std::optional<std::string> error = emitObject(object)) {
        result = fail(*error);
    }
    else {
        LinkJob job;
        job.objects.push_back(object);
        job.objects.insert(job.objects.end(), options.linkInputs.begin(), options.linkInputs.end());
        job.objects.insert(job.objects.end(), libraries.begin(), libraries.end());
        job.outputPath = outputPath;
        job.entrySymbol = isFreestanding(options) ? options.entrySymbol : "";
        job.uefi = options.profile == Profile::uefi;
        job.windowsSubsystem = options.windowsSubsystem;
        if (configure) {
            configure(job);
        }
        std::string commandLine;
        std::optional<std::string> linkError = runLink(job, paths, &commandLine);
        if (options.verbose) {
            err_ << commandLine << "\n";
        }
        if (linkError) {
            result = fail(*linkError);
        }
    }

    llvm::sys::fs::remove(object);
    return result;
}

}
