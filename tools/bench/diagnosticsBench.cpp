// How long an editor waits: from handing a file's text over to having its problems, with bob::tooling and
// with libclang, and again after an edit. compileBench.py runs it, a new process for each measurement.
//   diagnosticsBench bob <file.bob>
//   diagnosticsBench clang <file.cpp> [compiler argument ...]
// Prints: <first ms> <after an edit, median ms> <problems> <peak MB>

#include "bob/tooling/workspace.h"

#include <clang-c/Index.h>

#include <Windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace {

constexpr int editCount = 5;

double millisecondsOf(const std::function<void()>& work)
{
    auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string readFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Another number in the middle of the file, as if typed in a body there.
std::string edited(const std::string& text, int number)
{
    const std::string marker = "* 3 + weight";
    size_t at = text.find(marker, text.size() / 2);
    if (at == std::string::npos) {
        at = text.find(marker);
    }
    if (at == std::string::npos) {
        return text;
    }
    return text.substr(0, at) + "* " + std::to_string(10 + number) + text.substr(at + 3);
}

void report(double first, std::vector<double> edits, size_t problems)
{
    std::sort(edits.begin(), edits.end());
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
    std::printf("%.2f %.2f %zu %.1f\n", first, edits[edits.size() / 2], problems, static_cast<double>(counters.PeakWorkingSetSize) / 1048576.0);
}

int measureBob(const std::string& path, const std::string& text)
{
    bob::tooling::Workspace workspace;
    size_t problems = 0;
    double first = millisecondsOf([&] {
        workspace.open(path, text, 1);
        problems = workspace.diagnostics(path).size();
    });
    std::vector<double> edits;
    for (int i = 0; i < editCount; ++i) {
        std::string changed = edited(text, i);
        edits.push_back(millisecondsOf([&] {
            workspace.change(path, changed, i + 2);
            problems += workspace.diagnostics(path).size();
        }));
    }
    report(first, edits, problems);
    return 0;
}

int measureClang(const std::string& path, const std::string& text, const std::vector<const char*>& arguments)
{
    CXIndex index = clang_createIndex(0, 0);
    CXTranslationUnit unit = nullptr;
    size_t problems = 0;
    double first = millisecondsOf([&] {
        CXUnsavedFile file{path.c_str(), text.c_str(), static_cast<unsigned long>(text.size())};
        clang_parseTranslationUnit2(index, path.c_str(), arguments.data(), static_cast<int>(arguments.size()), &file, 1,
                                    clang_defaultEditingTranslationUnitOptions(), &unit);
        problems = unit != nullptr ? clang_getNumDiagnostics(unit) : 1;
    });
    if (unit == nullptr) {
        std::fprintf(stderr, "diagnosticsBench: libclang can't parse '%s'\n", path.c_str());
        return 1;
    }
    auto reparse = [&](const std::string& changed) {
        CXUnsavedFile file{path.c_str(), changed.c_str(), static_cast<unsigned long>(changed.size())};
        clang_reparseTranslationUnit(unit, 1, &file, clang_defaultReparseOptions(unit));
        problems += clang_getNumDiagnostics(unit);
    };
    // The first one also builds the precompiled preamble that the others use.
    reparse(text);
    std::vector<double> edits;
    for (int i = 0; i < editCount; ++i) {
        std::string changed = edited(text, i);
        edits.push_back(millisecondsOf([&] { reparse(changed); }));
    }
    report(first, edits, problems);
    clang_disposeTranslationUnit(unit);
    clang_disposeIndex(index);
    return 0;
}

}

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "usage: diagnosticsBench bob|clang <file> [compiler argument ...]\n");
        return 2;
    }
    const std::string path = argv[2];
    const std::string text = readFile(path);
    if (text.empty()) {
        std::fprintf(stderr, "diagnosticsBench: can't read '%s'\n", path.c_str());
        return 1;
    }
    if (std::string(argv[1]) == "bob") {
        return measureBob(path, text);
    }
    return measureClang(path, text, {argv + 3, argv + argc});
}
