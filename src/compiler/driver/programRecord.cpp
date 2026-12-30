#include "driver/programRecord.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/Path.h>

namespace bob::driver {

namespace {

constexpr const char* firstLine = "bob program record 1";

std::string beside(const std::string& directory, const std::string& outputPath, const char* extension)
{
    llvm::SmallString<260> path(directory);
    llvm::sys::path::append(path, llvm::sys::path::stem(outputPath) + extension);
    return std::string(path);
}

std::string joinedWords(const std::vector<std::string>& words)
{
    std::string text;
    for (const std::string& word : words) {
        text += (text.empty() ? "" : " ") + word;
    }
    return text;
}

std::vector<std::string> splitWords(llvm::StringRef text)
{
    llvm::SmallVector<llvm::StringRef> words;
    text.split(words, ' ', -1, false);
    std::vector<std::string> result;
    for (llvm::StringRef word : words) {
        result.push_back(word.str());
    }
    return result;
}

}

std::string programObjectPath(const std::string& directory, const std::string& outputPath)
{
    return beside(directory, outputPath, ".bobp.obj");
}

std::string programRecordPath(const std::string& directory, const std::string& outputPath)
{
    return beside(directory, outputPath, ".bobp");
}

// A line for each thing: its name, then its values, with tabs between.
std::string formatProgramRecord(const ProgramRecord& record)
{
    std::string text = std::string(firstLine) + "\n";
    text += "built\t" + record.built + "\n";
    text += "source\t" + record.source + "\n";
    text += "edited\t" + std::to_string(record.edited) + "\n";
    text += std::string("runtime\t") + (record.sharesRuntime ? "shared" : "own") + "\n";
    text += "links\t" + joinedWords(record.links) + "\n";
    text += "runs\t" + joinedWords(record.runs) + "\n";
    for (const ProgramRecord::Module& module : record.modules) {
        text += "module\t" + module.name + "\t" + module.version + "\t" + module.fingerprint + "\t" + module.dll + "\n";
    }
    return text + "end\n";
}

std::optional<ProgramRecord> parseProgramRecord(const std::string& text)
{
    ProgramRecord record;
    llvm::StringRef rest(text);
    llvm::StringRef line;
    std::tie(line, rest) = rest.split('\n');
    if (line != firstLine) {
        return std::nullopt;
    }
    while (!rest.empty()) {
        std::tie(line, rest) = rest.split('\n');
        const auto [key, value] = line.split('\t');
        if (key == "end") {
            return record;
        }
        if (key == "built") {
            record.built = value.str();
        }
        else if (key == "source") {
            record.source = value.str();
        }
        else if (key == "edited") {
            if (value.getAsInteger(10, record.edited)) {
                return std::nullopt;
            }
        }
        else if (key == "runtime") {
            record.sharesRuntime = value == "shared";
        }
        else if (key == "links") {
            record.links = splitWords(value);
        }
        else if (key == "runs") {
            record.runs = splitWords(value);
        }
        else if (key == "module") {
            llvm::SmallVector<llvm::StringRef> parts;
            value.split(parts, '\t');
            if (parts.size() != 4) {
                return std::nullopt;
            }
            record.modules.push_back({parts[0].str(), parts[1].str(), parts[2].str(), parts[3].str()});
        }
    }
    return std::nullopt;   // cut short
}

}
