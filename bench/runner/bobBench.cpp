// Runs the bob vs C++ benchmarks in bench/ (see docs/benchmarks.md).

#include "jsonInput.h"

#include <Windows.h>
#include <Psapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Measurement {
    bool started = false;
    uint32_t exitCode = 0;
    double milliseconds = 0.0;
    uint64_t peakBytes = 0;
};

struct Implementation {
    std::string label;
    fs::path exe;
    std::vector<Measurement> runs;
};

struct Benchmark {
    std::string name;
    std::string description;
    std::wstring arguments;
    std::vector<Implementation> implementations;
};

struct Options {
    int runs = 5;
    std::string markdownPath;
    std::vector<std::string> only;
};

Measurement run(const fs::path& exe, const std::wstring& arguments = L"")
{
    Measurement result;
    std::wstring commandLine = L"\"" + exe.wstring() + L"\"" + (arguments.empty() ? L"" : L" " + arguments);
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    LARGE_INTEGER frequency;
    LARGE_INTEGER begin;
    LARGE_INTEGER end;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&begin);
    if (!CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        return result;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    QueryPerformanceCounter(&end);
    result.started = true;
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    result.exitCode = code;
    PROCESS_MEMORY_COUNTERS memory = {};
    if (K32GetProcessMemoryInfo(process.hProcess, &memory, sizeof(memory))) {
        result.peakBytes = memory.PeakWorkingSetSize;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    result.milliseconds = static_cast<double>(end.QuadPart - begin.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
    return result;
}

double median(std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    size_t middle = values.size() / 2;
    return values.size() % 2 == 1 ? values[middle] : (values[middle - 1] + values[middle]) / 2.0;
}

std::vector<double> timesOf(const Implementation& implementation)
{
    std::vector<double> times;
    for (const Measurement& m : implementation.runs) {
        times.push_back(m.milliseconds);
    }
    return times;
}

// What follows `prefix` on the first line of `source` that starts with it.
std::string headerValue(const fs::path& source, const std::string& prefix)
{
    std::ifstream file(source);
    std::string line;
    while (std::getline(file, line)) {
        if (line.rfind(prefix, 0) == 0) {
            size_t start = line.find_first_not_of(' ', prefix.size());
            return start == std::string::npos ? "" : line.substr(start);
        }
    }
    return "";
}

std::optional<std::string> parseOptions(int argc, char** argv, Options& options)
{
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg.rfind("--runs=", 0) == 0) {
            options.runs = std::max(1, std::atoi(arg.c_str() + 7));
        }
        else if (arg.rfind("--markdown=", 0) == 0) {
            options.markdownPath = arg.substr(11);
        }
        else if (arg == "-h" || arg == "--help") {
            return std::string("usage: bobBench [--runs=N] [--markdown=<file>] [benchmark ...]\n"
                               "  compiles bench/programs/<name>[.<variant>].bob with bobc -O2 and times them against\n"
                               "  bench/cpp/<name>[.<variant>].exe\n");
        }
        else if (arg.rfind("-", 0) == 0) {
            return "unknown option '" + arg + "'\n";
        }
        else {
            options.only.push_back(arg);
        }
    }
    return std::nullopt;
}

fs::path ownDirectory()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return fs::path(path).parent_path();
}

std::string formatRow(const Benchmark& benchmark, const Implementation& implementation, double bobMedian)
{
    std::vector<double> times = timesOf(implementation);
    double middle = median(times);
    double fastest = *std::min_element(times.begin(), times.end());
    uint64_t peak = 0;
    for (const Measurement& m : implementation.runs) {
        peak = std::max(peak, m.peakBytes);
    }
    char ratio[32];
    std::snprintf(ratio, sizeof(ratio), "%.2fx", bobMedian / middle);
    char row[512];
    std::snprintf(row, sizeof(row), "| %s | %s | %.1f | %.1f | %s | %.1f | %u |\n", benchmark.name.c_str(), implementation.label.c_str(), middle,
                  fastest, implementation.label == "bob" ? "1.00x" : ratio, static_cast<double>(peak) / (1024.0 * 1024.0),
                  implementation.runs.front().exitCode);
    return row;
}

}

int main(int argc, char** argv)
{
    Options options;
    if (std::optional<std::string> message = parseOptions(argc, argv, options)) {
        std::fputs(message->c_str(), stderr);
        return message->rfind("usage", 0) == 0 ? 0 : 1;
    }
#ifndef NDEBUG
    std::fputs("bobBench: warning: this is a Debug build, so bobrt.lib is unoptimized; use the x64-release preset for real numbers\n", stderr);
#endif

    fs::path bin = ownDirectory();
    fs::path bobc = bin / "bobc.exe";
    fs::path cppDir = bin / "bench";
    fs::path programs = BOB_BENCH_PROGRAMS_DIR;
    fs::path work = fs::temp_directory_path() / "bobBench";
    fs::create_directories(work);

    std::vector<Benchmark> benchmarks;
    std::vector<fs::path> sources;
    for (const fs::directory_entry& entry : fs::directory_iterator(programs)) {
        if (entry.path().extension() == ".bob") {
            sources.push_back(entry.path());
        }
    }
    std::sort(sources.begin(), sources.end());
    for (const fs::path& source : sources) {
        std::string name = source.stem().string();
        // `<name>.<variant>.bob` is another bob implementation of `<name>.bob`, timed with it.
        if (name.find('.') != std::string::npos) {
            continue;
        }
        if (!options.only.empty() && std::find(options.only.begin(), options.only.end(), name) == options.only.end()) {
            continue;
        }
        Benchmark benchmark;
        benchmark.name = name;
        benchmark.description = headerValue(source, "# bench:");
        std::string input = headerValue(source, "# bench-input:");
        if (input == "json") {
            fs::path path = work / "input.json";
            JsonInput::write(path, 20'000'000);
            benchmark.arguments = L"\"" + path.wstring() + L"\"";
        }
        else if (!input.empty()) {
            std::fprintf(stderr, "bobBench: %s asks for an unknown input '%s'\n", name.c_str(), input.c_str());
            return 1;
        }
        std::vector<fs::path> bobSources = {source};
        for (const fs::path& other : sources) {
            if (other.stem().string().rfind(name + ".", 0) == 0) {
                bobSources.push_back(other);
            }
        }
        for (const fs::path& bobSource : bobSources) {
            std::string stem = bobSource.stem().string();
            fs::path bobExe = work / (stem + ".exe");
            std::wstring arguments = L"-O2 \"--runtime-dir=" + bin.wstring() + L"\" \"" + bobSource.wstring() + L"\" -o \"" + bobExe.wstring() + L"\"";
            Measurement compiled = run(bobc, arguments);
            if (!compiled.started || compiled.exitCode != 0) {
                std::fprintf(stderr, "bobBench: compiling %s failed\n", bobSource.string().c_str());
                return 1;
            }
            benchmark.implementations.push_back({stem == name ? "bob" : "bob " + stem.substr(name.size() + 1), bobExe, {}});
        }
        std::vector<fs::path> variants;
        for (const fs::directory_entry& entry : fs::directory_iterator(cppDir)) {
            std::string stem = entry.path().stem().string();
            if (entry.path().extension() == ".exe" && (stem == name || stem.rfind(name + ".", 0) == 0)) {
                variants.push_back(entry.path());
            }
        }
        std::sort(variants.begin(), variants.end());
        for (const fs::path& variant : variants) {
            std::string stem = variant.stem().string();
            std::string label = stem == name ? "C++" : "C++ " + stem.substr(name.size() + 1);
            benchmark.implementations.push_back({label, variant, {}});
        }
        benchmarks.push_back(std::move(benchmark));
    }

    bool failed = false;
    for (Benchmark& benchmark : benchmarks) {
        std::fprintf(stderr, "bobBench: %s", benchmark.name.c_str());
        // In turns, so that a busy moment on the machine doesn't fall on one implementation. Round 0 is the warm-up.
        for (int round = 0; round <= options.runs; ++round) {
            for (Implementation& implementation : benchmark.implementations) {
                Measurement m = run(implementation.exe, benchmark.arguments);
                if (!m.started) {
                    std::fprintf(stderr, "\nbobBench: could not start %s\n", implementation.exe.string().c_str());
                    return 1;
                }
                if (round > 0) {
                    implementation.runs.push_back(m);
                }
            }
            std::fputc('.', stderr);
        }
        std::fputc('\n', stderr);
    }

    std::ostringstream table;
    table << "| benchmark | implementation | median ms | min ms | bob time / this | peak MB | checksum |\n"
          << "|---|---|---:|---:|---:|---:|---:|\n";
    std::ostringstream notes;
    for (const Benchmark& benchmark : benchmarks) {
        double bobMedian = median(timesOf(benchmark.implementations.front()));
        uint32_t expected = benchmark.implementations.front().runs.front().exitCode;
        for (const Implementation& implementation : benchmark.implementations) {
            table << formatRow(benchmark, implementation, bobMedian);
            for (const Measurement& m : implementation.runs) {
                if (m.exitCode != expected) {
                    notes << "- **checksum mismatch**: " << benchmark.name << " " << implementation.label << " returned " << m.exitCode
                          << ", bob returned " << expected << "\n";
                    failed = true;
                    break;
                }
            }
        }
        notes << "- `" << benchmark.name << "`: " << benchmark.description << "\n";
    }
    std::string report = table.str() + "\n" + notes.str() + "\n" + std::to_string(options.runs) +
                         " timed runs each after one warm-up run; wall-clock time of the whole process, so every row includes start-up "
                         "(see `empty`). bob time / this above 1 means bob is slower.\n";
    std::fputs(report.c_str(), stdout);
    if (!options.markdownPath.empty()) {
        std::ofstream file(options.markdownPath);
        file << report;
    }
    return failed ? 1 : 0;
}
