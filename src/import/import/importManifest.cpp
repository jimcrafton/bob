#include "import/importManifest.h"

#include <sstream>

namespace bob::import {

namespace {

std::string trim(const std::string& text)
{
    size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos) {
        return {};
    }
    size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

std::vector<std::string> commaSeparated(const std::string& text)
{
    std::vector<std::string> parts;
    std::istringstream stream(text);
    std::string part;
    while (std::getline(stream, part, ',')) {
        part = trim(part);
        if (!part.empty()) {
            parts.push_back(part);
        }
    }
    return parts;
}

}

ImportManifest parseManifest(const std::string& text, std::vector<ManifestProblem>& problems)
{
    ImportManifest manifest;
    std::istringstream lines(text);
    std::string raw;
    int number = 0;
    while (std::getline(lines, raw)) {
        ++number;
        size_t hash = raw.find('#');
        std::string line = trim(hash == std::string::npos ? raw : raw.substr(0, hash));
        if (line.empty()) {
            continue;
        }
        size_t space = line.find_first_of(" \t");
        std::string keyword = line.substr(0, space);
        std::string value = space == std::string::npos ? std::string() : trim(line.substr(space));
        auto problem = [&](const std::string& message) { problems.push_back({number, message}); };
        if (value.empty()) {
            problem("'" + keyword + "' needs a value");
            continue;
        }
        if (keyword == "module") {
            size_t comma = value.find(',');
            manifest.module = trim(value.substr(0, comma));
            if (comma != std::string::npos) {
                manifest.version = trim(value.substr(comma + 1));
            }
        }
        else if (keyword == "header") {
            manifest.headers.push_back(value);
        }
        else if (keyword == "metadata") {
            manifest.metadata = value;
        }
        else if (keyword == "define") {
            manifest.defines.push_back(value);
        }
        else if (keyword == "argument") {
            manifest.arguments.push_back(value);
        }
        else if (keyword == "library") {
            manifest.libraries.push_back({value, {}, {}, {}});
        }
        else if (keyword == "function") {
            if (manifest.libraries.empty()) {
                problem("'function " + value + "' comes before any 'library': say which DLL it's in first");
                continue;
            }
            size_t nameEnd = value.find_first_of(" \t");
            if (nameEnd == std::string::npos) {
                manifest.libraries.back().functions.push_back(value);
                continue;
            }
            std::string name = value.substr(0, nameEnd);
            std::string rest = trim(value.substr(nameEnd));
            std::vector<std::string> interfaces;
            if (rest.compare(0, 6, "makes ") == 0 || rest.compare(0, 6, "makes\t") == 0) {
                interfaces = commaSeparated(rest.substr(6));
            }
            bool owned = rest == "owned";
            if (interfaces.empty() && !owned) {
                problem("'" + rest + "' after 'function " + name + "': only 'owned', or 'makes' and the COM interfaces it makes, can follow the name");
                continue;
            }
            if (name.find('*') != std::string::npos) {
                problem(std::string(owned ? "'owned'" : "'makes'") + " needs one function's name, not the pattern '" + name + "'");
                continue;
            }
            manifest.libraries.back().functions.push_back(name);
            if (owned) {
                manifest.libraries.back().owned.push_back(name);
            }
            else {
                manifest.libraries.back().factories.push_back({name, interfaces});
            }
        }
        else if (keyword == "constant") {
            manifest.constants.push_back(value);
        }
        else if (keyword == "type") {
            manifest.types.push_back(value);
        }
        else if (keyword == "rawStrings") {
            manifest.rawStrings.push_back(value);
        }
        else if (keyword == "anyThread") {
            manifest.anyThread.push_back(value);
        }
        else {
            problem("unknown directive '" + keyword + "'; one of module, header, metadata, define, argument, library, function, constant, type, rawStrings, anyThread");
        }
    }
    if (manifest.module.empty()) {
        problems.push_back({0, "no 'module name, version' line: the module the bindings go into"});
    }
    if (manifest.headers.empty() && manifest.metadata.empty()) {
        problems.push_back({0, "no 'header' or 'metadata' line: nothing to read"});
    }
    if (!manifest.headers.empty() && !manifest.metadata.empty()) {
        problems.push_back({0, "both 'header' and 'metadata' lines: a manifest reads C headers or the Win32 metadata, not both"});
    }
    for (const ImportLibrary& library : manifest.libraries) {
        if (!library.factories.empty() && manifest.metadata.empty()) {
            problems.push_back({0, "'makes' names COM interfaces, which only a 'metadata' manifest binds"});
            break;
        }
    }
    for (const ImportLibrary& library : manifest.libraries) {
        if (!library.owned.empty() && manifest.metadata.empty()) {
            problems.push_back({0, "'owned' needs a 'metadata' manifest: C headers don't say how a handle is freed"});
            break;
        }
    }
    if (!manifest.anyThread.empty() && manifest.metadata.empty()) {
        problems.push_back({0, "'anyThread' names COM interfaces, which only a 'metadata' manifest binds"});
    }
    return manifest;
}

bool matchesPattern(const std::string& pattern, const std::string& name)
{
    size_t p = 0;
    size_t n = 0;
    size_t star = std::string::npos;
    size_t resume = 0;
    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            resume = n;
        }
        else if (p < pattern.size() && pattern[p] == name[n]) {
            ++p;
            ++n;
        }
        else if (star != std::string::npos) {
            p = star + 1;
            n = ++resume;
        }
        else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

}
