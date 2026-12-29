#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bob::driver {

// What `bobc --make` keeps of a program's last compile, beside its object (docs/building.md "Make mode"): what the
// object was compiled from, so that a build that changes none of it only links.
struct ProgramRecord {
    struct Module {
        std::string name;
        std::string version;
        std::string fingerprint;
        std::string dll;
    };

    std::string built;   // driver::moduleStamp
    std::string source;
    int64_t edited = 0;  // the source's time
    bool sharesRuntime = false;
    std::vector<std::string> links;
    // Modules whose code its compile-time code ran (SemanticModel::modulesRun).
    std::vector<std::string> runs;
    std::vector<Module> modules;
};

std::string programObjectPath(const std::string& directory, const std::string& outputPath);
std::string programRecordPath(const std::string& directory, const std::string& outputPath);

std::optional<ProgramRecord> parseProgramRecord(const std::string& text);
std::string formatProgramRecord(const ProgramRecord& record);

}
