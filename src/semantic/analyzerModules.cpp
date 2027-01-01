// Modules and libraries (design §11.5): reading imported interfaces, unit
// sections, name clashes between imports, and what an interface may expose.

#include "analyzerInternal.h"
#include "moduleSearch.h"
#include "source/pathText.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <fstream>
#include <sstream>

namespace bob::sema::detail {

namespace {

std::vector<int> versionParts(const std::string& version)
{
    std::vector<int> parts;
    std::stringstream stream(version);
    std::string part;
    while (std::getline(stream, part, '.')) {
        parts.push_back(part.empty() ? 0 : std::atoi(part.c_str()));
    }
    while (parts.size() < 3) {
        parts.push_back(0);
    }
    return parts;
}

// Whether `items` (at namespace path `space`) declare the namespace `name`, sections included.
bool declaresNamespace(const std::vector<Node*>& items, const std::string& space, const std::string& name)
{
    for (const Node* item : items) {
        if (auto section = nodeCast<UnitSection>(item)) {
            if (declaresNamespace(section->items, space, name)) {
                return true;
            }
        }
        else if (auto declared = nodeCast<NamespaceDecl>(item)) {
            std::string path = space.empty() ? declared->name : space + "." + declared->name;
            if (path == name || path.rfind(name + ".", 0) == 0 ||
                declaresNamespace(declared->items, path, name)) {
                return true;
            }
        }
    }
    return false;
}

const Attribute* attributeNamed(const Node* node, std::string_view name)
{
    for (const Attribute* attribute : node->attributes) {
        if (attribute->name == name) {
            return attribute;
        }
    }
    return nullptr;
}

// "user32, gdi32" or "user32 gdi32": the names, in order, without repeats.
std::vector<std::string> splitLinks(const std::string& text)
{
    std::vector<std::string> names;
    std::string name;
    auto flush = [&]() {
        if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(name);
        }
        name.clear();
    };
    for (char c : text) {
        if (c == ',' || c == ' ' || c == '\t') {
            flush();
        }
        else {
            name += c;
        }
    }
    flush();
    return names;
}

bool validLibraryName(const std::string& name)
{
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '_' && c != '-' && c != '.') {
            return false;
        }
    }
    return !name.empty() && name.front() != '.' && !(name.size() > 4 && name.compare(name.size() - 4, 4, ".lib") == 0);
}

}

void Analyzer::linksAttribute(const Attribute* attribute, std::vector<std::string>& links)
{
    auto value = nodeCast<StringLiteral>(attribute->value);
    if (value == nullptr) {
        error(attribute, "sema.invalidAttribute", "'@[links:]' takes the libraries as a string: '@[links: \"user32, gdi32\"]'");
        return;
    }
    for (const std::string& name : splitLinks(value->value)) {
        if (!validLibraryName(name)) {
            error(attribute, "sema.invalidAttribute",
                  "'" + name + "' isn't a library name; write the name alone, without a directory or '.lib' ('user32')");
            continue;
        }
        if (std::find(links.begin(), links.end(), name) == links.end()) {
            links.push_back(name);
        }
    }
}

// ---------------------------------------------------------------------------
// loading

void Analyzer::loadImports(const std::vector<Import*>& imports, const std::string& directory, const ModuleInfo* importer)
{
    for (const Import* import : imports) {
        if (importer == nullptr) {
            currentImport_ = import;
        }
        loadModule(import, directory, importer);
    }
}

namespace {

std::string textOfFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = in ? static_cast<std::streamoff>(in.tellg()) : 0;
    std::string text(static_cast<size_t>(std::max<std::streamoff>(size, 0)), '\0');
    in.seekg(0);
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<size_t>(in.gcount()));
    return text;
}

// What an interface's header says of its module.
void readHeader(ModuleInfo& module, const Unit* unit)
{
    module.version = unit->version;
    module.fingerprint = stringAttribute(unit, "interface");
    module.needsReflector = attributeNamed(unit, "reflector") != nullptr;
    module.links = splitLinks(stringAttribute(unit, "links"));
    module.dll = stringAttribute(unit, "dll");
    if (module.sourcePath.empty()) {
        module.sourcePath = stringAttribute(unit, "source");
    }
    std::stringstream lines(stringAttribute(unit, "lines"));
    for (uint32_t line = 0; lines >> line;) {
        module.genericLines.push_back(line);
    }
    std::stringstream depends(stringAttribute(unit, "depends"));
    std::string entry;
    while (std::getline(depends, entry, ';')) {
        size_t equals = entry.find('=');
        if (equals != std::string::npos) {
            module.dependencies.push_back({entry.substr(0, equals), entry.substr(equals + 1)});
        }
    }
}

}

// Parses the module's interface: the text it was given, else the file at `path`. False with syntax errors.
bool Analyzer::readInterface(ModuleInfo& module, const std::filesystem::path& path)
{
    // Node ids key the whole model, so each interface gets its own range, after the one before.
    DiagnosticEngine diagnostics;
    const bool isGiven = options_.interfaces.count(module.name) != 0;
    InterfaceCache& cache = options_.cache != nullptr ? *options_.cache : ownCache_;
    if (options_.cache == nullptr || isGiven) {
        if (!isGiven) {
            module.text = textOfFile(path);
        }
        module.parsed = std::make_shared<const parser::ParsedUnit>(cache.parse(module.text, diagnostics));
        return diagnostics.errorCount() == 0;
    }
    std::shared_ptr<const InterfaceCache::Entry> entry = cache.find(module.interfacePath);
    if (entry == nullptr) {
        auto read = std::make_shared<InterfaceCache::Entry>();
        read->text = textOfFile(path);
        read->parsed = cache.parse(read->text, diagnostics);
        entry = read;
        if (diagnostics.errorCount() == 0) {
            cache.add(module.interfacePath, entry);
        }
    }
    module.text = entry->text;
    module.parsed = std::shared_ptr<const parser::ParsedUnit>(entry, &entry->parsed);
    return diagnostics.errorCount() == 0;
}

void Analyzer::checkCompiler(const Import* import, const Unit* unit, const ModuleInfo& module)
{
    const std::string built = stringAttribute(unit, "built");
    if (options_.target && !built.empty() && targetOfStamp(built) != *options_.target) {
        error(import->nameRange, "sema.otherTarget",
              "'" + module.name + "' (" + module.interfacePath + ") was compiled for " + targetName(targetOfStamp(built)) + ", and this unit is for " +
                  targetName(*options_.target) + "; compile it with --target=" + targetName(*options_.target) + ", in a folder of its own");
        return;
    }
    const size_t by = built.find("compiler=");
    if (!options_.compilerId.empty() && (by == std::string::npos || built.substr(by + 9) != options_.compilerId)) {
        // At this unit's own import, also when the module comes with another one.
        diagnostics_.warning((currentImport_ != nullptr ? currentImport_ : import)->nameRange, "sema.otherCompiler",
                             "'" + module.name + "' (" + module.interfacePath + ") was built by another bobc, so its code may not work with this one's; " +
                                 "recompile it, or get a copy built by this version");
    }
}

// Calls itself for a module's own imports, which can be a thousand deep: what doesn't is in functions of its own, so
// that its frame stays small (ToolingPlan.AThousandInterfacesDeepLoads).
ModuleInfo* Analyzer::loadModule(const Import* import, const std::string& directory, const ModuleInfo* importer)
{
    std::string importerName = importer != nullptr ? "'" + importer->name + "'" : "this unit";
    if (ModuleInfo* loaded = model_.moduleNamed(import->name)) {
        if (!versionSatisfies(loaded->version, import->version)) {
            error(import->nameRange, "sema.importVersion",
                  importerName + " needs '" + import->name + "' " + import->version + ", but version " + loaded->version + " is imported");
        }
        return loaded;
    }
    if (import->name == model_.program.name) {
        error(import->nameRange, "sema.importSelf", "a unit can't import itself");
        return nullptr;
    }

    // `core.io` -> core.io.bobi, in the importer's directory first, then the module paths.
    std::vector<std::string> directories = directory.empty() ? std::vector<std::string>() : importFolders(directory);
    directories.insert(directories.end(), options_.modulePaths.begin(), options_.modulePaths.end());
    // An interface given as text (bobc --serve) first, then one pinned to a path (--make), then the search.
    const auto given = options_.interfaces.find(import->name);
    std::filesystem::path found = given != options_.interfaces.end() ? pathFromUtf8(given->second.path) : std::filesystem::path();
    if (auto pinned = options_.interfacePaths.find(import->name); found.empty() && pinned != options_.interfacePaths.end()) {
        const bool isKnown = options_.cache != nullptr && options_.cache->find(pinned->second) != nullptr;
        if (isKnown || fileExists(pathFromUtf8(pinned->second))) {
            found = pathFromUtf8(pinned->second);
        }
    }
    const ModulePlatform platform{options_.target.value_or(options_.assumedTarget), !options_.freestanding};
    if (found.empty()) {
        const FoundModule searched = findModule(import->name, directories, platform, ModuleFiles::interfaces);
        if (!searched.rival.empty()) {
            error(import->nameRange, "sema.ambiguousImport", rivalText(import->name, searched, platform));
            return nullptr;
        }
        found = pathFromUtf8(searched.path);
    }
    if (found.empty()) {
        if (const std::string others = otherPlatformsText(import->name, directories, platform); !others.empty()) {
            error(import->nameRange, "sema.importNotFound", others);
            return nullptr;
        }
        std::string searched;
        for (const std::string& dir : directories) {
            searched += (searched.empty() ? "" : ", ") + dir;
        }
        std::string hint = " (compile it with 'bobc', or add its directory with --module-path=)";
        if (importer == nullptr && unit_ != nullptr && declaresNamespace(unit_->items, "", import->name)) {
            hint = "; '" + import->name + "' is one of this unit's namespaces, and namespaces are opened with 'use': 'use " + import->name +
                   ";' ('import' brings a module in; 'use' only shortens names)";
        }
        error(import->nameRange, "sema.importNotFound",
              "can't find module '" + import->name + "': no " + import->name + ".bobi in " + (searched.empty() ? "the module paths" : searched) + hint);
        return nullptr;
    }

    auto module = std::make_unique<ModuleInfo>();
    module->name = import->name;
    module->interfacePath = utf8FromPath(found);
    if (given != options_.interfaces.end()) {
        module->text = given->second.text;
        module->sourcePath = given->second.source;
    }
    const bool isReadable = readInterface(*module, found);
    const Unit* unit = module->parsed->unit;
    if (!isReadable || unit == nullptr ||
        (unit->unitKind != UnitKind::module && unit->unitKind != UnitKind::library) || unit->name != import->name ||
        attributeNamed(unit, "interface") == nullptr) {
        error(import->nameRange, "sema.badInterface",
              "'" + module->interfacePath + "' isn't a valid interface of '" + import->name + "'; recompile '" + import->name + "'");
        return nullptr;
    }
    readHeader(*module, unit);
    const std::string stem = utf8FromPath(found.stem());
    const TargetSystem target = options_.target.value_or(TargetSystem::windows);
    // For Linux also `geometry.a`, which `-o` can ask for.
    for (const std::string& fileName : {linkedLibraryName(target, stem, module->dll), stem + libraryExtension(target), stem + objectExtension(target)}) {
        if (given != options_.interfaces.end()) {
            break;   // nothing is linked against an interface given as text
        }
        const std::filesystem::path library = found.parent_path() / pathFromUtf8(fileName);
        if (fileExists(library)) {
            module->libraryPath = utf8FromPath(library);
            break;
        }
    }
    if (!versionSatisfies(module->version, import->version)) {
        error(import->nameRange, "sema.importVersion",
              importerName + " needs '" + import->name + "' " + import->version + ", but '" + module->interfacePath + "' is version " +
                  module->version);
    }
    module->file = std::make_unique<SourceFile>(module->sourcePath.empty() ? module->interfacePath : module->sourcePath, module->text);
    module->program.name = module->name;
    module->type = types_.addProgram(&module->program);
    ModuleInfo* raw = module.get();
    model_.modulesByName.emplace(module->name, raw);
    model_.modules.push_back(std::move(module));

    // Its own imports first (their declarations appear in its interface), with
    // the Pascal check: it must have been compiled against the interfaces we load.
    loadImports(unit->imports, utf8FromPath(found.parent_path()), raw);
    for (const auto& [name, fingerprint] : raw->dependencies) {
        const ModuleInfo* dependency = model_.moduleNamed(name);
        const auto text = options_.interfaces.find(name);
        const bool isPartial = text != options_.interfaces.end() && text->second.isPartial;
        if (dependency != nullptr && !isPartial && dependency->fingerprint != fingerprint) {
            error(import->nameRange, "sema.staleModule",
                  "'" + raw->name + "' was compiled against a different interface of '" + name + "' (" + dependency->interfacePath +
                      "); recompile '" + raw->name + "'");
        }
    }

    checkCompiler(import, unit, *raw);

    ModuleInfo* savedModule = unitModule_;
    ProgramInfo* savedProgram = unitProgram_;
    bool savedExporting = exporting_;
    unitModule_ = raw;
    unitProgram_ = &raw->program;
    exporting_ = false;
    collect(unit);
    unitModule_ = savedModule;
    unitProgram_ = savedProgram;
    exporting_ = savedExporting;
    return raw;
}

// ---------------------------------------------------------------------------
// sections, names

namespace {

std::string joinSpace(const std::string& outer, const std::string& inner)
{
    if (outer.empty()) {
        return inner;
    }
    return inner.empty() ? outer : outer + "." + inner;
}

// `a.b.c`, then `a.b`, `a` and the unit level: where code in `a.b.c` looks for a name.
std::vector<std::string> spaceChain(const std::string& space)
{
    std::vector<std::string> chain{space};
    std::string rest = space;
    while (!rest.empty()) {
        size_t dot = rest.rfind('.');
        rest = dot == std::string::npos ? std::string() : rest.substr(0, dot);
        chain.push_back(rest);
    }
    return chain;
}

std::vector<std::string> splitPath(const std::string& path)
{
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        size_t dot = path.find('.', start);
        parts.push_back(path.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
        if (dot == std::string::npos) {
            return parts;
        }
        start = dot + 1;
    }
}

std::string joinParts(const std::vector<std::string>& parts, size_t begin, size_t end)
{
    std::string out;
    for (size_t i = begin; i < end; ++i) {
        out = joinSpace(out, parts[i]);
    }
    return out;
}

SourceRange keywordRange(const Node* node, uint32_t length)
{
    return node->range.begin == node->range.end ? node->range : SourceRange{node->range.begin, node->range.begin + length};
}

}

std::vector<Analyzer::UnitItem> Analyzer::unitItems(const Unit* unit)
{
    std::vector<UnitItem> items;
    bool moduleUnit = unit->unitKind == UnitKind::module || unit->unitKind == UnitKind::library;
    flattenItems(unit->items, false, "", true, moduleUnit, items);
    return items;
}

// `sectionsAllowed` is true at unit level only: sections can't nest, or sit in a namespace.
void Analyzer::flattenItems(const std::vector<Node*>& nodes, bool inInterface, const std::string& space, bool sectionsAllowed, bool moduleUnit,
                            std::vector<UnitItem>& out)
{
    for (const Node* item : nodes) {
        if (auto section = nodeCast<UnitSection>(item)) {
            if (!space.empty()) {
                error(keywordRange(section, section->isInterface ? 9 : 14), "sema.sectionInNamespace",
                      "a section can't be inside a namespace; put the namespace inside the section instead");
                continue;
            }
            if (!sectionsAllowed) {
                error(item, "sema.nestedSection", "sections can't be nested");
                continue;
            }
            if (!moduleUnit && !importing()) {
                error(keywordRange(section, 9), "sema.sectionInProgram",
                      "only 'module' and 'lib' units have an interface; a program's declarations are all its own, so it has no sections");
            }
            flattenItems(section->items, section->isInterface, space, false, moduleUnit, out);
            continue;
        }
        if (auto declared = nodeCast<NamespaceDecl>(item)) {
            std::string inner = joinSpace(space, declared->name);
            for (size_t dot = inner.find('.'); dot != std::string::npos; dot = inner.find('.', dot + 1)) {
                namespaces_.insert({unitModule_, inner.substr(0, dot)});
            }
            namespaces_.insert({unitModule_, inner});
            flattenItems(declared->items, inInterface, inner, false, moduleUnit, out);
            continue;
        }
        out.push_back({item, inInterface, space});
    }
}

std::string Analyzer::dottedName(const Node* node)
{
    if (auto identifier = nodeCast<Identifier>(node)) {
        return identifier->name;
    }
    if (auto access = nodeCast<FieldAccess>(node)) {
        std::string prefix = dottedName(access->receiver);
        return prefix.empty() ? prefix : prefix + "." + access->field;
    }
    return "";
}

bool Analyzer::namespaceExists(const ModuleInfo* module, const std::string& space) const
{
    return space.empty() || namespaces_.count({module, space}) != 0;
}

void Analyzer::indexNames() const
{
    size_t list = 0;
    auto add = [&](const auto& declared, auto Declaration::* kind) {
        for (size_t& next = nameIndex_.read[list]; next < declared.size(); ++next) {
            Declaration declaration;
            declaration.*kind = declared[next].get();
            declaration.origin = &declared[next]->origin;
            auto& entries = nameIndex_.entries[declared[next]->name];
            auto after = std::find_if(entries.begin(), entries.end(), [&](const NameIndex::Entry& entry) { return entry.list > list; });
            entries.insert(after, {list, declaration});
        }
        ++list;
    };
    add(model_.records, &Declaration::record);
    add(model_.classes, &Declaration::classInfo);
    add(model_.enums, &Declaration::enumInfo);
    add(model_.namedTypes, &Declaration::named);
    add(model_.constants, &Declaration::constant);
    add(generics_, &Declaration::generic);
    add(model_.threadLocals, &Declaration::threadLocal);
    add(model_.executors, &Declaration::executor);
}

std::vector<Analyzer::Declaration> Analyzer::declarationsNamed(const std::string& name) const
{
    indexNames();
    std::vector<Declaration> found;
    if (auto known = nameIndex_.entries.find(name); known != nameIndex_.entries.end()) {
        for (const NameIndex::Entry& entry : known->second) {
            found.push_back(entry.declaration);
        }
    }
    return found;
}

bool Analyzer::seesModule(const ModuleInfo* module) const
{
    if (lookupCopy_ == nullptr || lookupModule_ == nullptr || module == lookupModule_) {
        return true;
    }
    const auto& seen = lookupModule_->dependencies;
    return std::any_of(seen.begin(), seen.end(), [&](const auto& each) { return each.first == module->name; });
}

const ModuleInfo* Analyzer::visibleModule(const std::string& name) const
{
    const ModuleInfo* module = model_.moduleNamed(name);
    return module != nullptr && seesModule(module) ? module : nullptr;
}

// The namespace a dotted prefix names, from where the code is: a `use` alias, one of
// the code's own namespaces (innermost first), or a module (the longest name that
// matches) and a namespace in it.
std::optional<Analyzer::SpaceTarget> Analyzer::resolveSpacePath(const std::string& path) const
{
    std::vector<std::string> parts = splitPath(path);
    for (const UseInfo& use : uses_) {
        if (use.module == lookupModule_ && !use.node->alias.empty() && use.node->alias == parts.front()) {
            SpaceTarget target{use.target.module, joinSpace(use.target.space, joinParts(parts, 1, parts.size()))};
            return namespaceExists(target.module, target.space) ? std::optional(target) : std::nullopt;
        }
    }
    for (const std::string& outer : spaceChain(space_)) {
        std::string candidate = joinSpace(outer, path);
        if (namespaces_.count({lookupModule_, candidate}) != 0) {
            return SpaceTarget{lookupModule_, candidate};
        }
    }
    for (size_t count = parts.size(); count > 0; --count) {
        if (const ModuleInfo* module = visibleModule(joinParts(parts, 0, count))) {
            SpaceTarget target{module, joinParts(parts, count, parts.size())};
            return namespaceExists(module, target.space) ? std::optional(target) : std::nullopt;
        }
    }
    return std::nullopt;
}

const Node* Analyzer::declarationNode(const Declaration& declared)
{
    return declared.record != nullptr      ? static_cast<const Node*>(declared.record->decl)
           : declared.classInfo != nullptr ? static_cast<const Node*>(declared.classInfo->decl)
           : declared.enumInfo != nullptr  ? static_cast<const Node*>(declared.enumInfo->decl)
           : declared.named != nullptr     ? static_cast<const Node*>(declared.named->decl)
           : declared.constant != nullptr  ? declared.constant->decl
           : declared.generic != nullptr   ? static_cast<const Node*>(declared.generic->decl)
           : declared.threadLocal != nullptr ? declared.threadLocal->decl
           : declared.executor != nullptr    ? declared.executor->decl
                                           : nullptr;
}

void Analyzer::noteName(const Node* name, const Declaration& declared)
{
    const Node* declaration = declarationNode(declared);
    if (declared) {
        checkPrivateUse(name->range, declared);
        noteSystemType(name, declared);
    }
    // In its own block a class's name means the copy that is being looked at.
    if (const GenericCopy* copy = declared ? declared.origin->copy : nullptr; copy != nullptr && copy->tree == declaration) {
        declaration = copy->pattern;
    }
    // A blank is an alias without a declaration of its own.
    if (declaration == nullptr && declared.named != nullptr && lookupCopy_ != nullptr) {
        for (const Node* param : lookupCopy_->block->params) {
            const bool isIt = static_cast<const GenericParam*>(param)->name == declared.named->name;
            declaration = isIt ? param : declaration;
        }
    }
    if (name->id != 0 && declaration != nullptr && lookupModule_ == nullptr && !importing()) {
        model_.nameDeclarations[name->id] = declaration;
    }
}

std::string Analyzer::qualifiedSpelling(const Declaration& declaration) const
{
    std::string name = declaration.record != nullptr      ? declaration.record->name
                       : declaration.classInfo != nullptr ? declaration.classInfo->name
                       : declaration.enumInfo != nullptr  ? declaration.enumInfo->name
                       : declaration.named != nullptr     ? declaration.named->name
                       : declaration.generic != nullptr   ? declaration.generic->name
                       : declaration.constant != nullptr  ? declaration.constant->name
                       : declaration.executor != nullptr  ? declaration.executor->name
                                                          : declaration.threadLocal->name;
    const Origin& origin = *declaration.origin;
    return joinSpace(joinSpace(origin.module != nullptr ? origin.module->name : std::string(), origin.space), name);
}

// What `name` (plain or dotted) means where the code is (design §11.5a). A plain name is
// looked for in the code's own namespace and those around it, then among the names a
// `use … { … }` line chose, then among the names `use x;` lines open together with
// imported modules' top levels. Two at the same step are ambiguous.
Analyzer::Declaration Analyzer::lookupName(const std::string& name, SourceRange range)
{
    size_t dot = name.rfind('.');
    if (dot != std::string::npos) {
        std::optional<SpaceTarget> target = resolveSpacePath(name.substr(0, dot));
        if (!target) {
            return {};
        }
        for (const Declaration& declaration : declarationsNamed(name.substr(dot + 1))) {
            if (declaration.origin->module == target->module && declaration.origin->space == target->space) {
                return declaration;
            }
        }
        return {};
    }
    if (lookupCopy_ != nullptr) {
        for (const auto& blank : lookupCopy_->blanks) {
            if (blank->name == name) {
                return {.named = blank.get(), .origin = &blank->origin};
            }
        }
        for (const auto& value : lookupCopy_->values) {
            if (value->name == name) {
                return {.constant = value.get(), .origin = &value->origin};
            }
        }
        if (const GenericType* generic = sameBlock(name)) {
            if (const GenericCopy* copy = knownCopy(generic->decl, lookupCopy_->arguments)) {
                return {.record = copy->record, .classInfo = copy->classInfo, .enumInfo = copy->enumInfo,
                        .origin = copy->record != nullptr      ? &copy->record->origin
                                  : copy->classInfo != nullptr ? &copy->classInfo->origin
                                                               : &copy->enumInfo->origin};
            }
        }
    }
    std::vector<Declaration> all = declarationsNamed(name);
    if (all.empty()) {
        return {};
    }
    for (const std::string& space : spaceChain(space_)) {
        for (const Declaration& declaration : all) {
            if (declaration.origin->module == lookupModule_ && declaration.origin->space == space) {
                return declaration;
            }
        }
    }
    // An imported module's code sees the compiled unit's top level as before: that's
    // where the built-in declarations made on first use (IoError, TraceStep …) live.
    if (lookupModule_ != nullptr) {
        for (const Declaration& declaration : all) {
            // Its generic blocks see only those: not what this unit happens to have by the name.
            const Node* node = declarationNode(declaration);
            const bool isMade = declaration.origin->copy == nullptr && (node == nullptr || node->id >= SemanticModel::kFirstModuleId);
            if (declaration.origin->module == nullptr && declaration.origin->space.empty() && (lookupCopy_ == nullptr || isMade)) {
                return declaration;
            }
        }
    }
    std::vector<Declaration> found;
    auto add = [&](const Declaration& declaration) {
        for (const Declaration& seen : found) {
            if (seen.origin == declaration.origin) {
                return;
            }
        }
        found.push_back(declaration);
    };
    auto pick = [&]() -> Declaration {
        if (found.size() > 1 && range.begin != range.end && lookupModule_ == nullptr) {
            std::string first = qualifiedSpelling(found[0]);
            std::string second = qualifiedSpelling(found[1]);
            error(range, "sema.ambiguousName",
                  "'" + name + "' is declared in both '" + first.substr(0, first.size() - name.size() - 1) + "' and '" +
                      second.substr(0, second.size() - name.size() - 1) + "'; write '" + first + "' or '" + second + "'");
        }
        return found.empty() ? Declaration{} : found.front();
    };
    auto matches = [](const Declaration& declaration, const SpaceTarget& target) {
        return declaration.origin->module == target.module && declaration.origin->space == target.space;
    };
    for (const UseInfo& use : uses_) {
        const std::vector<std::string>& names = use.node->names;
        if (use.module == lookupModule_ && use.node->selective && std::find(names.begin(), names.end(), name) != names.end()) {
            for (const Declaration& declaration : all) {
                if (matches(declaration, use.target)) {
                    add(declaration);
                }
            }
        }
    }
    if (!found.empty()) {
        return pick();
    }
    for (const UseInfo& use : uses_) {
        if (use.module == lookupModule_ && !use.node->selective && use.node->alias.empty()) {
            for (const Declaration& declaration : all) {
                if (matches(declaration, use.target)) {
                    add(declaration);
                }
            }
        }
    }
    for (const Declaration& declaration : all) {
        const ModuleInfo* module = declaration.origin->module;
        if (module != nullptr && module != lookupModule_ && declaration.origin->space.empty() && seesModule(module)) {
            add(declaration);
        }
    }
    return pick();
}

// The unit's `use` lines: each path must name a namespace. Runs once the namespaces are
// known and before anything is declared, since declaring resolves types. An interface file has its
// module's when it has generic blocks; one that opens what the interface leaves out opens nothing.
void Analyzer::resolveUses(const Unit* unit)
{
    for (const Use* use : unit->uses) {
        std::optional<SpaceTarget> target;
        if (namespaces_.count({unitModule_, use->path}) != 0) {
            target = SpaceTarget{unitModule_, use->path};
        }
        std::vector<std::string> parts = splitPath(use->path);
        for (size_t count = parts.size(); !target && count > 0; --count) {
            if (const ModuleInfo* module = model_.moduleNamed(joinParts(parts, 0, count))) {
                std::string space = joinParts(parts, count, parts.size());
                if (namespaceExists(module, space)) {
                    target = SpaceTarget{module, space};
                }
                break;
            }
        }
        if (!target && importing()) {
            continue;
        }
        if (!target) {
            bool fromModule = false;
            for (size_t count = parts.size(); !fromModule && count > 0; --count) {
                fromModule = model_.moduleNamed(joinParts(parts, 0, count)) != nullptr;
            }
            error(use->pathRange, "sema.unknownNamespace",
                  "no namespace '" + use->path + "': a 'use' path starts with an imported module or one of this unit's namespaces" +
                      (fromModule ? std::string()
                                  : "; did you mean 'import " + use->path + "'? ('import' brings a module in; 'use' only shortens names)"));
            continue;
        }
        if (!use->alias.empty()) {
            for (const UseInfo& other : uses_) {
                if (other.module == unitModule_ && other.node->alias == use->alias) {
                    error(use->aliasRange, "sema.redeclared", "'" + use->alias + "' already names a namespace");
                }
            }
        }
        uses_.push_back({use, *target, unitModule_});
    }
}

// Each name a `use … { … }` line chooses must be in its namespace.
void Analyzer::checkUseNames()
{
    for (const UseInfo& use : uses_) {
        if (use.module != nullptr) {
            continue;
        }
        std::vector<const Node*>& declarations = model_.useDeclarations[use.node->id];
        for (size_t i = 0; i < use.node->names.size(); ++i) {
            bool present = false;
            declarations.push_back(nullptr);
            for (const Declaration& declaration : declarationsNamed(use.node->names[i])) {
                if (!present && declaration.origin->module == use.target.module && declaration.origin->space == use.target.space) {
                    present = true;
                    declarations.back() = declarationNode(declaration);
                }
            }
            if (!present) {
                error(use.node->nameRanges[i], "sema.unknownMember", "namespace '" + use.node->path + "' has no '" + use.node->names[i] + "'");
            }
        }
    }
}

bool Analyzer::declaredHere(const std::string& name) const
{
    for (const Declaration& declaration : declarationsNamed(name)) {
        if (declaration.origin->module == unitModule_ && declaration.origin->space == space_) {
            return true;
        }
    }
    return types_.builtin(name) != nullptr || name == unitProgram_->name;
}

void Analyzer::readUnbuildable(ClassInfo* info, const ClassDecl* decl)
{
    std::stringstream entries(stringAttribute(decl, "unbuildable"));
    for (std::string entry; std::getline(entries, entry, ';');) {
        // No fields: the class is abstract.
        const size_t space = entry.find(' ');
        info->unbuildable[entry.substr(0, space)] = space != std::string::npos ? entry.substr(space + 1) : "";
    }
}

// Importers see none of a module's private subclasses, but an object or a class value they're given can be one.
void Analyzer::describeHiddenSubclasses()
{
    for (const auto& info : model_.classes) {
        if (info->isProtocol || info->origin.module != nullptr || !info->origin.exported) {
            continue;
        }
        HiddenSubclasses& hidden = info->hidden;
        for (const ClassInfo* below : info->withSubclasses()) {
            if (below->origin.exported) {
                continue;
            }
            hidden.any = true;
            for (const auto& [selector, message] : below->methods) {
                if (info->lookup(selector) != nullptr) {
                    hidden.messages.insert(selector);
                }
            }
            for (const auto& [selector, message] : below->classMethods) {
                const MessageInfo* above = info->lookupClassSide(selector);
                if (above == nullptr || above->self == nullptr) {
                    continue;
                }
                hidden.classMessages.insert(selector);
                if (message->self == nullptr || !sameSignature(message, above)) {
                    hidden.refused.insert({selector, {below->name, ""}});
                }
            }
            if (below->isAbstract()) {
                continue;
            }
            for (const auto& [selector, missing] : below->unbuildable) {
                if (info->lookupClassSide(selector) != nullptr) {
                    hidden.refused.insert({selector, {below->name, missing}});
                }
            }
            std::string missing;
            for (const FieldInfo& field : below->fields) {
                if (field.required && field.index >= info->fields.size()) {
                    missing += (missing.empty() ? "" : ", ") + field.name;
                }
            }
            if (below->fields.size() > kMaxConstructorFields) {
                missing = std::to_string(below->fields.size()) + " fields";
            }
            if (!missing.empty()) {
                hidden.refused.insert({"*", {below->name, missing}});
            }
        }
    }
}

void Analyzer::readHiddenSubclasses(ClassInfo* info, const ClassDecl* decl)
{
    HiddenSubclasses& hidden = info->hidden;
    if (hasAttribute(decl, "subclassed")) {
        hidden.any = true;
        // The instance messages overridden, then the class-side ones.
        std::stringstream sides(stringAttribute(decl, "subclassed"));
        for (std::set<std::string>* side : {&hidden.messages, &hidden.classMessages}) {
            std::string selectors;
            std::getline(sides, selectors, ';');
            std::stringstream words(selectors);
            for (std::string selector; words >> selector;) {
                side->insert(selector);
            }
        }
    }
    std::stringstream entries(stringAttribute(decl, "unsendable"));
    for (std::string entry; std::getline(entries, entry, ';');) {
        std::stringstream words(entry);
        std::string selector;
        HiddenSubclasses::Refusal refusal;
        words >> selector >> refusal.className >> std::ws;
        std::getline(words, refusal.missing);
        if (!refusal.className.empty()) {
            hidden.refused[selector] = refusal;
        }
    }
}

void Analyzer::readReceiverUses(MessageInfo* message, const MessageDecl* decl)
{
    std::stringstream uses(stringAttribute(decl, "receiver"));
    for (std::string use; std::getline(uses, use, ';');) {
        std::stringstream words(use);
        std::string word;
        words >> word;
        if (word == "value") {
            message->selfAsValue = true;
        }
        else if (word == "sends") {
            while (words >> word) {
                message->selfSends.push_back(word);
            }
        }
        else if (word == "builds" && message->owner != nullptr) {
            std::vector<const FieldInfo*>& given = message->selfBuilds.emplace_back();
            while (words >> word) {
                if (const FieldInfo* field = message->owner->field(word)) {
                    given.push_back(field);
                }
            }
        }
    }
}

void Analyzer::applyInterfaceAttributes(MessageInfo* message, const MessageDecl* decl)
{
    message->imported = true;
    message->isPrivate = message->isPrivate || hasAttribute(decl, "private");
    message->paramEscapes.assign(message->params.size(), false);
    message->paramHeld.assign(message->params.size(), false);
    // Most have none, and importing makes thousands of them.
    if (decl->attributes.empty()) {
        return;
    }
    std::stringstream keeps(stringAttribute(decl, "keeps"));
    std::string name;
    while (keeps >> name) {
        if (name == "self") {
            message->selfEscapes = true;
        }
        for (size_t i = 0; i < message->params.size(); ++i) {
            if (message->params[i]->name == name) {
                message->paramEscapes[i] = true;
            }
        }
    }
    std::stringstream holds(stringAttribute(decl, "holds"));
    while (holds >> name) {
        for (size_t i = 0; i < message->params.size(); ++i) {
            if (message->params[i]->name == name) {
                message->paramHeld[i] = true;
            }
        }
    }
    readReceiverUses(message, decl);
    // A contract its module compiled for other modules to run (design §5.6 item 3, decision 6).
    std::stringstream contract(stringAttribute(decl, "contract"));
    while (contract >> name) {
        message->exportedPre = message->exportedPre || name == "pre";
        message->exportedPost = message->exportedPost || name == "post";
        message->contractFails = message->contractFails || name == "fails";
    }
    std::stringstream frame(stringAttribute(decl, "contractFrame"));
    if (frame >> message->frameSize >> message->frameAlign) {
        message->frameAlign = std::max<uint64_t>(message->frameAlign, 1);
    }
    else {
        message->frameSize = 0;
        message->frameAlign = 1;
    }
}

// ---------------------------------------------------------------------------
// exports

bool Analyzer::isInterfaceType(const Type* type) const
{
    type = canonical(type);
    if (type == nullptr || type->kind == TypeKind::error) {
        return true;
    }
    if (isTuple(type)) {
        for (const FieldInfo& field : type->record->fields) {
            if (!isInterfaceType(field.type)) {
                return false;
            }
        }
        return true;
    }
    if (const GenericCopy* copy = copyOf(type); copy != nullptr && copy->isShared) {
        return true;
    }
    switch (type->kind) {
    case TypeKind::record:
        return type->record->origin.module != nullptr || type->record->origin.exported ||
               type->record == model_.interruptFrameRecord.get() || type->record == model_.contractFailureRecord.get() ||
               type->record == model_.traceStepRecord.get();
    case TypeKind::classType:
        return type->classInfo->origin.module != nullptr || type->classInfo->origin.exported || type->classInfo == model_.fieldMetaClass ||
               type->classInfo == model_.messageMetaClass || type->classInfo == model_.fileClass ||
               type->classInfo == model_.threadOptionsClass || type->classInfo == model_.nativeThreadClass;
    case TypeKind::enumType:
    case TypeKind::payloadEnum:
        return type->enumInfo->origin.module != nullptr || type->enumInfo->origin.exported || type->enumInfo->isBuiltin();
    case TypeKind::stringView:
    case TypeKind::metaInfo:
        return false;
    case TypeKind::block:
        for (const Type* param : type->params) {
            if (!isInterfaceType(param)) {
                return false;
            }
        }
        return isInterfaceType(type->result);
    default:
        break;
    }
    if (type->distinctOf != nullptr || isSubrange(type) || isOpaque(type)) {
        for (const auto& named : model_.namedTypes) {
            if (named->type == type) {
                return named->origin.module != nullptr || named->origin.exported;
            }
        }
        if (isSubrange(type) && !isInterfaceType(type->inner)) {
            return false;
        }
    }
    return (type->inner == nullptr || isInterfaceType(type->inner)) && (type->key == nullptr || isInterfaceType(type->key));
}

namespace {

// A generic record or enum, filled in, that a value of `type` may hold; null when there's none.
const GenericCopy* filledInValue(const Type* type)
{
    std::unordered_set<const Type*> seen;
    std::vector<const Type*> pending{type};
    while (!pending.empty()) {
        const Type* next = canonical(pending.back());
        pending.pop_back();
        if (next == nullptr || !seen.insert(next).second) {
            continue;
        }
        if (const GenericCopy* copy = copyOf(next); copy != nullptr && copy->classInfo == nullptr) {
            return copy;
        }
        pending.insert(pending.end(), {next->inner, next->key});
        if (next->kind == TypeKind::record) {
            for (const FieldInfo& field : next->record->fields) {
                pending.push_back(field.type);
            }
        }
        if (next->kind == TypeKind::payloadEnum) {
            for (const EnumMemberInfo& member : next->enumInfo->members) {
                pending.push_back(member.payload);
            }
        }
    }
    return nullptr;
}

}

void Analyzer::checkExports(const Unit* unit)
{
    if (unit->unitKind != UnitKind::module && unit->unitKind != UnitKind::library) {
        return;
    }
    auto require = [&](const Type* type, SourceRange range, const std::string& what) {
        const GenericCopy* filledIn = filledInPart(type, false);
        if (filledIn != nullptr && options_.bobDll) {
            error(range, "sema.privateInInterface",
                  what + " uses '" + filledIn->name() + "', and a generic class that's filled in can't cross a DLL: each side would have a class of its own; "
                         "use a protocol there, or build this module as a static library");
            return;
        }
        filledIn = filledIn != nullptr ? filledIn : filledInPart(type, true);
        if (filledIn != nullptr && !filledIn->isShared && filledIn->isExported) {
            if (const std::string met = privatelyMet(filledIn); !met.empty()) {
                error(range, "sema.privateInInterface",
                      what + " uses '" + filledIn->name() + "', which needs " + met + " from an 'extends' that isn't in the interface section; move it there, "
                             "or keep this declaration in 'implementation'");
                return;
            }
            for (const GenericArgument& argument : filledIn->arguments) {
                if (!isInterfaceType(argument.type)) {
                    type = argument.type;   // what's to be moved
                    break;
                }
            }
        }
        if (!isInterfaceType(type)) {
            error(range, "sema.privateInInterface",
                  what + " uses '" + typeName(type) + "', which isn't in the interface section; move it there or keep this declaration in 'implementation'");
        }
    };
    auto checkMessage = [&](const MessageInfo* message, const std::string& owner) {
        if (message == nullptr || message->decl == nullptr) {
            return;
        }
        for (const LocalInfo* param : message->params) {
            require(param->type, message->decl->selectorRange, owner + "'" + message->selector + "'");
        }
        require(message->returnType, message->decl->selectorRange, owner + "'" + message->selector + "'");
        if (const ExecutorInfo* executor = message->executor; executor != nullptr && executor->origin.module == nullptr && !executor->origin.exported) {
            error(message->decl->selectorRange, "sema.privateInInterface",
                  owner + "'" + message->selector + "' runs on '" + executor->name + "', which isn't in the interface section; declare it there");
        }
        // Interfaces write what a message fails with (design §5.6 item 4).
        for (const Type* failure : {message->failureType, message->slotFailureType}) {
            if (failure != nullptr) {
                require(failure, message->decl->selectorRange, "the failure of " + owner + "'" + message->selector + "'");
            }
        }
    };
    for (const auto& record : model_.records) {
        if (record->origin.exported) {
            for (const FieldInfo& field : record->fields) {
                require(field.type, field.decl != nullptr ? field.decl->nameRange : record->decl->nameRange, "the field '" + field.name + "'");
            }
        }
    }
    for (const auto& info : model_.enums) {
        if (info->origin.exported && info->origin.module == nullptr) {
            for (const EnumMemberInfo& member : info->members) {
                if (member.payload != nullptr) {
                    require(member.payload, member.decl->nameRange, "the member '" + member.name + "'");
                }
            }
        }
    }
    for (const auto& info : model_.classes) {
        if (!info->origin.exported) {
            continue;
        }
        if (info->superclass != nullptr) {
            require(info->superclass->type, info->decl->nameRange, "'" + info->name + "'");
        }
        for (const ClassInfo* protocol : info->protocols) {
            require(protocol->type, info->decl->nameRange, "'" + info->name + "'");
        }
        if (const ExecutorInfo* executor = info->executor; executor != nullptr && executor->origin.module == nullptr && !executor->origin.exported) {
            error(info->decl->nameRange, "sema.privateInInterface",
                  "'" + info->name + "' runs on '" + executor->name + "', which isn't in the interface section; declare it there");
            continue;
        }
        for (const FieldInfo& field : info->fields) {
            if (field.owner == info.get()) {
                // Importers need the whole layout, private fields included.
                require(field.type, field.decl->nameRange, "the field '" + field.name + "'");
            }
        }
        for (const auto& message : model_.messages) {
            if (message->owner == info.get() && !message->isGenerated() && message.get() != info->initializer) {
                checkMessage(message.get(), "'" + info->name + " ");
            }
        }
    }
    for (const auto& named : model_.namedTypes) {
        if (named->origin.exported && named->type != nullptr) {
            const Type* base = isSubrange(named->type) ? named->type->inner : named->type->distinctOf;
            if (base != nullptr || named->isAlias) {
                require(named->isAlias ? named->type : base, named->decl->nameRange, "the type '" + named->name + "'");
            }
        }
    }
    for (const auto& constant : model_.constants) {
        if (!constant->origin.exported || constant->type == nullptr) {
            continue;
        }
        require(constant->type, constant->nameRange, "the constant '" + constant->name + "'");
        // The interface would have to spell its value out, and an expression has no `of:` for types.
        if (const GenericCopy* filledIn = filledInValue(constant->type)) {
            error(constant->nameRange, "sema.privateInInterface",
                  "an exported constant can't hold a generic record or enum that's filled in ('" + filledIn->name() + "') yet; keep '" + constant->name +
                      "' in 'implementation', or answer it from a message");
            continue;
        }
        std::function<bool(const Type*)> writable = [&](const Type* type) -> bool {
            type = canonical(type);
            if (type->kind == TypeKind::dictionary || type->kind == TypeKind::hashtable) {
                return false;
            }
            return type->inner == nullptr || writable(type->inner);
        };
        if (!writable(constant->type)) {
            error(constant->nameRange, "sema.privateInInterface",
                  "an exported constant can't hold a dictionary or hashtable yet; keep '" + constant->name + "' in 'implementation'");
        }
    }
    for (const auto& extension : model_.extensions) {
        for (const MessageInfo* message : extension->messageList) {
            if (message->origin.exported) {
                require(extension->type, message->decl->selectorRange, "the extension message '" + message->selector + "'");
                checkMessage(message, "'" + typeName(extension->type) + " ");
            }
        }
    }
    for (const MessageInfo* message : model_.program.messages) {
        if (message->origin.exported) {
            checkMessage(message, "'" + model_.program.name + " ");
        }
    }
}

}

namespace bob::sema {

bool versionSatisfies(const std::string& available, const std::string& requested)
{
    if (requested.empty()) {
        return true;
    }
    std::vector<int> have = detail::versionParts(available);
    std::vector<int> want = detail::versionParts(requested);
    if (have[0] != want[0]) {
        return false;
    }
    return std::make_pair(have[1], have[2]) >= std::make_pair(want[1], want[2]);
}

}
