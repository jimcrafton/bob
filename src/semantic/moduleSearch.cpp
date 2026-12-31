#include "moduleSearch.h"

#include "source/pathText.h"

#include <algorithm>
#include <iterator>

namespace bob::sema {

namespace {

namespace fs = std::filesystem;

constexpr const char* familyNames[] = {"apple", "unix"};

template <size_t count>
bool isOneOf(const std::string& name, const char* const (&names)[count])
{
    return std::find(std::begin(names), std::end(names), name) != std::end(names);
}

// The parts of `platform/<name>` or `platform/<os>/<architecture>`.
struct PlatformFolder {
    fs::path holder;            // what holds `platform`
    std::string name;           // an os, a family or an architecture
    std::string architecture;   // only below an os
};

std::optional<PlatformFolder> splitFolder(const fs::path& folder)
{
    const std::string last = utf8FromPath(folder.filename());
    const fs::path above = folder.parent_path();
    if (above.filename() == "platform" && (isOneOf(last, targetOsNames) || isOneOf(last, familyNames) || isOneOf(last, targetArchitectureNames))) {
        return PlatformFolder{above.parent_path(), last, ""};
    }
    const std::string os = utf8FromPath(above.filename());
    if (isOneOf(last, targetArchitectureNames) && isOneOf(os, targetOsNames) && above.parent_path().filename() == "platform") {
        return PlatformFolder{above.parent_path().parent_path(), os, last};
    }
    return std::nullopt;
}

std::optional<PlatformFolder> platformFolder(const std::string& folder)
{
    fs::path path = (pathFromUtf8(folder.empty() ? "." : folder) / "").lexically_normal().parent_path();
    std::optional<PlatformFolder> split = splitFolder(path);
    if (!split && path.is_relative()) {
        std::error_code failed;
        path = (fs::absolute(path.empty() ? fs::path(".") : path, failed) / "").lexically_normal().parent_path();
        split = failed ? std::nullopt : splitFolder(path);
    }
    return split;
}

std::string folderOf(const std::string& file)
{
    return utf8FromPath(pathFromUtf8(file).parent_path());
}

std::string osName(const ModulePlatform& platform)
{
    return platform.hasSystem ? targetName(platform.system) : "none";
}

const char* architectureName(const ModulePlatform& platform)
{
    return isX64(platform.system) ? "x64" : "arm64";
}

// The os and its families, the most specific first.
std::vector<std::string> systemFolders(const ModulePlatform& platform)
{
    std::vector<std::string> names = {osName(platform)};
    if (platform.hasSystem && platform.system == TargetSystem::macos) {
        names.push_back("apple");
    }
    if (platform.hasSystem && platform.system != TargetSystem::windows) {
        names.push_back("unix");
    }
    return names;
}

std::string fileIn(const fs::path& folder, const std::string& name, ModuleFiles files)
{
    for (const char* extension : {".bob", ".bobi"}) {
        if (files == ModuleFiles::interfaces && std::string_view(extension) == ".bob") {
            continue;
        }
        const fs::path file = folder / pathFromUtf8(name + extension);
        if (fileExists(file)) {
            return utf8FromPath(file);
        }
    }
    return {};
}

bool isFolder(const fs::path& path)
{
    std::error_code failed;
    return fs::is_directory(path, failed);
}

}

FoundModule findModule(const std::string& name, const std::vector<std::string>& folders, const ModulePlatform& platform, ModuleFiles files)
{
    const std::string architecture = architectureName(platform);
    for (const std::string& folder : folders) {
        const fs::path plain = pathFromUtf8(folder);
        const fs::path platforms = plain / "platform";
        if (isFolder(platforms)) {
            if (std::string file = fileIn(platforms / osName(platform) / architecture, name, files); !file.empty()) {
                return {file, ""};
            }
            std::string bySystem;
            for (const std::string& each : systemFolders(platform)) {
                bySystem = bySystem.empty() ? fileIn(platforms / each, name, files) : bySystem;
            }
            const std::string byArchitecture = fileIn(platforms / architecture, name, files);
            if (!bySystem.empty()) {
                return {bySystem, byArchitecture};
            }
            if (!byArchitecture.empty()) {
                return {byArchitecture, ""};
            }
        }
        if (std::string file = fileIn(plain, name, files); !file.empty()) {
            return {file, ""};
        }
    }
    return {};
}

std::string rivalText(const std::string& name, const FoundModule& found, const ModulePlatform& platform)
{
    return "'" + name + "' is in both '" + found.path + "' and '" + found.rival + "', and neither folder is more specific; put the one to use in platform/" +
           osName(platform) + "/" + architectureName(platform);
}

std::string otherPlatformsText(const std::string& name, const std::vector<std::string>& folders, const ModulePlatform& platform)
{
    if (!findModule(name, folders, platform, ModuleFiles::sourcesOrInterfaces).path.empty()) {
        return {};   // it's there for this one, only not compiled
    }
    std::vector<std::string> found;
    bool namesArchitecture = false;
    const auto look = [&](const fs::path& in, const std::string& label, bool isByArchitecture) {
        if (!fileIn(in, name, ModuleFiles::sourcesOrInterfaces).empty() && std::find(found.begin(), found.end(), label) == found.end()) {
            found.push_back(label);
            namesArchitecture = namesArchitecture || isByArchitecture;
        }
    };
    for (const std::string& folder : folders) {
        const fs::path platforms = pathFromUtf8(folder) / "platform";
        if (!isFolder(platforms)) {
            continue;
        }
        for (const std::string os : targetOsNames) {
            const std::string label = os == "none" ? "freestanding programs" : os;
            look(platforms / os, label, false);
            for (const std::string architecture : targetArchitectureNames) {
                look(platforms / os / architecture, label + " on " + architecture, true);
            }
        }
        for (const char* family : familyNames) {
            look(platforms / family, family, false);
        }
        for (const char* architecture : targetArchitectureNames) {
            look(platforms / architecture, architecture, true);
        }
    }
    if (found.empty()) {
        return {};
    }
    std::string text = "there's no '" + name + "' for " + (platform.hasSystem ? osName(platform) : "freestanding programs");
    text += namesArchitecture ? std::string(" on ") + architectureName(platform) : "";
    text += "; found it for ";
    for (size_t i = 0; i < found.size(); ++i) {
        text += (i == 0 ? "" : i + 1 == found.size() ? " and " : ", ") + found[i];
    }
    return text;
}

std::vector<std::string> importFolders(const std::string& folder)
{
    const std::optional<PlatformFolder> split = platformFolder(folder);
    if (!split) {
        return {folder};
    }
    return {split->holder.empty() ? "." : utf8FromPath(split->holder), folder};
}

std::string platformPartOf(const std::string& file)
{
    const std::optional<PlatformFolder> split = platformFolder(folderOf(file));
    return !split ? std::string() : "platform/" + split->name + (split->architecture.empty() ? "" : "/" + split->architecture);
}

TargetSystem systemOfFile(const std::string& file, TargetSystem otherwise)
{
    for (TargetSystem system : {otherwise, TargetSystem::windows, TargetSystem::linuxGnu, TargetSystem::macos}) {
        if (platformRank(file, {system})) {
            return system;
        }
    }
    return otherwise;
}

std::optional<int> platformRank(const std::string& file, const ModulePlatform& platform)
{
    const std::optional<PlatformFolder> split = platformFolder(folderOf(file));
    if (!split) {
        return 5;
    }
    const std::string architecture = architectureName(platform);
    if (!split->architecture.empty()) {
        return split->name == osName(platform) && split->architecture == architecture ? std::optional(0) : std::nullopt;
    }
    const std::vector<std::string> names = systemFolders(platform);
    const auto at = std::find(names.begin(), names.end(), split->name);
    if (at != names.end()) {
        return 1 + static_cast<int>(at - names.begin());
    }
    return split->name == architecture ? std::optional(4) : std::nullopt;
}

}
