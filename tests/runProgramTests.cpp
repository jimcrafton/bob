#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "hostSystem.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

// Every tests/programs/run/*.bob declares its expected outcome in header comments:
//   # expect-exit: <code>
//   # expect-stderr: <text that stderr must contain>
// Each program is compiled and run at -O0 and -O2 for the system bobTests runs on: Windows, or macOS but for those
// in notOnMacos. On Windows also for Linux, but for those in notOnLinuxYet: through WSL, with the runtime
// src/runtime/linux builds there (docs/building.md, "Linux"). Without them the Linux tests are skipped.

namespace {

struct Expectation {
    int exitCode = 0;
    std::string stderrContains;
};

struct ProgramCase {
    std::filesystem::path path;
    int optLevel = 0;
};

// The programs of `run` that don't run on Linux yet, and the task of the Linux port (docs/roadmap.md) that each waits for.
struct NotYet {
    const char* program;
    const char* task;
};

constexpr NotYet notOnLinuxYet[] = {
    {"payloadEnumsManaged", "LX-12"},   // records by value to C
};

// The same for macOS on arm64. `needs` is a part of the error that bobc refuses each with, and nothing for `task`
// says it stays that way.
struct NotOnMacos {
    const char* program;
    const char* task;
    const char* needs;
};

constexpr NotOnMacos notOnMacos[] = {
    {"payloadEnumsManaged", "MX-07", "'Big', a record by value in a C function's signature on macos"},
    {"hardware", "", "'Cpu cpuid:' needs an x86-64 processor"},
    {"trapInterruptBound", "", "'@[interrupt]' needs an x86-64 processor"},
};

std::string readText(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

Expectation readExpectation(const std::string& source)
{
    Expectation expectation;
    std::istringstream lines(source);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("# expect-exit: ", 0) == 0) {
            expectation.exitCode = std::stoi(line.substr(15));
        }
        else if (line.rfind("# expect-stderr: ", 0) == 0) {
            expectation.stderrContains = line.substr(17);
        }
    }
    return expectation;
}

std::string readFileOrEmpty(const std::string& path)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
    return buffer ? std::string((*buffer)->getBuffer()) : std::string();
}

std::vector<ProgramCase> programCases(const char* folder = "run")
{
    std::vector<ProgramCase> cases;
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(BOB_TEST_PROGRAMS_DIR) / folder)) {
        if (entry.path().extension() == ".bob") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
        cases.push_back({file, 0});
        cases.push_back({file, 2});
    }
    return cases;
}

// `cases`, with the versions in `folder` in place of the programs with the same names.
std::vector<ProgramCase> withVersionsIn(const char* folder, std::vector<ProgramCase> cases)
{
    const std::vector<ProgramCase> versions = programCases(folder);
    std::erase_if(cases, [&](const ProgramCase& program) {
        return std::ranges::any_of(versions, [&](const ProgramCase& version) { return program.path.stem() == version.path.stem(); });
    });
    cases.insert(cases.end(), versions.begin(), versions.end());
    return cases;
}

template <typename Entry, size_t count>
std::vector<ProgramCase> without(const Entry (&entries)[count], std::vector<ProgramCase> cases)
{
    std::erase_if(cases, [&](const ProgramCase& program) {
        return std::ranges::any_of(entries, [&](const Entry& entry) { return program.path.stem() == entry.program; });
    });
    return cases;
}

// Those of `run`, but a program that calls Windows has its Linux version in `runLinux`, under the same name.
// None but on Windows, where WSL runs them.
std::vector<ProgramCase> linuxProgramCases()
{
    if (bob::hostSystem != bob::TargetSystem::windows) {
        return {};
    }
    return withVersionsIn("runLinux", without(notOnLinuxYet, programCases()));
}

// On macOS those that call the system are in `runMacos`, or in `runLinux` when one version does for both.
std::vector<ProgramCase> hostProgramCases()
{
    if (bob::hostSystem != bob::TargetSystem::macos) {
        return programCases();
    }
    return withVersionsIn("runMacos", withVersionsIn("runLinux", without(notOnMacos, programCases())));
}

std::string caseName(const ::testing::TestParamInfo<ProgramCase>& info)
{
    std::string name = info.param.path.stem().string() + "_O" + std::to_string(info.param.optLevel);
    for (char& c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c))) {
            c = '_';
        }
    }
    return name;
}

// A command line that runs `command` on Linux in `directory`, a path of this system's.
std::vector<std::string> onLinux(const std::string& directory, const std::vector<std::string>& command)
{
    llvm::SmallString<260> native(directory);
    llvm::sys::path::native(native);
    llvm::ErrorOr<std::string> wsl = llvm::sys::findProgramByName("wsl");
    std::vector<std::string> line = {wsl ? *wsl : "wsl.exe", "--cd", std::string(native), "--exec"};
    line.insert(line.end(), command.begin(), command.end());
    return line;
}

class WorkFolder : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobRun", workDir_));
    }

    void TearDown() override
    {
        llvm::sys::fs::remove_directories(workDir_);
    }

    std::string workPath(const char* name) const
    {
        llvm::SmallString<260> path(workDir_);
        llvm::sys::path::append(path, name);
        return std::string(path);
    }

    // What running programs for Linux needs and this machine hasn't, or nothing.
    std::string findWhatIsMissing() const
    {
        const std::string runtime = std::string(BOB_TEST_LINUX_RUNTIME_DIR) + "/libbobrt.a";
        if (!llvm::sys::fs::exists(runtime)) {
            return "no runtime for Linux at " + runtime + " (docs/building.md, \"Linux\")";
        }
        // The dynamic linker programs name, with glibc's version. It fails without WSL, a distribution or glibc.
        std::string error;
        if (execute(onLinux(std::string(workDir_), {"/lib64/ld-linux-x86-64.so.2", "--version"}), error) != 0) {
            return "no WSL distribution with glibc " + error;
        }
        return "";
    }

    // The same, found once.
    std::string whatIsMissingForLinux() const
    {
        static const std::string missing = findWhatIsMissing();
        return missing;
    }

    // Runs `command` with its output in the work directory's stdout.txt and stderr.txt, and `input`, a file, as its input.
    int execute(const std::vector<std::string>& command, std::string& error, const std::string& input = {}) const
    {
        const std::string stdoutPath = workPath("stdout.txt");
        const std::string stderrPath = workPath("stderr.txt");
        const std::optional<llvm::StringRef> redirects[] = {input.empty() ? std::nullopt : std::optional(llvm::StringRef(input)), llvm::StringRef(stdoutPath), llvm::StringRef(stderrPath)};
        const std::vector<llvm::StringRef> args(command.begin(), command.end());
        return llvm::sys::ExecuteAndWait(command[0], args, std::nullopt, redirects, 60, 0, &error);
    }

    llvm::SmallString<260> workDir_;
};

class RunProgram : public WorkFolder, public ::testing::WithParamInterface<ProgramCase> {
protected:
    void compileAndRun(bob::driver::DriverOptions options, const std::vector<std::string>& command) const;
};

void RunProgram::compileAndRun(bob::driver::DriverOptions options, const std::vector<std::string>& command) const
{
    const ProgramCase& program = GetParam();
    Expectation expectation = readExpectation(readText(program.path));
    options.inputPath = program.path.string();
    options.optLevel = program.optLevel;
    std::string diagnostics;
    llvm::raw_string_ostream out(diagnostics);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    ASSERT_EQ(driver.run(options), 0) << diagnostics;

    std::string error;
    int exitCode = execute(command, error);
    std::string stderrText = readFileOrEmpty(workPath("stderr.txt"));

    // Linux and macOS keep one byte of an exit code.
    const int expected = options.target != bob::TargetSystem::windows ? expectation.exitCode & 255 : expectation.exitCode;
    EXPECT_EQ(exitCode, expected) << error << "\nstderr: " << stderrText;
    if (!expectation.stderrContains.empty()) {
        EXPECT_NE(stderrText.find(expectation.stderrContains), std::string::npos) << stderrText;
    }
    if (expectation.stderrContains.find("bob: leak") == std::string::npos) {
        EXPECT_EQ(stderrText.find("bob: leak"), std::string::npos) << stderrText;
    }
}

class RunLinuxProgram : public RunProgram {
protected:
    void SetUp() override
    {
        RunProgram::SetUp();
        if (const std::string missing = whatIsMissingForLinux(); !missing.empty()) {
            GTEST_SKIP() << missing;
        }
    }
};

}

TEST_P(RunProgram, ExitCodeAndStderrMatch)
{
    bob::driver::DriverOptions options;
    options.target = bob::hostSystem;
    options.outputPath = workPath(hostFile("program.exe").c_str());
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    compileAndRun(options, {options.outputPath});
}

TEST_P(RunLinuxProgram, ExitCodeAndStderrMatch)
{
    bob::driver::DriverOptions options;
    options.target = bob::TargetSystem::linuxGnu;
    options.outputPath = workPath("program");
    options.runtimeDir = BOB_TEST_LINUX_RUNTIME_DIR;
    // `timeout` ends the program itself: ending wsl.exe would leave it running.
    compileAndRun(options, onLinux(std::string(workDir_), {"timeout", "30", "./program"}));
}

// io.bob, as EndToEnd.ConsoleFileAndClock runs it on Windows.
class LinuxProgram : public WorkFolder {};

TEST_F(LinuxProgram, ConsoleFileAndClock)
{
    if (const std::string missing = whatIsMissingForLinux(); !missing.empty()) {
        GTEST_SKIP() << missing;
    }
    std::ofstream(workPath("input.txt"), std::ios::binary) << "first\r\nsecond\n\nlast";
    for (int optLevel : {0, 2}) {
        bob::driver::DriverOptions options;
        options.target = bob::TargetSystem::linuxGnu;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/io/io.bob";
        options.outputPath = workPath("io");
        options.runtimeDir = BOB_TEST_LINUX_RUNTIME_DIR;
        options.optLevel = optLevel;
        std::string diagnostics;
        llvm::raw_string_ostream out(diagnostics);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << diagnostics;
        std::string error;
        const int exitCode = execute(onLinux(std::string(workDir_), {"timeout", "30", "./io", ".", "shared"}), error, workPath("input.txt"));
        const std::string stdErr = readFileOrEmpty(workPath("stderr.txt"));
        EXPECT_EQ(exitCode, 0) << "-O" << optLevel << ": failed check " << exitCode << "\n" << stdErr << error;
        EXPECT_EQ(readFileOrEmpty(workPath("stdout.txt")), "out:hello\n");
        EXPECT_EQ(stdErr, "err:hello\n") << "no leak report or trap expected";
    }
}

TEST(LinuxPrograms, ExceptionsExist)
{
    for (const NotYet& entry : notOnLinuxYet) {
        EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(BOB_TEST_PROGRAMS_DIR) / "run" / (std::string(entry.program) + ".bob")))
            << entry.program << " (" << entry.task << ")";
    }
}

// Each still has to be refused, for the reason the list gives: once it isn't, it belongs in the run.
class MacosPrograms : public WorkFolder {};

TEST_F(MacosPrograms, ExceptionsAreRefused)
{
    if (bob::hostSystem != bob::TargetSystem::macos) {
        GTEST_SKIP() << "bobc makes programs for macOS only there";
    }
    for (const NotOnMacos& entry : notOnMacos) {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/run/" + entry.program + ".bob";
        options.outputPath = workPath("program.o");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.compileOnly = true;
        std::string output;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        EXPECT_NE(driver.run(options), 0) << entry.program << " (" << entry.task << ")";
        EXPECT_NE(output.find(entry.needs), std::string::npos) << output;
    }
}

// The runtime for Linux is built apart from bobTests, so ask its build whether it's older than its sources.
class LinuxRuntime : public WorkFolder {};

TEST_F(LinuxRuntime, IsUpToDate)
{
    const std::string build = std::string(BOB_TEST_LINUX_RUNTIME_DIR) + "/..";
    if (!llvm::sys::fs::exists(build + "/build.ninja")) {
        GTEST_SKIP() << "no build of the runtime for Linux at " << build;
    }
    std::string error;
    if (execute(onLinux(build, {"ninja", "--version"}), error) != 0) {
        GTEST_SKIP() << "no WSL distribution with ninja " << error;
    }
    execute(onLinux(build, {"ninja", "-n"}), error);
    const std::string output = readFileOrEmpty(workPath("stdout.txt"));
    EXPECT_NE(output.find("no work to do"), std::string::npos)
        << "build it again: cd src/runtime/linux && cmake --build --preset linux-release\n" << output.substr(0, 500);
}

INSTANTIATE_TEST_SUITE_P(Programs, RunProgram, ::testing::ValuesIn(hostProgramCases()), caseName);
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(RunLinuxProgram);
INSTANTIATE_TEST_SUITE_P(Programs, RunLinuxProgram, ::testing::ValuesIn(linuxProgramCases()), caseName);
