#include "bob/tooling/workspace.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// What an editor asks, of any text. An exception, a crash, a failed STL check or a sanitizer report is a finding.
// `#----` lines split the input into several open documents, so imports can be fuzzed too.
namespace {

using bob::tooling::Position;
using bob::tooling::Workspace;

const std::string kSeparator = "#----\n";
constexpr int kPositions = 4;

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
        for (int n = 0; n < kPositions; ++n) {
            random = random * 6364136223846793005ull + 1442695040888963407ull;
            const size_t offset = static_cast<size_t>((random >> 33) % (texts[i].size() + 1));
            const Position position = positionAt(texts[i], offset);
            workspace.complete(paths[i], position);
            workspace.hover(paths[i], position);
            workspace.definition(paths[i], position);
        }
        // Typed up to there: the text ends at the caret.
        const std::string typed = texts[i].substr(0, static_cast<size_t>((random >> 20) % (texts[i].size() + 1)));
        workspace.change(paths[i], typed, 2);
        workspace.complete(paths[i], positionAt(typed, typed.size()));
    }
    return 0;
}
