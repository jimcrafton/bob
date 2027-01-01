#include "driver/targetCheck.h"

#include "analyzer.h"
#include "compiletime/evaluator.h"
#include "driver/driver.h"
#include "moduleSearch.h"
#include "parser/parser.h"
#include "source/pathText.h"
#include "versionCompare.h"

#include <llvm/Support/MemoryBuffer.h>

#include <algorithm>
#include <map>
#include <set>

namespace bob::driver {

namespace {

std::string folderOf(const std::string& path)
{
    return utf8FromPath(pathFromUtf8(path).parent_path());
}

std::string joined(const std::vector<std::string>& names)
{
    std::string text;
    for (size_t i = 0; i < names.size(); ++i) {
        text += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
    }
    return text;
}

// A file as one system's program has it.
struct CheckedUnit {
    std::string name;   // as imported; the input's own for the input
    std::string path;
    std::shared_ptr<const SourceFile> file;   // null for an interface without source
    parser::ParsedUnit parsed;
    sema::SemanticModel model;
    DiagnosticEngine diagnostics;
    std::vector<CheckedUnit*> imports;
    sema::InterfaceText interface;
    bool isDone = false;   // analyzed, without errors
    std::set<std::string> failed;   // the modules whose errors kept it from being analyzed
    // Who imported it first, and where.
    CheckedUnit* importer = nullptr;
    SourceRange importRange;
};

// The input and its modules, for one system.
class SystemCheck {
public:
    SystemCheck(const DriverOptions& options, TargetSystem system, TargetCheck& result) : options_(options), result_(result)
    {
        options_.target = system;
    }

    void run()
    {
        CheckedUnit& input = add("", options_.inputPath);
        if (read(input)) {
            input.name = input.parsed.unit->name;
            check(input);
        }
    }

    // Modules before what imports them.
    const std::vector<CheckedUnit*>& order() const { return order_; }
    const char* systemName() const { return targetName(options_.target); }

    CheckedUnit* moduleNamed(const std::string& name) const
    {
        auto found = modules_.find(name);
        return found != modules_.end() ? found->second : nullptr;
    }

private:
    CheckedUnit& add(const std::string& name, const std::string& path)
    {
        units_.push_back(std::make_unique<CheckedUnit>());
        units_.back()->name = name;
        units_.back()->path = path;
        return *units_.back();
    }

    // False when there's nothing to analyze: unreadable, or with syntax errors.
    bool read(CheckedUnit& unit)
    {
        auto buffer = llvm::MemoryBuffer::getFile(unit.path, true);
        unit.file = std::make_shared<SourceFile>(unit.path, buffer ? std::string((*buffer)->getBuffer()) : std::string());
        if (!buffer) {
            unit.diagnostics.error({}, "driver.unreadable", "cannot read '" + unit.path + "': " + buffer.getError().message());
        }
        else {
            unit.parsed = parser::parseSource(unit.file->text(), unit.diagnostics);
        }
        if (unit.diagnostics.errorCount() != 0 || unit.parsed.unit == nullptr) {
            order_.push_back(&unit);
            return false;
        }
        return true;
    }

    // Its modules first.
    void check(CheckedUnit& unit)
    {
        checking_.push_back(unit.name);
        for (const ast::Import* import : unit.parsed.unit->imports) {
            CheckedUnit* module = visit(unit, *import);
            if (module == nullptr) {
                continue;
            }
            unit.imports.push_back(module);
            if (!module->isDone && module->failed.empty()) {
                unit.failed.insert("'" + module->name + "'");
            }
            unit.failed.insert(module->failed.begin(), module->failed.end());
        }
        checking_.pop_back();
        order_.push_back(&unit);
        if (!unit.failed.empty()) {
            const std::vector<std::string> failed(unit.failed.begin(), unit.failed.end());
            result_.notChecked.push_back("'" + unit.path + "' for " + systemName() + ": " + joined(failed) + (failed.size() == 1 ? " has" : " have") + " errors");
            return;
        }
        if (unit.diagnostics.errorCount() == 0) {
            analyze(unit);
        }
    }

    // Null when it isn't found, which the analysis of `importer` reports, or can't be taken, which this does.
    CheckedUnit* visit(CheckedUnit& importer, const ast::Import& import)
    {
        const auto refuse = [&](const char* code, const std::string& message) {
            importer.diagnostics.error(import.nameRange, code, message);
            return nullptr;
        };
        if (auto start = std::find(checking_.begin(), checking_.end(), import.name); start != checking_.end()) {
            // A unit that imports itself is the analyzer's to report.
            if (start + 1 == checking_.end()) {
                return nullptr;
            }
            std::string cycle;
            for (auto it = start; it != checking_.end(); ++it) {
                cycle += "'" + *it + "' imports ";
            }
            return refuse("sema.importCycle", "modules can't import each other in a circle: " + cycle + "'" + import.name + "'");
        }
        if (CheckedUnit* known = moduleNamed(import.name)) {
            return known;
        }
        std::vector<std::string> folders = sema::importFolders(folderOf(importer.path));
        folders.insert(folders.end(), options_.modulePaths.begin(), options_.modulePaths.end());
        const sema::ModulePlatform platform{options_.target, true};
        const sema::FoundModule found = sema::findModule(import.name, folders, platform, sema::ModuleFiles::sourcesOrInterfaces);
        if (!found.rival.empty()) {
            return refuse("sema.ambiguousImport", sema::rivalText(import.name, found, platform));
        }
        if (found.path.empty()) {
            return nullptr;
        }
        result_.steps.push_back("for " + std::string(systemName()) + ", '" + import.name + "' is " + found.path);
        CheckedUnit& module = add(import.name, found.path);
        modules_[import.name] = &module;
        module.importer = &importer;
        module.importRange = import.nameRange;
        if (hasExtension(found.path, ".bobi")) {
            module.isDone = true;
            return &module;
        }
        if (!read(module)) {
            return &module;
        }
        const ast::Unit* unit = module.parsed.unit;
        if (unit->unitKind != ast::UnitKind::module && unit->unitKind != ast::UnitKind::library) {
            module.diagnostics.error(unit->nameRange, "sema.badImport",
                                     "'" + import.name + "' is imported, and this is a " + (unit->unitKind == ast::UnitKind::program ? "program" : "fragment") +
                                         ", not a module or lib");
        }
        else if (unit->name != import.name) {
            module.diagnostics.error(unit->nameRange, "sema.badImport", "this is '" + unit->name + "', not '" + import.name + "'; a module's file is named after it");
        }
        check(module);
        return &module;
    }

    void analyze(CheckedUnit& unit)
    {
        DriverOptions own = options_;
        own.inputPath = unit.path;
        sema::AnalyzeOptions analysis = analyzeOptionsFor(own, *unit.file);
        analysis.forTools = true;   // the generic blocks, to compare
        std::set<const CheckedUnit*> reached;
        std::vector<const CheckedUnit*> pending(unit.imports.begin(), unit.imports.end());
        while (!pending.empty()) {
            const CheckedUnit* next = pending.back();
            pending.pop_back();
            if (!reached.insert(next).second) {
                continue;
            }
            if (next->file == nullptr) {
                analysis.interfacePaths.emplace(next->name, next->path);
            }
            else {
                analysis.interfaces.emplace(next->name, next->interface);
            }
            pending.insert(pending.end(), next->imports.begin(), next->imports.end());
        }
        sema::analyze(unit.parsed.unit, unit.model, unit.diagnostics, analysis);
        if (unit.diagnostics.errorCount() != 0) {
            return;
        }
        const std::optional<size_t> skipped = compiletime::evaluateWithoutModules(unit.parsed.unit, unit.model, unit.diagnostics, options_.target, options_.verifyIr);
        if (!skipped || unit.diagnostics.errorCount() != 0) {
            return;
        }
        if (*skipped != 0) {
            result_.steps.push_back("for " + std::string(systemName()) + ", '" + unit.path + "' has compile-time code that needs a module's code, which didn't run");
        }
        unit.isDone = true;
        const ast::UnitKind kind = unit.parsed.unit->unitKind;
        if (kind == ast::UnitKind::module || kind == ast::UnitKind::library) {
            unit.model.buildStamp = moduleStamp(own);
            std::string fingerprint;
            unit.interface = {replaceExtension(unit.path, ".bobi"), sema::writeInterface(unit.parsed.unit, unit.model, fingerprint, unit.path), unit.path, *skipped != 0};
        }
    }

    DriverOptions options_;
    TargetCheck& result_;
    std::vector<std::unique_ptr<CheckedUnit>> units_;
    std::map<std::string, CheckedUnit*> modules_;
    std::vector<CheckedUnit*> order_;
    std::vector<std::string> checking_;
};

struct Version {
    CheckedUnit* unit = nullptr;
    std::vector<std::string> systems;
};

sema::ModuleVersion described(const Version& version)
{
    return {version.unit->path, joined(version.systems), version.unit->parsed.unit, &version.unit->model, version.unit->file->text()};
}

void compareVersions(const std::vector<Version>& versions)
{
    for (const Version& version : versions) {
        if (version.unit->file == nullptr) {
            const CheckedUnit& unit = *version.unit;
            unit.importer->diagnostics.warning(unit.importRange, "sema.versionsNotCompared",
                                               "'" + unit.name + "' isn't the same file for each system, and its versions can't be compared: '" + unit.path +
                                                   "' has no source");
            return;
        }
    }
    const auto first = std::find_if(versions.begin(), versions.end(), [](const Version& version) { return version.unit->isDone; });
    for (auto other = first; other != versions.end(); ++other) {
        if (other == first || !other->unit->isDone) {
            continue;
        }
        for (const sema::VersionDifference& difference : sema::versionDifferences(described(*first), described(*other))) {
            CheckedUnit& in = difference.isInFirst ? *first->unit : *other->unit;
            in.diagnostics.error(difference.range, "sema.versionsDiffer", difference.message);
        }
    }
}

// The versions of each module that isn't the same file for every system.
void compareModules(const std::vector<std::unique_ptr<SystemCheck>>& checks)
{
    std::vector<std::string> names;
    std::map<std::string, std::vector<Version>> versions;
    for (const auto& check : checks) {
        for (CheckedUnit* unit : check->order()) {
            for (CheckedUnit* module : unit->imports) {
                if (versions.count(module->name) == 0) {
                    names.push_back(module->name);
                }
                std::vector<Version>& known = versions[module->name];
                auto same = std::find_if(known.begin(), known.end(), [&](const Version& version) { return version.unit->path == module->path; });
                if (same == known.end()) {
                    known.push_back({module, {}});
                    same = known.end() - 1;
                }
                if (same->systems.empty() || same->systems.back() != check->systemName()) {
                    same->systems.push_back(check->systemName());
                }
            }
        }
    }
    for (const std::string& name : names) {
        if (versions[name].size() > 1) {
            compareVersions(versions[name]);
        }
    }
}

// What several systems have in common is reported once.
void report(const std::vector<std::unique_ptr<SystemCheck>>& checks, TargetCheck& result)
{
    struct Found {
        Diagnostic diagnostic;
        std::vector<std::string> systems;
    };
    std::vector<std::shared_ptr<const SourceFile>> files;
    std::map<std::string, std::vector<Found>> byPath;
    for (const auto& check : checks) {
        for (const CheckedUnit* unit : check->order()) {
            if (byPath.count(unit->path) == 0) {
                files.push_back(unit->file);
            }
            std::vector<Found>& found = byPath[unit->path];
            for (const Diagnostic& each : unit->diagnostics.diagnostics()) {
                const auto same = std::find_if(found.begin(), found.end(), [&](const Found& known) {
                    return known.diagnostic.severity == each.severity && known.diagnostic.code == each.code && known.diagnostic.message == each.message &&
                           known.diagnostic.range.begin == each.range.begin && known.diagnostic.range.end == each.range.end;
                });
                Found& entry = same != found.end() ? *same : found.emplace_back(Found{each, {}});
                if (entry.systems.empty() || entry.systems.back() != check->systemName()) {
                    entry.systems.push_back(check->systemName());
                }
            }
        }
    }
    for (const std::shared_ptr<const SourceFile>& file : files) {
        DiagnosticEngine diagnostics;
        for (Found& each : byPath[file->path()]) {
            // These name the systems themselves.
            const bool isOfVersions = each.diagnostic.code == "sema.versionsDiffer" || each.diagnostic.code == "sema.versionsNotCompared";
            const std::string message = each.diagnostic.message + (isOfVersions ? "" : " (for " + joined(each.systems) + ")");
            if (each.diagnostic.severity == Severity::error) {
                diagnostics.error(each.diagnostic.range, each.diagnostic.code, message, each.diagnostic.fixIts);
            }
            else if (each.diagnostic.severity == Severity::warning) {
                diagnostics.warning(each.diagnostic.range, each.diagnostic.code, message, each.diagnostic.fixIts);
            }
            else {
                diagnostics.report(each.diagnostic.severity, each.diagnostic.range, each.diagnostic.code, message);
            }
        }
        if (!diagnostics.diagnostics().empty()) {
            result.files.push_back({file, std::move(diagnostics)});
        }
    }
}

}

TargetCheck checkTargets(const DriverOptions& options)
{
    TargetCheck result;
    std::vector<std::unique_ptr<SystemCheck>> checks;
    for (TargetSystem system : options.checkTargets) {
        checks.push_back(std::make_unique<SystemCheck>(options, system, result));
        checks.back()->run();
    }
    compareModules(checks);
    report(checks, result);
    return result;
}

}
