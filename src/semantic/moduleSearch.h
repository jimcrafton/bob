#pragma once

#include "target.h"

#include <optional>
#include <string>
#include <vector>

// Which file an `import` means, platform folders included (docs/semantics.md "Platform folders"). The analyzer, make
// mode and the tools all ask here.
namespace bob::sema {

// What decides between platform folders. A freestanding or UEFI program has no system: `Target os` is `none`.
struct ModulePlatform {
    TargetSystem system = TargetSystem::windows;
    bool hasSystem = true;
};

enum class ModuleFiles {
    interfaces,           // `name.bobi`
    sourcesOrInterfaces,  // `name.bob`, else `name.bobi`
};

struct FoundModule {
    std::string path;    // empty: not found
    std::string rival;   // the same module in a folder that's no less specific: neither can be taken
};

// The folders are searched in order, each with its platform folders first.
FoundModule findModule(const std::string& name, const std::vector<std::string>& folders, const ModulePlatform& platform, ModuleFiles files);
// "'clipboard' is in … and in …, and neither …", for a module with a rival.
std::string rivalText(const std::string& name, const FoundModule& found, const ModulePlatform& platform);
// "there's no 'clipboard' for linux; found it for windows", or empty when no other platform has it.
std::string otherPlatformsText(const std::string& name, const std::vector<std::string>& folders, const ModulePlatform& platform);

// Where a file in `folder` looks first: the folder, or for one in a platform folder what holds `platform`, then the folder.
std::vector<std::string> importFolders(const std::string& folder);
// `platform/windows`, `platform/linux/x64`; empty when the file isn't in a platform folder.
std::string platformPartOf(const std::string& file);
// The system a file is for, by its platform folder, else `otherwise`. For tools, which have no `--target=`.
TargetSystem systemOfFile(const std::string& file, TargetSystem otherwise);
// How specific the file's folder is for the platform, 0 the most; empty when it's for another one.
std::optional<int> platformRank(const std::string& file, const ModulePlatform& platform);

}
