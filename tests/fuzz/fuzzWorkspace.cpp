#include "bob/tooling/workspace.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

// What an editor asks, of any text. An exception, a crash, a failed STL check or a sanitizer report is a finding.
// `#----` lines split the input into several open documents, so imports can be fuzzed too.
namespace {

using bob::tooling::Position;
using bob::tooling::Workspace;

const std::string kSeparator = "#----\n";
constexpr int kPositions = 4;
const char* const kNames[] = {"a", "count", "x", "Point", "at:", "at:put:", "draw:", "Renamed", "renamed", "do:", "string", "self", "class", "zq:zr:"};

uint64_t hashOf(const std::string& text)
{
    uint64_t hash = 1469598103934665603ull;
    for (const char c : text) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    }
    return hash;
}

Position positionAt(const std::string& text, size_t offset)
{
    Position result{1, 1};
    for (size_t i = 0; i < offset; ++i) {
        if (text[i] == '\n') {
            ++result.line;
            result.column = 1;
        }
        else if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
            ++result.column;
        }
    }
    return result;
}

void require(bool condition)
{
    if (!condition) {
        std::abort();
    }
}

size_t errorsIn(Workspace& workspace)
{
    size_t errors = 0;
    for (const std::string& path : workspace.openPaths()) {
        for (const auto& problem : workspace.diagnostics(path)) {
            errors += problem.severity == bob::tooling::Severity::error ? 1 : 0;
        }
    }
    return errors;
}

// What a rename gives must apply, add no errors, and leave as many references as there were.
void renameAt(Workspace& workspace, const std::vector<std::string>& paths, const std::vector<std::string>& texts, size_t document, size_t offset,
              uint64_t random)
{
    const std::string& path = paths[document];
    const Position position = positionAt(texts[document], offset);
    const auto found = workspace.references(path, position, true);
    const auto prepared = workspace.prepareRename(path, position);
    require(prepared.target.has_value() != prepared.refusal.has_value());
    std::string name = kNames[random % std::size(kNames)];
    if (prepared.target && random % 3 != 0) {
        name = prepared.target->placeholder;
        name.insert(name.back() == ':' ? name.size() - 1 : name.size(), "Z");
    }
    const auto rename = workspace.rename(path, position, name);
    require(!prepared.refusal || rename.refusal);
    require(!rename.refusal || rename.files.empty());
    if (rename.files.empty()) {
        return;
    }
    Workspace after;
    std::map<std::string, std::string> changed;
    for (size_t i = 0; i < paths.size(); ++i) {
        changed[paths[i]] = texts[i];
    }
    size_t moved = offset;
    for (const auto& file : rename.files) {
        std::string& text = changed.at(file.path);
        uint32_t end = static_cast<uint32_t>(text.size());
        for (auto edit = file.edits.rbegin(); edit != file.edits.rend(); ++edit) {
            require(edit->range.offset <= edit->range.endOffset && edit->range.endOffset <= end);
            end = edit->range.offset;
            text.replace(edit->range.offset, edit->range.endOffset - edit->range.offset, edit->newText);
        }
        if (file.path == path) {
            for (const auto& edit : file.edits) {
                if (edit.range.endOffset <= offset) {
                    moved += edit.newText.size() - (edit.range.endOffset - edit.range.offset);
                }
                else {
                    moved -= edit.range.offset < offset ? offset - edit.range.offset : 0;
                    break;
                }
            }
        }
    }
    for (const auto& [name, text] : changed) {
        after.open(name, text, 1);
    }
    // Fewer when the old name clashed with another.
    require(errorsIn(after) <= errorsIn(workspace));
    // At a label that names the parameter too, a position can come to be the message's.
    const auto again = after.references(path, positionAt(changed.at(path), std::min(moved, changed.at(path).size())), true);
    const bool renamedParameter = std::any_of(rename.files.begin(), rename.files.end(), [](const auto& file) {
        return std::any_of(file.edits.begin(), file.edits.end(), [](const auto& edit) { return edit.range.offset == edit.range.endOffset; });
    });
    require(renamedParameter || again.references.size() == found.references.size());
}

}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    const std::string input(reinterpret_cast<const char*>(data), size);
    std::vector<std::string> texts;
    size_t begin = 0;
    while (begin <= input.size() && texts.size() < 4) {
        const size_t end = input.find(kSeparator, begin);
        texts.push_back(input.substr(begin, end == std::string::npos ? end : end - begin));
        if (end == std::string::npos) {
            break;
        }
        begin = end + kSeparator.size();
    }

    Workspace workspace;
    std::vector<std::string> paths;
    for (size_t i = 0; i < texts.size(); ++i) {
        paths.push_back("C:/bobFuzzNowhere/d" + std::to_string(i) + ".bob");
        workspace.open(paths.back(), texts[i], 1);
    }
    uint64_t random = hashOf(input);
    for (size_t i = 0; i < texts.size(); ++i) {
        workspace.diagnostics(paths[i]);
        workspace.classes(paths[i]);
        workspace.outline(paths[i]);
        workspace.semanticTokens(paths[i]);
        for (int n = 0; n < kPositions; ++n) {
            random = random * 6364136223846793005ull + 1442695040888963407ull;
            const size_t offset = static_cast<size_t>((random >> 33) % (texts[i].size() + 1));
            const Position position = positionAt(texts[i], offset);
            workspace.complete(paths[i], position);
            workspace.hover(paths[i], position);
            workspace.definition(paths[i], position);
            renameAt(workspace, paths, texts, i, offset, random >> 12);
        }
        // Typed up to there: the text ends at the caret.
        const std::string typed = texts[i].substr(0, static_cast<size_t>((random >> 20) % (texts[i].size() + 1)));
        workspace.change(paths[i], typed, 2);
        workspace.semanticTokens(paths[i]);
        workspace.complete(paths[i], positionAt(typed, typed.size()));
        texts[i] = typed;
    }
    return 0;
}
