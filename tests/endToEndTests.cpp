#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "driver/linker.h"
#include "moduleSearch.h"
#include "driver/objectEmitter.h"
#include "driver/toolchain.h"
#include "hostSystem.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/DynamicLibrary.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

struct RunResult {
    int exitCode = -1;
    std::string stdOut;
    std::string stdErr;   // only when asked for
};

class EndToEnd : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobTests", workDir_));
    }

    void TearDown() override
    {
        llvm::sys::fs::remove_directories(workDir_);
    }

    std::string workPath(const char* name) const
    {
        llvm::SmallString<260> path(workDir_);
        llvm::sys::path::append(path, hostFile(name));
        return std::string(path);
    }

    int compile(const char* program, const std::string& exePath, std::string& diagnostics)
    {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/" + program;
        options.outputPath = exePath;
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        llvm::raw_string_ostream out(diagnostics);
        llvm::raw_string_ostream err(diagnostics);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    }

    RunResult runExe(const std::string& exePath, bool withErrors = false)
    {
        RunResult result;
        std::string outPath = workPath("stdout.txt");
        std::string errPath = workPath("stderr.txt");
        llvm::sys::fs::remove(outPath);   // LLVM empties a file that is there only on Windows
        llvm::sys::fs::remove(errPath);
        llvm::StringRef outRef(outPath);
        std::optional<llvm::StringRef> redirects[] = {std::nullopt, outRef, withErrors ? std::optional<llvm::StringRef>(errPath) : std::nullopt};
        llvm::StringRef args[] = {exePath};
        std::string error;
        result.exitCode = llvm::sys::ExecuteAndWait(exePath, args, std::nullopt, redirects, 30, 0, &error);
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(outPath);
        if (buffer) {
            result.stdOut = std::string((*buffer)->getBuffer());
        }
        buffer = withErrors ? llvm::MemoryBuffer::getFile(errPath) : llvm::MemoryBuffer::getMemBuffer("");
        if (buffer) {
            result.stdErr = std::string((*buffer)->getBuffer());
        }
        return result;
    }

    RunResult compileAndRun(const char* program)
    {
        std::string exePath = workPath("program.exe");
        std::string diagnostics;
        int compileResult = compile(program, exePath, diagnostics);
        EXPECT_EQ(compileResult, 0) << diagnostics;
        if (compileResult != 0) {
            return {};
        }
        return runExe(exePath);
    }

    llvm::SmallString<260> workDir_;
};

// BOB_HASH_SEED for the programs that start, and the bob DLLs that load, while it lives; null: not set.
class HashSeedVariable {
public:
    explicit HashSeedVariable(const char* value)
    {
#ifdef _WIN32
        char text[64];
        const DWORD count = GetEnvironmentVariableA(name, text, sizeof(text));
        if (count > 0 && count < sizeof(text)) {
            before_ = text;
        }
#else
        if (const char* text = getenv(name)) {
            before_ = text;
        }
#endif
        set(value);
    }

    ~HashSeedVariable()
    {
        set(before_ ? before_->c_str() : nullptr);
    }

    HashSeedVariable(const HashSeedVariable&) = delete;
    HashSeedVariable& operator=(const HashSeedVariable&) = delete;

private:
    static void set(const char* value)
    {
#ifdef _WIN32
        SetEnvironmentVariableA(name, value);
#else
        if (value != nullptr) {
            setenv(name, value, 1);
        }
        else {
            unsetenv(name);
        }
#endif
    }

    static constexpr const char* name = "BOB_HASH_SEED";
    std::optional<std::string> before_;
};

}

// Tables have no fixed order, and `hash` no fixed value (P33-04): both follow the seed, new for each run unless
// BOB_HASH_SEED gives it. Compile-time code always has the seed 0, so a build can be repeated.
TEST_F(EndToEnd, HashesFollowTheSeed)
{
    const std::string exe = workPath("hashSeed.exe");
    std::string diagnostics;
    {
        HashSeedVariable variable("5");
        ASSERT_EQ(compile("hashSeed.bob", exe, diagnostics), 0) << diagnostics;
    }
    auto run = [&](const char* seed) {
        HashSeedVariable variable(seed);
        RunResult result = runExe(exe, true);
        EXPECT_EQ(result.exitCode, 0) << result.stdErr;
        return result;
    };
    auto lines = [](const RunResult& result) {
        std::vector<std::string> found;
        std::istringstream in(result.stdOut);
        for (std::string line; std::getline(in, line);) {
            found.push_back(line);
        }
        found.resize(3);
        return found;
    };
    const RunResult zero = run("0");
    const std::vector<std::string> fixed = lines(zero);
    EXPECT_EQ(fixed[0], fixed[1]) << "compile-time code has the seed 0";
    EXPECT_EQ(run("0").stdOut, zero.stdOut);

    const RunResult seven = run("7");
    EXPECT_EQ(run("7").stdOut, seven.stdOut);
    EXPECT_EQ(seven.stdErr, "");
    const RunResult first = run(nullptr);
    const RunResult second = run(nullptr);
    EXPECT_EQ(first.stdErr, "");
    EXPECT_EQ(run("").stdErr, "");
    for (const auto& [a, b] : {std::pair(zero, seven), std::pair(first, second), std::pair(first, zero)}) {
        const std::vector<std::string> left = lines(a);
        const std::vector<std::string> right = lines(b);
        EXPECT_NE(left[0], right[0]);
        EXPECT_EQ(left[1], right[1]);
        // Every kind of value.
        std::istringstream leftHashes(left[2]);
        std::istringstream rightHashes(right[2]);
        int count = 0;
        for (std::string x, y; leftHashes >> x && rightHashes >> y; ++count) {
            EXPECT_NE(x, y) << "hash " << count;
        }
        EXPECT_EQ(count, 7);
    }
    const std::string tooLong(100, '1');
    for (const char* bad : {"seven", "-1", "18446744073709551616", tooLong.c_str()}) {
        EXPECT_EQ(run(bad).stdErr, "bob: BOB_HASH_SEED isn't a whole number from 0 to 18446744073709551615, so this run has a random seed\n") << bad;
    }
}

TEST_F(EndToEnd, HelloWritesToStdout)
{
    RunResult result = compileAndRun("hello.ll");
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_EQ(result.stdOut, "hello from bob\n");
}

TEST_F(EndToEnd, AccessorOverriddenBySubclassMessage)
{
    RunResult result = compileAndRun("accessorShadowing.bob");
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_EQ(result.stdOut, "dog dog\n");
}

TEST_F(EndToEnd, ExitCodeIsReturnedFromMain)
{
    RunResult result = compileAndRun("exitCode.ll");
    EXPECT_EQ(result.exitCode, 42);
    EXPECT_EQ(result.stdOut, "");
}

TEST_F(EndToEnd, Utf8BytesReachPipeUnchanged)
{
    RunResult result = compileAndRun("utf8.ll");
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_EQ(result.stdOut, "h\xC3\xA9llo \xE2\x9C\x93\n");
}

TEST_F(EndToEnd, LargeStackFrameUsesChkstkMemsetMemcpy)
{
    RunResult result = compileAndRun("bigFrame.ll");
    EXPECT_EQ(result.exitCode, 7);
}

// The same source gives the same object: nothing is emitted in the order of a table keyed by address.
TEST_F(EndToEnd, ObjectsAreRepeatable)
{
    for (const char* program : {"run/scopeExit.bob", "run/closures.bob", "run/contracts.bob", "run/tasks.bob"}) {
        std::string first;
        for (int i = 0; i < 4; ++i) {
            bob::driver::DriverOptions options;
            options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/" + program;
            options.outputPath = workPath("program.obj");
            options.runtimeDir = BOB_TEST_RUNTIME_DIR;
            options.compileOnly = true;
            std::string output;
            llvm::raw_string_ostream out(output);
            bob::driver::Driver driver(out, out);
            ASSERT_EQ(driver.run(options), 0) << output;
            llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> object = llvm::MemoryBuffer::getFile(options.outputPath, false, false, true);
            ASSERT_TRUE(static_cast<bool>(object)) << program;
            std::string bytes((*object)->getBuffer());
            if (i == 0) {
                first = bytes;
            }
            EXPECT_TRUE(bytes == first) << program;
        }
    }
}

TEST_F(EndToEnd, CompileOnlyProducesObject)
{
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/hello.ll";
    options.outputPath = workPath("hello.obj");
    options.compileOnly = true;
    std::string diagnostics;
    llvm::raw_string_ostream out(diagnostics);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    EXPECT_EQ(driver.run(options), 0) << diagnostics;
    EXPECT_TRUE(llvm::sys::fs::exists(options.outputPath));
}

TEST_F(EndToEnd, InvalidIrIsReported)
{
    std::string diagnostics;
    EXPECT_NE(compile("invalid.ll", workPath("invalid.exe"), diagnostics), 0);
    EXPECT_NE(diagnostics.find("error"), std::string::npos) << diagnostics;
}

TEST_F(EndToEnd, FallsBackToSdkKernel32WhenGeneratedLibIsMissing)
{
    if (!bob::driver::Toolchain::findSdkKernel32("")) {
        GTEST_SKIP() << "no Windows SDK kernel32.lib on this machine";
    }
    std::string runtimeDir = workPath("runtimeOnly");
    ASSERT_FALSE(llvm::sys::fs::create_directory(runtimeDir));
    ASSERT_FALSE(llvm::sys::fs::copy_file(std::string(BOB_TEST_RUNTIME_DIR) + "/bobrt.lib", runtimeDir + "/bobrt.lib"));

    bob::driver::DriverOptions options;
    options.runtimeDir = runtimeDir;
    bob::driver::Toolchain toolchain(options);
    bob::driver::ToolchainPaths paths;
    ASSERT_FALSE(toolchain.resolve(paths));
    EXPECT_TRUE(paths.kernel32FromSdk);

    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/hello.ll";
    options.outputPath = workPath("sdkHello.exe");
    std::string diagnostics;
    llvm::raw_string_ostream out(diagnostics);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    ASSERT_EQ(driver.run(options), 0) << diagnostics;
    EXPECT_EQ(runExe(options.outputPath).stdOut, "hello from bob\n");
}

TEST_F(EndToEnd, SyntaxOnlyReportsAllErrors)
{
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/syntaxError.bob";
    options.syntaxOnly = true;
    std::string output;
    std::string diagnostics;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    EXPECT_EQ(driver.run(options), 1);
    EXPECT_NE(diagnostics.find("syntaxError.bob:4:34: error: expected an expression"), std::string::npos) << diagnostics;
    EXPECT_NE(diagnostics.find("syntaxError.bob:7:11: error: expected ';'"), std::string::npos) << diagnostics;
    EXPECT_NE(diagnostics.find("2 errors"), std::string::npos) << diagnostics;
}

TEST_F(EndToEnd, DumpAstJson)
{
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/syntax/designExample.bob";
    options.dumpAst = bob::driver::AstDumpFormat::json;
    std::string output;
    std::string diagnostics;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    EXPECT_EQ(driver.run(options), 0) << diagnostics;
    EXPECT_NE(output.find("\"kind\": \"For\""), std::string::npos);
    EXPECT_NE(output.find("\"variable\": \"i\""), std::string::npos);
}

TEST_F(EndToEnd, ProgramWithoutMainIsRejected)
{
    std::string diagnostics;
    EXPECT_NE(compile("notYet.bob", workPath("notYet.exe"), diagnostics), 0);
    EXPECT_NE(diagnostics.find("sema.noMain"), std::string::npos) << diagnostics;
}

TEST_F(EndToEnd, ExplainDispatchReportsEachSend)
{
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/run/blocks.bob";
    options.outputPath = workPath("blocks.exe");
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    options.explainDispatch = true;
    std::string output;
    std::string diagnostics;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    EXPECT_EQ(driver.run(options), 0) << diagnostics;
    EXPECT_NE(output.find("'run:' -> block call"), std::string::npos) << output;
    EXPECT_NE(output.find("'apply:to:' -> tier 1, direct call to 'blocks apply:to:'"), std::string::npos) << output;
    EXPECT_NE(output.find("'*' -> tier 0, intrinsic int32 (overflow: trap)"), std::string::npos) << output;
    EXPECT_NE(output.find("'timesRepeat:' -> tier 0, inlined control flow"), std::string::npos) << output;
    EXPECT_NE(output.find("captures total by reference"), std::string::npos) << output;
}

TEST_F(EndToEnd, ExplainDispatchReportsItablesAndClosures)
{
    auto explain = [&](const char* program) {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/run/" + program + ".bob";
        options.outputPath = workPath((std::string(program) + ".exe").c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.explainDispatch = true;
        std::string output;
        std::string diagnostics;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(diagnostics);
        bob::driver::Driver driver(out, err);
        EXPECT_EQ(driver.run(options), 0) << diagnostics;
        return output;
    };
    std::string itables = explain("itables");
    // Scalable refines Shape, so its slots start with Shape's four messages.
    EXPECT_NE(itables.find("'scale:' -> tier 2, itable 'Scalable' slot 4"), std::string::npos) << itables;
    EXPECT_NE(itables.find("'bounds' -> tier 2, itable 'Shape' slot 1"), std::string::npos) << itables;
    std::string closures = explain("closures");
    EXPECT_NE(closures.find("captures count (boxed) -> heap closure (returned)"), std::string::npos) << closures;
}

TEST_F(EndToEnd, TimePhasesListsEachPhaseOnce)
{
    const auto phasesOf = [&](bool compileOnly, int optLevel, bool verifyIr = true) {
        bob::driver::DriverOptions options;
        options.verifyIr = verifyIr;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/run/bookGenerics.bob";
        options.outputPath = workPath(compileOnly ? "phases.obj" : "phases.exe");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.compileOnly = compileOnly;
        options.optLevel = optLevel;
        options.timePhases = true;
        std::string output;
        std::string diagnostics;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(diagnostics);
        bob::driver::Driver driver(out, err);
        EXPECT_EQ(driver.run(options), 0) << diagnostics;
        EXPECT_EQ(output, "");
        std::vector<std::string> names;
        std::istringstream lines(diagnostics);
        std::string line;
        std::getline(lines, line);
        EXPECT_EQ(line, "bobc: time by phase");
        double sum = 0;
        double total = 0;
        while (std::getline(lines, line)) {
            const std::string name = line.substr(2, line.find("  ", 2) - 2);
            const double milliseconds = std::atof(line.c_str() + line.find_first_of("0123456789"));
            EXPECT_GE(milliseconds, 0) << line;
            (name == "total" ? total : sum) += milliseconds;
            names.push_back(name);
        }
        EXPECT_NEAR(sum, total, 0.1);
        return names;
    };
    EXPECT_EQ(phasesOf(false, 2), (std::vector<std::string>{"parsing", "the core", "analysis", "compile-time code", "code generation", "checking the IR",
                                                            "LLVM optimization", "machine code", "writing the object", "link", "total"}));
    EXPECT_EQ(phasesOf(true, 0), (std::vector<std::string>{"parsing", "the core", "analysis", "compile-time code", "code generation", "checking the IR",
                                                           "machine code", "writing the object", "total"}));
    EXPECT_EQ(phasesOf(true, 0, false), (std::vector<std::string>{"parsing", "the core", "analysis", "compile-time code", "code generation", "machine code",
                                                                  "writing the object", "total"}));
}

// IR somebody else wrote is always checked: LLVM's parser takes some that would crash its back end.
TEST_F(EndToEnd, IrInputIsAlwaysVerified)
{
    std::ofstream(workPath("wrong.ll")) << "define i32 @f() {\n  %a = add i32 %b, 1\n  %b = add i32 1, 1\n  ret i32 %a\n}\n";
    bob::driver::DriverOptions options;
    options.inputPath = workPath("wrong.ll");
    options.outputPath = workPath("wrong.obj");
    options.compileOnly = true;
    options.verifyIr = false;
    std::string diagnostics;
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(err, err);
    EXPECT_EQ(driver.run(options), 1);
    EXPECT_NE(diagnostics.find("invalid IR: Instruction does not dominate all uses!"), std::string::npos) << diagnostics;
}

TEST_F(EndToEnd, ExplainGenericsReportsSizes)
{
    std::string output;
    const auto explain = [&](const std::string& path, int optLevel) {
        bob::driver::DriverOptions options;
        options.inputPath = path;
        options.outputPath = workPath("sizes.exe");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = optLevel;
        options.explainGenerics = true;
        output.clear();
        std::string diagnostics;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(diagnostics);
        bob::driver::Driver driver(out, err);
        EXPECT_EQ(driver.run(options), 0) << diagnostics;
    };
    // The number after `before`.
    const auto bytesOf = [&](const std::string& before) {
        const size_t at = output.find(before);
        EXPECT_NE(at, std::string::npos) << before << "\n" << output;
        return at == std::string::npos ? 0 : std::atoi(output.c_str() + at + before.size());
    };
    const std::string book = std::string(BOB_TEST_PROGRAMS_DIR) + "/run/bookGenerics.bob";
    explain(book, 0);
    const int plain = bytesOf("8 filled-in generics, ");
    EXPECT_GT(bytesOf("bookGenerics.bob:100:18: 'Stack of: int32' -> "), 100);
    EXPECT_GT(bytesOf("'array of: Job>>map:' (T: Job, R: string) -> "), 50);
    // Largest first, and together they are what the last line says.
    int sum = 0;
    int before = plain;
    std::istringstream lines(output);
    for (std::string line; std::getline(lines, line);) {
        if (const size_t arrow = line.find(" -> "); arrow != std::string::npos) {
            const int bytes = std::atoi(line.c_str() + arrow + 4);
            EXPECT_LE(bytes, before) << line;
            before = bytes;
            sum += bytes;
        }
    }
    EXPECT_EQ(sum, plain) << output;
    EXPECT_GT(bytesOf("of this unit's "), plain);
    explain(book, 2);
    EXPECT_LT(bytesOf("8 filled-in generics, "), plain);
    EXPECT_NE(output.find("'Node of: int32' -> no code of its own"), std::string::npos) << output;

    // A class that only another one needs, whose name starts with the same words.
    const std::string nested = workPath("nested.bob");
    std::ofstream(nested) << "program nested, 1.0.0\n{\n    generic [T: type] {\n        class Box { public { v: T; } msg get -> T { return v; } }\n"
                             "        class Outer { public { box: Box; } msg get -> T { return box get; } }\n    }\n"
                             "    msg main: (args: array) -> int32 { o: [Outer of: [Box of: int32]]? := nil; if o = nil { return 0; } return 1; }\n}\n";
    explain(nested, 0);
    EXPECT_GT(bytesOf("nested.bob:7:44: 'Box of: [Box of: int32]' -> "), 0);
    EXPECT_NE(output.find("; needed by 'Outer of: [Box of: int32]'"), std::string::npos) << output;
    EXPECT_NE(output.find("'Box of: int32' -> "), std::string::npos) << output;

    // Two blocks that extend one type: each has its own messages.
    const std::string twice = workPath("twice.bob");
    std::ofstream(twice) << "program twice, 1.0.0\n{\n    generic [T: type] { record Box { v: T; } extends Box { msg one -> T { return v; } } }\n"
                            "    generic [T: type] { extends Box of: T { msg two -> T { return v; } } }\n    @[alias] type Ints := Box of: int32;\n"
                            "    msg main: (args: array) -> int32 { b := Ints v: 0; return b one + b two; }\n}\n";
    explain(twice, 0);
    EXPECT_GT(bytesOf("'Box of: int32>>one' -> "), 0);
    EXPECT_GT(bytesOf("'Box of: int32>>two' -> "), 0);
    EXPECT_NE(output.find("2 filled-in generics, "), std::string::npos) << output;

    explain(std::string(BOB_TEST_PROGRAMS_DIR) + "/run/blocks.bob", 0);
    EXPECT_NE(output.find("0 filled-in generics, 0 of this unit's "), std::string::npos) << output;
}

TEST_F(EndToEnd, DumpLlvmPrintsTheModule)
{
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/run/factorial.bob";
    options.dumpLlvm = true;
    std::string output;
    std::string diagnostics;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    EXPECT_EQ(driver.run(options), 0) << diagnostics;
    EXPECT_NE(output.find("define i32 @bobMain(ptr"), std::string::npos) << output;
    EXPECT_NE(output.find("llvm.smul.with.overflow.i32"), std::string::npos) << output;
}

TEST_F(EndToEnd, ProvenRangesDropChecks)
{
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/provenRanges.bob";
    options.dumpLlvm = true;
    std::string output;
    std::string diagnostics;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    ASSERT_EQ(driver.run(options), 0) << diagnostics;
    auto body = [&](const std::string& message) {
        size_t start = output.find("@\"bob.provenRanges." + message + "\"(");
        if (start == std::string::npos) {
            start = output.find("@bob.provenRanges." + message + "(");
        }
        EXPECT_NE(start, std::string::npos) << message;
        size_t end = output.find("\n}\n", start);
        return start == std::string::npos ? std::string() : output.substr(start, end - start);
    };
    auto traps = [](const std::string& code, int reason) {
        return code.find("@bobRuntimeTrap(i32 " + std::to_string(reason) + ")") != std::string::npos;
    };
    const int overflow = 1;
    const int outOfRange = 6;
    const int badIndex = 8;
    std::string loopIndex = body("loopIndex");
    EXPECT_FALSE(traps(loopIndex, outOfRange)) << loopIndex;
    std::string doubled = body("doubled:");
    EXPECT_FALSE(traps(doubled, outOfRange)) << doubled;
    EXPECT_FALSE(traps(doubled, overflow)) << doubled;
    std::string increment = body("increment:");
    EXPECT_TRUE(traps(increment, outOfRange)) << increment;
    EXPECT_FALSE(traps(increment, overflow)) << increment;
    std::string anything = body("anything:");
    EXPECT_TRUE(traps(anything, outOfRange)) << anything;
    EXPECT_TRUE(traps(anything, overflow)) << anything;
    std::string lanes = body("lanes");
    EXPECT_FALSE(traps(lanes, badIndex)) << lanes;
}

TEST_F(EndToEnd, PortsAndCpuMessagesAreFixedInlineAsm)
{
    for (int optLevel : {0, 2}) {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/hardwareInstructions.bob";
        options.target = bob::TargetSystem::windows;   // x86-64
        options.dumpLlvm = true;
        options.optLevel = optLevel;
        std::string output;
        std::string diagnostics;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(diagnostics);
        bob::driver::Driver driver(out, err);
        ASSERT_EQ(driver.run(options), 0) << diagnostics;
        const char* expected[] = {
            "asm sideeffect \"inb %dx, %al\", \"={al},{dx},~{memory}\"",
            "asm sideeffect \"outb %al, %dx\", \"{al},{dx},~{memory}\"",
            "asm sideeffect \"inw %dx, %ax\", \"={ax},{dx},~{memory}\"",
            "asm sideeffect \"inl %dx, %eax\", \"={eax},{dx},~{memory}\"",
            "asm sideeffect \"outl %eax, %dx\", \"{eax},{dx},~{memory}\"",
            "asm sideeffect \"pause\", \"~{memory}\"",
            "asm sideeffect \"cli\", \"~{memory}\"",
            "asm sideeffect \"sti\", \"~{memory}\"",
            "asm sideeffect \"hlt\", \"~{memory}\"",
            "asm sideeffect \"rdmsr\", \"={eax},={edx},{ecx},~{memory}\"(i32 -1073741696)",
            "asm sideeffect \"wrmsr\", \"{ecx},{eax},{edx},~{memory}\"",
            "asm sideeffect \"movq %cr3, $0\", \"=r,~{memory}\"",
            "asm sideeffect \"movq $0, %cr3\", \"r,~{memory}\"",
            "asm sideeffect \"movq %cr2, $0\", \"=r,~{memory}\"",
            "asm sideeffect \"invlpg ($0)\", \"r,~{memory}\"",
            "asm sideeffect \"lgdt ($0)\", \"r,~{memory}\"",
            "asm sideeffect \"lidt ($0)\", \"r,~{memory}\"",
        };
        for (const char* text : expected) {
            EXPECT_NE(output.find(text), std::string::npos) << "-O" << optLevel << ": " << text << "\n" << output;
        }
    }
    // The asm text must assemble: build the executable (it is never run, the instructions are privileged).
    // An object is enough elsewhere: only Windows has the runtime to link with.
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/hardwareInstructions.bob";
    options.target = bob::TargetSystem::windows;
    options.compileOnly = bob::hostSystem != bob::TargetSystem::windows;
    options.outputPath = std::string(workDir_) + (options.compileOnly ? "/hardware.obj" : "/hardware.exe");
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    std::string diagnostics;
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(err, err);
    EXPECT_EQ(driver.run(options), 0) << diagnostics;
}

TEST_F(EndToEnd, LintWarnsAndFixesInPlace)
{
    const std::string source = "program tidy\r\n{\r\n    @[noalloc] @[async] unsafe msg go -> int32 {\r\n"
                               "        if (1 > 0) { return 1; }\r\n        return 0;\r\n    }\r\n"
                               "    msg main: (args: array) -> int32 { return 0; }\r\n}\r\n";
    std::string path = workPath("tidy.bob");
    {
        std::error_code error;
        llvm::raw_fd_ostream file(path, error);
        file << source;
    }
    auto runDriver = [&](bob::driver::LintMode mode, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = path;
        options.syntaxOnly = true;
        options.lint = mode;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    };
    std::string warned;
    EXPECT_EQ(runDriver(bob::driver::LintMode::warn, warned), 0) << warned;
    EXPECT_NE(warned.find("warning: write a declaration's attributes as one group, in the canonical order: '@[async, noalloc]' [lint.attributeGroups]"),
              std::string::npos)
        << warned;
    EXPECT_NE(warned.find("[lint.conditionParentheses]"), std::string::npos) << warned;

    std::string fixed;
    EXPECT_EQ(runDriver(bob::driver::LintMode::fix, fixed), 0) << fixed;
    EXPECT_NE(fixed.find("2 fixed"), std::string::npos) << fixed;
    auto rewritten = llvm::MemoryBuffer::getFile(path, false);
    ASSERT_TRUE(rewritten);
    std::string text((*rewritten)->getBuffer());
    EXPECT_NE(text.find("    @[async, noalloc] unsafe msg go -> int32 {\r\n        if 1 > 0 { return 1; }\r\n"), std::string::npos) << text;

    std::string again;
    EXPECT_EQ(runDriver(bob::driver::LintMode::warn, again), 0);
    EXPECT_EQ(again.find("[lint."), std::string::npos) << again;
}

TEST_F(EndToEnd, StackObjectsHaveNoRefcountCalls)
{
    bob::driver::DriverOptions options;
    options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/run/stackRefcount.bob";
    options.dumpLlvm = true;
    std::string output;
    std::string diagnostics;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(diagnostics);
    bob::driver::Driver driver(out, err);
    ASSERT_EQ(driver.run(options), 0) << diagnostics;
    size_t begin = output.find("define internal i32 @\"bob.stackRefcount.main:\"");
    ASSERT_NE(begin, std::string::npos) << output;
    std::string mainBody = output.substr(begin, output.find("\n}\n", begin) - begin);
    EXPECT_EQ(mainBody.find("@bobRetain"), std::string::npos) << mainBody;
    EXPECT_EQ(mainBody.find("@bobRelease"), std::string::npos) << mainBody;
}

namespace {

// Compiles `body` (the statements of a `main:`) with `items` at unit level, and
// returns the compiler's output; `exitCode` gets the driver's result.
std::string compileSource(const std::string& directory, const std::string& items, const std::string& messages, int& exitCode)
{
    std::string source = "program probe, 1.0.0\n{\n" + items + "\n" + messages +
                         "\nmsg main: (args: array) -> int32 { return 0; }\n}\n";
    llvm::SmallString<260> path(directory);
    llvm::sys::path::append(path, "probe.bob");
    {
        std::error_code error;
        llvm::raw_fd_ostream file(path, error);
        file << source;
    }
    llvm::SmallString<260> exe(directory);
    llvm::sys::path::append(exe, "probe.exe");
    bob::driver::DriverOptions options;
    options.inputPath = std::string(path);
    options.outputPath = std::string(exe);
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    std::string output;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(output);
    bob::driver::Driver driver(out, err);
    exitCode = driver.run(options);
    return output;
}

}

TEST_F(EndToEnd, CompileTimeFailuresAreCompileErrors)
{
    int exitCode = 0;
    std::string output = compileSource(workPath(""), "@[constant] BAD := self divide: 0;", "msg divide: (n: int32) -> int32 { return 10 / n; }", exitCode);
    EXPECT_NE(exitCode, 0);
    EXPECT_NE(output.find("couldn't run constant 'BAD': it trapped: division by zero"), std::string::npos) << output;

    output = compileSource(workPath(""), "@[constant] LIMIT := self limit;",
                           "msg limit -> int32 { check that: 3 > 5 because: \"the limit is above five\"; return 3; }", exitCode);
    EXPECT_NE(exitCode, 0);
    EXPECT_NE(output.find("bob: check failed in 'limit': the limit is above five"), std::string::npos) << output;

    output = compileSource(workPath(""), "@[compiletime] { compiler warning: \"just so you know\"; compiler error: \"stop here\"; }", "", exitCode);
    EXPECT_NE(exitCode, 0);
    EXPECT_NE(output.find("warning: just so you know"), std::string::npos) << output;
    EXPECT_NE(output.find("error: stop here [compiletime.error]"), std::string::npos) << output;

    output = compileSource(workPath(""), "@[constant] A := self viaB;\n@[constant] B := A + 1;", "msg viaB -> int32 { return B; }", exitCode);
    EXPECT_NE(exitCode, 0);
    EXPECT_NE(output.find("constant"), std::string::npos) << output;

    output = compileSource(workPath(""), "@[constant] size: uint8 := 4;\n@[compiletime] { if size <> 4 { compiler error: \"no\"; } }", "", exitCode);
    EXPECT_EQ(exitCode, 0) << output;

    // A C import that only the final link supplies: compile-time code can't call it.
    // (Merely sitting beside a constant is fine: boundInterrupts.bob, uefiInterrupts.bob.)
    output = compileSource(workPath(""), "class Asm { @[extern: \"C\"] msg bobTestNoted -> uint64; }\n@[constant] SEEN: uint64 := self read;",
                           "msg read -> uint64 { return unsafe (Asm bobTestNoted); }", exitCode);
    EXPECT_NE(exitCode, 0);
    EXPECT_NE(output.find("couldn't run constant 'SEEN': it trapped: a call to a C function that only the final program links in "
                          "('bobTestNoted' comes from an object or library linked into the final program"),
              std::string::npos)
        << output;

    // Without @[constant], a unit-level declaration is an error (mutable globals come later).
    output = compileSource(workPath(""), "plain := 3;", "", exitCode);
    EXPECT_NE(exitCode, 0);
    EXPECT_NE(output.find("must be a constant: '@[constant] NAME := value;'"), std::string::npos) << output;
    EXPECT_EQ(output.find("error: no"), std::string::npos) << output;
}

namespace {

std::string readProgramFile(const char* name)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
        llvm::MemoryBuffer::getFile(std::string(BOB_TEST_PROGRAMS_DIR) + "/modules/" + name);
    return buffer ? std::string((*buffer)->getBuffer()) : std::string();
}

}

// Phase 7's exit criterion: a program built from a module and a static library,
// each compiled on its own, Pascal-unit style (design §11.5).
class Modules : public EndToEnd {
protected:
    void write(const std::string& name, const std::string& text)
    {
        std::error_code error;
        llvm::raw_fd_ostream file(workPath(name.c_str()), error);
        file << text;
    }

    std::string readWork(const char* name)
    {
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> text = llvm::MemoryBuffer::getFile(workPath(name), false, false, true);
        EXPECT_TRUE(static_cast<bool>(text)) << name;
        return text ? std::string((*text)->getBuffer()) : std::string();
    }

    int build(const std::string& name, std::string& output, bool compileOnly = false, std::vector<std::string> linkInputs = {},
              std::vector<std::string> defInputs = {})
    {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.compileOnly = compileOnly;
        options.linkInputs = std::move(linkInputs);
        options.defInputs = std::move(defInputs);
        output.clear();
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    }

    // `bobc --make <name>`, in this process unless `configure` sets a compiler and jobs.
    int make(const std::string& name, std::string& output, const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.make = true;
        options.verbose = true;
        options.jobs = 1;
        if (configure) {
            configure(options);
        }
        output.clear();
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    }

    llvm::sys::TimePoint<> modified(const char* name)
    {
        llvm::sys::fs::file_status status;
        EXPECT_FALSE(llvm::sys::fs::status(workPath(name), status)) << name;
        return status.getLastModificationTime();
    }

    void writeModuleProgram()
    {
        for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
            write(name, readProgramFile(name));
        }
    }
};

// Windows takes 32,767 characters in a command line, which the libraries of a few hundred modules fill.
TEST_F(Modules, LinksMoreLibrariesThanACommandLineTakes)
{
    const std::string folder = "caf\xC3\xA9 with spaces/";
    ASSERT_FALSE(llvm::sys::fs::create_directory(workPath(folder.c_str())));
    write(folder + "kit.bob", "module kit, 1.0.0\n{\n    interface { @[extern: \"C\"] msg answer -> int32 { return 42; } }\n}\n");
    write("app.bob", "program app, 1.0.0\n{\n    @[extern: \"C\"] msg answer -> int32;\n    msg main: (args: array) -> int32 { return unsafe (self answer); }\n}\n");
    std::string output;
    ASSERT_EQ(build(folder + "kit.bob", output), 0) << output;
    const std::string library = workPath((folder + bob::staticLibraryName(bob::hostSystem, "kit")).c_str());
    ASSERT_EQ(build("app.bob", output, false, std::vector<std::string>(40000 / library.size(), library)), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 42);
}

// Every step takes paths as UTF-8, whatever the code page: the source, the interface it imports, the
// library it links, the executable and the depfile.
TEST_F(Modules, FoldersOutsideTheCodePage)
{
    const std::string folder = "caf\xC3\xA9_\xE6\x97\xA5\xE6\x9C\xAC/";
    ASSERT_FALSE(llvm::sys::fs::create_directory(workPath(folder.c_str())));
    for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
        write(folder + name, readProgramFile(name));
    }
    std::string output;
    ASSERT_EQ(make(folder + "app.bob", output, [&](bob::driver::DriverOptions& options) { options.depFile = workPath((folder + "app.d").c_str()); }), 0) << output;
    EXPECT_TRUE(llvm::sys::fs::exists(workPath((folder + "geometry.bobi").c_str())));
    EXPECT_EQ(runExe(workPath((folder + "app.exe").c_str())).exitCode, 0);
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> rule = llvm::MemoryBuffer::getFile(workPath((folder + "app.d").c_str()));
    ASSERT_TRUE(static_cast<bool>(rule));
    EXPECT_NE((*rule)->getBuffer().find("caf\xC3\xA9_\xE6\x97\xA5\xE6\x9C\xAC"), llvm::StringRef::npos) << (*rule)->getBuffer().str();
}

// Delphi's make mode: one command builds the modules a program imports, in order, and
// afterwards only what changed (docs/building.md "Make mode").
TEST_F(Modules, MakeBuildsImportedModulesInOrder)
{
    writeModuleProgram();
    std::string output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_LT(output.find("compiling 'geometry' (not built yet)"), output.find("compiling 'shapes' (not built yet)")) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("geometry.bobi"), false, false, true);
    ASSERT_TRUE(static_cast<bool>(written));
    std::string interface = std::string((*written)->getBuffer());
    const std::string target = bob::hostSystem == bob::TargetSystem::windows ? "" : std::string(" target=") + bob::targetName(bob::hostSystem);
    EXPECT_NE(interface.find("built: \"O0 cpu=baseline profile=hosted" + target + " reflect=invoke contracts=on traces=on compiler=" + std::string(bob::driver::compilerId()) + "\""), std::string::npos)
        << interface;

    // Nothing changed: nothing is compiled again.
    auto geometryLib = modified("geometry.lib");
    auto shapesLib = modified("shapes.lib");
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("'geometry' is up to date"), std::string::npos) << output;
    EXPECT_NE(output.find("'shapes' is up to date"), std::string::npos) << output;
    EXPECT_EQ(modified("geometry.lib"), geometryLib);
    EXPECT_EQ(modified("shapes.lib"), shapesLib);

    // Implementation only: geometry is compiled again, its interface stays as it was (same
    // file time too), so shapes isn't.
    auto geometryInterface = modified("geometry.bobi");
    std::string changed = readProgramFile("geometry.bob");
    changed.replace(changed.find("(a.x - b.x) abs"), 15, "((a.x - b.x) abs * 1)");
    write("geometry.bob", changed);
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'geometry' (its source changed)"), std::string::npos) << output;
    EXPECT_NE(output.find("'shapes' is up to date"), std::string::npos) << output;
    EXPECT_EQ(modified("geometry.bobi"), geometryInterface);
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);

    // The interface changes: shapes, compiled against the old one, is compiled again
    // (without --make, this is sema.staleModule).
    const std::string oldName = "@[constant] NAME := \"geometry\";";
    changed.replace(changed.find(oldName), oldName.size(), "@[constant] NAME := \"geometry2\";");
    write("geometry.bob", changed);
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'shapes' (the interface of 'geometry' changed)"), std::string::npos) << output;
    // app checks NAME = "geometry" as its check 3: the new constant reached it.
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 3);

    // Other options: the modules' code depends on them.
    ASSERT_EQ(make("app.bob", output, [](bob::driver::DriverOptions& options) { options.optLevel = 2; }), 0) << output;
    EXPECT_NE(output.find("compiling 'geometry' (it was built with other options"), std::string::npos) << output;
    EXPECT_NE(output.find("compiling 'shapes' (it was built with other options"), std::string::npos) << output;

    // --build-all compiles everything again.
    ASSERT_EQ(make("app.bob", output, [](bob::driver::DriverOptions& options) {
                  options.optLevel = 2;
                  options.buildAll = true;
              }),
              0)
        << output;
    EXPECT_NE(output.find("compiling 'geometry' (--build-all)"), std::string::npos) << output;
    EXPECT_NE(output.find("compiling 'shapes' (--build-all)"), std::string::npos) << output;
}

// `--target=linux` (docs/bob-proposal-linux-port.md §3.4), from whichever system bobc runs on.
class LinuxTarget : public Modules {
protected:
    int buildFor(bob::TargetSystem target, const std::string& name, std::string& output,
                 const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        return make(name, output, [&](bob::driver::DriverOptions& options) {
            options.target = target;
            options.make = false;
            options.verbose = false;
            if (configure) {
                configure(options);
            }
        });
    }
    // By the name `target` gives it: readWork's are this system's, so its `app.obj` is `app.o` here but on Windows.
    std::string readObject(bob::TargetSystem target, const std::string& stem)
    {
        llvm::SmallString<260> path(workDir_);
        llvm::sys::path::append(path, stem + bob::objectExtension(target));
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> object = llvm::MemoryBuffer::getFile(path, false, false, true);
        EXPECT_TRUE(static_cast<bool>(object)) << std::string(path);
        return object ? std::string((*object)->getBuffer()) : std::string();
    }
    int buildLinux(const std::string& name, std::string& output, const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        return buildFor(bob::TargetSystem::linuxGnu, name, output, configure);
    }
};

TEST_F(LinuxTarget, ObjectsAndArchivesAreElf)
{
    writeModuleProgram();
    std::string output;
    for (int level : {0, 2}) {
        ASSERT_EQ(buildLinux("app.bob", output,
                             [&](bob::driver::DriverOptions& options) {
                                 options.make = true;
                                 options.compileOnly = true;
                                 options.optLevel = level;
                             }),
                  0)
            << output;
        const std::string object = readWork("app.o");
        // 64-bit, little-endian, relocatable, x86-64.
        EXPECT_EQ(object.substr(0, 6), "\x7F" "ELF\x02\x01");
        EXPECT_EQ(object.substr(16, 4), std::string("\x01\0\x3E\0", 4));
        const std::string library = readWork("libgeometry.a");
        EXPECT_EQ(library.substr(0, 8), "!<arch>\n");
        EXPECT_NE(library.find("geometry.o/"), std::string::npos);
        EXPECT_NE(library.find("\x7F" "ELF"), std::string::npos);
        EXPECT_NE(readWork("geometry.bobi").find(" target=linux "), std::string::npos);
        EXPECT_FALSE(llvm::sys::fs::exists(workPath("") + "/geometry.lib"));
        EXPECT_FALSE(llvm::sys::fs::exists(workPath("libgeometry.bobi")));
    }

    std::string ir;
    ASSERT_EQ(buildLinux("app.bob", ir, [](bob::driver::DriverOptions& options) { options.dumpLlvm = true; }), 0) << ir;
    EXPECT_NE(ir.find("target triple = \"x86_64-unknown-linux-gnu\""), std::string::npos);

    // The same folder for the other system: --make sees that the modules don't fit.
    ASSERT_EQ(buildFor(bob::TargetSystem::windows, "app.bob", output,
                       [](bob::driver::DriverOptions& options) {
                           options.make = true;
                           options.verbose = true;
                           options.compileOnly = true;
                       }),
              0)
        << output;
    EXPECT_NE(output.find("compiling 'geometry'"), std::string::npos) << output;
}

// A large frame touches each of its pages, so it can't step over the guard page: in the code itself, and on Windows
// in __chkstk. The frames here are never written to, so nothing else would touch them.
TEST_F(LinuxTarget, LargeFramesAreProbed)
{
    write("large.ll", "declare void @use(ptr)\ndefine void @large() {\n  %room = alloca [262144 x i8], align 16\n"
                      "  call void @use(ptr %room)\n  ret void\n}\n");
    write("small.ll", "declare void @use(ptr)\ndefine void @small() {\n  %room = alloca [256 x i8], align 16\n"
                      "  call void @use(ptr %room)\n  ret void\n}\n");
    const std::string x64Probe("\x48\xC7\x04\x24\0\0\0\0", 8);   // movq $0, (%rsp)
    const std::string arm64Probe("\xFF\x03\x40\xF9", 4);       // ldr xzr, [sp]
    std::string error;
    const bool hasArm64 = !bob::driver::targetDataLayout(bob::TargetSystem::macos, error).empty();
    for (int level : {0, 2}) {
        auto objectOf = [&](bob::TargetSystem target, const std::string& name) {
            std::string output;
            const int code = buildFor(target, name + ".ll", output, [&](bob::driver::DriverOptions& options) {
                options.compileOnly = true;
                options.optLevel = level;
            });
            EXPECT_EQ(code, 0) << output;
            return readObject(target, name);
        };
        EXPECT_NE(objectOf(bob::TargetSystem::linuxGnu, "large").find(x64Probe), std::string::npos);
        EXPECT_EQ(objectOf(bob::TargetSystem::linuxGnu, "small").find(x64Probe), std::string::npos);
        const std::string windows = objectOf(bob::TargetSystem::windows, "large");
        EXPECT_NE(windows.find("__chkstk"), std::string::npos);
        EXPECT_EQ(windows.find(x64Probe), std::string::npos);
        if (hasArm64) {
            EXPECT_NE(objectOf(bob::TargetSystem::macos, "large").find(arm64Probe), std::string::npos);
        }
    }
}

// `@[links: "x"]`, where libx isn't: the error says where it looked. Only a program looks. linuxLinkTests.cpp has libraries that are there.
TEST_F(LinuxTarget, MissingLibrariesAreErrors)
{
    const std::string body = "{\n    msg main: (args: array) -> int32 { return 0; }\n}\n";
    write("own.bob", "@[links: \"nowhere\"] program own, 1.0.0\n" + body);
    write("binding.bob", "@[links: \"gone\"] module binding, 1.0.0\n{\n    interface { msg size -> int32 { return 4; } }\n}\n");
    write("user.bob", "program user, 1.0.0\nimport binding;\n" + body);
    const auto configure = [&](bob::driver::DriverOptions& options) {
        options.modulePaths = {workPath("modules")};
        options.sdkLibPath = workPath("sdk");
    };
    std::string output;
    EXPECT_EQ(buildLinux("own.bob", output, configure), 1);
    EXPECT_NE(output.find("this unit links 'nowhere', but there's no libnowhere.so or .a in "), std::string::npos) << output;
    EXPECT_NE(output.find(", " + workPath("modules") + ", " + workPath("sdk")), std::string::npos) << output;
    ASSERT_EQ(buildLinux("binding.bob", output, configure), 0) << output;
    EXPECT_EQ(buildLinux("user.bob", output, configure), 1);
    EXPECT_NE(output.find("module 'binding' links 'gone', but there's no libgone.so or .a in "), std::string::npos) << output;
}

// ld.lld makes a position-independent executable from a program, the runtime's archive and libc's stub.
// The runtime here is a stand-in with only what the program calls; the stub is an empty linker script.
TEST_F(LinuxTarget, LinksWithLdLld)
{
    write("rt.ll", "target triple = \"x86_64-unknown-linux-gnu\"\n"
                   "declare i32 @bobMain()\n"
                   "define void @bobRuntimeWrite(i32 %stream, ptr %bytes, i64 %count) {\n"
                   "  %fd = zext i32 %stream to i64\n"
                   "  %r = call i64 asm sideeffect \"syscall\", \"={rax},{rax},{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}\"(i64 1, i64 %fd, ptr %bytes, i64 %count)\n"
                   "  ret void\n}\n"
                   "define void @bobRuntimeTrap(i32 %reason) noreturn {\n  unreachable\n}\n"
                   "define void @_start() noreturn {\n"
                   "  call void asm sideeffect \"andq $$-16, %rsp\", \"~{memory}\"()\n"
                   "  %code = call i32 @bobMain()\n"
                   "  %exit = zext i32 %code to i64\n"
                   "  call void asm sideeffect \"syscall\", \"{rax},{rdi},~{rcx},~{r11}\"(i64 231, i64 %exit)\n"
                   "  unreachable\n}\n");
    ASSERT_FALSE(llvm::sys::fs::copy_file(std::string(BOB_TEST_PROGRAMS_DIR) + "/hello.ll", workPath("hello.ll")));
    std::string output;
    auto withRuntimeHere = [&](bob::driver::DriverOptions& options) { options.runtimeDir = workPath(""); };

    EXPECT_NE(buildLinux("hello.ll", output, withRuntimeHere), 0);
    EXPECT_NE(output.find("no bob runtime for linux: '"), std::string::npos) << output;
    EXPECT_NE(output.find("libbobrt.a' not found"), std::string::npos) << output;

    ASSERT_EQ(buildLinux("rt.ll", output, [](bob::driver::DriverOptions& options) { options.compileOnly = true; }), 0) << output;
    ASSERT_FALSE(bob::driver::writeStaticLibrary(bob::TargetSystem::linuxGnu, workPath("libbobrt.a"), {{workPath("rt.o"), "rt.o"}}));
    write("libc.so.6", "/* nothing */\n");
    ASSERT_EQ(buildLinux("hello.ll", output, withRuntimeHere), 0) << output;
    const std::string image = readWork("hello");
    EXPECT_EQ(image.substr(0, 6), "\x7F" "ELF\x02\x01");
    EXPECT_EQ(image.substr(16, 4), std::string("\x03\0\x3E\0", 4));   // ET_DYN: position-independent
    EXPECT_NE(image.find("/lib64/ld-linux-x86-64.so.2"), std::string::npos);

    // The runtime is built with debug info, which only a program with -g wants.
    bob::driver::LinkJob job;
    job.target = bob::TargetSystem::linuxGnu;
    for (bool debugInfo : {false, true}) {
        job.debugInfo = debugInfo;
        const std::vector<std::string> args = job.buildArguments({});
        EXPECT_EQ(std::count(args.begin(), args.end(), "--strip-debug"), debugInfo ? 0 : 1);
    }
}

// `Class named:` finds a class nothing else refers to, so its entry is in llvm.used, which the linker keeps,
// in the section the target's runtime looks in. The entry of a module's generic class merges with the class.
TEST_F(LinuxTarget, InvokeClassesAreInTheTargetsRegistry)
{
    write("kit.bob", "module kit, 1.0.0\n{\n    interface {\n"
                     "        generic [T: type] { @[reflect: invoke] class Box { public { value: T?; } } }\n    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport kit;\n{\n    @[reflect: invoke] class Unused { public { n: int32 := 1; } }\n"
                     "    msg never { b: kit.Box of: int32; }\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
    for (bob::TargetSystem target : {bob::TargetSystem::windows, bob::TargetSystem::linuxGnu}) {
        const std::string section = target == bob::TargetSystem::windows ? "section \".bobcls$m\"" : "section \"bobcls\"";
        std::string ir;
        ASSERT_EQ(buildFor(target, "kit.bob", ir), 0) << ir;
        ASSERT_EQ(buildFor(target, "app.bob", ir, [](bob::driver::DriverOptions& options) { options.dumpLlvm = true; }), 0) << ir;
        const auto lineOf = [&](const std::string& start) {
            const size_t at = ir.find("\n" + start);
            return at == std::string::npos ? std::string() : ir.substr(at + 1, ir.find('\n', at + 1) - at - 1);
        };
        EXPECT_NE(lineOf("@registry.app.Unused = ").find(section), std::string::npos) << ir;
        const std::string shared = lineOf("@\"registry.kit.Box of: int32\" = ");
        EXPECT_NE(shared.find(section), std::string::npos) << ir;
        EXPECT_NE(shared.find("comdat($\"class.kit.Box of: int32\")"), std::string::npos) << shared;
        const std::string used = lineOf("@llvm.used = ");
        EXPECT_NE(used.find("@registry.app.Unused"), std::string::npos) << used;
        EXPECT_NE(used.find("@\"registry.kit.Box of: int32\""), std::string::npos) << used;
    }
}

TEST_F(LinuxTarget, ImportsForTheOtherSystemAreErrors)
{
    write("size.bob", "module size, 1.0.0\n{\n    interface { msg size -> int32 { return 4; } }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport size;\n{\n    msg main: (args: array) -> int32 { return size size; }\n}\n");
    const auto compileOnly = [](bob::driver::DriverOptions& options) { options.compileOnly = true; };
    std::string output;
    for (bob::TargetSystem target : {bob::TargetSystem::linuxGnu, bob::TargetSystem::windows}) {
        const bob::TargetSystem other = target == bob::TargetSystem::windows ? bob::TargetSystem::linuxGnu : bob::TargetSystem::windows;
        ASSERT_EQ(buildFor(target, "size.bob", output), 0) << output;
        EXPECT_EQ(buildFor(target, "app.bob", output, compileOnly), 0) << output;
        EXPECT_NE(buildFor(other, "app.bob", output, compileOnly), 0);
        EXPECT_NE(output.find(std::string("was compiled for ") + bob::targetName(target) + ", and this unit is for " + bob::targetName(other)),
                  std::string::npos)
            << output;
        EXPECT_NE(output.find("[sema.otherTarget]"), std::string::npos) << output;
    }
}

// LD5: compile-time code runs where bobc does, so it can't run code of a module compiled for the other
// system. Importing that module is fine until a constant needs its code.
TEST_F(LinuxTarget, CompileTimeCodeCantRunTheOtherSystemsModules)
{
    write("kit.bob", "module kit, 1.0.0\n{\n    interface {\n        @[constant] BASE: int32 := 40;\n        msg answer -> int32 { return 42; }\n"
                     "        @[open] class Shape { msg sides -> int32 { return 3; } }\n"
                     "        class Wide { public { a: int64; b: int64; c: int64; d: int64; e: int64; f: int64; } msg sum -> int64 { return a + f; } }\n    }\n}\n");
    const bob::TargetSystem other = bob::hostSystem == bob::TargetSystem::windows ? bob::TargetSystem::linuxGnu : bob::TargetSystem::windows;
    std::string output;
    auto compiles = [&](bob::TargetSystem target, const std::string& declarations) {
        write("app.bob", "program app, 1.0.0\nimport kit;\n{\n" + declarations +
                             "    msg main: (args: array) -> int32 { s: kit.Shape; return kit answer + s sides; }\n}\n");
        return buildFor(target, "app.bob", output, [](bob::driver::DriverOptions& options) { options.compileOnly = true; }) == 0;
    };
    const std::string own = "    @[constant] SUM: int32 := self twice: kit.BASE;\n    msg twice: (n: int32) -> int32 { return n * 2; }\n";
    const std::string message = "    @[constant] ANSWER: int32 := kit answer;\n";
    const std::string object = "    @[constant] SIDES: int32 := self count;\n    msg count -> int32 { s: kit.Shape; return s sides; }\n";

    const std::string fields = "    @[constant] WIDE: int64 := (kit.Wide a: 1 b: 2 c: 3 d: 4 e: 5 f: 6) sum;\n";

    ASSERT_EQ(buildFor(bob::hostSystem, "kit.bob", output), 0) << output;
    for (const std::string& declarations : {own, message, object, fields}) {
        EXPECT_TRUE(compiles(bob::hostSystem, declarations)) << output;
    }
    ASSERT_EQ(buildFor(other, "kit.bob", output), 0) << output;
    EXPECT_TRUE(compiles(other, own)) << output;
    for (const auto& [declarations, name] : {std::pair(message, "ANSWER"), std::pair(object, "SIDES"), std::pair(fields, "WIDE")}) {
        EXPECT_FALSE(compiles(other, declarations));
        EXPECT_NE(output.find(std::string("couldn't run constant '") + name + "': it needs code from module 'kit', which is compiled for " +
                              bob::targetName(other)),
                  std::string::npos)
            << output;
        EXPECT_NE(output.find("[compiletime.otherTarget]"), std::string::npos) << output;
    }
}

// --make writes a module's interface before its code, keeps the program's object, and links it again with the
// modules' archives, under the names they have on Linux.
TEST_F(LinuxTarget, MakeKeepsTheProgramsObject)
{
    if (!llvm::sys::fs::exists(std::string(BOB_TEST_LINUX_RUNTIME_DIR) + "/libbobrt.a")) {
        GTEST_SKIP() << "no build of the runtime for Linux";
    }
    for (const bool parallel : {false, true}) {
        writeModuleProgram();
        const std::string folder = parallel ? "together" : "apart";
        std::string output;
        auto build = [&] {
            return buildLinux("app.bob", output, [&](bob::driver::DriverOptions& options) {
                options.make = true;
                options.verbose = true;
                options.runtimeDir = BOB_TEST_LINUX_RUNTIME_DIR;
                options.unitOutputDir = workPath(folder.c_str());
                if (parallel) {
                    options.jobs = 4;
                    options.compilerPath = std::string(BOB_TEST_RUNTIME_DIR) + hostFile("/bobc.exe");
                }
            });
        };
        ASSERT_EQ(build(), 0) << output;
        const std::string first = readWork("app");
        EXPECT_EQ(first.substr(0, 4), "\x7F" "ELF");
        EXPECT_TRUE(llvm::sys::fs::exists(workPath((folder + "/libgeometry.a").c_str())));
        EXPECT_TRUE(llvm::sys::fs::exists(workPath((folder + "/geometry.bobi").c_str())));
        EXPECT_FALSE(llvm::sys::fs::exists(workPath((folder + "/libgeometry.bobi").c_str())));

        std::string geometry = readProgramFile("geometry.bob");
        const std::string body = "(a.x - b.x) abs";
        geometry.replace(geometry.find(body), body.size(), "((a.x - b.x) abs + 1)");
        write("geometry.bob", geometry);
        ASSERT_EQ(build(), 0) << output;
        EXPECT_NE(output.find("compiling 'geometry'"), std::string::npos) << output;
        EXPECT_NE(output.find("'app' is up to date"), std::string::npos) << output;
        EXPECT_NE(readWork("app"), first);
    }
}

// How System V passes each (LX-12). `many` is variadic, so its call says it.
TEST_F(LinuxTarget, CSignaturesAreSystemV)
{
    write("app.bob", R"(program app, 1.0.0
{
    enum Shape { none; side: real64; code: int32; }
    record Pair { a: int32; b: int32; }
    record Triple { a: int32; b: int32; c: int32; }
    record Mixed { id: int16; x: real32; y: real32; }
    record Reals { a: real64; b: real32; }
    record Wide { a: int64; b: int64; c: int64; }
    record Lanes { v: real32x4; }
    record Broad { v: real32x8; }
    record Broads { all: array of: real32x8 by: [0 to: 1]; }
    @[packed] record Packed { a: uint8; b: int32; }
    @[union] record Either { n: int32; r: real64; }
    class C {
        @[extern: "C"] msg crowd: (a: int64) b: (int64) c: (int64) d: (int64) e: (int64) t: (Triple) n: (int64) -> Triple;
        @[extern: "C"] msg hidden: (a: int64) b: (int64) c: (int64) d: (int64) t: (Triple) -> Wide;
        @[extern: "C"] msg eight: (a: Reals) b: (Reals) c: (Reals) d: (real32) e: (Reals) f: (real32);
        @[extern: "C"] msg mixed: (m: Mixed) -> Mixed;
        @[extern: "C"] msg shape: (s: Shape) e: (Either) -> Shape;
        @[extern: "C"] msg wide: (w: Wide) -> Wide;
        @[extern: "C"] msg lanes: (v: Lanes) b: (Broad) -> Lanes;
        @[extern: "C"] msg packed: (p: Packed) n: (int8) u: (uint16) b: (bool) -> int16;
        @[extern: "C", variadic: 1] msg many: (n: int32) w: (Wide) b: (Broads) p: (Pair);
    }
    msg main: (args: array) -> int32 {
        wide: Wide;
        broads: Broads;
        pair: Pair;
        triple: Triple;
        triple := unsafe (C crowd: 1 b: 2 c: 3 d: 4 e: 5 t: triple n: 6);
        unsafe (C many: 1 w: wide b: broads p: pair);
        return 0;
    }
}
)");
    for (const bool hasAvx : {false, true}) {
        std::string ir;
        ASSERT_EQ(buildLinux("app.bob", ir,
                             [&](bob::driver::DriverOptions& options) {
                                 options.dumpLlvm = true;
                                 options.cpu = hasAvx ? "v3" : "baseline";
                             }),
                  0)
            << ir;
        for (const std::string& expected : {
                 // One register is left for a record that needs two: it goes on the stack, and the next one gets the register.
                 std::string("declare { i64, i64 } @crowd(i64, i64, i64, i64, i64, ptr byval(%record.Triple) align 8, i64)"),
                 // The hidden pointer for the result takes one too.
                 std::string("declare void @hidden(ptr noalias sret(%record.Wide), i64, i64, i64, i64, ptr byval(%record.Triple) align 8)"),
                 // The same for the eight registers of reals.
                 std::string("declare void @eight({ double, double }, { double, double }, { double, double }, float, ptr byval(%record.Reals) align 8, float)"),
                 std::string("declare { i64, float } @mixed({ i64, float })"),
                 std::string("declare { i64, i64 } @shape({ i64, i64 }, i64)"),
                 std::string("declare void @wide(ptr noalias sret(%record.Wide), ptr byval(%record.Wide) align 8)"),
                 // 12 bytes come back as 16, so that's the room they get.
                 std::string("%c.value = alloca { i64, i64 }, align 8"),
                 std::string("declare <4 x float> @lanes(<4 x float>, ") + (hasAvx ? "<8 x float>)" : "ptr byval(%record.Broad) align 32)"),
                 std::string("declare signext i16 @packed(ptr byval(%record.Packed) align 8, i8 signext, i16 zeroext, i1 zeroext)"),
             }) {
            EXPECT_NE(ir.find(expected), std::string::npos) << expected << "\n" << ir.substr(ir.find("declare"), 4000);
        }
        const size_t call = ir.find("call void (i32, ...) @many(");
        ASSERT_NE(call, std::string::npos);
        const std::string line = ir.substr(call, ir.find('\n', call) - call);
        EXPECT_NE(line.find("byval(%record.Wide) align 8"), std::string::npos) << line;
        EXPECT_NE(line.find("byval(%record.Broads) align 32"), std::string::npos) << line;
    }
}

// What bob doesn't pass as C does there, or what C compilers there don't pass alike.
TEST_F(LinuxTarget, CSignaturesThatCantAgreeAreRefused)
{
    auto compiles = [&](bob::TargetSystem target, const std::string& signature, std::string& output, const char* cpu, bool inClass) {
        write("app.bob", "program app, 1.0.0\n{\n    record Pair { a: int64; b: int64; }\n    record Nothing { }\n"
                         "    record Flags { @[bits: 3] low: uint32; @[bits: 5] high: uint32; }\n    record Holder { n: int32; flags: Flags; }\n"
                         "    record Link { next: [pointer to: Link]?; flags: [pointer to: Flags]?; }\n    enum Either { none; flags: Flags; }\n"
                         "    @[packed] record Odd { b: uint16; a: uint8; }\n    record Odds { all: array of: Odd by: [0 to: 1]; x: real32; }\n"
                         "    record Raised { @[align: 8] n: int32; }\n    @[packed] record Lowered { x: int32; y: Raised; }\n"
                         "    @[packed] record Uneven { a: uint8; b: uint16; }\n    record Unevens { all: array of: Uneven by: [0 to: 1]; }\n"
                         "    record Lanes { v: real32x4; }\n    record TwoLanes { v: array of: real32x4 by: [0 to: 1]; }\n"
                         "    record Broad { v: real32x8; }\n    record Broads { v: array of: real32x8 by: [0 to: 1]; }\n    @[union] record EitherBroad { a: Broad; b: real32x8; }\n"
                         "    @[union] record Row { one: real32x4; both: array of: real32x4 by: [0 to: 1]; }\n    record Rows { row: Row; }\n"
                         "    " + std::string(inClass ? "class C { " : "") + "@[extern: \"C\"" + signature + std::string(inClass ? " }\n" : "\n") +
                         "    msg main: (args: array) -> int32 { return 0; }\n}\n");
        return buildFor(target, "app.bob", output, [&](bob::driver::DriverOptions& options) {
                   options.compileOnly = true;
                   options.cpu = cpu;
               }) == 0;
    };
    std::string output;
    for (const auto& [signature, message, cpu] : {std::tuple{"] msg f: (p: Flags);", "'Flags' can't be in a C function's signature on linux: C can lay out the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f: (p: pointer to: Flags);", "the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f -> [pointer to: Flags]?;", "the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f -> Holder;", "'Holder' can't be in a C function's signature on linux: C can lay out the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f: (p: pointer to: Link);", "the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f: (e: Either);", "the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f: (p: Flags) -> int32 { return 0; }", "the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{", variadic: 1] msg f: (n: int32) p: (Flags);", "the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f: (g: cFunction { Flags -> int32 });", "the bit-fields of 'Flags'", "baseline"},
                                                  std::tuple{"] msg f: (p: Nothing);", "'Nothing', an empty record", "baseline"},
                                                  std::tuple{"] msg f: (p: Odds);", "'Odds', a record with unaligned parts", "baseline"},
                                                  std::tuple{"] msg f -> Lowered;", "'Lowered', a record with unaligned parts", "baseline"},
                                                  std::tuple{"] msg f: (p: Row);", "'Row', a union of a vector and a larger array", "v3"},
                                                  std::tuple{", variadic: 1] msg f: (n: int32) p: (Rows);", "'Rows', a union of a vector", "v3"},
                                                  std::tuple{", variadic: 2] msg f: (n: int32) p: (Broad) v: (int32);", "'Broad', a record of one 32-byte vector, can't be an argument of a variadic C function on linux", "v3"},
                                                  std::tuple{", variadic: 1] msg f: (n: int32) p: (EitherBroad);", "'EitherBroad', a record of one 32-byte vector", "v3"}}) {
        // On the program too: its messages are read before the records have their fields.
        for (const bool inClass : {true, false}) {
            EXPECT_FALSE(compiles(bob::TargetSystem::linuxGnu, signature, output, cpu, inClass)) << signature;
            EXPECT_NE(output.find(message), std::string::npos) << signature << output;
            EXPECT_NE(output.find("[sema.unsupported]"), std::string::npos) << signature << output;
            EXPECT_NE(output.find("1 error\n"), std::string::npos) << signature << output;
        }
        if (std::string(signature).find("Nothing") == std::string::npos) {
            EXPECT_TRUE(compiles(bob::TargetSystem::windows, signature, output, cpu, true)) << signature << output;
        }
    }
    for (const auto& [signature, cpu] : {std::pair{"] msg f: (p: Pair) n: (int8) -> uint16;", "baseline"}, std::pair{"] msg f: (g: cFunction { Pair -> Pair });", "baseline"},
                                         std::pair{"] msg f: (b: bool) -> bool;", "baseline"}, std::pair{"] msg f: (p: pointer to: Odds);", "baseline"},
                                         std::pair{"] msg f: (p: Unevens) o: (Odd);", "baseline"}, std::pair{"] msg f: (p: Row) r: (Rows);", "baseline"},
                                         std::pair{"] msg f: (p: TwoLanes) l: (Lanes) b: (Broad) -> EitherBroad;", "v3"}, std::pair{", variadic: 2] msg f: (n: int32) p: (Broads) b: (Broads) -> Broad;", "v3"},
                                         std::pair{", variadic: 2] msg f: (n: int32) p: (Broad) b: (Broad);", "baseline"}, std::pair{", variadic: 1] msg f: (s: string) n: (int16) p: (Lanes);", "baseline"}}) {
        EXPECT_TRUE(compiles(bob::TargetSystem::linuxGnu, signature, output, cpu, true)) << signature << output;
    }
}

// `--target=macos` (docs/bob-proposal-macos-port.md). Homebrew's LLVM makes arm64 code; Windows' build has x86-64 only.
class MacosTarget : public LinuxTarget {
protected:
    void SetUp() override
    {
        LinuxTarget::SetUp();
        std::string error;
        if (bob::driver::targetDataLayout(bob::TargetSystem::macos, error).empty()) {
            GTEST_SKIP() << error;
        }
    }

    int buildMacos(const std::string& name, std::string& output, const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        return buildFor(bob::TargetSystem::macos, name, output, configure);
    }

    // The errors of a program with `declarations`, compiled for `target`; empty when there are none.
    std::string errorsOf(bob::TargetSystem target, const std::string& declarations)
    {
        write("app.bob", "program app, 1.0.0\n{\n" + declarations + "    msg main: (args: array) -> int32 { return 0; }\n}\n");
        std::string output;
        const int code = buildFor(target, "app.bob", output, [](bob::driver::DriverOptions& options) { options.compileOnly = true; });
        return code == 0 ? std::string() : output;
    }
};

TEST_F(MacosTarget, ObjectsAndArchivesAreMachO)
{
    writeModuleProgram();
    std::string output;
    // 64-bit, little-endian, arm64.
    const std::string machO("\xCF\xFA\xED\xFE\x0C\0\0\x01", 8);
    for (int level : {0, 2}) {
        ASSERT_EQ(buildMacos("app.bob", output,
                             [&](bob::driver::DriverOptions& options) {
                                 options.make = true;
                                 options.compileOnly = true;
                                 options.optLevel = level;
                             }),
                  0)
            << output;
        EXPECT_EQ(readWork("app.o").substr(0, 8), machO);
        const std::string library = readWork("libgeometry.a");
        EXPECT_EQ(library.substr(0, 8), "!<arch>\n");
        EXPECT_NE(library.find("geometry.o"), std::string::npos);
        EXPECT_NE(library.find(machO), std::string::npos);
        EXPECT_NE(readWork("geometry.bobi").find(" target=macos "), std::string::npos);
    }
}

// ld64.lld makes a program for macOS 14.4 that needs libSystem only, and signs it.
TEST_F(MacosTarget, LinksWithLd64Lld)
{
    bob::driver::LinkJob job;
    job.target = bob::TargetSystem::macos;
    for (bool debugInfo : {false, true}) {
        job.debugInfo = debugInfo;
        const std::vector<std::string> args = job.buildArguments({});
        EXPECT_EQ(std::count(args.begin(), args.end(), "-S"), debugInfo ? 0 : 1);
    }

    ASSERT_FALSE(llvm::sys::fs::copy_file(std::string(BOB_TEST_PROGRAMS_DIR) + "/hello.ll", workPath("hello.ll")));
    std::string output;
    EXPECT_NE(buildMacos("hello.ll", output, [&](bob::driver::DriverOptions& options) { options.runtimeDir = workPath(""); }), 0);
    EXPECT_NE(output.find("no bob runtime for macos: '"), std::string::npos) << output;
    if (bob::hostSystem != bob::TargetSystem::macos) {
        return;   // no runtime
    }
    ASSERT_EQ(buildMacos("hello.ll", output), 0) << output;
    const std::string image = readWork("hello");
    EXPECT_EQ(image.substr(0, 4), "\xCF\xFA\xED\xFE");
    EXPECT_EQ(image.substr(12, 4), std::string("\x02\0\0\0", 4));   // MH_EXECUTE
    EXPECT_NE(image.find("/usr/lib/libSystem.B.dylib"), std::string::npos);
    EXPECT_EQ(image.find(".dylib", image.find("/usr/lib/libSystem.B.dylib") + 26), std::string::npos) << "another library";
    llvm::StringRef args[] = {"/usr/bin/codesign", "--verify", "--strict", image};
    const std::string path = workPath("hello");
    args[3] = path;
    EXPECT_EQ(llvm::sys::ExecuteAndWait("/usr/bin/codesign", args), 0);
}

// As InvokeClassesAreInTheTargetsRegistry. Two units with one generic class: the linker keeps one entry of it.
TEST_F(MacosTarget, SharedClassesAreRegisteredOnce)
{
    if (bob::hostSystem != bob::TargetSystem::macos) {
        GTEST_SKIP() << "no runtime for macOS here";
    }
    write("kit.bob", "module kit, 1.0.0\n{\n    interface {\n"
                     "        generic [T: type] { @[reflect: invoke] class Box { public { value: T?; } } }\n    }\n}\n");
    write("other.bob", "module other, 1.0.0\nimport kit;\n{\n    interface { msg make { b: kit.Box of: int32; } }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport kit;\nimport other;\n{\n"
                     "    msg main: (args: array) reflector: (r: Reflector) -> int32 {\n        b: kit.Box of: int32;\n        other make;\n"
                     "        return if (Class named: \"kit.Box of: int32\") <> nil and (Class named: \"Box of: int32\") <> nil { 0 } else { 1 };\n    }\n}\n");
    for (int level : {0, 2}) {
        std::string output;
        ASSERT_EQ(buildMacos("app.bob", output,
                             [&](bob::driver::DriverOptions& options) {
                                 options.make = true;
                                 options.optLevel = level;
                             }),
                  0)
            << output;
        EXPECT_EQ(runExe(workPath("app")).exitCode, 0);
        auto object = llvm::object::ObjectFile::createObjectFile(workPath("app"));
        ASSERT_TRUE(static_cast<bool>(object)) << llvm::toString(object.takeError());
        uint64_t bytes = 0;
        for (const llvm::object::SectionRef& section : object->getBinary()->sections()) {
            llvm::Expected<llvm::StringRef> name = section.getName();
            ASSERT_TRUE(static_cast<bool>(name));
            bytes += *name == "__bobcls" ? section.getSize() : 0;
        }
        EXPECT_EQ(bytes, 8u) << "-O" << level;
    }
}

// What bob can't pass as C does there. The rest is in cSignatureTests.cpp.
TEST_F(MacosTarget, CSignaturesThatCantAgreeAreRefused)
{
    const auto errors = [&](const std::string& signature, bool inClass) {
        const std::string message = "    @[extern: \"C\"" + signature + "\n";
        return errorsOf(bob::TargetSystem::macos, (inClass ? "class C {\n" + message + "}\n" : message) +
                                                      "    record Pair { a: int64; b: int64; }\n"
                                                      "    record Flags { @[bits: 3] low: uint32; @[bits: 5] high: uint32; }\n"
                                                      "    record Holder { flags: Flags; }\n"
                                                      "    record Nothing { }\n"
                                                      "    record Lanes { v: real32x4; }\n");
    };
    const std::pair<const char*, const char*> refused[] = {
        {"] msg f: (p: Flags);", "'Flags' can't be in a C function's signature on macos: C can lay out the bit-fields of 'Flags'"},
        {"] msg f -> Holder;", "the bit-fields of 'Flags'"},
        {"] msg f: (p: pointer to: Flags);", "the bit-fields of 'Flags'"},
        {"] msg f: (g: cFunction { Flags -> int32 });", "the bit-fields of 'Flags'"},
        {"] msg f: (p: Nothing);", "'Nothing', an empty record"},
        {", variadic: 1] msg f: (n: int32) p: (Lanes);", "'Lanes', a record with vectors, can't be a variadic argument on macos"},
    };
    // On the program too: its messages are read before the records have their fields.
    for (const bool inClass : {true, false}) {
        for (const auto& [signature, message] : refused) {
            const std::string output = errors(signature, inClass);
            EXPECT_NE(output.find(message), std::string::npos) << signature << output;
            EXPECT_NE(output.find("[sema.unsupported]"), std::string::npos) << signature << output;
            EXPECT_NE(output.find("1 error\n"), std::string::npos) << signature << output;
        }
        for (const char* signature : {"] msg f: (p: Pair) n: (int8) -> uint16;", "] msg f: (g: cFunction { Pair -> Pair });", "] msg f: (p: Lanes) -> Lanes;",
                                      ", variadic: 1] msg f: (n: int32) p: (Pair);", "] msg f: (s: string) -> int64;"}) {
            EXPECT_EQ(errors(signature, inClass), "") << signature;
        }
    }
}

// `@[links: "x"]`: libx.tbd, .dylib or .a in the source's folder or --module-path=, then the SDK's.
TEST_F(MacosTarget, LinksFindLibraries)
{
    if (bob::hostSystem != bob::TargetSystem::macos) {
        GTEST_SKIP() << "no runtime for macOS here";
    }
    const std::string body = "{\n    @[extern: \"C\"] msg answer -> int32;\n    msg main: (args: array) -> int32 { return unsafe (self answer) - 42; }\n}\n";
    write("missing.bob", "@[links: \"nowhere\"] program missing, 1.0.0\n" + body);
    std::string output;
    EXPECT_EQ(buildMacos("missing.bob", output), 1);
    EXPECT_NE(output.find("this unit links 'nowhere', but there's no libnowhere.tbd, .dylib or .a in"), std::string::npos) << output;

    // An archive, here one that bobc makes. Its interface is gone, so only the link can find it.
    write("kit.bob", "module kit, 1.0.0\n{\n    interface { @[extern: \"C\"] msg answer -> int32 { return 42; } }\n}\n");
    ASSERT_EQ(buildMacos("kit.bob", output), 0) << output;
    llvm::sys::fs::remove(workPath("kit.bobi"));
    write("app.bob", "@[links: \"kit\"] program app, 1.0.0\n" + body);
    ASSERT_EQ(buildMacos("app.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);

    if (!bob::driver::Toolchain::findMacosSdkLibrary("libz.tbd", "")) {
        GTEST_SKIP() << "no macOS SDK on this machine";
    }
    write("zip.bob", "@[links: \"z\"] program zip, 1.0.0\n{\n    @[extern: \"C\", symbol: \"crc32\"] msg crc: (start: uint64) text: (string) count: (uint32) -> uint64;\n"
                     "    msg main: (args: array) -> int32 { return if unsafe (self crc: 0 text: \"123456789\" count: 9) = 0xCBF43926 { 0 } else { 1 }; }\n}\n");
    ASSERT_EQ(buildMacos("zip.bob", output), 0) << output;
    EXPECT_EQ(output.find("warning"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("zip.exe")).exitCode, 0);
}

// `Target` answers for the program being built: compile-time code runs here, for a program that may run elsewhere.
TEST_F(LinuxTarget, TargetAnswersWhileCompiling)
{
    using bob::TargetSystem;
    using bob::driver::Profile;
    using Names = std::vector<std::string>;
    const Names v2{"hasSse3", "hasSsse3", "hasSse41", "hasSse42", "hasPopcnt", "hasCmpxchg16b", "hasCrc32c"};
    const Names v3{"hasAvx", "hasAvx2", "hasFma", "hasF16c", "hasBmi", "hasBmi2", "hasLzcnt", "hasMovbe"};
    const Names m1{"hasNeon", "hasLse", "hasCrc32", "hasCrc32c", "hasAes", "hasSha", "hasDotProduct", "hasFp16"};
    const auto join = [](Names a, const Names& b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };
    const Names sizes[] = {{"4", "2"}, {"8", "4"}};
    struct Case {
        TargetSystem system;
        Profile profile;
        const char* cpu;
        const char* os;
        int vectorSize;
        Names features;
    };
    const Case cases[] = {
        {TargetSystem::windows, Profile::hosted, "baseline", "windows", 16, {}},
        {TargetSystem::windows, Profile::hosted, "v2", "windows", 16, v2},
        {TargetSystem::windows, Profile::hosted, "v3", "windows", 32, join(v2, v3)},
        {TargetSystem::linuxGnu, Profile::hosted, "v4", "linux", 64, join(join(v2, v3), {"hasAvx512"})},
        {TargetSystem::linuxGnu, Profile::hosted, "baseline", "linux", 16, {}},
        {TargetSystem::windows, Profile::freestanding, "baseline", "none", 16, {}},
        {TargetSystem::windows, Profile::uefi, "v3", "none", 32, join(v2, v3)},
        {TargetSystem::macos, Profile::hosted, "baseline", "macos", 16, m1},
    };
    for (const Case& each : cases) {
        std::string error;
        const bool isMacos = each.system == TargetSystem::macos;
        if (isMacos && bob::driver::targetDataLayout(TargetSystem::macos, error).empty()) {
            continue;   // Windows' LLVM has x86-64 only
        }
        const bool isWindows = each.system == TargetSystem::windows;
        const bool isUnix = each.profile == Profile::hosted && !isWindows;
        const std::string profile = each.profile == Profile::hosted ? "hosted" : each.profile == Profile::uefi ? "uefi" : "freestanding";
        std::map<std::string, std::string> expected{
            {"os", std::string("TargetOs ") + each.os}, {"isUnix", isUnix ? "true" : "false"}, {"isApple", isMacos ? "true" : "false"},
            {"architecture", isMacos ? "TargetArchitecture arm64" : "TargetArchitecture x64"}, {"profile", "TargetProfile " + profile}, {"pointerSize", "8"},
            {"isLittleEndian", "true"}, {"cacheLineSize", isMacos ? "128" : "64"}, {"vectorSize", std::to_string(each.vectorSize)},
            {"cLongSize", sizes[!isWindows][0]}, {"wideCharSize", sizes[!isWindows][1]}, {"isCCharSigned", "true"}};
        for (const bob::TargetFeature& feature : bob::targetFeatures) {
            const bool has = std::find(each.features.begin(), each.features.end(), feature.message) != each.features.end();
            expected[feature.message] = has ? "true" : "false";
        }
        std::string checks;
        for (const auto& [selector, answer] : expected) {
            checks += "        if (Target " + selector + ") <> (" + answer + ") { compiler error: \"" + selector + " isn't " + answer + "\"; }\n";
        }
        write("facts.bob", "module facts, 1.0.0\n{\n    interface {\n        @[constant] OS := Target os;\n        msg os -> TargetOs { return Target os; }\n    }\n"
                           "    @[compiletime] {\n" + checks + "    }\n}\n");
        std::string output;
        EXPECT_EQ(buildFor(each.system, "facts.bob", output,
                           [&](bob::driver::DriverOptions& options) {
                               options.profile = each.profile;
                               options.cpu = each.cpu;
                           }),
                  0)
            << each.os << ' ' << profile << ' ' << each.cpu << '\n' << output;
        EXPECT_NE(readWork("facts.bobi").find(std::string("TargetOs ") + each.os), std::string::npos) << readWork("facts.bobi");
    }

    // Another unit reads them back from the interface.
    std::string output;
    ASSERT_EQ(buildLinux("facts.bob", output), 1);   // the last case's checks don't hold here
    write("facts.bob", "module facts, 1.0.0\n{\n    interface {\n        @[constant] OS := Target os;\n        msg os -> TargetOs { return Target os; }\n    }\n}\n");
    ASSERT_EQ(buildLinux("facts.bob", output), 0) << output;
    write("app.bob", "program app, 1.0.0\nimport facts;\n{\n    @[compiletime] {\n        if facts.OS <> TargetOs linux { compiler error: \"another system\"; }\n    }\n"
                     "    msg main: (args: array) -> int32 { return if facts os = facts.OS { 0 } else { 1 }; }\n}\n");
    EXPECT_EQ(buildLinux("app.bob", output, [](bob::driver::DriverOptions& options) { options.compileOnly = true; }), 0) << output;
}

// The side of a condition that never runs has no code, at -O0 too, so what it calls needn't exist on this target.
TEST_F(LinuxTarget, UnusedSidesHaveNoCode)
{
    using bob::TargetSystem;
    write("app.bob", "program app, 1.0.0\n{\n"
                     "    @[extern: \"C\"] unsafe msg onlyOnWindows: (n: int32) -> int32;\n"
                     "    @[extern: \"C\"] unsafe msg onlyOnLinux: (n: int32) -> int32;\n"
                     "    @[extern: \"C\"] unsafe msg neverCalled: (n: int32) -> int32;\n"
                     "    msg pick -> int32 {\n"
                     "        return case Target os of { TargetOs windows: { unsafe (self onlyOnWindows: 1) } } else { unsafe (self onlyOnLinux: 1) };\n"
                     "    }\n"
                     "    msg main: (args: array) reflector: (r: Reflector) -> int32 {\n"
                     "        if Target os = TargetOs windows {\n"
                     "            _ := Library load: \"a.dll\" ifFailed { return 1; };\n"
                     "            @[compiletime] { if Target isUnix { compiler error: \"never runs\"; } }\n"
                     "        }\n"
                     "        else { @[compiletime] { if Target isUnix isFalse { compiler error: \"never runs\"; } } }\n"
                     "        if Target os = TargetOs linux and (unsafe (self onlyOnLinux: 2)) = 2 { return 2; }\n"
                     "        n := if Target isUnix { unsafe (self onlyOnLinux: 3) } else { unsafe (self onlyOnWindows: 3) };\n"
                     "        return n + self pick;\n"
                     "    }\n}\n");
    // Loading a library shares bobrt.dll, which bobc looks for even with -c. Only a build on Windows has one.
    const bool needsRuntimeDll = bob::hostSystem != TargetSystem::windows;
    if (needsRuntimeDll) {
        llvm::SmallString<260> path(workDir_);
        llvm::sys::path::append(path, "bobrt.dll");
        std::error_code error;
        llvm::raw_fd_ostream file(path, error);
        ASSERT_FALSE(error) << error.message();
    }
    for (TargetSystem target : {TargetSystem::windows, TargetSystem::linuxGnu}) {
        const bool isWindows = target == TargetSystem::windows;
        for (int level : {0, 2}) {
            std::string output;
            ASSERT_EQ(buildFor(target, "app.bob", output,
                               [&](bob::driver::DriverOptions& options) {
                                   options.compileOnly = true;
                                   options.optLevel = level;
                                   options.explainDispatch = level == 0;
                                   if (isWindows && needsRuntimeDll) {
                                       options.runtimeDir = std::string(workDir_);
                                   }
                               }),
                      0)
                << output;
            const std::string object = readObject(target, "app");
            const auto has = [&](const char* name) { return object.find(name) != std::string::npos; };
            EXPECT_EQ(has("onlyOnWindows"), isWindows) << level;
            EXPECT_EQ(has("onlyOnLinux"), !isWindows) << level;
            EXPECT_EQ(has("bobLibraryLoad"), isWindows) << level;
            EXPECT_FALSE(has("neverCalled")) << level;
            if (level != 0) {
                continue;
            }
            EXPECT_NE(output.find(isWindows ? "not compiled: 'Target os' is TargetOs windows\n" : "not compiled: 'Target os' is TargetOs linux\n"), std::string::npos) << output;
            EXPECT_NE(output.find(isWindows ? "not compiled: 'Target isUnix' is false\n" : "not compiled: 'Target os = TargetOs windows' is false\n"), std::string::npos) << output;
            EXPECT_EQ(output.find("'onlyOnLinux:' ->") != std::string::npos, !isWindows) << output;
        }
    }
}

// An imported constant is what its interface says; a generic class's value blank decides nothing.
TEST_F(LinuxTarget, DecidedByAnotherModulesConstants)
{
    write("facts.bob", "module facts, 1.0.0\n{\n    interface {\n        @[constant] HAS_WINDOWS := Target os = TargetOs windows;\n        @[constant] COUNTED := facts count: 3;\n"
                       "        msg count: (n: int32) -> int32 { return n * 2; }\n"
                       "        generic [N: int32] { class Few { msg pick -> int32 { if N = 1 { return unsafe (facts onlyForOne: 1); } return 0; } } }\n"
                       "        @[extern: \"C\"] unsafe msg onlyForOne: (n: int32) -> int32;\n    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport facts;\n{\n    @[extern: \"C\"] unsafe msg onWindows: (n: int32) -> int32;\n    @[extern: \"C\"] unsafe msg whenCounted: (n: int32) -> int32;\n"
                     "    msg main: (args: array) -> int32 {\n        few: facts.Few of: 2;\n        if facts.HAS_WINDOWS { return unsafe (self onWindows: 1); }\n"
                     "        if facts.COUNTED <> 6 { return unsafe (self whenCounted: 1); }\n        return few pick;\n    }\n}\n");
    std::string output;
    ASSERT_EQ(buildLinux("facts.bob", output), 0) << output;
    ASSERT_EQ(buildLinux("app.bob", output,
                         [](bob::driver::DriverOptions& options) {
                             options.compileOnly = true;
                             options.optLevel = 0;
                         }),
              0)
        << output;
    const std::string object = readWork("app.o");
    EXPECT_EQ(object.find("onWindows"), std::string::npos);
    EXPECT_EQ(object.find("whenCounted"), std::string::npos);
    EXPECT_NE(object.find("onlyForOne"), std::string::npos);
}

class PlatformFolders : public LinuxTarget {
protected:
    // A module that says where it is, in `folder` of the work folder ("" for itself).
    void writeVersion(const std::string& folder, const std::string& name = "clipboard", const std::string& imports = "")
    {
        llvm::sys::fs::create_directories(workPath(folder.c_str()));
        write((folder.empty() ? "" : folder + "/") + name + ".bob",
              "module " + name + ", 1.0.0\n" + imports + "{\n    interface { msg place -> string { return \"" + (folder.empty() ? "plain" : folder) + "\"; } }\n}\n");
    }

    void writeApp(const std::string& name = "clipboard")
    {
        write("app.bob", "program app, 1.0.0\nimport " + name + ";\n{\n    msg main: (args: array) -> int32 { Console printLine: " + name + " place; return 0; }\n}\n");
    }

    int makeFor(bob::TargetSystem target, std::string& output, const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        return buildFor(target, "app.bob", output, [&](bob::driver::DriverOptions& options) {
            options.make = true;
            options.verbose = true;
            options.compileOnly = true;
            if (configure) {
                configure(options);
            }
        });
    }

    // The folder make mode took `name` from, with `/` between its parts.
    std::string takenFrom(const std::string& output, const std::string& name = "clipboard")
    {
        const std::string start = "bobc: '" + name + "' is " + workPath("");
        const size_t at = output.find(start);
        if (at == std::string::npos) {
            return "nowhere: " + output;
        }
        std::string file = output.substr(at + start.size(), output.find('\n', at) - at - start.size());
        std::replace(file.begin(), file.end(), '\\', '/');
        file.erase(0, file.find_first_not_of('/'));
        const size_t slash = file.rfind('/');
        return slash == std::string::npos ? "" : file.substr(0, slash);
    }
};

TEST_F(PlatformFolders, TheMostSpecificWins)
{
    using bob::TargetSystem;
    writeApp();
    const std::pair<TargetSystem, std::vector<std::string>> orders[] = {
        {TargetSystem::windows, {"platform/windows/x64", "platform/windows", ""}},
        {TargetSystem::linuxGnu, {"platform/linux/x64", "platform/linux", "platform/unix", ""}},
        {TargetSystem::windows, {"platform/windows/x64", "platform/x64", ""}},
        {TargetSystem::linuxGnu, {"platform/x64", ""}},
    };
    for (const auto& [target, order] : orders) {
        // From the least specific on, each one takes over from the one before; the others' never count.
        llvm::sys::fs::remove_directories(workPath("platform"));
        for (const char* other : {"platform/macos", "platform/apple", "platform/arm64", "platform/none", "platform/windows/arm64", "platform/linux/arm64"}) {
            writeVersion(other);
        }
        for (auto folder = order.rbegin(); folder != order.rend(); ++folder) {
            writeVersion(*folder);
            std::string output;
            ASSERT_EQ(makeFor(target, output), 0) << output;
            EXPECT_EQ(takenFrom(output), *folder) << output;
            // Without make mode, its interface is found the same way.
            ASSERT_EQ(buildFor(target, "app.bob", output, [](bob::driver::DriverOptions& options) { options.compileOnly = true; }), 0) << output;
        }
        // Interfaces without source, too.
        for (const std::string& folder : order) {
            llvm::sys::fs::remove(workPath((folder + (folder.empty() ? "" : "/") + "clipboard.bob").c_str()));
        }
        std::string output;
        ASSERT_EQ(makeFor(target, output), 0) << output;
        EXPECT_EQ(takenFrom(output), order.front()) << output;
    }
}

TEST_F(PlatformFolders, NeitherASystemNorAProcessorIsMoreSpecific)
{
    using bob::TargetSystem;
    writeApp();
    writeVersion("");
    writeVersion("platform/x64");
    for (const char* rival : {"platform/linux", "platform/unix"}) {
        writeVersion(rival);
        std::string output;
        ASSERT_EQ(buildLinux((std::string(rival) + "/clipboard.bob").c_str(), output), 0) << output;
        ASSERT_EQ(buildLinux("platform/x64/clipboard.bob", output), 0) << output;
        for (const bool isMake : {true, false}) {
            EXPECT_EQ(makeFor(TargetSystem::linuxGnu, output, [&](bob::driver::DriverOptions& options) { options.make = isMake; }), 1) << output;
            std::replace(output.begin(), output.end(), '\\', '/');
            EXPECT_NE(output.find("'clipboard' is in both '"), std::string::npos) << output;
            EXPECT_NE(output.find(std::string(rival) + "/clipboard.bob"), std::string::npos) << output;
            EXPECT_NE(output.find("platform/x64/clipboard.bob"), std::string::npos) << output;
            EXPECT_NE(output.find("put the one to use in platform/linux/x64"), std::string::npos) << output;
            EXPECT_EQ(output.find("[sema.ambiguousImport]") != std::string::npos, !isMake) << output;
        }
        // Only the processor's is for Windows.
        ASSERT_EQ(makeFor(TargetSystem::windows, output), 0) << output;
        EXPECT_EQ(takenFrom(output), "platform/x64");
        llvm::sys::fs::remove_directories(workPath(rival));
    }
    writeVersion("platform/linux");
    writeVersion("platform/linux/x64");
    std::string output;
    ASSERT_EQ(makeFor(TargetSystem::linuxGnu, output), 0) << output;
    EXPECT_EQ(takenFrom(output), "platform/linux/x64");
}

TEST_F(PlatformFolders, SaysWhichPlatformsHaveIt)
{
    using bob::TargetSystem;
    writeApp();
    writeVersion("platform/windows");
    for (const bool isMake : {true, false}) {
        const auto missing = [&](TargetSystem target, bob::driver::Profile profile) {
            std::string output;
            EXPECT_EQ(makeFor(target, output, [&](bob::driver::DriverOptions& options) {
                          options.make = isMake;
                          options.profile = profile;
                      }),
                      1);
            EXPECT_NE(output.find("[sema.importNotFound]"), std::string::npos) << output;
            return output;
        };
        using bob::driver::Profile;
        std::string output = missing(TargetSystem::linuxGnu, Profile::hosted);
        EXPECT_NE(output.find("there's no 'clipboard' for linux; found it for windows [sema"), std::string::npos) << output;
        // Windows' object format doesn't make it a program for Windows.
        output = missing(TargetSystem::windows, Profile::freestanding);
        EXPECT_NE(output.find("there's no 'clipboard' for freestanding programs; found it for windows [sema"), std::string::npos) << output;
        writeVersion("platform/macos/arm64");
        writeVersion("platform/none");
        output = missing(TargetSystem::linuxGnu, Profile::hosted);
        EXPECT_NE(output.find("there's no 'clipboard' for linux on x64; found it for windows, macos on arm64 and freestanding programs"), std::string::npos) << output;
        llvm::sys::fs::remove_directories(workPath("platform/macos"));
        llvm::sys::fs::remove_directories(workPath("platform/none"));
    }
    // There, but not compiled: the ordinary error.
    std::string output;
    EXPECT_EQ(buildFor(TargetSystem::windows, "app.bob", output, [](bob::driver::DriverOptions& options) { options.compileOnly = true; }), 1);
    EXPECT_NE(output.find("can't find module 'clipboard': no clipboard.bobi in"), std::string::npos) << output;
}

TEST_F(PlatformFolders, TheirFilesImportWhatIsBesidePlatform)
{
    using bob::TargetSystem;
    writeApp();
    const std::string imports = "import common;\nimport handles;\n";
    for (const char* folder : {"platform/unix", "platform/windows/x64"}) {
        writeVersion(folder, "clipboard", imports);
    }
    writeVersion("", "common");
    writeVersion("platform/unix", "handles");
    writeVersion("platform/linux", "handles");
    writeVersion("platform/windows", "handles");
    std::string output;
    // `handles` is the program's version of it, not the one beside the importer.
    ASSERT_EQ(makeFor(TargetSystem::linuxGnu, output), 0) << output;
    EXPECT_EQ(takenFrom(output), "platform/unix");
    EXPECT_EQ(takenFrom(output, "handles"), "platform/linux");
    EXPECT_EQ(takenFrom(output, "common"), "");
    ASSERT_EQ(buildLinux("platform/unix/clipboard.bob", output), 0) << output;
    ASSERT_EQ(makeFor(TargetSystem::windows, output), 0) << output;
    EXPECT_EQ(takenFrom(output, "handles"), "platform/windows");
    ASSERT_EQ(buildFor(TargetSystem::windows, "platform/windows/x64/clipboard.bob", output), 0) << output;
}

// Asked directly: only an LLVM with arm64 can build for macOS.
TEST_F(PlatformFolders, MacosHasTwoFamilies)
{
    const bob::sema::ModulePlatform macos{bob::TargetSystem::macos, true};
    const std::vector<std::string> folders = {workPath("")};
    const auto found = [&] { return bob::sema::findModule("clipboard", folders, macos, bob::sema::ModuleFiles::sourcesOrInterfaces); };
    writeVersion("platform/linux");
    writeVersion("platform/x64");
    EXPECT_EQ(found().path, "");
    EXPECT_EQ(bob::sema::otherPlatformsText("clipboard", folders, macos), "there's no 'clipboard' for macos on arm64; found it for linux and x64");
    int expectedRank = 5;
    for (const std::string folder : {"", "platform/unix", "platform/apple", "platform/macos", "platform/macos/arm64"}) {
        writeVersion(folder);
        const bob::sema::FoundModule module = found();
        EXPECT_EQ(bob::sema::platformPartOf(module.path), folder);
        EXPECT_EQ(module.rival, "");
        const std::optional<int> rank = bob::sema::platformRank(module.path, macos);
        ASSERT_TRUE(rank);
        EXPECT_LE(*rank, expectedRank) << folder;
        expectedRank = *rank - 1;
    }
    llvm::sys::fs::remove_directories(workPath("platform/macos"));
    writeVersion("platform/arm64");
    EXPECT_EQ(bob::sema::platformPartOf(found().path), "platform/apple");
    EXPECT_EQ(bob::sema::platformPartOf(found().rival), "platform/arm64");

    using bob::TargetSystem;
    EXPECT_EQ(bob::sema::systemOfFile("a/platform/apple/x.bob", TargetSystem::windows), TargetSystem::macos);
    EXPECT_EQ(bob::sema::systemOfFile("a/platform/unix/x.bob", TargetSystem::macos), TargetSystem::macos);
    EXPECT_EQ(bob::sema::systemOfFile("a/platform/linux/x64/x.bob", TargetSystem::windows), TargetSystem::linuxGnu);
    EXPECT_EQ(bob::sema::systemOfFile("a/platforms/linux/x.bob", TargetSystem::windows), TargetSystem::windows);
}

// A searched folder is finished, its platform folders included, before the next one.
TEST_F(PlatformFolders, ModulePathsHaveThemToo)
{
    using bob::TargetSystem;
    writeApp();
    writeVersion("libs/platform/windows");
    writeVersion("libs");
    writeVersion("more/platform/linux");
    const auto withPaths = [&](bob::driver::DriverOptions& options) { options.modulePaths = {workPath("libs"), workPath("more")}; };
    std::string output;
    ASSERT_EQ(makeFor(TargetSystem::windows, output, withPaths), 0) << output;
    EXPECT_EQ(takenFrom(output), "libs/platform/windows");
    ASSERT_EQ(makeFor(TargetSystem::linuxGnu, output, withPaths), 0) << output;
    EXPECT_EQ(takenFrom(output), "libs");
}

// All of a module's versions have one name in --unit-output-dir=.
TEST_F(PlatformFolders, MakeNoticesAnotherVersion)
{
    writeApp();
    writeVersion("platform/unix");
    writeVersion("platform/linux");
    writeVersion("");
    const auto intoOut = [&](bob::driver::DriverOptions& options) { options.unitOutputDir = workPath("out"); };
    std::string output;
    ASSERT_EQ(makeFor(bob::TargetSystem::linuxGnu, output, intoOut), 0) << output;
    ASSERT_EQ(makeFor(bob::TargetSystem::linuxGnu, output, intoOut), 0) << output;
    EXPECT_NE(output.find("'clipboard' is up to date"), std::string::npos) << output;
    for (const char* gone : {"platform/linux", "platform/unix"}) {
        llvm::sys::fs::remove_directories(workPath(gone));
        ASSERT_EQ(makeFor(bob::TargetSystem::linuxGnu, output, intoOut), 0) << output;
        EXPECT_NE(output.find("compiling 'clipboard' (it was built from '"), std::string::npos) << output;
    }
    ASSERT_EQ(makeFor(bob::TargetSystem::linuxGnu, output, intoOut), 0) << output;
    EXPECT_NE(output.find("'clipboard' is up to date"), std::string::npos) << output;
}

TEST_F(PlatformFolders, TheProgramRunsThisSystemsVersion)
{
    writeApp();
    for (const char* folder : {"platform/windows", "platform/linux", "platform/macos", ""}) {
        writeVersion(folder);
    }
    std::string output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    const RunResult result = runExe(workPath("app.exe"));
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_NE(result.stdOut.find(std::string("platform/") + bob::targetName(bob::hostSystem)), std::string::npos) << result.stdOut;
}

// `bobc --check-targets=`
class TargetCheck : public PlatformFolders {
protected:
    int check(std::string& output, std::vector<bob::TargetSystem> targets = {bob::TargetSystem::windows, bob::TargetSystem::linuxGnu},
              const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        const int code = buildFor(bob::hostSystem, "app.bob", output, [&](bob::driver::DriverOptions& options) {
            options.checkTargets = std::move(targets);
            if (configure) {
                configure(options);
            }
        });
        std::replace(output.begin(), output.end(), '\\', '/');
        return code;
    }

    void writeModule(const std::string& folder, const std::string& body, const std::string& header = "module lab, 1.0.0\n")
    {
        llvm::sys::fs::create_directories(workPath(folder.c_str()));
        write(folder + "/lab.bob", header + "{\n" + body + "\n}\n");
    }

    // What the check says of two versions' `interface { }` sections, for a program that uses nothing of them.
    std::string differences(const std::string& windows, const std::string& linuxOnes)
    {
        write("app.bob", "program app, 1.0.0\nimport lab;\n{\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
        writeModule("platform/windows", "interface {\n" + windows + "\n}");
        writeModule("platform/linux", "interface {\n" + linuxOnes + "\n}");
        std::string output;
        const int code = check(output);
        EXPECT_EQ(code, output.find(" error: ") != std::string::npos ? 1 : 0) << output;
        return output;
    }
};

TEST_F(TargetCheck, TheSampleProgram)
{
    std::string output;
    const auto forSample = [](bob::driver::DriverOptions& options) { options.inputPath = BOB_TEST_PROGRAMS_DIR "/platform/app.bob"; };
    EXPECT_EQ(check(output, {bob::TargetSystem::windows, bob::TargetSystem::linuxGnu, bob::TargetSystem::macos}, forSample), 0);
    EXPECT_EQ(output, "");
    ASSERT_EQ(make("app.bob", output,
                   [&](bob::driver::DriverOptions& options) {
                       forSample(options);
                       options.unitOutputDir = workPath("");
                       options.outputPath = workPath("sample.exe");
                   }),
              0)
        << output;
    EXPECT_EQ(runExe(workPath("sample.exe")).exitCode, 0);
}

TEST_F(TargetCheck, AMessageMissingFromOneVersionIsReported)
{
    const std::string output = differences("msg copy: (text: string) { } msg paste -> string { return \"\"; }", "msg paste -> string { return \"\"; }");
    EXPECT_NE(output.find("platform/windows/lab.bob:4:5: error: 'lab copy:' is only there for windows, not for linux ("), std::string::npos) << output;
    EXPECT_NE(output.find("platform/linux/lab.bob) [sema.versionsDiffer]"), std::string::npos) << output;
    EXPECT_NE(output.find("1 error\n"), std::string::npos) << output;
}

TEST_F(TargetCheck, WhatACallerCanWriteMustMatch)
{
    const struct {
        const char* windows;
        const char* linuxOnes;
        const char* expected;
    } cases[] = {
        {"msg size -> int32 { return 1; }", "msg size -> int64 { return 1; }", "'lab size' answers a 'int64' for linux, but answers a 'int32' for windows"},
        {"msg size { }", "msg size -> int64 { return 1; }", "'lab size' answers a 'int64' for linux, but answers nothing for windows"},
        {"msg put: (n: int32) to: (m: int32) { }", "msg put: (n: int32) to: (m: int32?) { }", "'lab put:to:' takes a 'int32?' for 'to:' for linux, but takes a 'int32' for 'to:' for windows"},
        // Written otherwise, though they stand for the same here.
        {"@[alias] type Word := int32; msg put: (n: Word) { }", "@[alias] type Word := int64; msg put: (n: int32) { }", "'lab put:' takes a 'int32'"},
        {"@[noalloc] msg put: (n: int32) { }", "msg put: (n: int32) { }", "'lab put:' isn't '@[noalloc]' for linux, but is '@[noalloc]' for windows"},
        {"msg load { }", "@[async] msg load { }", "'lab load' is '@[async]' for linux"},
        {"msg load -> int32 { return 1; }", "msg load -> int32 { fail 3; }", "'lab load' can fail with a 'int32' for linux, but can't fail for windows"},
        {"msg load -> int32 { fail \"no\"; }", "msg load -> int32 { fail 3; }", "'lab load' can fail with a 'int32' for linux, but can fail with a 'string' for windows"},
        {"msg load -> int32 { return 1; }", "@[extern: \"C\"] msg load -> int32;", "'lab load' is a C function, which needs 'unsafe' for linux"},
        {"@[constant] MOST: int32 := 5;", "@[constant] MOST: int64 := 5;", "'MOST' is a 'int64' for linux, but is a 'int32' for windows"},
        {"@[constant] MOST := 5;", "@[constant] MOST := \"5\";", "'MOST' is a 'string' for linux"},
        {"record Point { x: int32; y: int32; }", "record Point { x: int32; }", "'Point y' is only there for windows"},
        {"record Point { x: int32; y: int32; }", "record Point { y: int32; x: int32; }", "'Point' has its fields in another order for linux than for windows"},
        {"record Point { x: int32; }", "record Point { x: int16; }", "'Point x' is a 'int16' for linux"},
        {"record Point { x: int32; }", "class Point { public { x: int32; } }", "'Point' is a class for linux, but is a record for windows"},
        {"@[alias] type Handle := int32;", "type Handle := int32;", "'Handle' is a type of its own for linux, but is another name for a type for windows"},
        {"type Handle := opaque;", "type Handle := opaque; type Icon := opaque inherits Handle;", "'Icon' is only there for linux"},
        {"enum Color { red; green; }", "enum Color { red; green; blue; }", "'Color blue' is only there for linux"},
        {"enum Token { number: int32; stop; }", "enum Token { number: int64; stop; }", "'Token number' carries a 'int64' for linux"},
        {"enum Color : uint8 { red; }", "enum Color : uint16 { red; }", "'Color' is stored as a 'uint16' for linux"},
        {"class Gauge { public { rate: int32 := 1; } }", "class Gauge { readable { rate: int32 := 1; } }", "'Gauge rate' can only be read for linux"},
        {"@[protocol] class Runs { msg go; } class Go implements Runs { public { n: int32; } msg go { } } class Gauge { public { r: Runs := Go n: 1; } }",
         "@[protocol] class Runs { msg go; } class Go implements Runs { public { n: int32; } msg go { } } class Gauge { public { r: Runs; } }",
         "'Gauge r' has to be given a value when the object is made for linux"},
        {"class Gauge { msg tick { } }", "class Gauge { @[static] msg tick { } }", "'Gauge tick' is only there for windows"},
        {"@[open] class Gauge { msg tick { } }", "class Gauge { msg tick { } }", "'Gauge' isn't '@[open]' for linux"},
        {"class Gauge { msg tick { } }", "class Gauge { msg tick { } msg destroy { } }", "'Gauge' has a 'destroy', so it can't be copied for linux"},
        {"class Gauge { msg tick { } }", "class Gauge { msg tick; }", "'Gauge' is abstract for linux"},
        {"class Gauge { } class Alarm inherits Gauge { }", "class Gauge { } class Alarm { }", "'Alarm' inherits nothing for linux"},
        {"@[protocol] class Runs { msg go; } class Gauge implements Runs { msg go { } }", "@[protocol] class Runs { msg go; } class Gauge { msg go { } }",
         "'Gauge' implements no protocol for linux, but implements 'Runs' for windows"},
        {"@[protocol] class Runs { msg go; }", "@[protocol] class Runs { msg go { } }", "'Runs go' has a body for linux"},
        {"extends int32 { msg twice -> int32 { return self * 2; } }", "extends int64 { msg twice -> int64 { return self * 2; } }", "'int32 twice' is only there for windows"},
        {"namespace net { record Packet { n: int32; } }", "record Packet { n: int32; }", "'net.Packet' is only there for windows"},
        {"generic [T: type] { class Box { public { value: T; } } }", "generic [T: type] { class Box { public { value: T?; } } }", "'Box value' is a 'T?' for linux"},
        {"generic [T: type] { class Box { public { value: T; } } }", "generic [T: type, n: int32] { class Box { public { value: T; } } }",
         "'Box' is generic in '[T: type, n: int32]' for linux"},
        {"generic [T: type] { class Box { public { value: T; } } }", "generic [T: type] { requires T { msg < (o: T) -> bool; } class Box { public { value: T; } } }",
         "'Box' has 'requires T { msg < (o: T) -> bool; }' for linux, but requires nothing of its blanks for windows"},
        {"@[open] class Gauge { private { msg reset { } } }", "@[open] class Gauge { }", "'Gauge reset' is only there for windows"},
        {"@[executor] ui; class Gauge { }", "@[executor] ui; @[runsOn: ui] class Gauge { }", "'Gauge' runs on 'ui' for linux"},
        {"@[shareable] class Gauge { }", "class Gauge { }", "'Gauge' isn't '@[shareable]' for linux"},
        {"@[reflect: invoke] class Gauge { }", "@[reflect: identity] class Gauge { }", "'Gauge' has the reflection level 'identity' for linux"},
        {"type Most := 0 to: 5;", "@[constant] Most := 5;", "'Most' is a constant for linux, but is a range for windows"},
        {"generic [T: type] { extends array of: T { msg second -> T { return self at: 1; } } }", "", "'array of: T second' is only there for windows"},
    };
    for (const auto& each : cases) {
        const std::string output = differences(each.windows, each.linuxOnes);
        EXPECT_NE(output.find(std::string(" error: ") + each.expected), std::string::npos) << each.windows << "\n" << each.linuxOnes << "\n" << output;
        EXPECT_NE(output.find("[sema.versionsDiffer]"), std::string::npos) << output;
    }
}

TEST_F(TargetCheck, WhatOnlyTheModuleSeesMayDiffer)
{
    const struct {
        const char* windows;
        const char* linuxOnes;
    } cases[] = {
        {"@[alias] type Word := int32; msg put: (n: Word) -> array of: Word { return [n]; }", "@[alias] type Word := int64; msg put: (n: Word) -> array of: Word { return [n]; }"},
        {"type Handle := int32; msg open -> Handle { return Handle fromValue: 1; }", "type Handle := uint64; msg open -> Handle { return Handle fromValue: 1; }"},
        {"type Percent := 0 to: 100;", "type Percent := 0 to: 1000;"},
        {"@[constant] MOST: int32 := 5; @[constant] NAMES := [\"a\"];", "@[constant] MOST: int32 := 6; @[constant] NAMES := [\"b\", \"c\"];"},
        {"enum Code { gone := 2; full := 5; }", "enum Code { gone := 7; full := 9; }"},
        {"class Gauge { private { a: int32 := 1; } msg tick { } }", "class Gauge { private { b: string := \"\"; c: int64 := 0; } msg tick { self other; } private { msg other { } } }"},
        {"class Kept { } class Bag { private { k: Kept?; } msg put: (item: Kept) { k := item; } }", "class Kept { } class Bag { private { k: Kept?; } msg put: (other: Kept) { } }"},
        {"class Meter { private { msg reset { } } msg tick { self reset; } }", "class Meter { msg tick { } }"},
        {"class Meter { public { a: int32; b: int32; } }", "class Meter { public { b: int32 := 3; a: int32; } }"},
        {"msg half: (n: int32) -> int32 { pre { check that: n > 0; } return n / 2; }", "msg half: (n: int32) -> int32 { return n / 2; }"},
        {"@[packed] record Mark { a: int8; n: int32; }", "record Mark { a: int8; n: int32; }"},
        // An override is the code's business.
        {"@[open] class Base { @[open] msg go { } } class Gauge inherits Base { @[override] msg go { } }", "@[open] class Base { @[open] msg go { } } class Gauge inherits Base { }"},
        {"namespace net { record P { n: int32; } record Q { p: P; } }", "namespace net { record P { n: int32; } record Q { p: net.P; } }"},
        {"generic [T: type] { class Box { public { value: T; } msg peek -> T { return value; } } }", "generic [E: type] { class Box { public { value: E; } msg peek -> E { return value; } } }"},
        {"msg twice: (n: int32) -> int32 { return n + n; } record A { n: int32; } record B { n: int32; }", "record B { n: int32; } record A { n: int32; } msg twice: (m: int32) -> int32 { return m * 2; }"},
    };
    for (const auto& each : cases) {
        EXPECT_EQ(differences(each.windows, each.linuxOnes), "") << each.windows << "\n" << each.linuxOnes;
    }
    // What isn't exported.
    write("app.bob", "program app, 1.0.0\nimport lab;\n{\n    msg main: (args: array) -> int32 { return lab one; }\n}\n");
    writeModule("platform/windows", "interface { msg one -> int32 { return lab two; } }\nimplementation { msg two -> int32 { return 1; } class Hidden { } }");
    writeModule("platform/linux", "interface { msg one -> int32 { return 1; } }\nimplementation { @[constant] OWN := 5; }");
    std::string output;
    EXPECT_EQ(check(output), 0);
    EXPECT_EQ(output, "");
}

TEST_F(TargetCheck, VersionNumbersMustMatch)
{
    write("app.bob", "program app, 1.0.0\nimport lab;\n{\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
    writeModule("platform/windows", "interface { }");
    writeModule("platform/linux", "interface { }", "module lab, 1.1.0\n");
    std::string output;
    EXPECT_EQ(check(output), 1);
    EXPECT_NE(output.find("platform/linux/lab.bob:1:8: error: 'lab' is version 1.1.0 for linux, but is version 1.0.0 for windows ("), std::string::npos) << output;
}

TEST_F(TargetCheck, ErrorsNameTheSystems)
{
    using bob::TargetSystem;
    write("app.bob", "program app, 1.0.0\nimport lab;\n{\n    msg main: (args: array) -> int32 {\n        if Target isUnix { (ThreadOptions name: \"a\") apartment; }\n        return lab nothing;\n    }\n}\n");
    writeModule("platform/windows", "interface { }");
    writeModule("platform/unix", "interface { }");
    std::string output;
    EXPECT_EQ(check(output, {TargetSystem::windows, TargetSystem::linuxGnu, TargetSystem::macos}), 1);
    EXPECT_NE(output.find("(for windows, linux and macos) [sema."), std::string::npos) << output;
    EXPECT_NE(output.find("program is for linux (for linux) [sema.notOnTarget]"), std::string::npos) << output;
    EXPECT_NE(output.find("program is for macos (for macos) [sema.notOnTarget]"), std::string::npos) << output;
    EXPECT_EQ(output.find("(for windows) "), std::string::npos) << output;

    // A module's error keeps what imports it from being checked, for that system.
    write("app.bob", "program app, 1.0.0\nimport lab;\n{\n    msg main: (args: array) -> int32 { return lab one; }\n}\n");
    writeModule("platform/windows", "interface { msg one -> int32 { return 1; } }");
    writeModule("platform/unix", "interface { msg one -> int32 { return two; } }");
    EXPECT_EQ(check(output), 1);
    EXPECT_NE(output.find("(for linux) [sema.undeclared]"), std::string::npos) << output;
    EXPECT_NE(output.find("bobc: didn't check '"), std::string::npos) << output;
    EXPECT_NE(output.find("app.bob' for linux: 'lab' has errors"), std::string::npos) << output;
    EXPECT_EQ(output.find("[sema.versionsDiffer]"), std::string::npos) << output;

    write("middle.bob", "module middle, 1.0.0\nimport lab;\n{\n    interface { }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport middle;\n{\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
    EXPECT_EQ(check(output), 1);
    EXPECT_NE(output.find("middle.bob' for linux: 'lab' has errors"), std::string::npos) << output;
    EXPECT_NE(output.find("app.bob' for linux: 'lab' has errors"), std::string::npos) << output;

    // Nothing for one of them.
    write("app.bob", "program app, 1.0.0\nimport lab;\n{\n    msg main: (args: array) -> int32 { return lab one; }\n}\n");
    llvm::sys::fs::remove_directories(workPath("platform/unix"));
    EXPECT_EQ(check(output), 1);
    EXPECT_NE(output.find("there's no 'lab' for linux; found it for windows (for linux) [sema.importNotFound]"), std::string::npos) << output;
    EXPECT_EQ(check(output, {TargetSystem::windows}), 0) << output;
}

TEST_F(TargetCheck, WritesNothing)
{
    writeModuleProgram();
    std::string output;
    EXPECT_EQ(check(output), 0) << output;
    std::error_code error;
    for (llvm::sys::fs::directory_iterator file(workPath(""), error), end; file != end && !error; file.increment(error)) {
        EXPECT_TRUE(llvm::StringRef(file->path()).ends_with(".bob")) << file->path();
    }
}

TEST_F(TargetCheck, CompileTimeCodeRunsUnlessItNeedsAModules)
{
    write("lab.bob", "module lab, 1.0.0\n{\n    interface {\n        @[constant] MOST: int32 := 4 * 2;\n        class Box { public { n: int32; a: int64; b: int64; c: int64; d: int64; } msg size -> int32 { return n; } }\n"
                     "        msg twice: (n: int32) -> int32 { return n * 2; }\n    }\n}\n");
    const auto program = [&](const std::string& declarations) {
        write("app.bob", "program app, 1.0.0\nimport lab;\n{\n    " + declarations + "\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
    };
    std::string output;
    const auto verbose = [](bob::driver::DriverOptions& options) { options.verbose = true; };
    for (bob::TargetSystem system : {bob::TargetSystem::windows, bob::TargetSystem::linuxGnu, bob::TargetSystem::macos}) {
        program("@[compiletime] { if MOST <> 9 { compiler error: \"most is \\(MOST)\"; } }");
        EXPECT_EQ(check(output, {system}), 1);
        EXPECT_NE(output.find("error: most is 8 (for " + std::string(bob::targetName(system)) + ") [compiletime.error]"), std::string::npos) << output;

        program("@[constant] FOUR := lab twice: 2; @[constant] NEXT: int32 := FOUR + 1; @[constant] SIZE := (Box n: 3 a: 1 b: 2 c: 3 d: 4) size; @[constant] OWN := MOST + 1;\n"
                "    @[compiletime] { if OWN <> 9 { compiler error: \"own\"; } }");
        EXPECT_EQ(check(output, {system}, verbose), 0) << output;
        EXPECT_NE(output.find("has compile-time code that needs a module's code, which didn't run"), std::string::npos) << output;
    }
}

TEST_F(TargetCheck, InterfacesWithoutSource)
{
    writeApp();
    writeVersion("platform/windows");
    writeVersion("platform/linux");
    std::string output;
    ASSERT_EQ(buildLinux("platform/linux/clipboard.bob", output), 0) << output;
    llvm::sys::fs::remove(workPath("platform/linux/clipboard.bob"));
    EXPECT_EQ(check(output), 0);
    EXPECT_NE(output.find("app.bob:2:8: warning: 'clipboard' isn't the same file for each system, and its versions can't be compared: '"), std::string::npos) << output;
    EXPECT_NE(output.find("platform/linux/clipboard.bobi' has no source [sema.versionsNotCompared]"), std::string::npos) << output;
}

TEST_F(TargetCheck, ImportsThatCantBeTaken)
{
    using bob::TargetSystem;
    writeApp();
    writeVersion("platform/linux");
    writeVersion("platform/x64");
    std::string output;
    EXPECT_EQ(check(output), 1);
    EXPECT_NE(output.find("neither folder is more specific; put the one to use in platform/linux/x64 (for linux) [sema.ambiguousImport]"), std::string::npos) << output;
    llvm::sys::fs::remove_directories(workPath("platform"));

    write("clipboard.bob", "module clipboard, 1.0.0\nimport other;\n{\n    interface { }\n}\n");
    write("other.bob", "module other, 1.0.0\nimport clipboard;\n{\n    interface { }\n}\n");
    EXPECT_EQ(check(output), 1);
    EXPECT_NE(output.find("other.bob:2:8: error: modules can't import each other in a circle: 'clipboard' imports 'other' imports 'clipboard'"), std::string::npos) << output;

    write("clipboard.bob", "module klipboard, 1.0.0\n{\n    interface { }\n}\n");
    EXPECT_EQ(check(output), 1);
    EXPECT_NE(output.find("clipboard.bob:1:8: error: this is 'klipboard', not 'clipboard'"), std::string::npos) << output;
}

// Ports, interrupts and most of `Cpu` are x86-64's; the rest of the unit is checked as usual.
TEST_F(MacosTarget, X64OnlyFeaturesAreRefused)
{
    const std::pair<const char*, const char*> cases[] = {
        {"    msg f { a := Cpu cpuid: 1; check that: a.eax <> 0; }\n", "'Cpu cpuid:' needs an x86-64 processor, and macos runs on arm64"},
        {"    msg f -> uint64 { return Cpu timestamp; }\n", "'Cpu timestamp' needs"},
        {"    unsafe msg f: (p: port of: uint8) -> uint8 { return p contents; }\n", "a port's 'contents' needs"},
        {"    unsafe msg f: (p: port of: uint8) { p contents := 1; }\n", "a port's 'contents :=' needs"},
        {"    class K { @[interrupt, static] msg irq: (frame: pointer to: InterruptFrame) { } }\n", "'@[interrupt]' needs"},
    };
    for (const auto& [code, message] : cases) {
        const std::string output = errorsOf(bob::TargetSystem::macos, code);
        EXPECT_NE(output.find(message), std::string::npos) << code << output;
        EXPECT_NE(output.find("[sema.notOnTarget]"), std::string::npos) << code << output;
        EXPECT_NE(output.find("1 error\n"), std::string::npos) << output;
        EXPECT_EQ(errorsOf(bob::TargetSystem::windows, code), "") << code;
    }
    EXPECT_EQ(errorsOf(bob::TargetSystem::macos, "    msg f { Cpu pause; }\n"), "");
    EXPECT_EQ(errorsOf(bob::TargetSystem::macos, "    msg f { if Target architecture = TargetArchitecture x64 { a := Cpu cpuid: 1; check that: a.eax <> 0; } }\n"), "");
}

// A module another bobc built may not fit this one's classes and runtime, whatever its interface says.
TEST_F(Modules, MakeRebuildsWhatAnotherCompilerBuilt)
{
    writeModuleProgram();
    std::string output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    const std::string id = std::string(" compiler=") + bob::driver::compilerId();
    for (const std::string& other : {std::string(" compiler=0123456789abcdef"), std::string()}) {   // and one from before the id
        std::string interface = readWork("geometry.bobi");
        ASSERT_NE(interface.find(id), std::string::npos) << interface;
        interface.replace(interface.find(id), id.size(), other);
        write("geometry.bobi", interface);
        ASSERT_EQ(make("app.bob", output), 0) << output;
        EXPECT_NE(output.find("compiling 'geometry' (it was built by another bobc)"), std::string::npos) << output;
        EXPECT_NE(output.find("'shapes' is up to date"), std::string::npos) << output;
        ASSERT_EQ(make("app.bob", output), 0) << output;
        EXPECT_NE(output.find("'geometry' is up to date"), std::string::npos) << output;
    }
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);
}

// Without its source, all bobc can do is say so: with --make or not, and for a module imported by another.
TEST_F(Modules, WarnsAboutAnImportAnotherCompilerBuilt)
{
    writeModuleProgram();
    std::string output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_EQ(output.find("sema.otherCompiler"), std::string::npos) << output;
    const std::string id = std::string(" compiler=") + bob::driver::compilerId();
    const std::string interface = readWork("geometry.bobi");
    for (const char* name : {"geometry.bob", "shapes.bob"}) {
        ASSERT_FALSE(llvm::sys::fs::remove(workPath(name)));
    }
    write("direct.bob", "program direct, 1.0.0\nimport shapes;\n{\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
    for (const std::string& other : {std::string(" compiler=0123456789abcdef"), std::string()}) {
        std::string changed = interface;
        changed.replace(changed.find(id), id.size(), other);
        write("geometry.bobi", changed);
        for (const char* program : {"app.bob", "direct.bob"}) {
            for (bool making : {false, true}) {
                ASSERT_EQ(making ? make(program, output) : build(program, output), 0) << output;
                const size_t first = output.find("[sema.otherCompiler]");
                EXPECT_NE(output.find("warning: 'geometry' ("), std::string::npos) << output;
                ASSERT_NE(first, std::string::npos) << output;
                EXPECT_EQ(output.find("[sema.otherCompiler]", first + 1), std::string::npos) << output;
                // At this unit's own import, also when the module comes with another.
                EXPECT_TRUE(output.find("direct.bob") == std::string::npos || output.find("direct.bob:2:8: warning") != std::string::npos) << output;
            }
        }
    }
}

// A module built with --dll=bob stays a DLL when --make compiles it again, for the same reasons as any other.
TEST_F(Modules, MakeKeepsBobDlls)
{
    auto writeApi = [&](const std::string& name, const std::string& answer) {
        write(name + ".bob", "module " + name + ", 1.0.0\n{\n    interface {\n        class Box { public { size: int32 := 1; } }\n"
                             "        msg answer -> int32 { return " + answer + "; }\n    }\n}\n");
    };
    auto makeDll = [&](const char* name) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name);
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = true;
        options.bobDll = true;
        std::string output;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        EXPECT_EQ(driver.run(options), 0) << output;
    };
    writeApi("first", "1");
    writeApi("second", "10");
    makeDll("first.bob");
    makeDll("second.bob");
    write("middle.bob", "module middle, 1.0.0\nimport first;\n{\n    interface {\n        msg more -> int32 { b: first.Box; return first answer + b size; }\n    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport first;\nimport second;\nimport middle;\n{\n"
                     "    msg main: (args: array) -> int32 { return first answer + second answer + middle more; }\n}\n");
    std::string output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("'first' is up to date"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 13);

    // Its code changes, not its interface: the import library stays as it was, and it's up to date afterwards.
    writeApi("first", "2");
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'first' (its source changed)"), std::string::npos) << output;
    EXPECT_NE(output.find("'middle' is up to date"), std::string::npos) << output;
    EXPECT_NE(readWork("first.bobi").find("dll: \"" + hostFile("first.dll") + "\""), std::string::npos);
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 15);
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_EQ(output.find("compiling"), std::string::npos) << output;

    ASSERT_FALSE(llvm::sys::fs::remove(workPath("second.dll")));
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'second' (not built yet)"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 15);

    // Both at once, in child processes, with other options.
    ASSERT_EQ(make("app.bob", output, [](bob::driver::DriverOptions& options) {
                  options.optLevel = 2;
                  options.buildAll = true;
                  options.jobs = 4;
                  options.compilerPath = std::string(BOB_TEST_RUNTIME_DIR) + hostFile("/bobc.exe");
              }),
              0)
        << output;
    for (const char* interface : {"first.bobi", "second.bobi"}) {
        EXPECT_NE(readWork(interface).find("dll: \""), std::string::npos) << interface;
        EXPECT_NE(readWork(interface).find("built: \"O2 "), std::string::npos) << interface;
    }
    EXPECT_EQ(readWork("middle.bobi").find("dll: \""), std::string::npos);
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 15);
}

// In parallel: each module in its own bobc process, as soon as its imports are built; the
// outputs in --unit-output-dir, and a depfile naming every source read.
// The interfaces a module reads are more than a command line takes, and --make's own list of them isn't.
TEST_F(Modules, MakeBuildsAModuleWithManyImports)
{
    std::string imports;
    std::string sum = "0";
    for (int i = 0; i < 100; ++i) {
        const std::string name = "part" + std::to_string(i) + std::string(60, 'x');
        write(name + ".bob", "module " + name + ", 1.0.0\n{\n    interface { msg one -> int32 { return 1; } }\n}\n");
        imports += "import " + name + ";\n";
        sum += " + " + name + " one";
    }
    write("all.bob", "module all, 1.0.0\n" + imports + "{\n    interface { msg sum -> int32 { return " + sum + "; } }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport all;\n{\n    msg main: (args: array) -> int32 { return all sum; }\n}\n");
    const std::string units = "units" + std::string(100, 'u');
    std::string output;
    ASSERT_EQ(make("app.bob", output,
                   [&](bob::driver::DriverOptions& options) {
                       options.jobs = 16;
                       options.verbose = false;
                       options.compilerPath = std::string(BOB_TEST_RUNTIME_DIR) + hostFile("/bobc.exe");
                       options.unitOutputDir = workPath(units.c_str());
                       options.listFiles = {workPath("list.txt")};
                       options.depFile = workPath("app.d");
                   }),
              0)
        << output.substr(0, 2000);
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 100);
    EXPECT_NE(readWork("app.d").find("list.txt"), std::string::npos);
}

TEST_F(Modules, MakeCompilesModulesInParallel)
{
    // A diamond: left and right both import base, and can compile at the same time.
    write("base.bob", "module base, 1.0.0\n{\n    interface {\n        msg one -> int32 { return 1; }\n    }\n}\n");
    for (const char* side : {"left", "right"}) {
        write(std::string(side) + ".bob", "module " + std::string(side) + ", 1.0.0\nimport base;\n{\n    interface {\n"
                                              "        msg two -> int32 { return base one + base one; }\n    }\n}\n");
    }
    write("top.bob", "program top, 1.0.0\nimport left;\nimport right;\n{\n"
                     "    msg main: (args: array) -> int32 { return left two + right two - 4; }\n}\n");
    std::string output;
    auto parallel = [&](bob::driver::DriverOptions& options) {
        options.jobs = 4;
        options.compilerPath = std::string(BOB_TEST_RUNTIME_DIR) + hostFile("/bobc.exe");
        options.unitOutputDir = workPath("units");
        options.depFile = workPath("top.d");
    };
    ASSERT_EQ(make("top.bob", output, parallel), 0) << output;
    EXPECT_EQ(runExe(workPath("top.exe")).exitCode, 0);
    for (const char* built : {"units/base.lib", "units/base.bobi", "units/left.lib", "units/left.bobi", "units/right.lib", "units/right.bobi"}) {
        EXPECT_TRUE(llvm::sys::fs::exists(workPath(built))) << built;
    }
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("base.bobi")));
    // base before both sides, each child's output in one piece.
    EXPECT_LT(output.find("compiling 'base'"), output.find("compiling 'left'")) << output;
    EXPECT_LT(output.find("compiling 'base'"), output.find("compiling 'right'")) << output;

    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> depFile = llvm::MemoryBuffer::getFile(workPath("top.d"));
    ASSERT_TRUE(static_cast<bool>(depFile));
    std::string rule = std::string((*depFile)->getBuffer());
    EXPECT_EQ(rule.find("top.exe:"), rule.find("top.exe")) << rule;
    for (const char* read : {"top.bob", "base.bob", "left.bob", "right.bob", "left.bobi"}) {
        EXPECT_NE(rule.find(read), std::string::npos) << read << "\n" << rule;
    }

    // Again: all up to date, and the program is relinked.
    ASSERT_EQ(make("top.bob", output, parallel), 0) << output;
    EXPECT_EQ(output.find("compiling"), std::string::npos) << output;

    // A module that doesn't compile stops the build, and its errors are shown.
    write("right.bob", "module right, 1.0.0\nimport base;\n{\n    interface {\n        msg two -> int32 { return nope; }\n    }\n}\n");
    EXPECT_NE(make("top.bob", output, parallel), 0);
    EXPECT_NE(output.find("right.bob"), std::string::npos) << output;
    EXPECT_NE(output.find("nope"), std::string::npos) << output;
}

// The program is compiled again only when something it was compiled from changed; otherwise its kept object is linked.
// In a chain, where only one module can start at a time, --make writes the interfaces itself and keeps those it has
// read. They and the code are what compiling the modules one by one makes, and everything is reported once.
TEST_F(Modules, MakeBuildsAChain)
{
    const int count = 8;
    auto name = [](int i) { return "link" + std::to_string(i); };
    auto writeLink = [&](int i, const std::string& extra) {
        const std::string before = name(i - 1) + ".Link" + std::to_string(i - 1);
        const std::string own = std::to_string(i);
        write(name(i) + ".bob", "module " + name(i) + ", 1.0.0\n" + (i > 0 ? "import " + name(i - 1) + ";\n" : "") + "{\n    interface {\n" +
                                    (i == 0 ? "        enum Trouble { deep; }\n        generic [T: type] { extends array of: T { msg third -> T { return self at: 2; } } }\n" : "") +
                                    // Compile-time code, which --make leaves to the module's own process.
                                    (i == 4 ? "        @[constant] SIZE := link3.Link3 count3 + 1;\n" : "") +
                                    "        @[open] class Link" + own + (i > 0 ? " inherits " + before : "") + " {\n            public { value" + own + ": int64; }\n" +
                                    "            @[static] msg count" + own + " -> int64 { return " + own + "; }\n" +
                                    "            @[open" + (i > 0 ? ", override, fails: link0.Trouble" : ", fails: Trouble") + "] msg depth: (n: int64) -> int64 { if n > 100 { fail " + (i > 0 ? "link0." : "") + "Trouble deep; } return " + own + " + n; }\n" +
                                    (i > 0 ? "            msg from" + own + ": (link: " + before + ") -> " + before + " { return link; }\n" : "") + extra + "        }\n    }\n}\n");
    };
    for (int i = 0; i < count; ++i) {
        writeLink(i, "");
    }
    write("chain.bob", "program chain, 1.0.0\nimport link7;\nimport link4;\nimport link0;\n{\n    msg main: (args: array) -> int32 {\n"
                       "        link: link0.Link0 := link7.Link7 value7: 1;\n        deep := link depth: 10 ifFailed { [e] return 1; };\n"
                       "        return (deep + SIZE + ([1, 2, 3] third) asInt64) asInt32;\n    }\n}\n");
    std::string output;
    auto configure = [&](const char* folder, unsigned jobs) {
        return [&, folder, jobs](bob::driver::DriverOptions& options) {
            options.jobs = jobs;
            options.compilerPath = std::string(BOB_TEST_RUNTIME_DIR) + hostFile("/bobc.exe");
            options.unitOutputDir = workPath(folder);
        };
    };
    ASSERT_EQ(make("chain.bob", output, configure("chained", 4)), 0) << output;
    EXPECT_EQ(output.find("error"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("chain.exe")).exitCode, 17 + 4 + 3);
    ASSERT_EQ(make("chain.bob", output, configure("chained", 4)), 0) << output;
    EXPECT_EQ(output.find("compiling"), std::string::npos) << output;
    ASSERT_EQ(make("chain.bob", output, configure("inTurn", 1)), 0) << output;
    for (int i = 0; i < count; ++i) {
        // A build of only this module reads every interface from disk.
        ASSERT_FALSE(llvm::sys::fs::create_directories(workPath("alone")));
        bob::driver::DriverOptions options;
        options.inputPath = workPath((name(i) + ".bob").c_str());
        options.outputPath = workPath(("alone/" + name(i) + ".lib").c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        for (int j = 0; j < i; ++j) {
            options.moduleInterfaces.emplace_back(name(j), workPath(("alone/" + name(j) + ".bobi").c_str()));
        }
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << output;
        const std::string alone = readWork(("alone/" + name(i) + ".bobi").c_str());
        EXPECT_FALSE(alone.empty());
        EXPECT_EQ(readWork(("chained/" + name(i) + ".bobi").c_str()), alone);
        EXPECT_EQ(readWork(("inTurn/" + name(i) + ".bobi").c_str()), alone);
    }

    writeLink(2, "            msg broken -> int64 { return nowhere; }\n");
    EXPECT_NE(make("chain.bob", output, configure("chained", 4)), 0);
    const size_t first = output.find("nowhere'");
    ASSERT_NE(first, std::string::npos) << output;
    EXPECT_EQ(output.find("nowhere'", first + 1), std::string::npos) << output;
    EXPECT_EQ(output.find("compiling 'link3'"), std::string::npos) << output;
    writeLink(2, "            msg late -> int64 { return 2; }\n");
    ASSERT_EQ(make("chain.bob", output, configure("chained", 4)), 0) << output;
    EXPECT_EQ(runExe(workPath("chain.exe")).exitCode, 17 + 4 + 3);
}

TEST_F(Modules, MakeKeepsTheProgramsObject)
{
    writeModuleProgram();
    std::string output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'app' (not built yet)"), std::string::npos) << output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("'app' is up to date"), std::string::npos) << output;

    // A body in a module: the program isn't compiled, and has the new code.
    std::string geometry = readProgramFile("geometry.bob");
    const std::string body = "(a.x - b.x) abs";
    geometry.replace(geometry.find(body), body.size(), "((a.x - b.x) abs + 1)");
    write("geometry.bob", geometry);
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("'app' is up to date"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 2);   // app's check 2 is that distance

    // A module's interface.
    const std::string name = "@[constant] NAME := \"geometry\";";
    geometry.replace(geometry.find(name), name.size(), "@[constant] NAME := \"geometry2\";");
    write("geometry.bob", geometry);
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'app' (the interface of 'geometry' changed)"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 5);

    // The program's source, with a time that isn't later: a file put back from elsewhere.
    write("geometry.bob", readProgramFile("geometry.bob"));
    ASSERT_EQ(make("app.bob", output), 0) << output;
    const llvm::sys::TimePoint<> before = modified("app.bob") - std::chrono::hours(1);
    std::string app = readProgramFile("app.bob");
    app.replace(app.find("failures := 0;"), 14, "failures := 40;");
    write("app.bob", app);
    int file = 0;
    ASSERT_FALSE(llvm::sys::fs::openFileForReadWrite(workPath("app.bob"), file, llvm::sys::fs::CD_OpenExisting, llvm::sys::fs::OF_None));
    ASSERT_FALSE(llvm::sys::fs::setLastAccessAndModificationTime(file, before));
    llvm::sys::fs::file_t handle = llvm::sys::fs::convertFDToNativeFile(file);
    ASSERT_FALSE(llvm::sys::fs::closeFile(handle));
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'app' (its source changed)"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 40);

    // Other options, --build-all, and a record cut short.
    ASSERT_EQ(make("app.bob", output, [](bob::driver::DriverOptions& options) { options.optLevel = 2; }), 0) << output;
    EXPECT_NE(output.find("compiling 'app' (it was built with other options"), std::string::npos) << output;
    ASSERT_EQ(make("app.bob", output, [](bob::driver::DriverOptions& options) {
                  options.optLevel = 2;
                  options.buildAll = true;
              }),
              0)
        << output;
    EXPECT_NE(output.find("compiling 'app' (--build-all)"), std::string::npos) << output;
    const std::string record = readWork("app.bobp");
    write("app.bobp", record.substr(0, record.size() - 6));
    ASSERT_EQ(make("app.bob", output, [](bob::driver::DriverOptions& options) { options.optLevel = 2; }), 0) << output;
    EXPECT_NE(output.find("compiling 'app' (not built yet)"), std::string::npos) << output;

    // A program that doesn't compile leaves nothing to link.
    write("app.bob", app + "}");
    EXPECT_NE(make("app.bob", output), 0);
    EXPECT_NE(make("app.bob", output), 0) << output;
}

// A module used only inside another's code: the interface of that one stays, and the program links the new one.
// P33-10: a warning stops the build, in the modules --make compiles too, and in one it had already built.
TEST_F(Modules, WarningsAsErrors)
{
    std::string tally = "module tally, 1.0.0\n{\n    interface { class Tally { msg total -> int32 { totl := 1; return 2; } } }\n}\n";
    write("tally.bob", tally);
    write("app.bob", "program app, 1.0.0\nimport tally;\n{\n    msg main: (args: array of: string) -> int32 { t: Tally; return t total - 2; }\n}\n");
    const auto strict = [](bob::driver::DriverOptions& options) { options.warningsAsErrors = true; };
    std::string output;
    ASSERT_EQ(make("app.bob", output), 0) << output;
    EXPECT_NE(output.find("warning: 'totl' is never read"), std::string::npos) << output;
    EXPECT_NE(make("app.bob", output, strict), 0);
    EXPECT_NE(output.find("error: 'totl' is never read"), std::string::npos) << output;
    EXPECT_NE(output.find("1 error"), std::string::npos) << output;
    // It's still not built.
    EXPECT_NE(make("app.bob", output, strict), 0) << output;

    tally.replace(tally.find("totl := 1; "), 11, "");
    write("tally.bob", tally);
    ASSERT_EQ(make("app.bob", output, strict), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);
}

TEST_F(Modules, MakeLinksAModuleAnImplementationStartsToUse)
{
    write("inner.bob", "module inner, 1.0.0\n{\n    interface {\n        msg seven -> int32 { return 7; }\n    }\n}\n");
    write("outer.bob", "module outer, 1.0.0\n{\n    interface {\n        msg value -> int32 { return 1; }\n    }\n}\n");
    write("user.bob", "program user, 1.0.0\nimport outer;\n{\n    msg main: (args: array) -> int32 { return outer value; }\n}\n");
    std::string output;
    ASSERT_EQ(make("user.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("user.exe")).exitCode, 1);
    write("outer.bob", "module outer, 1.0.0\nimport inner;\n{\n    interface {\n        msg value -> int32 { return inner seven; }\n    }\n}\n");
    ASSERT_EQ(make("user.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("user.exe")).exitCode, 7);
}

// Compile-time code runs an imported module's code, so it needs that compiled, and a new body
// there changes what it computed though no interface of that module says so.
TEST_F(Modules, MakeFollowsCompileTimeCodeIntoModules)
{
    auto writeBase = [&](const std::string& answer) {
        write("base.bob", "module base, 1.0.0\n{\n    interface {\n        msg twice: (n: int32) -> int32 { return " + answer + "; }\n    }\n}\n");
    };
    writeBase("n * 2");
    write("table.bob", "module table, 1.0.0\nimport base;\n{\n    interface {\n        @[constant] SIZE := base twice: 10;\n    }\n}\n");
    write("plain.bob", "module plain, 1.0.0\nimport base;\n{\n    interface {\n        @[constant] LIMIT := 2 + 3;\n"
                       "        msg four -> int32 { return base twice: 2; }\n    }\n}\n");
    write("ct.bob", "program ct, 1.0.0\nimport table;\nimport base;\nimport plain;\n{\n    @[constant] MORE := base twice: 3;\n"
                    "    msg main: (args: array) -> int32 { return SIZE + MORE + plain four; }\n}\n");
    std::string output;
    for (const bool parallel : {false, true}) {
        const auto configure = [&](bob::driver::DriverOptions& options) {
            options.unitOutputDir = workPath(parallel ? "together" : "apart");
            if (parallel) {
                options.jobs = 4;
                options.compilerPath = std::string(BOB_TEST_RUNTIME_DIR) + hostFile("/bobc.exe");
            }
        };
        const std::string folder = parallel ? "together/" : "apart/";
        writeBase("n * 2");
        ASSERT_EQ(make("ct.bob", output, configure), 0) << output;
        EXPECT_EQ(output.find("error"), std::string::npos) << output;
        EXPECT_EQ(runExe(workPath("ct.exe")).exitCode, 30);
        EXPECT_NE(readWork((folder + "table.bobi").c_str()).find("runs: \"base\""), std::string::npos);
        EXPECT_EQ(readWork((folder + "plain.bobi").c_str()).find("runs:"), std::string::npos);
        ASSERT_EQ(make("ct.bob", output, configure), 0) << output;
        EXPECT_EQ(output.find("compiling"), std::string::npos) << output;

        writeBase("n * 3");
        ASSERT_EQ(make("ct.bob", output, configure), 0) << output;
        EXPECT_NE(output.find("compiling 'table' (its compile-time code runs 'base', which was built again)"), std::string::npos) << output;
        EXPECT_NE(output.find("'plain' is up to date"), std::string::npos) << output;
        EXPECT_EQ(runExe(workPath("ct.exe")).exitCode, 45);
        // Only the program's own compile-time code runs `base`; `table` comes out the same.
        ASSERT_EQ(make("ct.bob", output, configure), 0) << output;
        EXPECT_EQ(output.find("compiling"), std::string::npos) << output;
    }
}

// An importer starts from an interface that's written before the code. If the code never comes, the next build
// makes it, whatever the interface says it was built with.
TEST_F(Modules, MakeFinishesAnInterruptedBuild)
{
    writeModuleProgram();
    std::string output;
    const auto parallel = [&](bob::driver::DriverOptions& options) {
        options.jobs = 4;
        options.compilerPath = std::string(BOB_TEST_RUNTIME_DIR) + hostFile("/bobc.exe");
    };
    ASSERT_EQ(make("app.bob", output, parallel), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);

    // What a build leaves when it's stopped between the two: the marker is made last, and the library is gone.
    bob::driver::DriverOptions options;
    options.inputPath = workPath("geometry.bob");
    options.outputPath = workPath("geometry.lib");
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    options.interfaceReady = workPath("missing/ready");
    std::string ignored;
    llvm::raw_string_ostream out(ignored);
    bob::driver::Driver driver(out, out);
    EXPECT_NE(driver.run(options), 0);
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("geometry.bobi")));
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("geometry.lib")));

    ASSERT_EQ(make("app.bob", output, parallel), 0) << output;
    EXPECT_NE(output.find("compiling 'geometry' (not built yet)"), std::string::npos) << output;
    EXPECT_NE(output.find("'shapes' is up to date"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);
}

TEST_F(Modules, MakeReportsImportCycles)
{
    write("a.bob", "module a, 1.0.0\nimport b;\n{\n}\n");
    write("b.bob", "module b, 1.0.0\nimport a;\n{\n}\n");
    write("cyclic.bob", "program cyclic, 1.0.0\nimport a;\n{\n    extends cyclic { @[static] msg main: args:array -> int32 { return 0; } }\n}\n");
    std::string output;
    EXPECT_NE(make("cyclic.bob", output), 0);
    EXPECT_NE(output.find("modules can't import each other in a circle: 'a' imports 'b' imports 'a'"), std::string::npos) << output;

    // A program in the place of a module.
    write("b.bob", "program b, 1.0.0\n{\n}\n");
    EXPECT_NE(make("cyclic.bob", output), 0);
    EXPECT_NE(output.find("is a program, not a module or lib, so 'import b' can't use it"), std::string::npos) << output;
}

TEST_F(Modules, ProgramWithAModuleAndAStaticLibrary)
{
    for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
        write(name, readProgramFile(name));
    }
    std::string output;
    ASSERT_EQ(build("geometry.bob", output), 0) << output;
    ASSERT_EQ(build("shapes.bob", output), 0) << output;
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("geometry.lib")));
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("shapes.bobi")));
    ASSERT_EQ(build("app.bob", output), 0) << output;
    RunResult run = runExe(workPath("app.exe"));
    EXPECT_EQ(run.exitCode, 0);

    // The interface holds declarations only: no bodies, no implementation section.
    std::string interface = readProgramFile("geometry.bob");
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("geometry.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_EQ(bobi.find("Helper"), std::string::npos) << bobi;
    EXPECT_EQ(bobi.find("return "), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[weak] target: geometry.Square?;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[reflect: introspect] class Square implements"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("onChange: block { int32 -> int32 };"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[alias] type Scale := block { int32 -> int32 };"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[constant] SQUARES: array of: int32 := [1, 4, 9, 16, 25];"), std::string::npos) << bobi;

    // Changing only implementation code keeps the interface, so dependents stay valid.
    std::string fingerprint = bobi.substr(bobi.find("interface: \""), 30);
    std::string changed = readProgramFile("geometry.bob");
    changed.replace(changed.find("(a.x - b.x) abs"), 15, "((a.x - b.x) abs * 1)");
    write("geometry.bob", changed);
    ASSERT_EQ(build("geometry.bob", output), 0) << output;
    ASSERT_EQ(build("app.bob", output), 0) << output;
    written = llvm::MemoryBuffer::getFile(workPath("geometry.bobi"));
    EXPECT_NE(std::string((*written)->getBuffer()).find(fingerprint), std::string::npos);

    // Changing the interface makes units compiled against the old one stale.
    const std::string oldName = "@[constant] NAME := \"geometry\";";
    changed.replace(changed.find(oldName), oldName.size(), "@[constant] NAME := \"geometry2\";");
    write("geometry.bob", changed);
    ASSERT_EQ(build("geometry.bob", output), 0) << output;
    EXPECT_NE(build("app.bob", output), 0);
    EXPECT_NE(output.find("'shapes' was compiled against a different interface of 'geometry'"), std::string::npos) << output;
    ASSERT_EQ(build("shapes.bob", output), 0) << output;
    EXPECT_EQ(build("app.bob", output), 0) << output;
}

// Invoke-level reflection across modules: the class registry spans every
// module linked in, and a module that acts through reflection says so in its
// interface, so a program must declare a Reflector to use it.
TEST_F(Modules, ReflectionAcrossModules)
{
    std::string output;
    write("plugins.bob", "module plugins, 1.0.0\n{\n"
                         "    interface {\n"
                         "        @[reflect: invoke] class Widget { public { size: int64 := 5; } msg grow: (n: int64) -> int64 { size := size + n; return size; } }\n"
                         "        msg sizeOf: (name: string) -> int64 {\n"
                         "            result: int64 := 0;\n"
                         "            (Class named: name) ifNotNil: { [c] w: Widget := c new; result := c perform: \"grow:\" on: w with: 1i64; };\n"
                         "            return result;\n"
                         "        }\n"
                         "    }\n"
                         "    implementation { @[reflect: invoke] class Hidden inherits Widget { } }\n"
                         "}\n");
    ASSERT_EQ(build("plugins.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("plugins.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    EXPECT_NE(std::string((*written)->getBuffer()).find("reflector: \"needed\""), std::string::npos) << std::string((*written)->getBuffer());
    // The module's own messages are written at unit level (D6).
    EXPECT_NE(std::string((*written)->getBuffer()).find("\n    msg sizeOf: (name: string) -> int64;\n"), std::string::npos)
        << std::string((*written)->getBuffer());
    EXPECT_EQ(std::string((*written)->getBuffer()).find("extends plugins"), std::string::npos) << std::string((*written)->getBuffer());

    const std::string body = "{\n    msg main: (args: array)%s -> int32 {\n"
                             "        a := plugins sizeOf: \"plugins.Widget\";\n"
                             "        b := plugins sizeOf: \"Hidden\";\n"
                             "        missing := plugins sizeOf: \"host.Widget\";\n"
                             "        return if a = 6 and b = 6 and missing = 0 { 0 } else { 1 };\n"
                             "    }\n}\n";
    auto program = [&](const std::string& reflector) {
        std::string text = body;
        text.replace(text.find("%s"), 2, reflector);
        return "program host, 1.0.0\nimport plugins;\n" + text;
    };
    write("host.bob", program(""));
    EXPECT_NE(build("host.bob", output), 0);
    EXPECT_NE(output.find("the imported module 'plugins' acts through reflection"), std::string::npos) << output;

    write("host.bob", program(" reflector: (r: Reflector)"));
    ASSERT_EQ(build("host.bob", output), 0) << output;
    RunResult run = runExe(workPath("host.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// bob-to-bob DLLs (P12-08), linked at build time: `bobc --dll=bob` writes the DLL, its import
// library and its interface; the program imports it like a module. Both share bobrt.dll, so
// objects, strings and protocol calls cross in both directions, and a trap in the DLL ends
// the program as any trap does.
TEST_F(Modules, BobDllLinkedAtBuildTime)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("api.bob", "lib api, 1.0.0\n{\n    interface {\n"
                     "        @[protocol] class Greeter { msg greet: (name: string) -> string; }\n"
                     "        class Counter { public { count: int64 := 0; } msg bump -> int64 { count := count + 1; return count; } }\n"
                     "        msg makeCounter -> Counter { c: Counter; return c; }\n"
                     "        msg shout: (s: string) -> string { return s + \", loudly!\"; }\n"
                     "        msg ask: (g: Greeter) -> string { return g greet: \"the dll\"; }\n"
                     "        msg divide: (a: int32) by: (b: int32) -> int32 { return a / b; }\n"
                     "        msg here -> ThreadId { return Thread current; }\n"
                     "        msg visit -> int64 { return visits count; }\n"
                     "    }\n"
                     "    implementation {\n        @[shareable] class Visits { private { made: int64; } msg count -> int64 { made := made + 1; return made; } }\n"
                     "        @[threadLocal] visits: Visits;\n    }\n}\n");
    std::string output;
    ASSERT_EQ(buildWith("api.bob", true, output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("api.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    EXPECT_NE(std::string((*written)->getBuffer()).find(", dll: \"" + hostFile("api.dll") + "\", layouts: \""), std::string::npos) << std::string((*written)->getBuffer());

    write("app.bob", "program app, 1.0.0\nimport api;\n{\n"
                     "    class Hello implements Greeter { msg greet: (name: string) -> string { return \"hello from the program to \" + name; } }\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        c := api makeCounter;\n        c bump;\n        n := c bump;\n"
                     "        s := api shout: \"a string made in the program\";\n"
                     "        h: Hello;\n        answer := api ask: h;\n"
                     "        check that: n = 2 and c count = 2 and api here = Thread current;\n"
                     "        api visit;\n"
                     "        t := { return api visit; } startOnNewThread;\n        u := { return api visit; } start;\n"
                     "        check that: t wait = 1 and u wait = 1 and api visit = 2;\n"
                     "        check that: s = \"a string made in the program, loudly!\";\n"
                     "        check that: answer = \"hello from the program to the dll\";\n"
                     "        return 0;\n    }\n}\n");
    ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("bobrt.dll")));
    RunResult run = runExe(workPath("app.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
    EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;

    write("app.bob", "program app, 1.0.0\nimport api;\n{\n    msg main: (args: array) -> int32 {\n"
                     "        return api divide: 1 by: args count asInt32 - args count asInt32;\n    }\n}\n");
    ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 101);
}

// A program and its bob DLLs have one seed: they share tables. A DLL for C reads its own as it loads.
TEST_F(Modules, HashSeedOfDlls)
{
    auto buildDll = [&](const std::string& name, bool bobDll, bool dll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = dll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("api.bob", "lib api, 1.0.0\n{\n    interface {\n"
                     "        msg fill -> set of: string { s: set of: string := [\"one\", \"two\", \"three\", \"four\"]; return s; }\n"
                     "        msg hashOf: (s: string) -> uint64 { return s hash; }\n    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport api;\n{\n    msg main: (args: array) -> int32 {\n"
                     "        s := api fill;\n        s add: \"five\";\n"
                     "        for word in [\"one\", \"two\", \"three\", \"four\", \"five\"] { check that: (s includes: word) and word hash = (api hashOf: word); }\n"
                     "        Console printLine: \"\\(\"one\" hash)\";\n        return 0;\n    }\n}\n");
    std::string output;
    ASSERT_EQ(buildDll("api.bob", true, true, output), 0) << output;
    ASSERT_EQ(buildDll("app.bob", false, false, output), 0) << output;
    auto run = [&](const char* seed) {
        HashSeedVariable variable(seed);
        RunResult result = runExe(workPath("app.exe"), true);
        EXPECT_EQ(result.exitCode, 0) << result.stdErr;
        return result.stdOut;
    };
    const std::string seven = run("7");
    EXPECT_EQ(run("7"), seven);
    EXPECT_NE(run(nullptr), run(nullptr));

    write("forC.bob", "module forC, 1.0.0\n{\n    interface {\n"
                      "        @[extern: \"C\"] msg hashOne -> uint64 { return \"one\" hash; }\n    }\n}\n");
    ASSERT_EQ(buildDll("forC.bob", false, true, output), 0) << output;
#ifdef _WIN32
    auto load = [&](const char* seed) {
        HashSeedVariable variable(seed);
        uint64_t hash = 0;
        HMODULE library = LoadLibraryA(workPath("forC.dll").c_str());
        EXPECT_NE(library, nullptr) << GetLastError();
        if (library != nullptr) {
            hash = reinterpret_cast<uint64_t (*)()>(GetProcAddress(library, "hashOne"))();
            FreeLibrary(library);
        }
        return hash;
    };
    EXPECT_EQ(std::to_string(load("7")) + "\n", seven);
    EXPECT_NE(load(nullptr), load(nullptr));
#else
    // Once: macOS keeps the library, and its seed, when it's closed.
    HashSeedVariable variable("7");
    void* library = dlopen(workPath("forC.dll").c_str(), RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(library, nullptr) << dlerror();
    EXPECT_EQ(std::to_string(reinterpret_cast<uint64_t (*)()>(dlsym(library, "hashOne"))()) + "\n", seven);
#endif
}

// An executor of a library is one for the whole program (P30-01), whether it's linked in or a bob DLL.
TEST_F(Modules, ExecutorOfALibrary)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("shapes.bob", "lib shapes, 1.0.0\n{\n    interface {\n"
                        "        @[executor] ui;\n        namespace deep { @[executor] unused; }\n"
                        "        @[runsOn: ui, async] msg draw: (n: int64) -> int64 { return self plain: n; }\n"
                        "        @[runsOn: ui] msg plain: (n: int64) -> int64 { return n * 2; }\n"
                        "        class Canvas { @[static, runsOn: ui, async] msg paint: (s: string) -> string { return s + \"!\"; } }\n"
                        "    }\n    implementation { @[executor] hidden; msg go { hidden run: { }; } }\n}\n");
    write("app.bob", "program app\nimport shapes;\n{\n"
                     "    @[runsOn: shapes.ui, async] msg mine: (n: int64) -> int64 { return n + (shapes plain: n); }\n"
                     "    @[runsOn: shapes.deep.unused, async] msg other { }\n"
                     "    @[runsOn: shapes.ui, async] msg failing: (n: int64) -> int64 { if n = 3 { fail \"three\"; } return n; }\n"
                     "    msg oops: (n: int64) { if n = 3 { fail \"three\"; } }\n"
                     // A failure leaves `run:` too.
                     "    msg tryIt: (n: int64) -> int64 {\n        shapes.ui run: { self oops: n; };\n        return 1;\n        error { [e] return 2; }\n    }\n"
                     "    msg main -> int32 {\n        sum := shapes.ui run: {\n            worker := {\n"
                     "                defer { shapes.ui stop; }\n"
                     "                a := (async shapes draw: 4) wait;\n                b := (async self mine: 5) wait;\n"
                     "                c := (async shapes.Canvas paint: \"x\") wait;\n"
                     "                d := (async self failing: 3) wait ifFailed { [e] 100 };\n"
                     "                return a + b + c bytes count + d;\n            } start;\n"
                     "            shapes.ui runUntilStopped;\n            return worker wait;\n        };\n"
                     "        check that: sum = 8 + 15 + 2 + 100;\n"
                     "        check that: (self tryIt: 3) = 2 and (self tryIt: 4) = 1;\n"
                     "        shapes.deep.unused run: { async self other; };\n        return 0;\n    }\n}\n");
    write("off.bob", "program off\nimport shapes;\n{\n    msg main -> int32 { return (shapes plain: 1) asInt32; }\n}\n");
    std::string output;
    for (const bool bobDll : moduleForms()) {
        ASSERT_EQ(buildWith("shapes.bob", bobDll, output), 0) << output;
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        const RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << bobDll << run.stdOut;
        EXPECT_NE(buildWith("off.bob", false, output), 0);
        EXPECT_NE(output.find("sema.wrongExecutor"), std::string::npos) << output;
    }
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("shapes.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    const std::string interface = std::string((*written)->getBuffer());
    EXPECT_NE(interface.find("@[executor] ui;"), std::string::npos) << interface;
    EXPECT_NE(interface.find("@[async, runsOn: shapes.ui] msg draw:"), std::string::npos) << interface;
    EXPECT_EQ(interface.find("hidden"), std::string::npos) << interface;

    // A whole class, by class value and through a subclass elsewhere too.
    const auto canvas = [](const std::string& attributes) {
        return "lib canvas, 1.0.0\n{\n    interface {\n        @[executor] ui;\n        " + attributes +
               " class Canvas {\n            public { width: int64; }\n            private { log: string; }\n"
               "            msg wide -> int64 { return width * 2; }\n"
               "            @[open, async] msg grow: (n: int64) -> int64 { width := width + n; return self wide; }\n"
               "            msg destroy { check that: width > 0; }\n        }\n    }\n}\n";
    };
    write("canvas.bob", canvas("@[open, runsOn: ui]"));
    write("draw.bob", "program draw\nimport canvas;\n{\n"
                      "    class Board inherits canvas.Canvas { @[override, async] msg grow: (n: int64) -> int64 { width := width + n * 10; return self wide; } }\n"
                      "    msg main -> int32 {\n        sum := canvas.ui run: {\n            one := canvas.Canvas width: 1;\n            two: canvas.Canvas := Board width: 2;\n"
                      "            worker := {\n                defer { canvas.ui stop; }\n                return ((async one grow: 1) wait) + ((async two grow: 1) wait);\n            } start;\n"
                      "            canvas.ui runUntilStopped;\n            return worker wait;\n        };\n"
                      "        check that: sum = 4 + 24;\n        return 0;\n    }\n}\n");
    write("offCanvas.bob", "program offCanvas\nimport canvas;\n{\n    msg f: (c: canvas.Canvas) -> int64 { return c width; }\n    msg main -> int32 { return 0; }\n}\n");
    for (const bool bobDll : moduleForms()) {
        ASSERT_EQ(buildWith("canvas.bob", bobDll, output), 0) << output;
        ASSERT_EQ(buildWith("draw.bob", false, output), 0) << output;
        const RunResult run = runExe(workPath("draw.exe"));
        EXPECT_EQ(run.exitCode, 0) << bobDll << run.stdOut;
        EXPECT_NE(buildWith("offCanvas.bob", false, output), 0);
        EXPECT_NE(output.find("sema.wrongExecutor"), std::string::npos) << output;
    }

    write("leaky.bob", "module leaky, 1.0.0\n{\n    interface { @[runsOn: ui] class C { } }\n    implementation { @[executor] ui; }\n}\n");
    EXPECT_NE(build("leaky.bob", output), 0);
    EXPECT_NE(output.find("'C' runs on 'ui', which isn't in the interface section"), std::string::npos) << output;
    write("leaky.bob", "module leaky, 1.0.0\n{\n    interface { @[runsOn: ui] msg f { } }\n    implementation { @[executor] ui; }\n}\n");
    EXPECT_NE(build("leaky.bob", output), 0);
    EXPECT_NE(output.find("runs on 'ui', which isn't in the interface section"), std::string::npos) << output;
}

// A payload enum (phase 13) crosses a module boundary: the interface writes its members
// and payload types, and the importer builds values with the same layout.
TEST_F(Modules, PayloadEnumInInterface)
{
    write("tokens.bob", "module tokens, 1.0.0\n{\n    interface {\n"
                        "        record Span { start: uint32; length: uint32; }\n"
                        "        enum Token : uint8 { number: int64; word: Span; open; }\n"
                        "        msg first -> Token { return Token word: (Span start: 3 length: 4); }\n"
                        "        msg size -> int64 { return Token meta size; }\n"
                        "    }\n}\n");
    std::string output;
    ASSERT_EQ(build("tokens.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("tokens.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string interface = std::string((*written)->getBuffer());
    EXPECT_NE(interface.find("enum Token : uint8 { number: int64; word: tokens.Span; open; }"), std::string::npos) << interface;

    write("app.bob", "program app, 1.0.0\nimport tokens;\n{\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        t := tokens first;\n        u := Token number: 7;\n        list: array of: Token := [t, u, Token open];\n"
                     "        check that: Token meta size = tokens size and Token meta size = 16 and list count = 3;\n"
                     "        return 0;\n    }\n}\n");
    ASSERT_EQ(build("app.bob", output), 0) << output;
    RunResult run = runExe(workPath("app.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// Setters (phase 15) cross a static module and a bob DLL: the interface writes custom
// setters as `msg name := v:T;`, a public field satisfies a protocol's getter and setter on
// both sides, and a setter's symbol (`…level:set`) links and exports.
TEST_F(Modules, SettersCrossModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("meters.bob", "lib meters, 1.0.0\n{\n    interface {\n"
                        "        @[protocol] class Framed { msg frame -> string; msg frame := (f: string); }\n"
                        "        class Box implements Framed { public { frame: string := \"\"; } }\n"
                        "        class Gauge {\n"
                        "            private { raw: int64; }\n"
                        "            msg level -> int64 { return raw / 10; }\n"
                        "            msg level := (n: int64) { raw := n * 10; }\n"
                        "        }\n"
                        "        msg set: (f: Framed) to: (s: string) { f frame := s; }\n"
                        "        msg read: (f: Framed) -> string { return f frame; }\n"
                        "    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport meters;\n{\n"
                     "    class Label implements Framed { public { frame: string := \"\"; } }\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        b: Box;\n        b frame := \"box\";\n"
                     "        g: Gauge;\n        g level := 4;\n        g level := g level + 1;\n"
                     "        l: Label;\n        meters set: l to: \"label \" + b frame;\n"
                     "        meters set: b to: \"set in the module\";\n"
                     "        f: Framed := l;\n"
                     "        check that: g level = 5;\n"
                     "        check that: f frame = \"label box\" and (meters read: l) = \"label box\";\n"
                     "        check that: b frame = \"set in the module\" and (meters read: b) = b frame;\n"
                     "        return 0;\n    }\n}\n");
    for (const bool bobDll : moduleForms()) {
        std::string output;
        ASSERT_EQ(buildWith("meters.bob", bobDll, output), 0) << output;
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("meters.bobi"));
        ASSERT_TRUE(static_cast<bool>(written));
        std::string interface = std::string((*written)->getBuffer());
        EXPECT_NE(interface.find("msg level := (n: int64);"), std::string::npos) << interface;
        EXPECT_EQ(interface.find("msg frame := (f: string);", interface.find("class Box")), std::string::npos) << interface;
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << (bobDll ? "dll: " : "static: ") << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }
}

// Which accessors are overridden isn't written in the interface: the importer works it out, with the same vtable.
TEST_F(Modules, AccessorOverridesCrossModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("zoo.bob", "lib zoo, 1.0.0\n{\n    interface {\n"
                     "        class Animal { public { name: string := \"animal\"; legs: int32 := 4; } }\n"
                     "        class Dog inherits Animal {\n"
                     "            @[override] msg name -> string { return \"dog\"; }\n"
                     "            @[override] msg legs := (n: int32) { super legs := n * 2; }\n"
                     "            msg wag -> int32 { return 1; }\n"
                     "        }\n"
                     "        msg dog -> Animal { d: Dog; return d; }\n"
                     "        msg nameOf: (a: Animal) -> string { return a name; }\n"
                     "    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport zoo;\n{\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        plain: Animal;\n        a := zoo dog;\n        d: Dog;\n"
                     "        check that: a name = \"dog\" and (zoo nameOf: a) = \"dog\" and plain name = \"animal\";\n"
                     "        a legs := 5;\n        a legs incr;\n        plain legs incr;\n"
                     "        check that: a legs = 22 and plain legs = 5 and d wag = 1;\n"
                     "        return 0;\n    }\n}\n");
    for (const bool bobDll : moduleForms()) {
        std::string output;
        ASSERT_EQ(buildWith("zoo.bob", bobDll, output), 0) << output;
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << (bobDll ? "dll: " : "static: ") << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }
}

TEST_F(Modules, ClassSideInheritanceCrossesModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("zoo.bob", "lib zoo, 1.0.0\n{\n    interface {\n"
                     "        class Animal { public { name: string; legs: int32 := 4; }\n"
                     "            @[static] msg named: (n: string) -> Self { a := self name: n; a legs := self start ifFailed { [e] fail e; }; return a; }\n"
                     "            @[static] msg start -> int32 { return 4; }\n"
                     "            @[static] msg maybe: (n: string) -> Self? { return self named: n ifFailed { [e] fail e; }; }\n"
                     "            msg say -> string { return name; } }\n"
                     "        class Dog inherits Animal { @[static, override] msg start -> int32 { return super start + 1; } @[override] msg say -> string { return \"dog \" + name; } }\n"
                     "        class Tagged inherits Animal { public { tag: block { -> int32 }; } }\n"
                     "    }\n    implementation { class Hidden inherits Dog { @[static, override] msg start -> int32 { fail 3; } } }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport zoo;\n{\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        d := Dog named: \"Rex\" ifFailed { return 1; };\n        wag: Dog := d;\n        a := Animal named: \"Cat\" ifFailed { return 2; };\n"
                     "        m := Dog maybe: \"Bo\" ifFailed { return 3; };\n"
                     "        check that: wag say = \"dog Rex\" and d legs = 5 and a legs = 4 and a say = \"Cat\" and Dog start = 5;\n"
                     "        if m <> nil {\n            check that: m say = \"dog Bo\";\n        }\n"
                     "        return 0;\n    }\n}\n");
    write("bad.bob", "program bad, 1.0.0\nimport zoo;\n{\n    msg main: (args: array) -> int32 { t := Tagged maybe: \"x\"; return 0; }\n}\n");
    for (const bool bobDll : moduleForms()) {
        std::string output;
        ASSERT_EQ(buildWith("zoo.bob", bobDll, output), 0) << output;
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << (bobDll ? "dll: " : "static: ") << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
        EXPECT_NE(buildWith("bad.bob", false, output), 0);
        EXPECT_NE(output.find("'Tagged maybe:' can't build a 'Tagged'"), std::string::npos) << output;
    }
}

// A module's private subclasses aren't in its interface, but its objects and class values can be of them.
TEST_F(Modules, PrivateSubclassesAreReached)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("zoo.bob", R"bob(lib zoo, 1.0.0
{
    interface {
        @[protocol] class Keeper { msg keep: (a: Animal); }
        class Animal {
            public { name: string; legs: int32 := 4; }
            @[static] msg named: (n: string) -> Self { return self name: n; }
            @[static] msg first -> int32 { return 10; }
            @[static] msg hello -> int32 { return 1; }
            @[static] msg risky: (n: int32) -> int32 { return n; }
            @[static] msg odd: (n: int32) -> int32 { return n; }
            msg speak -> int32 { return 1; }
            msg hold: (k: Keeper) { }
        }
        class Cat inherits Animal { @[static, override] msg hello -> int32 { return 3; } @[override] msg speak -> int32 { return 3; } }
        class Need { public { a: int32; } @[static] msg with: (n: int32) -> Self { return self a: n; } }
        class Alone { public { a: int32; } @[static] msg with: (n: int32) -> Self { return self a: n; } }
        class Shelter { public { kind: Class of: Animal; } msg adopt: (n: string) -> Animal { return kind named: n; } }
        msg pet -> Animal { return Dog name: "d"; }
        msg cat -> Cat { return Lion name: "l"; }
        msg dogs -> Class of: Animal { return Dog; }
        msg kinds -> array of: [Class of: Animal] { return [Animal, Cat, Dog, Lion]; }
        msg needy -> Class of: Need { return Needy; }
    }
    implementation {
        class Dog inherits Animal {
            private { k: Keeper?; }
            @[static, override] msg hello -> int32 { return 2; }
            @[static, override] msg risky: (n: int32) -> int32 { if n > 5 { fail 9; } return n + 100; }
            @[static] msg odd: (n: string) -> int32 { return 1; }
            @[override] msg speak -> int32 { return 2; }
            @[override] msg legs -> int32 { return super legs * 10; }
            @[override] msg hold: (k: Keeper) { self.k := k; }
        }
        class Lion inherits Cat { @[override] msg speak -> int32 { return 4; } }
        class Needy inherits Need { public { f: block { -> int32 }; } }
    }
}
)bob");
    write("app.bob", R"bob(program app, 1.0.0
import zoo;
{
    class Mine implements Keeper { public { a: int32; } msg keep: (a: Animal) { } }
    msg give: (a: Animal) { m: Mine; m a := 5; a hold: m; }
    msg main: (args: array) -> int32 {
        a := zoo pet;
        check that: a speak = 2 and a legs = 40 and (zoo cat) speak = 4;
        self give: a;
        d := zoo dogs;
        check that: d hello = 2 and d first = 10 and a class = d;
        b := d named: "Rex";
        check that: b speak = 2 and b name = "Rex" and b class = d;
        c := d name: "Bo" legs: 3;
        check that: c legs = 30 and c class = d and (c copy) class = d;
        r := d risky: 7 ifFailed { [e] e };
        check that: r = 9;
        sum := 0;
        for each in zoo kinds { sum := sum * 10 + each hello; }
        check that: sum = 1323;
        cls := Cat;
        check that: cls hello = 3 and (Shelter kind: cls) kind = Cat;
        s := Shelter kind: d;
        check that: (s adopt: "x") speak = 2;
        al := Alone;
        check that: (al with: 3) a = 3 and (al a: 4) a = 4;
        return 0;
    }
}
)bob");
    write("bad.bob", R"bob(program bad, 1.0.0
import zoo;
{
    msg main: (args: array) -> int32 {
        n := zoo needy;
        n with: 3;
        n a: 3;
        d := zoo dogs;
        d odd: 3;
        d risky: 3;
        Animal risky: 3;
        return 0;
    }
}
)bob");
    for (const bool bobDll : moduleForms()) {
        std::string output;
        ASSERT_EQ(buildWith("zoo.bob", bobDll, output), 0) << output;
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << (bobDll ? "dll: " : "static: ") << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
        EXPECT_NE(buildWith("bad.bob", false, output), 0);
        for (const char* expected : {"'a:' can't be sent to a 'Class of: Need': it can be 'Needy', and 'a:' doesn't give 'f'",
                                     "'with:' can't be sent to a 'Class of: Need': it can be 'Needy', and 'with:' doesn't give 'f'",
                                     "'odd:' can't be sent to a 'Class of: Animal': it can be 'Dog'", "'risky:' can fail with 'int32'"}) {
            EXPECT_NE(output.find(expected), std::string::npos) << expected << "\n" << output;
        }
    }
}

// `supports:` sees the classes an interface doesn't show, and a class copied into another image.
TEST_F(Modules, SupportsSeesPrivateSubclasses)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("sz.bob", R"bob(lib sz, 1.0.0
{
    interface {
        @[protocol] class Barker { msg bark -> int32; }
        class Animal { public { name: string; } }
        class Cat inherits Animal { msg purr -> int32 { return 3; } }
        msg pet -> Animal { return Dog name: "d"; }
        msg cat -> Animal { return Lion name: "l"; }
        msg isCat: (a: Animal) -> bool { return a supports: Cat; }
        class Trouble { public { id: int32; } }
        class Missing inherits Trouble { }
        @[fails: Trouble] msg look: (n: int32) -> int32 {
            if n = 1 { fail Missing id: 41; }
            if n = 2 { fail Odd id: 42; }
            return n;
        }
    }
    implementation {
        class Odd inherits Trouble { }
        class Dog inherits Animal implements Barker { msg bark -> int32 { return 2; } }
        class Lion inherits Cat { @[override] msg purr -> int32 { return 4; } }
    }
}
)bob");
    write("sa.bob", R"bob(program sa, 1.0.0
import sz;
{
    class Robot implements Barker { msg bark -> int32 { return 9; } }
    msg bark: (a: Animal) -> int32 { if a supports: Barker { return a bark; } return 0; }
    msg purr: (a: Animal) -> int32 { if a supports: Cat { return a purr; } return 0; }
    msg robot: (b: Barker) -> bool { return b supports: Robot; }
    msg kind: (a: Animal) -> int32 {
        return case a of { Cat: { [c] c purr } Barker: { a bark * 10 } Animal: { 0 } };
    }
    msg lookUp: (n: int32) -> int32 {
        return sz look: n;
        error { [e] case e of { Missing: { return e id; } Trouble: { return -1; } } }
    }
    msg main: (args: array) -> int32 {
        dog := sz pet;
        lion := sz cat;
        mine := Cat name: "m";
        r: Robot;
        check that: (self bark: dog) = 2 and (self bark: lion) = 0;
        check that: (self purr: dog) = 0 and (self purr: lion) = 4 and (self purr: mine) = 3;
        check that: (sz isCat: mine) and (sz isCat: dog) isFalse;
        check that: (self robot: r);
        check that: (self kind: dog) = 20 and (self kind: lion) = 4 and (self kind: mine) = 3 and (self kind: (Animal name: "x")) = 0;
        check that: (self lookUp: 1) = 41 and (self lookUp: 2) = -1 and (self lookUp: 3) = 3;
        return 0;
    }
}
)bob");
    write("sb.bob", R"bob(program sb, 1.0.0
import sz;
{
    @[protocol] class Mine { msg own; }
    msg f: (a: Animal) -> bool { return a supports: Mine; }
    msg main: (args: array) -> int32 { return 0; }
}
)bob");
    for (const bool bobDll : moduleForms()) {
        std::string output;
        ASSERT_EQ(buildWith("sz.bob", bobDll, output), 0) << output;
        ASSERT_EQ(buildWith("sa.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("sa.exe"));
        EXPECT_EQ(run.exitCode, 0) << (bobDll ? "dll: " : "static: ") << run.stdOut;
        EXPECT_NE(buildWith("sb.bob", false, output), 0);
        EXPECT_NE(output.find("sema.neverSupports"), std::string::npos) << output;
    }
}

// P33-09: an interface says what a message stores in its receiver, so an importer is told of a block that holds `self`.
TEST_F(Modules, BlocksThatHoldSelfAcrossModules)
{
    std::string output;
    write("widgets.bob", R"bob(lib widgets, 1.0.0
{
    interface {
        class Button {
            private { onPress: block { }?; all: array of: Button; }
            msg connect: (action: block { }) named: (name: string) { onPress := action; }
            msg runNow: (action: block { }) { action run; }
            msg give: (action: block { }) -> block { } { return action; }
            msg add: (child: Button) { all add: child; }
        }
        @[open] class View {
            @[open] msg connect: (action: block { }) { }
        }
        @[protocol] class Target { msg connect: (action: block { }); }
    }
}
)bob");
    ASSERT_EQ(build("widgets.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("widgets.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    const std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[keeps: \"action\", holds: \"action\"] msg connect:"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[keeps: \"action\"] msg give:"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[keeps: \"child\", holds: \"child\"] msg add:"), std::string::npos) << bobi;

    write("panel.bob", R"bob(program panel, 1.0.0
import widgets;
{
    class Panel {
        public { ok: Button; view: View; target: Target?; count: int32; }
        msg click { count := count + 1; }
        msg show { ok connect: { self click; } named: "ok"; }
        msg quiet {
            ok runNow: { self click; };
            view connect: { self click; };
            target ifNotNil: { [t] t connect: { self click; }; };
        }
        msg grow { b: Button; b connect: { self click; } named: "b"; ok add: b; }
    }
    msg main: (args: array) -> int32 { p: Panel; p quiet; return p count - 1; }
}
)bob");
    EXPECT_EQ(build("panel.bob", output), 0) << output;
    size_t count = 0;
    for (size_t at = output.find("[sema.blockHoldsSelf]"); at != std::string::npos; at = output.find("[sema.blockHoldsSelf]", at + 1)) {
        ++count;
    }
    EXPECT_EQ(count, 2u) << output;   // `show` and `grow`: which code `view` and `target` run can't be known
    EXPECT_NE(output.find("panel.bob:7:"), std::string::npos) << output;
    EXPECT_NE(output.find("panel.bob:13:"), std::string::npos) << output;
}

// What an unseen override or implementer keeps may not be on the sender's stack.
TEST_F(Modules, UnseenCodeKeepsItsArguments)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("kz.bob", R"bob(lib kz, 1.0.0
{
    interface {
        class Item { public { n: int32; } }
        @[protocol] class Keeper { msg keep: (i: Item); msg last -> int32; }
        class Base { msg hold: (i: Item) { } msg held -> int32 { return 0; } }
        msg keeper -> Keeper { return Hoarder n: 1; }
        msg base -> Base { return Deep n: 1; }
    }
    implementation {
        class Hoarder implements Keeper { public { n: int32; } private { i: Item?; } msg keep: (i: Item) { self.i := i; } msg last -> int32 { return i ifNil: { return 0; } ifNotNil: { [x] return x n; }; } }
        class Deep inherits Base { public { n: int32; } private { i: Item?; } @[override] msg hold: (i: Item) { self.i := i; } @[override] msg held -> int32 { return i ifNil: { return 0; } ifNotNil: { [x] return x n; }; } }
    }
}
)bob");
    write("ka.bob", R"bob(program ka, 1.0.0
import kz;
{
    class Mine implements Keeper { public { a: int32; } msg keep: (i: Item) { } msg last -> int32 { return a; } }
    msg one: (k: Keeper) { i := Item n: 7; k keep: i; }
    msg two: (b: Base) { j := Item n: 8; b hold: j; }
    msg main: (args: array) -> int32 {
        k := kz keeper;
        b := kz base;
        self one: k;
        self two: b;
        check that: k last = 7;
        check that: b held = 8;
        return 0;
    }
}
)bob");
    for (const bool bobDll : moduleForms()) {
        std::string output;
        ASSERT_EQ(buildWith("kz.bob", bobDll, output), 0) << output;
        ASSERT_EQ(buildWith("ka.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("ka.exe"));
        EXPECT_EQ(run.exitCode, 0) << (bobDll ? "dll: " : "static: ") << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }
}

// `@[noalloc]` crosses modules through the interface: declared messages (not inferred ones),
// protocol contracts and @[noalloc] block types. An importer's noalloc code may call only
// what the module declared @[noalloc].
TEST_F(Modules, NoallocCrossModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("sensors.bob", "lib sensors, 1.0.0\n{\n    interface {\n"
                         "        @[noalloc] type Tick := block { int64 };\n"
                         "        @[protocol] class Sink { @[noalloc] msg put: (v: int64); }\n"
                         "        class Counter {\n"
                         "            public { total: int64; }\n"
                         "            @[noalloc] msg add: (v: int64) { total := total + v; }\n"
                         "            @[noalloc] msg each: (f: block { int64 }) { f run: total; }\n"
                         "            msg count -> int64 { return total; }\n"
                         "        }\n"
                         "        @[noalloc] msg twice: (v: int64) -> int64 { return v * 2; }\n"
                         "        @[noalloc] msg fire: (t: Tick) { t run: 7; }\n"
                         "    }\n}\n");
    write("probe.bob", "program probe, 1.0.0\nimport sensors;\n{\n"
                       "    class Meter implements Sink { public { sum: int64; } msg put: (v: int64) { sum := sum + v; } }\n"
                       "    class Probe {\n"
                       "        public { c: Counter; m: Meter; seen: int64; }\n"
                       "        @[noalloc] msg poke {\n"
                       "            c add: (sensors twice: 3);\n"
                       "            c each: { [x] seen := seen + x; };\n"
                       "            s: Sink := m;\n"
                       "            s put: 5;\n"
                       "            sensors fire: { [x] seen := seen + x; };\n"
                       "        }\n"
                       "    }\n"
                       "    msg main: (args: array) -> int32 {\n"
                       "        p: Probe;\n        p poke;\n"
                       "        check that: p c total = 6 and p seen = 13 and p m sum = 5 and p c count = 6;\n"
                       "        return 0;\n    }\n}\n");
    write("bad.bob", "program bad, 1.0.0\nimport sensors;\n{\n"
                     "    class Probe { public { c: Counter; } @[noalloc] msg poke -> int64 { return c count; } }\n"
                     "    class Meter implements Sink { msg put: (v: int64) { t := v printString; } }\n"
                     "    msg main: (args: array) -> int32 { return 0; }\n}\n");
    for (const bool bobDll : moduleForms()) {
        std::string output;
        ASSERT_EQ(buildWith("sensors.bob", bobDll, output), 0) << output;
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("sensors.bobi"));
        ASSERT_TRUE(static_cast<bool>(written));
        std::string interface = std::string((*written)->getBuffer());
        EXPECT_NE(interface.find("@[noalloc] msg add: (v: int64);"), std::string::npos) << interface;
        EXPECT_NE(interface.find("@[noalloc] block { int64 }"), std::string::npos) << interface;
        EXPECT_EQ(interface.find("@[noalloc] msg count"), std::string::npos) << interface;
        ASSERT_EQ(buildWith("probe.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("probe.exe"));
        EXPECT_EQ(run.exitCode, 0) << (bobDll ? "dll: " : "static: ") << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
        EXPECT_NE(buildWith("bad.bob", false, output), 0);
        EXPECT_NE(output.find("poke calls 'Counter count' of module 'sensors', which isn't declared @[noalloc] there"), std::string::npos) << output;
        EXPECT_NE(output.find("'Meter put:' is @[noalloc] but may allocate: put: makes a string"), std::string::npos) << output;
    }
}

// Payload enums with managed payloads cross a static module and a bob DLL: built on one
// side and matched, compared, printed, hashed and released on the other, with no leak.
TEST_F(Modules, ManagedPayloadEnumsCrossModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    for (const bool bobDll : moduleForms()) {
        SCOPED_TRACE(bobDll ? "bob DLL" : "static module");
        write("events.bob", std::string(bobDll ? "lib" : "module") +
                                " events, 1.0.0\n{\n    interface {\n"
                                "        class Socket { public { port: int32; } }\n"
                                "        enum Event { idle; text: string; values: array of: int32; peer: Socket; }\n"
                                "        enum Key { none; word: string; number: int64; }\n"
                                "        @[constant] GREETING: Key := Key word: \"hel\" + \"lo\";\n"
                                "        msg make: (s: string) -> Event { return Event text: s + \"!\"; }\n"
                                "        msg length: (e: Event) -> int64 {\n"
                                "            n: int64 := -1;\n"
                                "            case e of { Event text: { [t] n := t bytes count; } } else { }\n"
                                "            return n;\n"
                                "        }\n"
                                "        msg table -> hashtable keys: Key values: int32 {\n"
                                "            h: hashtable keys: Key values: int32;\n"
                                "            h at: (Key word: \"a\") put: 1;\n"
                                "            return h;\n"
                                "        }\n"
                                "    }\n}\n");
        std::string output;
        ASSERT_EQ(buildWith("events.bob", bobDll, output), 0) << output;
        write("app.bob", "program app, 1.0.0\nimport events;\n{\n    msg main: (args: array) -> int32 {\n"
                         "        e := events make: \"hi\";\n"
                         "        check that: (events length: e) = 3;\n"
                         "        case e of { Event text: { [t] check that: t = \"hi!\"; } } else { check that: false; }\n"
                         "        check that: e name = \"text\";\n"
                         "        check that: (events length: (Event values: [1, 2])) = -1;\n"
                         "        p := Event peer: (Socket port: 8);\n"
                         "        check that: p name = \"peer\";\n"
                         "        k := Key word: \"a\";\n"
                         "        check that: k = (Key word: \"a\") and k printString = \"Key word: \\\"a\\\"\";\n"
                         "        check that: GREETING = (Key word: \"hello\");\n"
                         "        t := events table;\n"
                         "        t at: (Key number: 5) put: 2;\n"
                         "        check that: ((t at: k) ifNil: 0) = 1;\n"
                         "        check that: ((t at: (Key number: 5)) ifNil: 0) = 2;\n"
                         "        check that: t count = 2;\n"
                         "        return 0;\n    }\n}\n");
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }
}

// Tuples cross a static module and a bob DLL in signatures, fields, payloads and constants:
// the interface spells them, and the importer interns the same types.
TEST_F(Modules, TuplesCrossModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    for (const bool bobDll : moduleForms()) {
        SCOPED_TRACE(bobDll ? "bob DLL" : "static module");
        write("shapes.bob", std::string(bobDll ? "lib" : "module") +
                                " shapes, 1.0.0\n{\n    interface {\n"
                                "        class Tag { public { label: string := \"t\"; } }\n"
                                "        class Store { public { last: tuple [count: int32, name: string] := [count: 0, name: \"\"]; } }\n"
                                "        enum Reading { none; sample: tuple [at: int64, value: real64]; }\n"
                                "        @[constant] ORIGIN := [x: 1, y: 2];\n"
                                "        msg split: (s: string) -> tuple [head: string, rest: string] {\n"
                                "            return [head: s, rest: s + \"!\"];\n"
                                "        }\n"
                                "        msg tagged -> tuple [Tag, int32]? { t: Tag; return [t, 7]; }\n"
                                "        msg sum: (pairs: array of: tuple [int32, int32]) -> int32 {\n"
                                "            n := 0;\n"
                                "            for [a, b] in pairs { n := n + a + b; }\n"
                                "            return n;\n"
                                "        }\n"
                                "    }\n}\n");
        std::string output;
        ASSERT_EQ(buildWith("shapes.bob", bobDll, output), 0) << output;
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("shapes.bobi"));
        ASSERT_TRUE(static_cast<bool>(written));
        std::string interface((*written)->getBuffer());
        EXPECT_NE(interface.find("-> tuple [head: string, rest: string]"), std::string::npos) << interface;
        EXPECT_NE(interface.find("-> tuple [shapes.Tag, int32]?"), std::string::npos) << interface;
        write("app.bob", "program app, 1.0.0\nimport shapes;\n{\n    msg main: (args: array) -> int32 {\n"
                         "        [head: h, rest: r] := shapes split: \"a\";\n"
                         "        check that: h = \"a\" and r = \"a!\";\n"
                         "        whole: tuple [string, string] := shapes split: \"b\";\n"
                         "        check that: whole printString = \"[\\\"b\\\", \\\"b!\\\"]\";\n"
                         "        (shapes tagged) ifNotNil: { [t] [tag, n] := t; check that: tag label = \"t\" and n = 7; } ifNil: { check that: false; };\n"
                         "        check that: (shapes sum: [[1, 2], [3, 4]]) = 10;\n"
                         "        s: Store;\n"
                         "        s last := [count: 3, name: \"c\"];\n"
                         "        check that: s last = [count: 3, name: \"c\"];\n"
                         "        check that: (Reading sample: [at: 1, value: 0.5]) = (Reading sample: [at: 1, value: 0.5]);\n"
                         "        check that: ORIGIN.x = 1 and ORIGIN.y = 2;\n"
                         "        return 0;\n    }\n}\n");
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }
}

// An `@[open]` class (P28-01) works across modules as before: its open messages go through the tables,
// even with no override anywhere, and the interface says which they are.
TEST_F(Modules, OpenClassesCrossModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("ui.bob", R"bob(lib ui, 1.0.0
{
    interface {
        class Item { public { n: int32; } }
        class Widget { msg measure -> int32; msg twice -> int32 { return self measure * 2; } }
        @[open] class View inherits Widget {
            public { x: int32 := 2; }
            @[open] msg draw: (i: Item) -> int32 { return i n + x; }
            @[open, fails: string] msg load -> int32 { if x > 5 { fail "big"; } return x; }
            @[open] msg measure -> int32 { return x; }
            msg show: (i: Item) -> int32 { return self draw: i; }
            @[open, static] msg kind -> int32 { return 1; }
            @[static] msg kinds -> int32 { return self kind * 10; }
        }
        @[open] class Alone { @[open, static] msg id -> int32 { return 7; } @[open] msg go -> int32 { return 8; } }
        @[open] class Shape { msg area -> int32; }
        msg hidden -> View { return Keeper x: 4; }
        msg shape -> Shape { return Square side: 3; }
    }
    implementation {
        class Keeper inherits View { private { i: Item?; } @[override] msg draw: (i: Item) -> int32 { self.i := i; return 100; } @[static, override] msg kind -> int32 { return 2; } }
        class Square inherits Shape { public { side: int32; } msg area -> int32 { return side * side; } }
    }
}
)bob");
    write("app.bob", R"bob(program app, 1.0.0
import ui;
{
    msg name: (v: View) -> int32 { case v of { View: { return 1; } } }
    msg main: (args: array) -> int32 {
        i := Item n: 3;
        v: View;
        h := ui hidden;
        check that: (v draw: i) = 5 and (v show: i) = 5 and v twice = 4;
        check that: (h draw: i) = 100 and (h show: i) = 100 and h twice = 8;
        check that: (h load ifFailed { [e] 0 }) = 4 and ((View x: 9) load ifFailed { [e] 0 }) = 0;
        k: Class of: View := h class;
        check that: k kind = 2 and k kinds = 20 and View kinds = 10;
        a := Alone;
        check that: a id = 7;
        lone: Alone;
        check that: lone go = 8;
        check that: (ui shape) area = 9 and (self name: h) = 1 and (h copy) x = 4;
        return 0;
    }
}
)bob");
    write("bad.bob", R"bob(program bad, 1.0.0
import ui;
{
    @[noalloc] msg f: (v: View) { v measure; }
    msg g: (v: View) -> int32 { v load; k: Class of: View := v class; k x: 3; return 0; }
    msg main: (args: array) -> int32 { return 0; }
}
)bob");
    for (const bool bobDll : moduleForms()) {
        SCOPED_TRACE(bobDll ? "bob DLL" : "static module");
        std::string output;
        ASSERT_EQ(buildWith("ui.bob", bobDll, output), 0) << output;
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("ui.bobi"));
        ASSERT_TRUE(static_cast<bool>(written));
        std::string interface((*written)->getBuffer());
        for (const char* expected : {"@[open, reflect: introspect] class Alone", "@[open, static] msg id", "@[open, fails: string] msg load", "@[open, abstract] msg area"}) {
            EXPECT_NE(interface.find(expected), std::string::npos) << expected << "\n" << interface;
        }
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
        EXPECT_NE(buildWith("bad.bob", false, output), 0);
        for (const char* expected : {"'load' can fail with 'string'", "another module's class with more fields"}) {
            EXPECT_NE(output.find(expected), std::string::npos) << expected << "\n" << output;
        }
    }
}

// An @[open] class inherited in another module (P28-02), and again in a third.
TEST_F(Modules, SubclassesInOtherModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, int optLevel, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        options.optLevel = optLevel;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("ui.bob", R"bob(lib ui, 1.0.0
{
    interface {
        class Log { public { text: string; } msg add: (s: string) { text := text + s; } }
        @[protocol] class Named { msg name -> string; msg loud -> string { return self name + "!"; } }
        class Widget {
            public { log: Log; }
            private { count: int32 := 1; }
            msg measure: (n: int32) -> int32 { pre { check that: n > 0 because: "n is positive"; } return n; }
            msg init { log add: "W"; }
            msg destroy { log add: "w"; }
        }
        @[open] class View inherits Widget implements Named {
            public { title: string := "view"; onDraw: block { int32 -> int32 } := { [n: int32] return n + 1; }; }
            private { secret: int32 := 5; items: array of: string := ["a"]; }
            @[open] msg name -> string { return title; }
            @[open] msg draw: (n: int32) -> int32 {
                pre { before := count; check that: n < 100 because: "n is small"; }
                post { [result] check that: result >= n because: "not less"; check that: before >= 1; }
                return n;
            }
            msg show: (n: int32) -> int32 { return self draw: n; }
            @[open, fails: string] msg load -> int32 { fail "view"; }
            @[open, override] msg measure: (n: int32) -> int32 { return n * 2; }
            @[open, static] msg kind -> int32 { return 1; }
            @[static] msg kinds -> int32 { return self kind * 10; }
            @[static] msg titled: (t: string) with: (l: Log) -> Self { return self log: l title: t; }
            msg describe -> string { return self step; }
            private { @[open] msg step -> string { return "step"; } msg peek -> int32 { return secret; } }
            msg init { log add: "V"; }
        }
        @[open] class Shape { msg area -> int32; msg twice -> int32 { return self area * 2; } }
        msg make: (k: Class of: View) log: (l: Log) -> View { return k titled: "made" with: l; }
        msg drawAll: (views: array of: View) -> int32 { sum := 0; for v in views { sum := sum + (v draw: 1); } return sum; }
        msg risky: (v: View) -> int32 { return v load ifFailed { [e] e bytes count asInt32 }; }
        msg which: (v: View) -> int32 { k: Class of: View := v class; return k kinds; }
        msg again: (s: Shape) -> Shape { return s copy; }
    }
}
)bob");
    write("mid.bob", R"bob(lib mid, 1.0.0
import ui;
{
    interface {
        @[open] class Panel inherits ui.View {
            public { depth: int32 := 7; tags: array of: string; }
            @[override] msg draw: (n: int32) -> int32 { return (super draw: n) + depth; }
            @[override, static] msg kind -> int32 { return 2; }
            @[open] msg fold -> int32 { return self draw: 2; }
            msg init { log add: "P"; tags add: title; }
            msg destroy { log add: "p"; }
            msg spy -> int32 { return secret + (self peek) + (items count asInt32); }
        }
    }
}
)bob");
    write("app.bob", R"bob(program app, 1.0.0
import ui;
import mid;
{
    class Dial inherits View {
        public { n: int32 := 3; }
        @[override] msg draw: (n: int32) -> int32 { return n * 10; }
        @[override, fails: string] msg load -> int32 { if n = 3 { fail "four"; } return n; }
        @[override] msg name -> string { return "clock " + super name; }
        private { @[override] msg step -> string { return "tick"; } }
    }
    class Deep inherits Panel {
        public { extra: string := "x"; }
        @[override] msg fold -> int32 { return super fold + 1; }
        @[override] msg measure: (n: int32) -> int32 { return super measure: n + 1; }
        @[override, static] msg kind -> int32 { return super kind + 1; }
        @[static] msg fresh: (l: Log) -> Self { return self log: l; }
    }
    class Square inherits Shape { public { side: int32; } msg area -> int32 { return side * side; } }
    class Fixed inherits Shape { public { area: int32; } }
    msg run: (l: Log) {
        c := Dial log: l;
        d := Deep log: l title: "deep";
        v: View := c;
        check that: (c show: 2) = 20 and (v show: 3) = 30 and (d show: 1) = 8 and d fold = 10;
        check that: (ui drawAll: [c, d, View log: l]) = 10 + 8 + 1;
        check that: (ui risky: c) = 4 and (ui risky: d) = 4;
        check that: (ui which: c) = 10 and (ui which: d) = 30 and Panel kinds = 20;
        m := ui make: Deep log: l;
        check that: m title = "made" and (m draw: 1) = 8 and (ui which: m) = 30;
        s: Named := d;
        check that: s loud = "deep!" and c loud = "clock view!" and c describe = "tick" and d describe = "step";
        check that: d spy = 11 and (d measure: 2) = 6 and (d onDraw run: 4) = 5;
        z := ui again: (Square side: 6);
        check that: (z supports: Square) and z area = 36 and z class = Square;
        w := case v of { Dial: { [k] k n } } else { 0 };
        check that: w = 3;
        shapes: array of: Shape := [Square side: 3, Fixed area: 4];
        t := 0;
        for x in shapes { t := t + x twice; }
        check that: t = 26;
        f := Deep fresh: l;
        check that: f extra = "x" and f tags count = 1;
    }
    msg main: (args: array) -> int32 {
        l: Log;
        self run: l;
        Console printLine: l text;
        return 0;
    }
}
)bob");
    const std::string trap = R"bob(program trap, 1.0.0
import ui;
{
    class Dial inherits View {
        @[override] msg draw: (n: int32) -> int32 { return n; }
        @[override] msg measure: (n: int32) -> int32 { return n; }
    }
    class Low inherits View { @[override] msg draw: (n: int32) -> int32 { return n - 1; } }
    msg main: (args: array) -> int32 {
        l: Log;
        v: View := Dial log: l;
        w: View := Low log: l;
        return SEND;
    }
}
)bob";
    write("bad.bob", R"bob(program bad, 1.0.0
import ui;
{
    class A inherits Widget { }
    class B inherits View { msg show: (n: int32) -> int32 { return 1; } }
    class C inherits View { msg peek -> int32 { return 1; } }
    class D inherits View { msg title -> string { return "x"; } }
    class E inherits View { @[override, fails: string] msg draw: (n: int32) -> int32 { fail "x"; } }
    class F inherits View { @[override, fails: int32] msg load -> int32 { fail 3; } }
    class G inherits View { @[static, override] msg kind -> int64 { return 1; } }
    class H inherits View { @[static, override] msg kinds -> int32 { return 1; } }
    class I inherits Shape { }
    class J inherits View { msg loud -> string { return "x"; } }
    msg f: (v: View) -> int32 { return v peek; }
    msg main: (args: array) -> int32 { i: I; return 0; }
}
)bob");
    write("unbuildable.bob", R"bob(program unbuildable, 1.0.0
import ui;
{
    class K inherits View { public { extra: block { int32 -> int32 }; } }
    msg main: (args: array) -> int32 { return 0; }
}
)bob");
    struct Form {
        const char* name;
        bool uiDll;
        bool midDll;
    };
    for (const Form& form : {Form{"static modules", false, false}, Form{"bob DLLs", true, true}, Form{"a static module on a bob DLL", true, false}}) {
        if ((form.uiDll || form.midDll) && !hostHasDlls) {
            continue;
        }
        SCOPED_TRACE(form.name);
        std::string output;
        ASSERT_EQ(buildWith("ui.bob", form.uiDll, 0, output), 0) << output;
        ASSERT_EQ(buildWith("mid.bob", form.midDll, 0, output), 0) << output;
        for (int optLevel : {0, 2}) {
            ASSERT_EQ(buildWith("app.bob", false, optLevel, output), 0) << output;
            RunResult run = runExe(workPath("app.exe"));
            EXPECT_EQ(run.exitCode, 0) << run.stdOut;
            // Each class's `init` once, superclass first; `destroy` the other way round.
            EXPECT_NE(run.stdOut.find("WVWVPWVwWVPWVPpwpwpww"), std::string::npos) << run.stdOut;
        }
    }
    struct Broken {
        const char* send;
        const char* report;
    };
    for (const Broken& broken : {Broken{"v show: 200", "precondition failed in 'View draw:': n is small (ui.bob:"},
                                 Broken{"w show: 3", "postcondition failed in 'View draw:': not less (ui.bob:"},
                                 Broken{"v measure: -1", "precondition failed in 'Widget measure:': n is positive (ui.bob:"}}) {
        std::string text = trap;
        text.replace(text.find("SEND"), 4, broken.send);
        write("trap.bob", text);
        std::string output;
        ASSERT_EQ(buildWith("trap.bob", false, 0, output), 0) << output;
        RunResult run = runExe(workPath("trap.exe"), true);
        EXPECT_NE(run.exitCode, 0);
        EXPECT_NE(run.stdErr.find(broken.report), std::string::npos) << run.stdErr;
    }
    std::string output;
    EXPECT_NE(buildWith("bad.bob", false, 0, output), 0);
    for (const char* expected : {"'Widget' is a class of module 'ui' that isn't '@[open]'", "'show:' is a message of 'View' of module 'ui' that isn't '@[open]'",
                                 "'peek' is a private message of 'View' of module 'ui' that isn't '@[open]'", "'title' would replace the accessor of the public field 'title' of 'View'",
                                 "'E draw:' fails with 'string', but 'View draw:', which it overrides, is @[open] and declared without",
                                 "'F load' fails with 'int32', but 'View load', which it overrides, is declared '@[fails: string]'",
                                 "'kind' overrides the one 'View' of module 'ui' has", "'kinds' is a message of 'View'", "'loud' is a message of",
                                 "'peek' is a private message"}) {
        EXPECT_NE(output.find(expected), std::string::npos) << expected << "\n" << output;
    }
    EXPECT_NE(buildWith("unbuildable.bob", false, 0, output), 0);
    EXPECT_NE(output.find("'titled:with:', which 'K' has from 'View' of module 'ui', can't build a 'K': it doesn't give 'extra'"), std::string::npos) << output;
}

// Guards, blocks, tasks, protocols, extensions and `copy` of subclasses elsewhere (P28-02).
TEST_F(Modules, WhatSubclassesInOtherModulesTakeOver)
{
    write("lib.bob", R"bob(module lib, 1.0.0
{
    interface {
        @[open, shareable] class Base {
            private { n: int32 := 1; seen: array of: int32; }
            @[open] msg draw: (k: int32) -> int32 { return k; }
            @[open, fails: string] msg load: (k: int32) -> int32 {
                pre { limit := k * 2; check that: k > 0; error { fail "low"; } }
                post { [r] check that: r <= limit; }
                return k;
            }
            msg run: (k: int32) -> int32 { return self draw: k; }
            msg keep: (k: int32) { seen add: k; }
            msg kept -> int64 { return seen count; }
        }
        @[open] class Node { public { next: Node?; @[weak] owner: Node?; name: string := "n"; } @[open] msg step: (f: block { Node -> int32 }) -> int32 { return f run: self; } }
        msg walk: (n: Node) -> int32 { return n step: { [m] return m name bytes count asInt32; }; }
    }
}
)bob");
    write("app.bob", R"bob(program app, 1.0.0
import lib;
{
    @[protocol] class Drawer { msg draw: (k: int32) -> int32; }
    class X inherits Base implements Drawer { @[override] msg draw: (k: int32) -> int32 { self keep: k; return k + 1; } @[override, fails: string] msg load: (k: int32) -> int32 { return k; } }
    class Y inherits Base implements Drawer { }
    class Tail inherits Node { public { kids: array of: Node; } @[override] msg step: (f: block { Node -> int32 }) -> int32 { t := super step: f; for k in kids { t := t + (k step: f); } return t; } }
    extends Node { msg shout -> string { return name + "!"; } }
    class Sq inherits Node { msg copy -> Sq { return Sq name: "copied"; } }
    msg go: (d: Drawer) -> int32 { return d draw: 4; }
    msg main: (args: array) -> int32 {
        x: X; y: Y; b: Base := x;
        check that: (self go: x) = 5 and (self go: y) = 4 and (b run: 7) = 8 and x kept = 2;
        r := (x load: 0) ifFailed { [e] -9 };
        check that: r = -9 and ((x load: 3) ifFailed { [e] 0 }) = 3;
        check that: ((b load: 0) ifFailed { [e] -8 }) = -8;
        n: Node; sq: Sq;
        t2 := Tail name: "abcd" kids: [n];
        check that: (lib walk: t2) = 5;
        check that: t2 shout = "abcd!";
        s: Node := sq;
        check that: s copy name = "copied";
        return 0;
    }
}
)bob");
    write("meters.bob", R"bob(module meters, 1.0.0
{
    interface {
        @[open, shareable] class Meter {
            private { total: int32; }
            @[open] msg add: (n: int32) { total := total + n; }
            @[open, async] msg slow: (n: int32) -> int32 { self add: n; return total; }
            msg sum -> int32 { return total; }
        }
        msg feed: (m: Meter) -> int32 { t := async m slow: 5; return t wait; }
    }
}
)bob");
    write("queue.bob", R"bob(program queue, 1.0.0
import meters;
{
    class Double inherits Meter {
        public { calls: int32; }
        @[override] msg add: (n: int32) { calls := calls + 1; super add: n * 2; }
        @[async, override] msg slow: (n: int32) -> int32 { self add: n; return calls + 100; }
    }
    msg main: (args: array) -> int32 {
        d: Double;
        r := meters feed: d;
        check that: r = 101 and d sum = 10 and d calls = 1;
        return 0;
    }
}
)bob");
    auto build = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    for (const bool bobDll : moduleForms()) {
        SCOPED_TRACE(bobDll ? "bob DLL" : "static module");
        for (const auto& [module, program] : {std::pair<std::string, std::string>{"lib", "app"}, {"meters", "queue"}}) {
            std::string output;
            ASSERT_EQ(build(module + ".bob", bobDll, output), 0) << output;
            ASSERT_EQ(build(program + ".bob", false, output), 0) << output;
            EXPECT_EQ(runExe(workPath((program + ".exe").c_str())).exitCode, 0) << program;
        }
    }
}

// An importer has to give a module class's array of objects (P11-22), and needn't know of a private tuple the module fills.
TEST_F(Modules, FirstValuesCrossModules)
{
    write("cars.bob", "module cars, 1.0.0\n{\n    interface {\n"
                      "        class Car { public { size: int32 := 4; } }\n"
                      "        class Garage {\n"
                      "            public { slots: array of: Car by: [0 to: 1]; }\n"
                      "            private { best: tuple [Car, int32] := [Car size: 6, 1]; }\n"
                      "            msg total -> int32 { [c, n] := best; return (slots at: 1) size + c size + n; }\n"
                      "        }\n    }\n}\n");
    const std::string start = "program app, 1.0.0\nimport cars;\n{\n    msg main: (args: array) -> int32 {\n        c: Car;\n";
    auto build = [&](const char* name, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name);
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    std::string output;
    ASSERT_EQ(build("cars.bob", output), 0) << output;
    write("app.bob", start + "        g: Garage;\n        return g total;\n    }\n}\n");
    EXPECT_NE(build("app.bob", output), 0);
    EXPECT_NE(output.find("g := Garage slots: "), std::string::npos) << output;
    write("app.bob", start + "        g := Garage slots: [c, c];\n        return g total;\n    }\n}\n");
    ASSERT_EQ(build("app.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 11);
}

// A module class's `destroy` runs when an importer's last reference goes (P18-02); its
// interface keeps 'destroy', so the importer can't copy the class or send destroy.
TEST_F(Modules, DestroyCrossModules)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    for (const bool bobDll : moduleForms()) {
        SCOPED_TRACE(bobDll ? "bob DLL" : "static module");
        write("pool.bob", std::string(bobDll ? "lib" : "module") +
                              " pool, 1.0.0\n{\n    interface {\n"
                              "        class Counter { public { open: int64 := 0; } }\n"
                              "        class Handle {\n"
                              "            public { counter: Counter; }\n"
                              "            msg destroy { counter open := counter open - 1; }\n"
                              "        }\n"
                              "        msg take: (c: Counter) -> Handle {\n"
                              "            c open := c open + 1;\n"
                              "            defer { c open := c open + 10; }\n"
                              "            return Handle counter: c;\n"
                              "        }\n"
                              "    }\n}\n");
        std::string output;
        ASSERT_EQ(buildWith("pool.bob", bobDll, output), 0) << output;
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("pool.bobi"));
        ASSERT_TRUE(static_cast<bool>(written));
        std::string interface((*written)->getBuffer());
        EXPECT_NE(interface.find("msg destroy"), std::string::npos) << interface;
        write("app.bob", "program app, 1.0.0\nimport pool;\n{\n    msg main: (args: array) -> int32 {\n"
                         "        c: Counter;\n"
                         "        {\n"
                         "            h := pool take: c;\n"
                         "            check that: c open = 11;\n"
                         "        }\n"
                         "        check that: c open = 10;\n"
                         "        return 0;\n    }\n}\n");
        ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;

        write("bad.bob", "program bad, 1.0.0\nimport pool;\n{\n    msg main: (args: array) -> int32 {\n"
                         "        c: Counter;\n"
                         "        h := pool take: c;\n"
                         "        other := h copy;\n"
                         "        h destroy;\n"
                         "        return 0;\n    }\n}\n");
        EXPECT_NE(buildWith("bad.bob", false, output), 0);
        EXPECT_NE(output.find("sema.noCopy"), std::string::npos) << output;
        EXPECT_NE(output.find("sema.destroyNotSendable"), std::string::npos) << output;
    }
}

// A static module linked into a bob DLL and into the program that imports the DLL has a
// copy of its classes in each image (P11-20): class identity matches the copies by name
// and interface fingerprint, so `=`, `isKindOf:` and `Class named:` see one class.
TEST_F(Modules, StaticModuleClassesMatchAcrossImages)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("shapes.bob", "module shapes, 1.0.0\n{\n    interface {\n"
                        "        @[reflect: invoke] class Shape { public { size: int64 := 1; } }\n"
                        "        @[reflect: invoke] class Square inherits Shape { }\n"
                        "    }\n}\n");
    write("maker.bob", "lib maker, 1.0.0\nimport shapes;\n{\n    interface {\n"
                       "        msg square -> Shape { s: Square; return s; }\n"
                       "        msg squareClass -> Class { return Square class; }\n"
                       "    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport shapes;\nimport maker;\n{\n"
                     "    msg main: (args: array) reflector: (r: Reflector) -> int32 {\n"
                     "        s := maker square;\n        mine: Square;\n"
                     "        check that: s class = mine class;\n"
                     "        check that: (s class <> mine class) isFalse;\n"
                     "        check that: maker squareClass = Square class;\n"
                     "        check that: (s class isKindOf: Shape class);\n"
                     "        check that: (s class isKindOf: Square class);\n"
                     "        check that: (Shape class isKindOf: maker squareClass) isFalse;\n"
                     "        check that: (Class named: \"Square\") <> nil;\n"
                     "        return 0;\n    }\n}\n");
    std::string output;
    ASSERT_EQ(build("shapes.bob", output), 0) << output;
    ASSERT_EQ(buildWith("maker.bob", true, output), 0) << output;
    ASSERT_EQ(buildWith("app.bob", false, output), 0) << output;
    RunResult run = runExe(workPath("app.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// A program and a bob DLL built with version 1.0.0 of another run with a later one (P28-03): they
// use the overrides it adds, and don't load when a class they depend on is laid out otherwise.
TEST_F(Modules, NewVersionsOfBobDlls)
{
    auto buildWith = [&](const std::string& name, bool bobDll, int optLevel, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        options.optLevel = optLevel;
        options.explainDispatch = name == "app.bob";
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    const std::string first = R"bob(module base, 1.0.0
{
    interface {
        record Big { a: int64; b: int64; c: int64; d: int32; }
        class Log { public { text: string; } msg add: (s: string) { text := text + s; } }
        @[protocol] class Shown { msg name -> string; msg loud -> string { return self name + "!"; } }
        @[open] class View implements Shown {
            public { log: Log; w: int32 := 3; }
            @[open] msg name -> string { return "View"; }
            @[open] msg draw { log add: "v"; }
            msg show { self draw; }
            @[open] msg big: (n: int64) -> Big { return (Big a: n b: 2 c: 3 d: 4); }
            @[open, fails: string] msg risky: (n: int32) -> int32 { if n > 5 { fail "high"; } return n; }
            @[open] msg + (n: int32) -> int32 { return w + n; }
            msg <= (o: View) -> bool { return w <= o w; }
            @[open, static] msg kind -> string { return "view"; }
            @[static] msg kinds -> string { return self kind + "s"; }
        }
        @[open] class Button inherits View { }
        @[open, shareable] class Turn implements Shown {
            @[open] msg name -> string { return "turn"; }
            @[open, override] msg loud -> string { return self name + "?"; }
            @[open, async] msg later: (n: int32) -> int32 { return n; }
        }
        @[open] class Turning inherits Turn { }
        class Plain { public { n: int32 := 1; } msg two -> int32 { return n * 2; } @[static] msg id -> int32 { return 1; } }
        class Child inherits Plain { }
        msg make -> Plain { return Child n: 4; }
    }
    implementation { }
}
)bob";
    auto with = [](std::string text, const std::vector<std::pair<std::string, std::string>>& changes) {
        for (const auto& [from, to] : changes) {
            const size_t at = text.find(from);
            EXPECT_NE(at, std::string::npos) << from;
            text.replace(at, from.size(), to);
        }
        return text;
    };
    const std::string second = with(first, {{"base, 1.0.0", "base, 1.1.0"},
                                            {"class Button inherits View { }", R"bob(class Button inherits View {
            @[override] msg name -> string { return "Button"; }
            @[override] msg loud -> string { return "BUTTON"; }
            @[override] msg draw { log add: "b"; super draw; }
            @[override] msg big: (n: int64) -> Big { return (Big a: n + 1 b: 2 c: 3 d: 5); }
            @[override, fails: string] msg risky: (n: int32) -> int32 { if n > 2 { fail "over"; } return n * 10; }
            @[override] msg + (n: int32) -> int32 { return 50 + n; }
            @[override, static] msg kind -> string { return "button"; }
        })bob"},
                                            {"class Turning inherits Turn { }", "class Turning inherits Turn { @[override] msg name -> string { return \"turning\"; } @[override, async] msg later: (n: int32) -> int32 { return n * 100; } }"},
                                            {"class Child inherits Plain { }", "class Child inherits Plain { @[override] msg two -> int32 { return n * 3; } @[override, static] msg id -> int32 { return 2; } }"},
                                            {"msg two ->", "msg three -> int32 { return 3; } msg two ->"}});
    write("mid.bob", R"bob(module mid, 1.0.0
import base;
{
    interface { @[open] class Fancy inherits base.Button { @[open] msg extra -> string { return self name; } } }
}
)bob");
    write("app.bob", R"bob(program app, 1.0.0
import base;
import mid;
{
    class Mine inherits mid.Fancy {
        @[override] msg draw { log add: "<"; super draw; log add: ">"; }
        @[static] msg above -> string { return super kind; }
        msg sum -> int32 { return super + 1; }
    }
    class Last inherits Mine { }
    class Round inherits base.Turning { }
    msg shown: (s: base.Shown) { Console print: "\(s name) \(s loud) "; }
    msg main: (args: array) -> int32 {
        log := (base.Log text: "");
        m := (Last log: log);
        b: base.View := (base.Button log: log);
        m draw; m show; b draw; b show;
        Console print: log text + " ";
        self shown: m; self shown: b;
        r: Round;
        self shown: r;
        Console print: "\(m extra) \(Last kind) \(Last kinds) \(Last above) \(base.Button kinds) \(m sum) \(b + 1) ";
        big := m big: 1;
        Console print: "\(big.a) \(big.d) ";
        Console print: "\(m risky: 2 ifFailed { [e] 0 }) \(b risky: 4 ifFailed { [e] 0 }) ";
        t := async r later: 7;
        p := base make;
        Console print: "\(t wait) \(p two) \(base.Child id) \(b <= m)\n";
        return 0;
    }
}
)bob");
    write("host.bob", std::string(R"bob(program host, 1.0.0
{
    msg main: (args: array) reflector: (r: Reflector) -> int32 {
        l := Library load: ")bob") + hostFile("mid.dll") + R"bob(" ifFailed { [e] return if e = IoError notFound { 1 } else { 2 }; };
        return 0;
    }
}
)bob");
    const char* const before = "<v><v>vv View View! View View! turn turn? View view views view views 4 4 1 4 2 4 7 8 1 true\n";
    const char* const after = "<bv><bv>bvbv Button BUTTON Button BUTTON turning turning? Button button buttons button buttons 51 51 2 5 20 0 700 12 2 true\n";
    for (int optLevel : {0, 2}) {
        SCOPED_TRACE("-O" + std::to_string(optLevel));
        std::string output;
        llvm::sys::fs::remove(workPath("base.bobi"));
        write("base.bob", first);
        ASSERT_EQ(buildWith("base.bob", true, optLevel, output), 0) << output;
        ASSERT_EQ(buildWith("mid.bob", true, optLevel, output), 0) << output;
        ASSERT_EQ(buildWith("app.bob", false, optLevel, output), 0) << output;
        for (const std::string& expected : {"'show' -> tier 1v, call to 'View>>show' through " + hostFile("base.dll"), std::string("of 'Fancy' (super; a later version of a DLL may override it)")}) {
            EXPECT_NE(output.find(expected), std::string::npos) << expected << "\n" << output;
        }
        ASSERT_EQ(buildWith("host.bob", false, optLevel, output), 0) << output;
        RunResult run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0);
        EXPECT_EQ(run.stdOut, before);

        write("base.bob", second);
        ASSERT_EQ(buildWith("base.bob", true, optLevel, output), 0) << output;
        EXPECT_EQ(output.find("sema.breakingChange"), std::string::npos) << output;
        run = runExe(workPath("app.exe"));
        EXPECT_EQ(run.exitCode, 0);
        EXPECT_EQ(run.stdOut, after);
        EXPECT_EQ(runExe(workPath("host.exe")).exitCode, 0);

        for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{{"w: int32 := 3;", "w: int32 := 3; h: int32 := 4;"}, {"msg show {", "msg hide { } msg show {"}}) {
            write("base.bob", with(second, {{from, to}}));
            ASSERT_EQ(buildWith("base.bob", true, optLevel, output), 0) << output;
            EXPECT_NE(output.find("warning: programs built with 'base' 1.1.0 may not work with this one: 'View'"), std::string::npos) << output;
#ifdef _WIN32
            // Windows shows a message box otherwise.
            const UINT shown = SetErrorMode(SEM_FAILCRITICALERRORS);
#endif
            run = runExe(workPath("app.exe"));
#ifdef _WIN32
            SetErrorMode(shown);
#endif
            if (bob::hostSystem == bob::TargetSystem::windows) {
                EXPECT_EQ(static_cast<uint32_t>(run.exitCode), 0xC0000139u) << run.stdOut;   // STATUS_ENTRYPOINT_NOT_FOUND
            }
            else {
                EXPECT_LT(run.exitCode, 0) << run.stdOut;   // dyld aborts it: "Symbol not found"
                EXPECT_EQ(run.stdOut.find("View"), std::string::npos) << run.stdOut;
            }
            EXPECT_EQ(runExe(workPath("host.exe")).exitCode, 1);
            write("base.bob", second);
            ASSERT_EQ(buildWith("base.bob", true, optLevel, output), 0) << output;
        }
    }
}

// --compare-interface: what a new version of a bob DLL may not change (P28-03).
TEST_F(Modules, BreakingChangesOfBobDlls)
{
    const std::string first = R"bob(module kit, 1.2.0
{
    interface {
        record Pos { x: int32; y: int32; }
        enum Hue : uint8 { red; green; }
        @[constant] limit := 5;
        class Log { public { text: string := ""; } }
        @[protocol] class Shown { msg name -> string; }
        @[open] class View implements Shown {
            public { w: int32 := 3; }
            @[open] msg name -> string { return "View"; }
            @[open, noalloc] msg size -> int32 { return w; }
            @[open, fails: string] msg risky -> int32 { fail "no"; }
            @[open] msg checked: (n: int32) { pre { check that: n > 0; } }
            @[open, static] msg made -> Self { return self w: 1; }
        }
        @[open] class Button inherits View { }
        class Plain { public { n: int32 := 1; } private { l: Log?; } msg two -> int32 { return n * 2; } msg use: (g: Log) { } }
        class Child inherits Plain { }
        @[executor] ui;
        @[executor] files;
        @[runsOn: ui] class Pane { msg paint { } }
        class Note { }
        msg make: (n: int32) -> Plain { return Plain n: n; }
    }
    implementation { }
}
)bob";
    std::string released;
    auto compare = [&](const std::string& text, std::string& output) {
        write("kit.bob", text);
        bob::driver::DriverOptions options;
        options.inputPath = workPath("kit.bob");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = true;
        options.bobDll = true;
        options.compareInterface = released;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    std::string output;
    ASSERT_EQ(compare(first, output), 0) << output;
    released = workPath("released.bobi");
    ASSERT_FALSE(llvm::sys::fs::copy_file(workPath("kit.bobi"), released));

    struct Change {
        const char* from;
        const char* to;
        const char* expected;
    };
    const Change changes[] = {
        {"", "", nullptr},
        {"class Button inherits View { }", "class Button inherits View { @[override] msg name -> string { return \"B\"; } }", nullptr},
        {"class Child inherits Plain { }", "class Child inherits Plain { @[override] msg two -> int32 { return 9; } } class Other { }", nullptr},
        {"msg two ->", "msg three -> int32 { return 3; } msg two ->", nullptr},
        {"limit := 5", "limit := 6", nullptr},
        {"y: int32; }", "y: int64; }", "'Pos' is declared otherwise"},
        {"green;", "green; blue;", "'Hue' is declared otherwise"},
        {"limit := 5", "limit := \"five\"", "the constant 'limit' is a 'string', not a 'int32'"},
        {"msg name -> string; }", "msg name -> string; msg other { } }", "'Shown', which programs can implement, has other messages (new: 'other')"},
        {"w: int32 := 3;", "w: int32 := 3; h: int32 := 4;", "'View' lays out its fields otherwise (new: 'h')"},
        {"@[open, noalloc] msg size", "@[open] msg more { } @[open, noalloc] msg size", "'View', which programs can inherit, has other messages (new: 'more')"},
        {"@[open, noalloc] msg size", "@[open] msg size", "'View size' isn't '@[noalloc]' anymore"},
        {"@[open, noalloc] msg size", "@[noalloc] msg size", "'View size' isn't '@[open]' anymore"},
        {"@[open, fails: string] msg risky -> int32 { fail \"no\"; }", "@[open] msg risky -> int32 { return 1; }", "'View risky' can't fail anymore"},
        {"pre { check that: n > 0; }", "", "'View checked:' has another contract"},
        {"return self w: 1;", "return self w: 1 ; } @[static] msg other { ", "has other messages (new: 'other')"},
        {"@[open] class Button", "class Button", "'Button' isn't '@[open]' anymore"},
        {"class Plain", "@[open] class Plain", "'Plain' is '@[open]' now"},
        {"class Child inherits Plain { }", "class Child inherits Plain { } class Kid inherits Plain { }", "'Kid' is a new subclass of 'Plain'"},
        {"implementation { }", "implementation { class Kid inherits Plain { } }", "'Plain' has a private subclass now"},
        {"use: (g: Log) { }", "use: (g: Log) { l := g; }", "'Plain use:' may keep 'g' now"},
        {"class Child inherits Plain { }", "class Child inherits Plain { @[override] msg use: (g: Log) { self.l := g; } }", "'Child use:' may keep 'g' now"},
        {"class Child inherits Plain { }", "class Child inherits Plain { msg destroy { } }", "'Child' has a 'destroy' now"},
        {"class Child inherits Plain { }", "", "'Child' is gone"},
        {"msg two -> int32 { return n * 2; }", "", "'Plain two' is gone"},
        {"msg make: (n: int32)", "msg make: (n: int8)", "'kit make:' takes or answers other types"},
        {"@[runsOn: ui] class Pane", "class Pane", "'Pane' isn't '@[runsOn:]' anymore"},
        {"@[runsOn: ui] class Pane", "@[runsOn: files] class Pane", "'Pane' runs on 'files' now"},
        {"class Note", "@[runsOn: ui] class Note", "'Note' runs on 'ui' now"},
        {"class View implements Shown", "class View", "'View' doesn't implement 'kit.Shown' anymore"},
    };
    for (const Change& change : changes) {
        SCOPED_TRACE(std::string(change.from) + " -> " + change.to);
        std::string text = first;
        const size_t at = text.find(change.from);
        ASSERT_NE(at, std::string::npos);
        text.replace(at, std::string(change.from).size(), change.to);
        const int result = compare(text, output);
        if (change.expected == nullptr) {
            EXPECT_EQ(result, 0) << output;
            EXPECT_EQ(output, "");
            continue;
        }
        EXPECT_NE(result, 0);
        EXPECT_NE(output.find(std::string("error: programs built with 'kit' 1.2.0 may not work with this one: ")), std::string::npos) << output;
        EXPECT_NE(output.find(change.expected), std::string::npos) << output;
        // A new major version may change anything.
        text.replace(text.find("1.2.0"), 5, "2.0.0");
        EXPECT_EQ(compare(text, output), 0) << output;
        EXPECT_EQ(output, "");
    }
    released = workPath("nowhere.bobi");
    EXPECT_NE(compare(first, output), 0);
    EXPECT_NE(output.find("which --compare-interface names"), std::string::npos) << output;
}

// bob-to-bob DLLs (P12-08), loaded at run time: `Library load:` maps a plugin built with
// `--dll=bob`, `classesImplementing:` finds its classes through a protocol from a module
// both sides import, and `c new` makes them. A missing DLL fails with IoError notFound.
TEST_F(Modules, PluginLoadedAtRunTime)
{
    write("pluginApi.bob", "lib pluginApi, 1.0.0\n{\n    interface {\n"
                           "        @[protocol] class Plugin { msg name -> string; msg run: (n: int64) -> int64; }\n    }\n}\n");
    write("doubler.bob", "lib doubler, 1.0.0\nimport pluginApi;\n{\n    implementation {\n"
                         "        @[reflect: invoke] class Doubler implements Plugin {\n"
                         "            msg name -> string { return \"doubler\"; }\n"
                         "            msg run: (n: int64) -> int64 { return n * 2; }\n"
                         "        }\n    }\n}\n");
    write("host.bob", "program host, 1.0.0\nimport pluginApi;\n{\n"
                      "    msg failureOf: (path: string) -> int32 {\n"
                      "        library := Library load: path ifFailed { [e] return if e = IoError notFound { 1 } else { 2 }; };\n"
                      "        return 0;\n    }\n"
                      "    msg main: (args: array) reflector: (r: Reflector) -> int32 {\n"
                      "        check that: (self failureOf: \"noSuchPlugin.dll\") = 1;\n"
                      "        plugin := Library load: \"" + hostFile("doubler.dll") + "\" ifFailed { [e] return 3; };\n"
                      "        classes := plugin classesImplementing: Plugin;\n"
                      "        check that: classes count = 1;\n"
                      "        total := 0i64;\n        names := \"\";\n"
                      "        for c in classes {\n            p: Plugin := c new;\n"
                      "            total := total + (p run: 21);\n            names := names + p name;\n        }\n"
                      "        check that: total = 42 and names = \"doubler\";\n"
                      "        check that: (Class named: \"doubler.Doubler\") <> nil;\n"
                      "        return 0;\n    }\n}\n");
    std::string output;
    ASSERT_EQ(build("pluginApi.bob", output), 0) << output;
    {
        bob::driver::DriverOptions options;
        options.inputPath = workPath("doubler.bob");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = true;
        options.bobDll = true;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << output;
    }
    ASSERT_EQ(build("host.bob", output), 0) << output;
    RunResult run = runExe(workPath("host.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

#ifdef _WIN32
// A bare name is a DLL beside the program or one of Windows' (P33-07): not one in the current directory or in PATH,
// where others may put files. That goes for the DLLs it needs too. A path is taken as Windows takes it.
TEST_F(Modules, BareLibraryNamesArentLookedForEverywhere)
{
    auto buildWith = [&](const std::string& name, bool bobDll, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = bobDll;
        options.bobDll = bobDll;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    write("base.bob", "lib base, 1.0.0\n{\n    interface { msg one -> int32 { return 1; } }\n}\n");
    write("mid.bob", "lib mid, 1.0.0\nimport base;\n{\n    interface { msg two -> int32 { return base one + 1; } }\n}\n");
    write("alone.bob", "lib alone, 1.0.0\n{\n    interface { msg one -> int32 { return 1; } }\n}\n");
    write("host.bob", "program host, 1.0.0\n{\n    msg main: (args: array) reflector: (r: Reflector) -> int32 {\n"
                      "        library := Library load: (args at: 0) ifFailed { [e] return if e = IoError notFound { 1 } else { 2 }; };\n"
                      "        return 0;\n    }\n}\n");
    std::string output;
    for (const char* dll : {"base.bob", "mid.bob", "alone.bob"}) {
        ASSERT_EQ(buildWith(dll, true, output), 0) << output;
    }
    ASSERT_EQ(buildWith("host.bob", false, output), 0) << output;

    // The process has one current directory and one PATH; the programs it starts inherit them.
    struct Surroundings {
        std::filesystem::path directory = std::filesystem::current_path();
        std::string path;

        Surroundings()
        {
            path.resize(GetEnvironmentVariableA("PATH", nullptr, 0));
            path.resize(GetEnvironmentVariableA("PATH", path.data(), static_cast<DWORD>(path.size())));
        }

        ~Surroundings()
        {
            std::filesystem::current_path(directory);
            SetEnvironmentVariableA("PATH", path.c_str());
        }
    } before;
    const std::filesystem::path beside = std::filesystem::path(std::string(workDir_));
    const std::filesystem::path current = beside / "current";
    const std::filesystem::path listed = beside / "listed";
    std::filesystem::create_directories(current / "sub");
    std::filesystem::create_directories(listed);
    std::filesystem::current_path(current);
    SetEnvironmentVariableA("PATH", (listed.string() + ";" + before.path).c_str());
    const std::string host = workPath("host.exe");
    auto load = [&](const std::string& name) {
        llvm::StringRef args[] = {host, name};
        std::string error;
        return llvm::sys::ExecuteAndWait(host, args, std::nullopt, {}, 30, 0, &error);
    };
    enum { loaded = 0, notFound = 1 };
    EXPECT_EQ(load("alone.dll"), loaded);
    EXPECT_EQ(load("alone"), loaded);
    EXPECT_EQ(load("version.dll"), loaded);
    EXPECT_EQ(load("mid.dll"), loaded);
    EXPECT_EQ(load("nothing.dll"), notFound);

    std::filesystem::rename(beside / "base.dll", current / "base.dll");
    EXPECT_EQ(load("mid.dll"), notFound) << "it needs base.dll";
    std::filesystem::rename(current / "base.dll", listed / "base.dll");
    EXPECT_EQ(load("mid.dll"), notFound) << "it needs base.dll";

    std::filesystem::copy_file(beside / "alone.dll", current / "sub" / "alone.dll");
    std::filesystem::copy_file(beside / "alone.dll", listed / "alone.dll");
    std::filesystem::rename(beside / "alone.dll", current / "alone.dll");
    EXPECT_EQ(load("alone.dll"), notFound);
    EXPECT_EQ(load("alone"), notFound);
    for (const std::string& path : {std::string(".\\alone.dll"), std::string("./alone.dll"), std::string("sub\\alone.dll"), (listed / "alone.dll").string()}) {
        EXPECT_EQ(load(path), loaded) << path;
    }
}
#endif

// `@[extern: "C", variadic: n]` (P12-09): msvcrt's sprintf, with C's default promotions
// (int8/uint8 to int, real32 to double) and a string converted for a variadic argument.
TEST_F(Modules, VariadicCFunction)
{
    const std::string library = bob::hostSystem == bob::TargetSystem::windows ? "msvcrt" : "System";
    if (library == "System" && !bob::driver::Toolchain::findMacosSdkLibrary("libSystem.tbd", "")) {
        GTEST_SKIP() << "no macOS SDK on this machine";
    }
    write("msvcrt.def", "LIBRARY msvcrt.dll\nEXPORTS\n    sprintf\n");
    write("formats.bob", "@[links: \"" + library + "\"] program formats, 1.0.0\n{\n"
                         "    class Crt {\n"
                         "        @[extern: \"C\", variadic: 2] msg sprintf: (buffer: pointer to: uint8) format: (string) a: (int32) b: (real64) c: (string) "
                         "d: (uint8) e: (real32) f: (int8) -> int32;\n"
                         "        @[extern: \"C\", symbol: \"sprintf\", variadic: 2] msg sprintf2: (buffer: pointer to: uint8) format: (string) -> int32;\n"
                         "    }\n"
                         "    msg main: (args: array) -> int32 {\n"
                         "        buffer: array of: uint8 by: [0 to: 127];\n"
                         "        unsafe {\n"
                         "            p: pointer to: uint8 := (buffer address) asPointer;\n"
                         "            n := Crt sprintf: p format: \"%d|%.2f|%s|%u|%.1f|%d\" a: -42 b: 3.14159 c: \"bob\" d: 200 e: 2.5 f: -7;\n"
                         "            check that: (string fromCString: p count: n) = \"-42|3.14|bob|200|2.5|-7\";\n"
                         "            m := Crt sprintf2: p format: \"plain\";\n"
                         "            check that: (string fromCString: p count: m) = \"plain\";\n"
                         "        }\n"
                         "        return 0;\n    }\n}\n");
    std::string output;
    ASSERT_EQ(build("formats.bob", output), 0) << output;
    RunResult run = runExe(workPath("formats.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// `bobc --dll` (P12-07): a lib's C exports in a DLL, its import library and a C header. The
// test process is the C caller: it loads the DLL and calls through the exported symbols.
// A C program may unload a bob DLL while a thread that asked it for its native handle still runs
// (P26-03): the handle is closed then, and nothing of the DLL is called when the thread ends.
TEST_F(Modules, NativeHandlesOfAnUnloadedDll)
{
    write("hand.bob", "module hand, 1.0.0\n"
                      "{\n"
                      "    interface {\n"
                      "        @[extern: \"C\"] msg handOver -> uint64 { return unsafe (Thread current nativeHandle); }\n"
                      "    }\n"
                      "}\n");
    const std::string windowsHost = "program host, 1.0.0\n"
                      "{\n"
                      "    @[extern: \"C\", symbol: \"LoadLibraryW\", strings: utf16] msg loadLibrary: (name: string) -> uint64;\n"
                      "    @[extern: \"C\", symbol: \"GetProcAddress\"] msg procAddress: (library: uint64) name: (name: string) -> uint64;\n"
                      "    @[extern: \"C\", symbol: \"WaitForSingleObject\"] msg waitFor: (handle: uint64) milliseconds: (uint32) -> uint32;\n"
                      "    type Hand := cFunction { -> uint64 };\n"
                      "    type Free := cFunction { uint64 -> int32 };\n"
                      "\n"
                      "    msg useAndUnload -> bool {\n"
                      "        unsafe {\n"
                      "            library := self loadLibrary: \"hand.dll\";\n"
                      "            check that: library <> 0;\n"
                      "            hand := Hand fromValue: (self procAddress: library name: \"handOver\");\n"
                      "            handle := hand run;\n"
                      "            # The thread itself, still running.\n"
                      "            check that: handle <> 0 and (self waitFor: handle milliseconds: 0) = 258;\n"
                      "            free := Free fromValue: (self procAddress: (self loadLibrary: \"kernel32.dll\") name: \"FreeLibrary\");\n"
                      "            check that: (free run: library) <> 0;\n"
                      "            # Closed with the DLL; its code is gone, so nothing may call it when this thread ends.\n"
                      "            return (self waitFor: handle milliseconds: 0) = 0xFFFFFFFF;\n"
                      "        }\n"
                      "    }\n"
                      "\n"
                      "    msg main: (args: array) -> int32 {\n"
                      "        for i in 1 to: 5 {\n"
                      "            t := { return self useAndUnload; } startOnNewThread;\n"
                      "            check that: t wait;\n"
                      "            check that: unsafe ((self waitFor: t nativeHandle milliseconds: 20000) = 0);\n"
                      "        }\n"
                      "        return 0;\n"
                      "    }\n"
                      "}\n";
    // macOS keeps the library there: the handle, and what's called when the thread ends, are still good.
    const std::string macosHost = "@[links: \"System\"] program host, 1.0.0\n"
                      "{\n"
                      "    @[extern: \"C\", symbol: \"dlopen\"] msg open: (name: string) mode: (int32) -> uint64;\n"
                      "    @[extern: \"C\", symbol: \"dlsym\"] msg symbolIn: (library: uint64) name: (name: string) -> uint64;\n"
                      "    @[extern: \"C\", symbol: \"dlclose\"] msg close: (library: uint64) -> int32;\n"
                      "    @[extern: \"C\", symbol: \"usleep\"] msg sleep: (microseconds: uint32) -> int32;\n"
                      "    type Hand := cFunction { -> uint64 };\n"
                      "\n"
                      "    msg useAndUnload -> bool {\n"
                      "        unsafe {\n"
                      "            library := self open: \"" + workPath("hand.dll") + "\" mode: 2;\n"
                      "            check that: library <> 0;\n"
                      "            hand := Hand fromValue: (self symbolIn: library name: \"handOver\");\n"
                      "            handle := hand run;\n"
                      "            check that: handle <> 0 and (self close: library) = 0;\n"
                      "            return hand run = handle;\n"
                      "        }\n"
                      "    }\n"
                      "\n"
                      "    msg main: (args: array) -> int32 {\n"
                      "        for i in 1 to: 5 {\n"
                      "            t := { return self useAndUnload; } startOnNewThread;\n"
                      "            check that: t wait;\n"
                      "            check that: unsafe (self sleep: 2000) = 0;\n"
                      "        }\n"
                      "        return 0;\n"
                      "    }\n"
                      "}\n";
    if (bob::hostSystem == bob::TargetSystem::macos && !bob::driver::Toolchain::findMacosSdkLibrary("libSystem.tbd", "")) {
        GTEST_SKIP() << "no macOS SDK on this machine";
    }
    write("host.bob", bob::hostSystem == bob::TargetSystem::windows ? windowsHost : macosHost);
    bob::driver::DriverOptions options;
    options.inputPath = workPath("hand.bob");
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    options.dll = true;
    std::string output;
    {
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << output;
    }
    ASSERT_EQ(build("host.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("host.exe")).exitCode, 0);
}

// A C program may call a bob DLL from threads of its own (P30-02): each has its own heap and @[threadLocal]
// values, given back when it ends. Unloading gives everything else back, so it can be done over and over.
TEST_F(Modules, DllCalledFromManyThreads)
{
    write("many.bob", "module many, 1.0.0\n"
                      "{\n"
                      "    @[threadLocal] calls := 0;\n"
                      "    @[threadLocal] names: array of: string;\n"
                      "    interface {\n"
                      "        @[extern: \"C\"] msg manyWork: (n: int32) -> int32 {\n"
                      "            calls := calls + 1;\n"
                      "            names add: \"call \" + calls printString;\n"
                      "            total := 0;\n"
                      "            for i in 1 to: n {\n"
                      "                words: array of: string;\n"
                      "                for j in 1 to: 20 { words add: j printString + \"-\" + i printString; }\n"
                      "                total := total + words count asInt32;\n"
                      "            }\n"
                      "            return if total = n * 20 and names count = calls { calls asInt32 } else { -1 };\n"
                      "        }\n"
                      "    }\n"
                      "}\n");
    bob::driver::DriverOptions options;
    options.inputPath = workPath("many.bob");
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    options.dll = true;
    std::string output;
    {
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << output;
    }
#ifdef _WIN32
    const std::string path = workPath("many.dll");
    using Work = int32_t (*)(int32_t);
    for (int round = 0; round < 3; ++round) {
        HMODULE library = LoadLibraryA(path.c_str());
        ASSERT_NE(library, nullptr);
        auto work = reinterpret_cast<Work>(GetProcAddress(library, "manyWork"));
        ASSERT_NE(work, nullptr);
        std::atomic<int> wrong = 0;
        // The later threads take over what the earlier ones left.
        for (int wave = 0; wave < 3; ++wave) {
            std::vector<std::thread> threads;
            for (int i = 0; i < 8; ++i) {
                threads.emplace_back([&] {
                    for (int call = 1; call <= 5; ++call) {
                        if (work(200) != call) {
                            ++wrong;
                        }
                    }
                });
            }
            for (std::thread& thread : threads) {
                thread.join();
            }
        }
        EXPECT_EQ(wrong, 0);
        EXPECT_EQ(work(1), 1);
        EXPECT_NE(FreeLibrary(library), 0);
        ASSERT_EQ(GetModuleHandleA("many.dll"), nullptr);
    }
    // More often than a process has thread-local slots (1,088).
    for (int round = 0; round < 1200; ++round) {
        HMODULE library = LoadLibraryA(path.c_str());
        ASSERT_NE(library, nullptr);
        ASSERT_EQ(reinterpret_cast<Work>(GetProcAddress(library, "manyWork"))(1), 1) << round;
        FreeLibrary(library);
    }
#else
    // Once loaded it stays, with each thread's values.
    using Work = int32_t (*)(int32_t);
    int before = 0;
    for (int round = 0; round < 1200; ++round) {
        void* library = dlopen(workPath("many.dll").c_str(), RTLD_NOW | RTLD_LOCAL);
        ASSERT_NE(library, nullptr) << dlerror();
        auto work = reinterpret_cast<Work>(dlsym(library, "manyWork"));
        ASSERT_NE(work, nullptr);
        ASSERT_EQ(work(1), ++before);
        std::atomic<int> wrong = 0;
        std::vector<std::thread> threads;
        for (int i = 0; i < (round < 9 ? 8 : 1); ++i) {
            threads.emplace_back([&] {
                for (int call = 1; call <= 5; ++call) {
                    wrong += work(round < 9 ? 200 : 1) != call;
                }
            });
        }
        // The threads of every other round end after it's closed.
        if (round % 2 == 0) {
            for (std::thread& thread : threads) {
                thread.join();
            }
        }
        ASSERT_EQ(dlclose(library), 0);
        for (std::thread& thread : threads) {
            if (thread.joinable()) {
                thread.join();
            }
        }
        ASSERT_EQ(wrong, 0) << round;
    }
#endif
}

TEST_F(Modules, DllWithCExports)
{
    // In a C signature only where C lays bit-fields out as bob does.
    constexpr bool hasFlags = bob::hostSystem == bob::TargetSystem::windows;
    const std::string flags = !hasFlags ? "" :
                         "        record Flags { @[bits: 3] ready: uint32; @[bits: 7] count: int32; @[bits: 2] mode: uint32; }\n"
                         "        @[extern: \"C\"] msg mathFlags: (f: Flags) -> int32 { return f.count * 10 + f.ready asInt32 + f.mode asInt32 * 1000; }\n";
    write("mathlib.bob", "lib mathlib, 1.0.0\n{\n    interface {\n"
                         "        record Point { x: int32; y: int32; }\n"
                         "        enum Mode : uint8 { add; multiply; }\n"
                         "        enum Shape { none; point: Point; size: uint16; }\n"
                         "        @[union] record Bits { real: real64; integer: uint64; }\n"
                         "        @[packed] record Tag { kind: uint8; size: uint32; }\n"
                         "        @[align: 16] record Wide { a: uint8; b: array of: uint16 by: [0 to: 2]; }\n"
                         "        type Op := cFunction { int32 -> int32 };\n"
                         + flags +
                         "        @[extern: \"C\"] msg mathCombine: (a: int32) b: (int32) mode: (Mode) -> int32 {\n"
                         "            return if mode = Mode multiply { a * b } else { a + b };\n"
                         "        }\n"
                         "        @[extern: \"C\"] msg mathLength: (p: Point) -> int32 { return p.x abs + p.y abs; }\n"
                         "        @[extern: \"C\"] msg mathShape: (s: Shape) -> int32 {\n"
                         "            case s of { Shape point: { [p] return p.x + p.y; } Shape size: { [n] return n asInt32; } } else { return -1; }\n"
                         "        }\n"
                         "        @[extern: \"C\"] msg mathBits: (b: Bits) -> uint64 { return unsafe (b.integer); }\n"
                         "        @[extern: \"C\"] msg mathApply: (f: Op) x: (int32) -> int32 { return unsafe (f run: x); }\n"
                         "        @[extern: \"C\"] msg mathTag: (t: [pointer to: Tag]?) w: (Wide) -> int32 { return w.a asInt32; }\n"
                         "        @[extern: \"C\"] msg mathGreeting -> int32 { s := \"hello\" + \", \" + \"world\"; return s bytes count asInt32; }\n"
                         "    }\n}\n");
    bob::driver::DriverOptions options;
    options.inputPath = workPath("mathlib.bob");
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    options.dll = true;
    std::string output;
    {
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << output;
    }
    EXPECT_EQ(llvm::sys::fs::exists(workPath("mathlib.lib")), bob::hostSystem == bob::TargetSystem::windows);

    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("mathlib.h"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string header((*written)->getBuffer());
    for (const char* part : {"MATHLIB_API int32_t mathCombine(int32_t a, int32_t b, Mode mode);", "typedef uint8_t Mode;",
                             "enum { Mode_add = 0, Mode_multiply = 1 };", "typedef struct Point {\n    int32_t x;\n    int32_t y;\n} Point;",
                             "typedef union Bits {", "typedef int32_t (*Op)(int32_t);",
                             "typedef struct Shape {\n    uint8_t tag;\n    union {\n        Point point;\n        uint16_t size;\n    } payload;\n} Shape;",
                             "enum { Shape_none = 0, Shape_point = 1, Shape_size = 2 };", "MATHLIB_API int32_t mathShape(Shape s);", "MATHLIB_API int32_t mathApply(Op f, int32_t x);",
                             "#pragma pack(push, 1)", "BOB_ALIGN(16) uint8_t a;", "uint16_t b[3];", "MATHLIB_API int32_t mathGreeting(void);"}) {
        EXPECT_NE(header.find(part), std::string::npos) << part << "\n" << header;
    }
    // The header is C, and its layouts are bob's.
    if (std::string(BOB_TEST_CLANG).empty()) {
        GTEST_SKIP() << "no clang to compile the header with";
    }
    write("useMathlib.c", std::string("#include \"mathlib.h\"\n"
                          "_Static_assert(sizeof(Point) == 8, \"Point\");\n_Static_assert(sizeof(Tag) == 5, \"Tag\");\n"
                          "_Static_assert(sizeof(Wide) == 16 && _Alignof(Wide) == 16, \"Wide\");\n_Static_assert(sizeof(Bits) == 8, \"Bits\");\n")
                          + std::string(hasFlags ? "_Static_assert(sizeof(Flags) == 4, \"Flags\");\n" : "") +
                          "_Static_assert(sizeof(Shape) == 12, \"Shape\");\n"
                          "int twice(int x) { return 2 * x; }\n"
                          "int use(void) { Point p = {3, -4}; return mathCombine(2, 3, Mode_add) + mathLength(p) + mathApply(twice, 5); }\n");
    std::string clang = BOB_TEST_CLANG;
    std::string source = workPath("useMathlib.c");
    const std::string clangTarget = std::string("--target=") + bob::targetTriple(bob::hostSystem);
    llvm::StringRef clangArgs[] = {clang, "-fsyntax-only", "-std=c11", clangTarget, source};
    std::string clangError;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(clang, clangArgs, std::nullopt, {}, 60, 0, &clangError), 0) << clangError << header;

    std::string loadError;
    llvm::sys::DynamicLibrary library = llvm::sys::DynamicLibrary::getPermanentLibrary(workPath("mathlib.dll").c_str(), &loadError);
    ASSERT_TRUE(library.isValid()) << loadError;
    struct Point {
        int32_t x;
        int32_t y;
    };
    union Bits {
        double real;
        uint64_t integer;
    };
    auto combine = reinterpret_cast<int32_t (*)(int32_t, int32_t, uint8_t)>(library.getAddressOfSymbol("mathCombine"));
    auto length = reinterpret_cast<int32_t (*)(Point)>(library.getAddressOfSymbol("mathLength"));
    auto bits = reinterpret_cast<uint64_t (*)(Bits)>(library.getAddressOfSymbol("mathBits"));
    auto apply = reinterpret_cast<int32_t (*)(int32_t (*)(int32_t), int32_t)>(library.getAddressOfSymbol("mathApply"));
    auto greeting = reinterpret_cast<int32_t (*)()>(library.getAddressOfSymbol("mathGreeting"));
    ASSERT_TRUE(combine != nullptr && length != nullptr && bits != nullptr && apply != nullptr && greeting != nullptr);
    EXPECT_EQ(combine(2, 3, 0), 5);
    EXPECT_EQ(combine(2, 3, 1), 6);
    EXPECT_EQ(length(Point{3, -4}), 7);
    Bits one;
    one.real = 1.0;
    EXPECT_EQ(bits(one), 0x3FF0000000000000ull);
    EXPECT_EQ(apply([](int32_t x) { return x * 3; }, 7), 21);
    EXPECT_EQ(greeting(), 12);
    // A payload enum is `{ tag, union }`; 12 bytes, so C passes it by reference to a copy.
    struct Shape {
        uint8_t tag;
        union {
            Point point;
            uint16_t size;
        } payload;
    };
    auto shape = reinterpret_cast<int32_t (*)(Shape)>(library.getAddressOfSymbol("mathShape"));
    ASSERT_NE(shape, nullptr);
    Shape s{};
    s.tag = 1;
    s.payload.point = Point{30, 12};
    EXPECT_EQ(shape(s), 42);
    s = Shape{};
    s.tag = 2;
    s.payload.size = 9;
    EXPECT_EQ(shape(s), 9);
    s = Shape{};
    EXPECT_EQ(shape(s), -1);
    if (hasFlags) {
        // C's own bit-field layout (MSVC rules), read by bob.
        struct Flags {
            uint32_t ready : 3;
            int32_t count : 7;
            uint32_t mode : 2;
        };
        auto flags = reinterpret_cast<int32_t (*)(Flags)>(library.getAddressOfSymbol("mathFlags"));
        ASSERT_NE(flags, nullptr);
        Flags f{};
        f.ready = 5;
        f.count = -20;
        f.mode = 3;
        EXPECT_EQ(flags(f), 3000 - 200 + 5);
    }
    for (const char* inside : {"bobMain", "bobRetain", "bobLibraryStart"}) {
        EXPECT_EQ(library.getAddressOfSymbol(inside), nullptr) << inside;
    }
}

// What only macOS has to its libraries: names, search paths, and symbols that stay inside.
class MacosLibraries : public Modules {
protected:
    void SetUp() override
    {
        Modules::SetUp();
        if (bob::hostSystem != bob::TargetSystem::macos) {
            GTEST_SKIP() << "only on macOS";
        }
    }

    // `bobc --dll` or `--dll=bob`, or a program.
    void buildAs(const std::string& name, bool dll, bool bobDll, const std::string& outputPath = "", int optLevel = 0)
    {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.outputPath = outputPath;
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = dll;
        options.bobDll = bobDll;
        options.optLevel = optLevel;
        options.modulePaths = {workPath("libs")};
        std::string output;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << output;
    }

    int runTool(const std::vector<std::string>& arguments)
    {
        llvm::ErrorOr<std::string> tool = llvm::sys::findProgramByName(arguments[0]);
        std::vector<llvm::StringRef> args(arguments.begin(), arguments.end());
        return tool ? llvm::sys::ExecuteAndWait(*tool, args, std::nullopt, {}, 60) : -1;
    }

    const std::string pluginApi_ = "lib pluginApi, 1.0.0\n{\n    interface {\n        @[protocol] class Plugin { msg run: (n: int64) -> int64; }\n    }\n}\n";
};

// C code links a library by `-l` and finds it by its own `-rpath`; a bob program finds it beside itself.
TEST_F(MacosLibraries, CLibraryFromCAndFromBob)
{
    write("mathlib.bob", "lib mathlib, 1.0.0\n{\n    interface { @[extern: \"C\"] msg mathTwice: (n: int32) -> int32 { s := \"\\(n)\" + \"b\"; return n * s bytes count asInt32; } }\n}\n");
    ASSERT_NO_FATAL_FAILURE(buildAs("mathlib.bob", true, false));
    write("app.bob", "@[links: \"mathlib\"] program app, 1.0.0\n{\n    @[extern: \"C\"] msg mathTwice: (n: int32) -> int32;\n"
                     "    msg main -> int32 { return (unsafe (self mathTwice: 4)) - 8; }\n}\n");
    ASSERT_NO_FATAL_FAILURE(buildAs("app.bob", false, false));
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);
    if (!bob::driver::Toolchain::findMacosSdkLibrary("libSystem.tbd", "")) {
        GTEST_SKIP() << "no command line tools to compile the C program with";
    }
    write("use.c", "#include \"mathlib.h\"\nint main(void) { return mathTwice(7) - 14; }\n");
    const std::string folder = workPath("mathlib.h").substr(0, workPath("mathlib.h").rfind('/'));
    ASSERT_EQ(runTool({"xcrun", "clang", workPath("use.c"), "-L" + folder, "-lmathlib", "-Wl,-rpath,@loader_path", "-o", workPath("use.exe")}), 0);
    EXPECT_EQ(runExe(workPath("use.exe")).exitCode, 0);
}

// Loaded by name from the program's folder, wherever the program is started from, and by path from a folder that has
// a runtime of its own: there's still one. The same library again is the same one.
TEST_F(MacosLibraries, PluginsAreFoundBesideTheProgram)
{
    ASSERT_FALSE(llvm::sys::fs::create_directory(workPath("libs")));
    ASSERT_FALSE(llvm::sys::fs::create_directory(workPath("plugins")));
    write("pluginApi.bob", pluginApi_);
    ASSERT_NO_FATAL_FAILURE(buildAs("pluginApi.bob", false, false));
    auto plugin = [](const std::string& name, const std::string& answer) {
        return "lib " + name + ", 1.0.0\nimport pluginApi;\n{\n    implementation {\n        @[reflect: invoke] class Worker implements Plugin {\n"
               "            msg run: (n: int64) -> int64 { return " + answer + "; }\n        }\n    }\n}\n";
    };
    write("doubler.bob", plugin("doubler", "n * 2"));
    write("tripler.bob", plugin("tripler", "n * 3"));
    write("broken.dll", "not a library");
    write("host.bob", "program host, 1.0.0\nimport pluginApi;\n{\n"
                      "    msg failureOf: (path: string) -> int32 {\n"
                      "        library := Library load: path ifFailed { [e] return if e = IoError notFound { 1 } else { 2 }; };\n        return 0;\n    }\n"
                      "    msg run: (path: string) -> int64 {\n"
                      "        plugin := Library load: path ifFailed { [e] return -1; };\n"
                      "        classes := plugin classesImplementing: Plugin;\n        if classes count <> 1 { return -2; }\n"
                      "        for c in classes { worker: Plugin := c new; return worker run: 10; }\n        return -3;\n    }\n"
                      "    msg main: (args: array) reflector: (r: Reflector) -> int32 {\n"
                      "        check that: (self run: \"libdoubler.dylib\") = 20;\n"
                      "        check that: (self run: \"libdoubler.dylib\") = 20;\n"
                      "        check that: (self run: \"" + workPath("plugins") + "/libtripler.dylib\") = 30;\n"
                      "        check that: (Class named: \"doubler.Worker\") <> nil and (Class named: \"tripler.Worker\") <> nil;\n"
                      "        check that: (self failureOf: \"libnowhere.dylib\") = 1;\n"
                      "        check that: (self failureOf: \"libbroken.dylib\") = 2;\n"
                      "        return 0;\n    }\n}\n");
    ASSERT_NO_FATAL_FAILURE(buildAs("doubler.bob", true, true));
    ASSERT_NO_FATAL_FAILURE(buildAs("tripler.bob", true, true, workPath("plugins") + "/libtripler.dylib"));
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("plugins") + "/libbobrt.dylib"));
    ASSERT_NO_FATAL_FAILURE(buildAs("host.bob", false, false));
    EXPECT_EQ(runExe(workPath("host.exe")).exitCode, 0);
    ASSERT_FALSE(llvm::sys::fs::create_link(workPath("host.exe"), workPath("libs") + "/linked"));
    EXPECT_EQ(runExe(workPath("libs") + "/linked").exitCode, 0);
}

// A bare name is a library beside the program or one of the system's (P33-07): not one in the current folder or in
// dyld's variables, where others may put files. That goes for the bob libraries it needs too.
TEST_F(MacosLibraries, BareNamesArentLookedForEverywhere)
{
    write("base.bob", "lib base, 1.0.0\n{\n    interface { msg one -> int32 { return 1; } }\n}\n");
    write("mid.bob", "lib mid, 1.0.0\nimport base;\n{\n    interface { msg two -> int32 { return base one + 1; } }\n}\n");
    write("alone.bob", "lib alone, 1.0.0\n{\n    interface { msg one -> int32 { return 1; } }\n}\n");
    // How the last of its arguments loads.
    write("host.bob", "program host, 1.0.0\n{\n    msg main: (args: array) reflector: (r: Reflector) -> int32 {\n        result := 3;\n"
                      "        for i in 0 to: args count - 1 {\n            result := 0;\n"
                      "            Library load: (args at: i) ifFailed { [e] result := if e = IoError notFound { 1 } else { 2 }; };\n        }\n"
                      "        return result;\n    }\n}\n");
    for (const char* library : {"base.bob", "mid.bob", "alone.bob"}) {
        ASSERT_NO_FATAL_FAILURE(buildAs(library, true, true));
    }
    ASSERT_NO_FATAL_FAILURE(buildAs("host.bob", false, false));

    // The programs this process starts inherit its current folder.
    struct Surroundings {
        std::filesystem::path directory = std::filesystem::current_path();

        ~Surroundings() { std::filesystem::current_path(directory); }
    } before;
    const std::filesystem::path beside = std::filesystem::path(std::string(workDir_));
    const std::filesystem::path current = beside / "current";
    const std::filesystem::path listed = beside / "listed";
    std::filesystem::create_directories(current / "sub");
    std::filesystem::create_directories(listed);
    std::filesystem::current_path(current);
    const std::string host = workPath("host.exe");
    auto load = [&](const std::vector<std::string>& names, const std::vector<std::string>& variables = {}) {
        std::vector<llvm::StringRef> args = {host};
        args.insert(args.end(), names.begin(), names.end());
        const std::vector<llvm::StringRef> environment(variables.begin(), variables.end());
        std::string error;
        return llvm::sys::ExecuteAndWait(host, args, environment, {}, 30, 0, &error);
    };
    enum { loaded = 0, notFound = 1 };
    EXPECT_EQ(load({"libalone.dylib"}), loaded);
    EXPECT_EQ(load({"libmid.dylib"}), loaded);
    EXPECT_EQ(load({"libz.dylib"}), loaded);
    EXPECT_EQ(load({"CoreFoundation"}), loaded);
    EXPECT_EQ(load({"libnothing.dylib"}), notFound);
    EXPECT_EQ(load({"alone"}), notFound) << "nothing is added to a name";
    EXPECT_EQ(load({"current"}), notFound) << "a folder isn't a library";

    std::filesystem::rename(beside / "libbase.dylib", current / "libbase.dylib");
    EXPECT_EQ(load({"libmid.dylib"}), notFound) << "it needs libbase.dylib";

    // Only the one beside the program could load.
    write("current/libalone.dylib", "not a library");
    EXPECT_EQ(load({"libalone.dylib"}), loaded);
    std::filesystem::copy_file(beside / "libalone.dylib", listed / "libalone.dylib");
    std::filesystem::rename(beside / "libalone.dylib", current / "libalone.dylib");
    EXPECT_EQ(load({"libalone.dylib"}), notFound);
    EXPECT_EQ(load({"libalone.dylib"}, {"DYLD_LIBRARY_PATH=" + listed.string()}), notFound);
    EXPECT_EQ(load({"libalone.dylib"}, {"DYLD_FALLBACK_LIBRARY_PATH=" + listed.string()}), notFound);

    // A name with a folder is taken as macOS takes it.
    std::filesystem::copy_file(current / "libalone.dylib", current / "sub" / "libalone.dylib");
    EXPECT_EQ(load({"./libalone.dylib"}), loaded);
    EXPECT_EQ(load({"sub/libalone.dylib"}), loaded);
    EXPECT_EQ(load({(listed / "libalone.dylib").string()}), loaded);
    EXPECT_EQ(load({"sub/libnothing.dylib"}), notFound);
    EXPECT_EQ(load({(listed / "libalone.dylib").string(), "libalone.dylib"}), loaded) << "it's loaded already";
}

// A module linked into a library stays inside it; the library's own unit and its C functions are exported.
TEST_F(MacosLibraries, ExportsOnlyItsOwnUnit)
{
    write("inner.bob", "module inner, 1.0.0\n{\n    interface { class Part { public { n: int32; } } msg part -> Part { return Part n: 3; } }\n}\n");
    ASSERT_NO_FATAL_FAILURE(buildAs("inner.bob", false, false));
    write("outer.bob", "lib outer, 1.0.0\nimport inner;\n{\n    interface {\n        class Whole { public { n: int32; } }\n"
                       "        msg whole -> Whole { return Whole n: inner part n; }\n        @[extern: \"C\"] msg outerCount -> int32 { return self whole n; }\n    }\n}\n");
    for (const bool bobDll : {false, true}) {
        ASSERT_NO_FATAL_FAILURE(buildAs("outer.bob", true, bobDll));
        std::string error;
        llvm::sys::DynamicLibrary library = llvm::sys::DynamicLibrary::getLibrary(workPath("outer.dll").c_str(), &error);
        ASSERT_TRUE(library.isValid()) << error;
        auto has = [&](const char* symbol) { return library.getAddressOfSymbol(symbol) != nullptr; };
        EXPECT_TRUE(has("outerCount"));
        EXPECT_EQ(has("class.outer.Whole"), bobDll);
        EXPECT_EQ(has("bobLibraryImage"), bobDll);
        for (const char* inside : {"class.inner.Part", "bob.inner.part", "bobMain"}) {
            EXPECT_FALSE(has(inside)) << inside;
        }
        ASSERT_FALSE(llvm::sys::fs::remove(workPath("outer.dll")));
    }
}

// Import libraries (P12-05): bobc makes them from .def files itself, for `@[links:]` on the
// unit or a .def input, and a module's links reach the programs that import it.
TEST_F(Modules, ImportLibrariesFromDefFiles)
{
    BOB_ONLY_ON_WINDOWS(".def files describe Windows DLLs");
    std::string output;
    write("user32.def", "LIBRARY user32.dll\nEXPORTS\n    GetSystemMetrics\n");
    const std::string user32 = "    class User32 { @[extern: \"C\"] msg GetSystemMetrics: (index: int32) -> int32; }\n";
    auto program = [&](const std::string& head, const std::string& call) {
        return head + " program app, 1.0.0\n{\n" + user32 + "    msg main: (args: array) -> int32 {\n"
               "        return if " + call + " > 0 { 0 } else { 1 };\n    }\n}\n";
    };

    // @[links:] with the .def next to the source.
    write("app.bob", program("@[links: \"user32\"]", "(unsafe (User32 GetSystemMetrics: 0))"));
    ASSERT_EQ(build("app.bob", output), 0) << output;
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("user32.lib")));
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);

    // A .def input instead.
    write("app.bob", program("", "(unsafe (User32 GetSystemMetrics: 0))"));
    ASSERT_EQ(build("app.bob", output, false, {}, {workPath("user32.def")}), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);

    // A module built with the .def records it; its importer links it unasked.
    write("screen.bob", "module screen, 1.0.0\n{\n    interface {\n" + user32 +
                            "msg width -> int32 { return unsafe (User32 GetSystemMetrics: 0); }"
                            "    }\n}\n");
    ASSERT_EQ(build("screen.bob", output, false, {}, {workPath("user32.def")}), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("screen.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    EXPECT_NE(std::string((*written)->getBuffer()).find(", links: \"user32\"]"), std::string::npos) << std::string((*written)->getBuffer());
    write("viewer.bob", "program viewer, 1.0.0\nimport screen;\n{\n    msg main: (args: array) -> int32 {\n"
                        "        return if screen width > 0 { 0 } else { 1 };\n    }\n}\n");
    ASSERT_EQ(build("viewer.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("viewer.exe")).exitCode, 0);

    // A library that can't be found anywhere.
    write("app.bob", program("@[links: \"bobNoSuchLibrary\"]", "1"));
    EXPECT_NE(build("app.bob", output), 0);
    EXPECT_NE(output.find("this unit links 'bobNoSuchLibrary', but there's no bobNoSuchLibrary.def next to"), std::string::npos) << output;
    write("app.bob", program("@[links: \"user32.lib\"]", "1"));
    EXPECT_NE(build("app.bob", output), 0);
    EXPECT_NE(output.find("'user32.lib' isn't a library name; write the name alone"), std::string::npos) << output;
}

// A @[union] keeps its attribute through the interface, so an importer gets the same
// layout and the same unsafe-read rule.
TEST_F(Modules, UnionsInAnInterface)
{
    std::string output;
    write("words.bob", "module words, 1.0.0\n{\n    interface {\n"
                       "        record Halves { low: uint16; high: uint16; }\n"
                       "        @[union, align: 8] record Word { halves: Halves; whole: uint32; }\n"
                       "msg swap: (w: Word) -> Word { unsafe { return Word whole: (w.whole shr 16) + (w.whole shl 16); } }"
                       "    }\n}\n");
    ASSERT_EQ(build("words.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("words.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string interface((*written)->getBuffer());
    EXPECT_NE(interface.find("@[union, align: 8] record Word { halves: words.Halves; whole: uint32; }"), std::string::npos) << interface;

    write("user.bob", "program user, 1.0.0\nimport words;\n{\n    msg main: (args: array) -> int32 {\n"
                      "        w: Word;\n"
                      "        w.halves.low := 1;\n"
                      "        s := words swap: w;\n"
                      "        unsafe { check that: s.halves.high = 1 and s.halves.low = 0 and Word meta size = 8; }\n"
                      "        return 0;\n"
                      "    }\n}\n");
    ASSERT_EQ(build("user.bob", output), 0) << output;
    RunResult run = runExe(workPath("user.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    write("user.bob", "program user, 1.0.0\nimport words;\n{\n    msg main: (args: array) -> int32 {\n"
                      "        w: Word;\n        return w.whole asInt32;\n    }\n}\n");
    EXPECT_NE(build("user.bob", output), 0);
    EXPECT_NE(output.find("reading '.whole' of the @[union] 'Word'"), std::string::npos) << output;
}

TEST_F(Modules, ContainersOfBlocksInAnInterface)
{
    std::string output;
    write("events.bob", "module events, 1.0.0\n{\n    interface {\n        class Bus {\n"
                        "            public { handlers: dictionary of: block { int32 -> int32 }; }\n"
                        "            msg on: (name: string) do: (h: block { int32 -> int32 }) { handlers at: name put: h; }\n"
                        "            msg all -> array of: block { int32 -> int32 } { return handlers values; }\n"
                        "        }\n    }\n}\n");
    ASSERT_EQ(build("events.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("events.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("handlers: dictionary of: block { int32 -> int32 };"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg all -> array of: block { int32 -> int32 };"), std::string::npos) << bobi;
    write("listen.bob", "program listen, 1.0.0\nimport events;\n{\n"
                        "    msg main: (args: array) -> int32 {\n"
                        "        bus: Bus;\n        k := 5;\n"
                        "        bus on: \"a\" do: { [x] return x + k; };\n        bus on: \"b\" do: { [x] return x * 2; };\n"
                        "        sum := 0;\n        for h in bus all { sum := sum + (h run: 10); }\n"
                        "        return if sum = 35 { 0 } else { 1 };\n"
                        "    }\n}\n");
    ASSERT_EQ(build("listen.bob", output), 0) << output;
    RunResult run = runExe(workPath("listen.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

TEST_F(Modules, CFunctionsInAnInterface)
{
    std::string output;
    write("clib.bob", "module clib, 1.0.0\n{\n    interface {\n"
                      "        type Op := cFunction { int32 -> int32 };\n"
                      "        class C { @[extern: \"C\"] msg memset: (dst: pointer to: uint8) value: (int32) count: (uint64) -> [pointer to: uint8]?; }\n"
                      "        @[extern: \"C\"] msg clibTwice: (f: Op) x: (int32) -> int32 { return unsafe (f run: (f run: x)); }\n"
                      "    }\n}\n");
    ASSERT_EQ(build("clib.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("clib.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("extern: \"C\", symbol: \"memset\"] msg memset: (dst: pointer to: uint8) value: (int32)"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg clibTwice: (f: cFunction { int32 -> int32 }) x: (int32) -> int32;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[alias] type Op := cFunction { int32 -> int32 };"), std::string::npos) << bobi;
    write("useC.bob", "program useC, 1.0.0\nimport clib;\n{\n"
                      "    msg main: (args: array) -> int32 {\n"
                      "        b: array of: uint8 by: [0 to: 1];\n"
                      "        unsafe { C memset: b address asPointer value: 3 count: 2; }\n"
                      "        n := clib clibTwice: { [x] return x + 1; } x: (b at: 1);\n"
                      "        return if n = 5 { 0 } else { 1 };\n"
                      "    }\n}\n");
    ASSERT_EQ(build("useC.bob", output), 0) << output;
    RunResult run = runExe(workPath("useC.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

TEST_F(Modules, AssembledObjectsLinkIntoProgramsAndModules)
{
    std::string output;
    const char* asmClass = "        class Asm { @[extern: \"C\"] msg bobTestAddTwo: (a: int64) b: (int64) -> int64; }\n";
    write("asmProgram.bob", std::string("program asmProgram, 1.0.0\n{\n") + asmClass +
                                "    msg main: (args: array) -> int32 {\n"
                                "        return if unsafe ((Asm bobTestAddTwo: 40 b: 2) = 42) { 0 } else { 1 };\n"
                                "    }\n}\n");
    ASSERT_EQ(build("asmProgram.bob", output, false, {BOB_TEST_ASM_OBJECT}), 0) << output;
    EXPECT_EQ(runExe(workPath("asmProgram.exe")).exitCode, 0);

    // A module carries its assembled code in its static library, so importers link nothing extra.
    write("asmLib.bob", std::string("module asmLib, 1.0.0\n{\n    interface {\n") + asmClass +
                            "        record Device { status: port of: uint8; }\n"
                            "        msg addTwo: (a: int64) b: (int64) -> int64 { return unsafe (Asm bobTestAddTwo: a b: b); }\n"
                            "        msg statusOf: (d: Device) -> uint16 { return d.status asUInt16; }\n"
                            "    }\n}\n");
    ASSERT_EQ(build("asmLib.bob", output, false, {BOB_TEST_ASM_OBJECT}), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("asmLib.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("status: port of: uint8;"), std::string::npos) << bobi;
    write("useAsm.bob", "program useAsm, 1.0.0\nimport asmLib;\n{\n"
                        "    msg main: (args: array) -> int32 {\n"
                        "        d := asmLib.Device status: unsafe (0x64 asPort);\n"
                        "        return if (asmLib addTwo: 5 b: 6) = 11 and (asmLib statusOf: d) = 0x64 { 0 } else { 1 };\n"
                        "    }\n}\n");
    ASSERT_EQ(build("useAsm.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("useAsm.exe")).exitCode, 0);

    EXPECT_NE(build("asmLib.bob", output, false, {hostFile("kernel32.lib")}), 0);
    EXPECT_NE(output.find("a module's static library takes " + std::string(bob::objectExtension(bob::hostSystem)) + " files only"), std::string::npos) << output;
}

// The stubs can't take a real interrupt in user mode, but iretq to the same
// privilege level works: raiseInterrupt.asm pushes a CPU-style frame, jumps to
// the stub and checks that every volatile register comes back unchanged.
TEST_F(Modules, InterruptHandlersRunThroughTheirStubs)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> source =
        llvm::MemoryBuffer::getFile(std::string(BOB_TEST_PROGRAMS_DIR) + "/interrupts.bob");
    ASSERT_TRUE(static_cast<bool>(source));
    write("interrupts.bob", std::string((*source)->getBuffer()));
    for (int optLevel : {0, 2}) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath("interrupts.bob");
        options.target = bob::TargetSystem::windows;   // x86-64
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = optLevel;
        options.dumpLlvm = true;
        std::string ir;
        {
            llvm::raw_string_ostream out(ir);
            llvm::raw_string_ostream err(ir);
            bob::driver::Driver driver(out, err);
            ASSERT_EQ(driver.run(options), 0) << ir;
        }
        EXPECT_NE(ir.find("@\"bob.interrupts.Kernel.class.pageFault:errorCode:.interrupt\"() #"), std::string::npos) << ir;
        EXPECT_NE(ir.find("cld\\0A\\09movq 64(%rbp), %rdx\\0A\\09leaq 72(%rbp), %rcx"), std::string::npos) << ir;
        EXPECT_NE(ir.find("addq $$8, %rsp\\0A\\09iretq\""), std::string::npos) << ir;
        EXPECT_NE(ir.find("cld\\0A\\09leaq 64(%rbp), %rcx"), std::string::npos) << ir;
        EXPECT_NE(ir.find("naked"), std::string::npos) << ir;

        if (bob::hostSystem != bob::TargetSystem::windows) {
            continue;   // it can't run here
        }
        options.dumpLlvm = false;
        options.outputPath = workPath(optLevel == 0 ? "interrupts0.exe" : "interrupts2.exe");
        options.linkInputs = {BOB_TEST_INTERRUPT_OBJECT};
        std::string output;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        ASSERT_EQ(driver.run(options), 0) << output;
        RunResult run = runExe(options.outputPath);
        EXPECT_EQ(run.exitCode, 0) << "-O" << optLevel << ": " << run.stdOut;
    }
}

// A handler that belongs to an object (design §6.8 decision 8): the stub passes the
// bound object as self, ahead of the frame and error code.
TEST_F(Modules, BoundInterruptHandlersRunThroughTheirStubs)
{
    BOB_ONLY_ON_WINDOWS("x86-64 interrupts");
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> source =
        llvm::MemoryBuffer::getFile(std::string(BOB_TEST_PROGRAMS_DIR) + "/boundInterrupts.bob");
    ASSERT_TRUE(static_cast<bool>(source));
    write("boundInterrupts.bob", std::string((*source)->getBuffer()));
    for (int optLevel : {0, 2}) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath("boundInterrupts.bob");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = optLevel;
        options.outputPath = workPath(optLevel == 0 ? "bound0.exe" : "bound2.exe");
        options.linkInputs = {BOB_TEST_INTERRUPT_OBJECT};
        std::string output;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        ASSERT_EQ(driver.run(options), 0) << output;
        RunResult run = runExe(options.outputPath);
        EXPECT_EQ(run.exitCode, 0) << "-O" << optLevel << ": " << run.stdOut;
    }
}

// An exported handler keeps its attribute in the interface; an importer takes its stub's address.
TEST_F(Modules, InterruptHandlersInAnInterface)
{
    BOB_ONLY_ON_WINDOWS("x86-64 interrupts");
    std::string output;
    write("irqs.bob", "module irqs, 1.0.0\n{\n    interface {\n"
                      "        class Handlers { @[interrupt: 13, static] msg protection: (frame: pointer to: InterruptFrame) errorCode: (uint64) { } }\n"
                      "    }\n}\n");
    ASSERT_EQ(build("irqs.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("irqs.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[static, interrupt: 13] msg protection: (frame: pointer to: InterruptFrame) errorCode: (uint64);"), std::string::npos)
        << bobi;
    write("useIrqs.bob", "program useIrqs, 1.0.0\nimport irqs;\n{\n"
                         "    msg main: (args: array) -> int32 {\n"
                         "        entry := irqs.Handlers interruptEntry: \"protection\";\n"
                         "        return if entry <> 0 { 0 } else { 1 };\n"
                         "    }\n}\n");
    ASSERT_EQ(build("useIrqs.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("useIrqs.exe")).exitCode, 0);
}

TEST_F(Modules, PointersInAnInterface)
{
    std::string output;
    write("dev.bob", "module dev, 1.0.0\n{\n    interface {\n"
                     "        record Regs { id: uint32; next: [pointer to: Regs]?; }\n"
                     "        class Device { public { regs: volatilePointer to: Regs; window: slice of: uint8; } }\n"
                     "unsafe msg read: (p: pointer to: uint32) -> uint32 { return p contents; }"
                     "    }\n}\n");
    ASSERT_EQ(build("dev.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("dev.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("next: [pointer to: dev.Regs]?;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("regs: volatilePointer to: dev.Regs; window: slice of: uint8;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg read: (p: pointer to: uint32) -> uint32;"), std::string::npos) << bobi;
    write("useDev.bob", "program useDev, 1.0.0\nimport dev;\n{\n"
                        "    msg main: (args: array) -> int32 {\n"
                        "        n: uint32 := 3;\n        got: uint32 := unsafe (dev read: n address);\n"
                        "        return if got = 3 { 0 } else { 1 };\n"
                        "    }\n}\n");
    ASSERT_EQ(build("useDev.bob", output), 0) << output;
    RunResult run = runExe(workPath("useDev.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

TEST_F(Modules, AlignedRecordsInAnInterface)
{
    std::string output;
    write("cache.bob", "module cache, 1.0.0\n{\n    interface {\n"
                       "        @[align: 64] record Line { a: uint8; @[align: 16] b: uint32; }\n"
                       "msg make: (n: uint32) -> Line { return Line a: 1 b: n; }"
                       "    }\n}\n");
    ASSERT_EQ(build("cache.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("cache.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[align: 64] record Line { a: uint8; @[align: 16] b: uint32; }"), std::string::npos) << bobi;
    // The importer lays the record out the same way: the value crosses intact.
    write("useCache.bob", "program useCache, 1.0.0\nimport cache;\n{\n"
                          "    msg main: (args: array) -> int32 {\n"
                          "        line := cache make: 42;\n"
                          "        return if line.b = 42 and Line meta size = 64 { 0 } else { 1 };\n"
                          "    }\n}\n");
    ASSERT_EQ(build("useCache.bob", output), 0) << output;
    RunResult run = runExe(workPath("useCache.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// A module's @[compiletime] message runs in the importer's compiler; one that uses
// `compiler error:` still links, and reports at the importer's code.
TEST_F(Modules, CompileTimeMessagesInAnInterface)
{
    std::string output;
    write("digits.bob", "module digits, 1.0.0\n{\n    interface {\n        class Digits {\n"
                        "            @[static, compiletime] msg parse: (text: string) -> int64 {\n"
                        "                value: int64 := 0;\n"
                        "                for b in text bytes {\n"
                        "                    if b < 48 or b > 57 { compiler error: \"not a digit\"; return 0; }\n"
                        "                    value := value * 10 + (b - 48) asInt64;\n"
                        "                }\n"
                        "                return value;\n"
                        "            }\n"
                        "            @[static] msg one -> int64 { return 1; }\n"
                        "        }\n    }\n}\n");
    ASSERT_EQ(build("digits.bob", output), 0) << output;
    write("good.bob", "program good, 1.0.0\nimport digits;\n{\n    @[constant] n: int64 := Digits parse: \"41\";\n"
                      "    msg main: (args: array) -> int32 { return (n + Digits one - 42) asInt32; }\n}\n");
    ASSERT_EQ(build("good.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("good.exe")).exitCode, 0);
    write("bad.bob", "program bad, 1.0.0\nimport digits;\n{\n    @[constant] n: int64 := Digits parse: \"4x\";\n"
                     "    msg main: (args: array) -> int32 { return n asInt32; }\n}\n");
    output.clear();
    EXPECT_NE(build("bad.bob", output), 0);
    EXPECT_NE(output.find("bad.bob:4:"), std::string::npos) << output;
    EXPECT_NE(output.find("not a digit [compiletime.error]"), std::string::npos) << output;
}

TEST_F(Modules, NamesOfTwoImportsAreAmbiguous)
{
    std::string output;
    for (const auto& [name, value] : {std::pair<std::string, std::string>{"a", "1"}, {"b", "2"}}) {
        write(name + ".bob", "module " + name + ", 1.0.0\n{\n    interface {\n        @[constant] BARE := " + value + ";\n        @[constant] RATE := -" + value +
                                 ".5;\n        @[constant] TYPED: int32 := " + value + ";\n        @[constant] TEXT := \"" + value +
                                 "\";\n        enum Mode { off; on; }\n    }\n}\n");
        ASSERT_EQ(build(name + ".bob", output), 0) << output;
    }
    const std::string imports = "import a;\nimport b;\n";
    auto buildApp = [&](const std::string& head, const std::string& body, const std::string& items = "") {
        write("app.bob", "program app, 1.0.0\n" + head + "{\n" + items + "    msg main: (args: array) -> int32 { " + body + " }\n}\n");
        output.clear();
        return build("app.bob", output);
    };
    auto count = [&](const std::string& text) {
        size_t found = 0;
        for (size_t at = output.find(text); at != std::string::npos; at = output.find(text, at + 1)) {
            ++found;
        }
        return found;
    };

    struct Case {
        const char* name;
        const char* body;
        const char* items;
        size_t errors = 1;
    };
    const Case cases[] = {
        {"BARE", "return BARE;", ""},
        {"BARE", "x := 5; return x + BARE;", ""},
        {"BARE", "return BARE + BARE;", "", 2},
        {"BARE", "x: uint8 := BARE; return x asInt32;", ""},
        {"BARE", "x := [BARE, 5]; return x at: 0;", ""},
        {"BARE", "n := 0; for i in 1 to: BARE { n := n + i; } return n;", ""},
        {"BARE", "return TWICE;", "    @[constant] TWICE := BARE * 2;\n"},
        {"BARE", "return 0;", "    type Upto := 0 to: BARE;\n"},
        {"BARE", "return 0;", "    type Upto := -5 to: BARE negated;\n"},
        {"RATE", "r := 1.0; return (r + RATE) asInt32;", ""},
        {"TYPED", "return TYPED;", ""},
        {"TEXT", "return TEXT bytes count asInt32;", ""},
        {"Mode", "return (Mode off) ordinal;", ""},
        {"Mode", "return 0;", "    type Some := Mode off to: a.Mode on;\n"},
    };
    for (const Case& c : cases) {
        EXPECT_NE(buildApp(imports, c.body, c.items), 0) << c.body << c.items;
        const std::string name = c.name;
        EXPECT_EQ(count("'" + name + "' is declared in both 'a' and 'b'; write 'a." + name + "' or 'b." + name + "' [sema.ambiguousName]"), c.errors)
            << c.body << c.items << output;
        EXPECT_EQ(count(" error: "), c.errors) << c.body << c.items << output;
    }

    const std::string spaces = "    namespace n { @[constant] SIZE := 3; }\n    namespace o { @[constant] SIZE := 4; }\n";
    for (const char* uses : {"use n;\nuse o;\n", "use n { SIZE };\nuse o { SIZE };\n"}) {
        EXPECT_NE(buildApp(uses, "return SIZE;", spaces), 0) << uses;
        EXPECT_EQ(count("'SIZE' is declared in both 'n' and 'o'; write 'n.SIZE' or 'o.SIZE' [sema.ambiguousName]"), 1u) << uses << output;
    }

    // A qualified name, the unit's own, a local and one that's chosen say which is meant.
    ASSERT_EQ(buildApp(imports, "return a.BARE * 10 + b.BARE + (Some first) ordinal;", "    type Some := a.Mode off to: a.Mode on;\n"), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 12);
    ASSERT_EQ(buildApp(imports, "return BARE;", "    @[constant] BARE := 7;\n"), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 7);
    ASSERT_EQ(buildApp(imports, "return self f: 8;", "    msg f: (BARE: int32) -> int32 { return BARE; }\n"), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 8);
    ASSERT_EQ(buildApp("use n;\nuse o { SIZE };\n", "return SIZE;", spaces), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 4);
}

TEST_F(Modules, InterfaceRules)
{
    std::string output;
    write("a.bob", "module a, 1.0.0\n{\n    interface { record Point { x: int32; } class Base { } }\n}\n");
    write("b.bob", "module b, 2.1.0\n{\n    interface { record Point { y: int8; } }\n}\n");
    ASSERT_EQ(build("a.bob", output), 0) << output;
    ASSERT_EQ(build("b.bob", output), 0) << output;

    // Two imports declare Point: unqualified use is ambiguous; qualified works.
    write("clash.bob", "program clash, 1.0.0\nimport a;\nimport b;\n{\n    msg main: (args: array) -> int32 {\n"
                       "        p: Point;\n        q: a.Point;\n        return 0;\n    }\n}\n");
    EXPECT_NE(build("clash.bob", output), 0);
    EXPECT_NE(output.find("'Point' is declared in both 'a' and 'b'; write 'a.Point' or 'b.Point'"), std::string::npos) << output;

    // Versions, closed classes, missing modules.
    write("rules.bob", "program rules, 1.0.0\nimport a, 1.2;\nimport b, 1.0;\nimport nowhere;\n{\n    class Mine inherits a.Base { }\n"
                       "msg main: (args: array) -> int32 { return 0; }}\n");
    EXPECT_NE(build("rules.bob", output), 0);
    EXPECT_NE(output.find("needs 'a' 1.2"), std::string::npos) << output;
    EXPECT_NE(output.find("needs 'b' 1.0"), std::string::npos) << output;
    EXPECT_NE(output.find("can't find module 'nowhere'"), std::string::npos) << output;
    EXPECT_NE(output.find("that isn't '@[open]', so only that module can inherit it"), std::string::npos) << output;

    // An interface can't use an implementation type; programs have no sections.
    write("leaky.bob", "module leaky, 1.0.0\n{\n    interface { record Pair { inner: Hidden; } }\n    implementation { record Hidden { v: int32; } }\n}\n");
    EXPECT_NE(build("leaky.bob", output), 0);
    EXPECT_NE(output.find("isn't in the interface section"), std::string::npos) << output;
    write("mine.bob", "module mine, 1.0.0\n{\n    interface { @[threadLocal] shared: int32; }\n}\n");
    EXPECT_NE(build("mine.bob", output), 0);
    EXPECT_NE(output.find("'shared' is @[threadLocal], which stays inside its unit"), std::string::npos) << output;
    write("sections.bob", "program sections, 1.0.0\n{\n    interface { record R { v: int32; } }\n"
                          "msg main: (args: array) -> int32 { return 0; }}\n");
    EXPECT_NE(build("sections.bob", output), 0);
    EXPECT_NE(output.find("a program's declarations are all its own"), std::string::npos) << output;
}

// A generic block in an interface goes there as source: every unit compiles the classes it uses and the linker keeps one.
TEST_F(Modules, GenericClassesAcrossModules)
{
    for (const char* name : {"containers.bob", "scores.bob", "genericApp.bob"}) {
        write(name, readProgramFile(name));
    }
    std::string output;
    for (int optLevel : {2, 0}) {
        ASSERT_EQ(make("genericApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        RunResult run = runExe(workPath("genericApp.exe"));
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }

    // Its place in the file isn't part of the interface; the code of a generic class is.
    const std::string source = readProgramFile("containers.bob");
    write("containers.bob", "# one line down\n" + source);
    ASSERT_EQ(make("genericApp.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'containers' (its source changed)"), std::string::npos) << output;
    EXPECT_NE(output.find("'scores' is up to date"), std::string::npos) << output;
    std::string changed = source;
    changed.replace(changed.find("return counter n + FIRST"), 24, "return counter n + 1 + FIRST");
    write("containers.bob", changed);
    ASSERT_EQ(make("genericApp.bob", output), 0) << output;
    EXPECT_NE(output.find("compiling 'scores' (the interface of 'containers' changed)"), std::string::npos) << output;
    EXPECT_EQ(runExe(workPath("genericApp.exe")).exitCode, 2);

    // A failed check says where it is in the module's source.
    write("full.bob", "program full, 1.0.0\nimport containers;\n{\n    msg main: (args: array) -> int32 {\n        v: Vector of: int32;\n"
                      "        for i in 1 to: 101 { v push: i; }\n        return 0;\n    }\n}\n");
    ASSERT_EQ(build("full.bob", output), 0) << output;
    const RunResult full = runExe(workPath("full.exe"), true);
    EXPECT_EQ(full.exitCode, 101);
    EXPECT_NE(full.stdErr.find("items count < 100 (containers.bob:19:"), std::string::npos) << full.stdErr;
}

// Both units make `Pane of: int64`, a class that checks its thread, and the linker keeps one.
TEST_F(Modules, GenericClassesOnAnExecutor)
{
    for (const char* name : {"panes.bob", "paneApp.bob"}) {
        write(name, readProgramFile(name));
    }
    write("paneOff.bob", "program paneOff\nimport panes;\n{\n    msg main -> int32 { pane: Pane of: string; return 0; }\n}\n");
    std::string output;
    for (int optLevel : {2, 0}) {
        ASSERT_EQ(make("paneApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        const RunResult run = runExe(workPath("paneApp.exe"));
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }
    EXPECT_NE(build("paneOff.bob", output), 0);
    EXPECT_NE(output.find("'Pane of: string' is @[runsOn: ui]"), std::string::npos) << output;
}

TEST_F(Modules, GenericRecordsAndEnums)
{
    for (const char* name : {"spans.bob", "spansApp.bob"}) {
        write(name, readProgramFile(name));
    }
    std::string output;
    for (int optLevel : {2, 0}) {
        ASSERT_EQ(make("spansApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        const RunResult run = runExe(workPath("spansApp.exe"), true);
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdErr, "");
    }
}

// A record of the importer's, and a filled-in one of the module's, that meet a requirement with a field.
TEST_F(Modules, GenericRequirementsMetByFields)
{
    write("runs.bob", "module runs, 1.0.0\n{\n    interface {\n        record Mark { start: int32; }\n        generic [T: type] { record S { start: T; end: T; } }\n"
                      "        generic [T: type] {\n            requires T { msg start -> int32; }\n"
                      "            class Sum { public { total: int32 := 0; } msg add: (v: T) { total := total + v start; } }\n"
                      "            extends array of: T { msg total -> int32 { sum: Sum of: T; for each in self { sum add: each; } return sum total; } }\n        }\n    }\n}\n");
    write("runsApp.bob", "program runsApp, 1.0.0\nimport runs;\n{\n    record Own { size: int32; start: int32; }\n    @[alias] type Ints := S of: int32;\n"
                         "    msg main: (args: array) -> int32 {\n        own: Sum of: Own; own add: (Own size: 1 start: 2);\n        marks: Sum of: Mark; marks add: (Mark start: 30);\n"
                         "        ints: Sum of: Ints; ints add: (Ints start: 400 end: 1);\n"
                         "        return own total + marks total + ints total + [Own size: 0 start: 1000, Own size: 0 start: 4000] total - 5432;\n    }\n}\n");
    std::string output;
    for (int optLevel : {2, 0}) {
        ASSERT_EQ(make("runsApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        const RunResult run = runExe(workPath("runsApp.exe"), true);
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdErr, "");
    }
}

// `requires M: View { … }` in a module's interface, filled in by an importer with classes of its own and of the module.
TEST_F(Modules, GenericRequiresAClass)
{
    const std::string rows = "        generic [M: type] {\n            requires M: View { msg text -> string; }\n"
                             "            class Rows {\n                private { items: array of: M; views: array of: View; }\n"
                             "                msg add: (item: M) { item draw; items add: item; views add: item; }\n"
                             "                msg texts -> string { all := \"\"; for each in items { all := all + each text + each drawn printString; } return all; }\n            }\n"
                             "            extends array of: M { msg texts -> string { all := \"\"; for each in self { all := all + each text; } return all; } }\n        }\n";
    write("views.bob", "module views, 1.0.0\n{\n    interface {\n        @[open] class View { readable { drawn: int32 := 0; } @[open] msg draw { drawn := drawn + 1; } }\n"
                       "        class Title inherits View { public { text: string := \"title\"; } }\n" + rows + "    }\n}\n");
    const std::string app = "program viewsApp, 1.0.0\nimport views;\n{\n    class Label inherits View { public { text: string := \"own\"; } @[override] msg draw { super draw; super draw; } }\n"
                            "    class Dog { public { text: string := \"dog\"; } }\n"
                            "    msg main: (args: array) -> int32 {\n        r: Rows of: FILL;\n        l: Label; r add: l;\n        t: Rows of: Title; title: Title; t add: title;\n"
                            "        if r texts <> \"own2\" or t texts <> \"title1\" or [l, l] texts <> \"ownown\" { return 1; }\n        return 0;\n    }\n}\n";
    const auto filledWith = [&](const std::string& type) { return std::string(app).replace(app.find("FILL"), 4, type); };
    std::string output;
    for (int optLevel : {2, 0}) {
        write("viewsApp.bob", filledWith("Label"));
        ASSERT_EQ(make("viewsApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        const RunResult run = runExe(workPath("viewsApp.exe"), true);
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdErr, "");
    }
    write("viewsApp.bob", filledWith("Dog"));
    EXPECT_NE(make("viewsApp.bob", output), 0);
    EXPECT_NE(output.find("'Rows' needs a 'View', or a class that inherits it, and 'Dog' isn't one"), std::string::npos) << output;

    write("hidden.bob", "module hidden, 1.0.0\n{\n    interface {\n" + rows + "    }\n    implementation { class View { readable { drawn: int32 := 0; } msg draw { } } }\n}\n");
    EXPECT_NE(build("hidden.bob", output), 0);
    EXPECT_NE(output.find("'View' isn't in the interface section"), std::string::npos) << output;
}

// A module's generic class that holds the importer's object weakly.
TEST_F(Modules, GenericBlanksHeldWeakly)
{
    write("events.bob", "module events, 1.0.0\n{\n    interface {\n        generic [M: type] {\n            requires M { msg rank -> int32; }\n"
                        "            class Listener { public { @[weak] target: M?; } msg rank -> int32 { t := target; if t = nil { return -1; } return t rank; } }\n        }\n    }\n}\n");
    const std::string app = "program eventsApp, 1.0.0\nimport events;\n{\n    class View { public { rank: int32; } }\n    @[alias] type ForView := Listener of: FILL;\n"
                            "    msg main: (args: array) -> int32 {\n        v: View? := View rank: 5;\n        l := ForView target: v;\n        if l rank <> 5 { return 1; }\n"
                            "        v := nil;\n        return l rank + 1;\n    }\n}\n";
    const auto filledWith = [&](const std::string& type) { return std::string(app).replace(app.find("FILL"), 4, type); };
    std::string output;
    for (int optLevel : {2, 0}) {
        write("eventsApp.bob", filledWith("View"));
        ASSERT_EQ(make("eventsApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        const RunResult run = runExe(workPath("eventsApp.exe"), true);
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdErr, "");
    }
    std::string bad = filledWith("Day");
    write("eventsApp.bob", bad.insert(bad.find("    class View"), "    enum Day { mon; }\n    extends Day { msg rank -> int32 { return 1; } }\n"));
    EXPECT_NE(make("eventsApp.bob", output), 0);
    EXPECT_NE(output.find("eventsApp.bob:7:30: error: 'Listener' holds 'M' weakly, and 'Day' isn't a class"), std::string::npos) << output;
}

// Generic blocks with what `main` got while they were built.
TEST_F(Modules, GenericsWithOpenClasses)
{
    for (const char* name : {"sums.bob", "sumsApp.bob"}) {
        write(name, readProgramFile(name));
    }
    std::string output;
    for (int optLevel : {2, 0}) {
        ASSERT_EQ(make("sumsApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        const RunResult run = runExe(workPath("sumsApp.exe"), true);
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdErr, "");
    }
    const std::pair<const char*, const char*> cases[] = {
        {"generic [T: type] { @[open] class Box { } }", "a class in a 'generic' block can't be '@[open]'"},
        {"generic [T: type] { class Box { msg a: (v: T) -> bool { return v supports: Thing; } } } class Thing { }", "list it in 'requires T"},
        {"generic [T: type] { class Box { msg a: (v: T) { c: Class of: T := T; } } }", "'Class of:' takes a class, not a 'T'"},
        {"@[threadLocal] hid: int32; generic [T: type] { class Box { msg a -> int32 { return hid; } } }", "which stays inside its unit"},
    };
    for (const auto& [code, expected] : cases) {
        write("bad.bob", std::string("module bad, 1.0.0\n{\n    interface {\n") + code + "\n}\n}\n");
        EXPECT_NE(build("bad.bob", output), 0) << code;
        EXPECT_NE(output.find(expected), std::string::npos) << output;
    }
}

TEST_F(Modules, GenericExtensionsAcrossModules)
{
    for (const char* name : {"sorting.bob", "sortApp.bob"}) {
        write(name, readProgramFile(name));
    }
    std::string output;
    for (int optLevel : {2, 0}) {
        ASSERT_EQ(make("sortApp.bob", output, [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }), 0) << output;
        RunResult run = runExe(workPath("sortApp.exe"));
        EXPECT_EQ(run.exitCode, 0) << run.stdOut;
        EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
    }
    for (const char* name : {"containers.bob", "extendsApp.bob"}) {
        write(name, readProgramFile(name));
    }
    ASSERT_EQ(make("extendsApp.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("extendsApp.exe")).exitCode, 0);

    struct Case {
        const char* module;
        const char* interface_;
        const char* implementation;
        const char* expected;
    };
    const Case cases[] = {
        {"m1", "generic [T: type] { extends array of: T { msg foo -> int64 { return self bar; } } }",
         "generic [T: type] { extends array of: T { msg bar -> int64 { return 1; } } }", "'array of: T bar' isn't in the interface section, and other modules compile this extension"},
        {"m2", "generic [T: type] { requires T { msg bar -> int64; } class B { public { v: T?; } } } msg m: (b: B of: [array of: int32]) { }",
         "generic [T: type] { extends array of: T { msg bar -> int64 { return 1; } } }", "which needs 'array of: int32 bar' from an 'extends' that isn't in the interface section"},
        {"m3", "generic [T: type] { extends array of: T { msg largest -> T? { return nil; } } }", "msg m: (a: array of: int32) { a largest; }",
         "'array of: T' already has 'largest' from another generic block in module 'sorting'"},
    };
    for (const Case& c : cases) {
        const std::string file = std::string(c.module) + ".bob";
        write(file, std::string("module ") + c.module + ", 1.0.0\nimport sorting;\n{\n    interface {\n" + c.interface_ + "\n}\n    implementation {\n" + c.implementation + "\n}\n}\n");
        EXPECT_NE(build(file, output), 0) << c.interface_;
        EXPECT_NE(output.find(c.expected), std::string::npos) << output;
    }
}

TEST_F(Modules, GenericInterfaceRules)
{
    std::string output;
    write("containers.bob", readProgramFile("containers.bob"));
    ASSERT_EQ(build("containers.bob", output), 0) << output;
    const std::string box = "generic [T: type] { class Box { public { v: T?; } msg f -> int32 { return ";
    const std::string sorted = "generic [T: type] { requires T { msg rank -> int32; } class Sorted { msg r: (t: T) -> int32 { return t rank; } } }\n";
    const std::string rank = "extends int32 { msg rank -> int32 { return self + 41; } }";
    struct Case {
        const char* module;
        std::string declarations;
        std::string implementation;
        const char* expected;
    };
    const Case cases[] = {
        // The block's code can use only what importers have.
        {"m1", box + "LIMIT; } } }", "@[constant] LIMIT := 3;", "'LIMIT' isn't in the interface section, and other modules compile 'Box' from this code"},
        {"m2", box + "3 tripled; } } }", "extends int32 { msg tripled -> int32 { return self * 3; } }", "'int32 tripled' isn't in the interface section"},
        {"m3", box + "m3 secret; } } }", "msg secret -> int32 { return 1; }", "'secret' isn't in the interface section"},
        {"m4", "generic [T: type] { class Box { private { h: Helper?; } } }", "class Helper { }", "'Helper' isn't in the interface section"},
        {"m5", sorted + "generic [T: type] { class Uses { msg k -> int32 { s: Sorted of: int32; return s r: 2; } } }", rank, "'int32 rank' isn't in the interface section"},
        // A class filled in with something private, or fit only by something private, is the unit's own.
        {"m6", "msg v: (x: Vector of: Priv) { }", "record Priv { n: int32; }", "uses 'Priv', which isn't in the interface section"},
        {"m7", sorted + "msg s: (x: Sorted of: int32) { }", rank, "which needs 'int32 rank' from an 'extends' that isn't in the interface section"},
        // Another module could make a subclass this one never sees.
        {"m8", "class Base { } generic [T: type] { class D inherits Base { public { v: T?; } } }", "", "inheriting a class in a generic block of a module's interface isn't supported yet"},
        {"m9", box + "1; } } } class Sub inherits Box of: int32 { }", "", "inheriting 'Box of: int32', whose generic block is in the module's interface, isn't supported yet"},
    };
    for (const Case& c : cases) {
        const std::string file = std::string(c.module) + ".bob";
        write(file, std::string("module ") + c.module + ", 1.0.0\nimport containers;\n{\n    interface {\n" + c.declarations + "\n}\n    implementation {\n" +
                        c.implementation + "\n}\n}\n");
        EXPECT_NE(build(file, output), 0) << c.declarations;
        EXPECT_NE(output.find(c.expected), std::string::npos) << output;
    }

    // An importer may meet a requirement for itself.
    write("ranks.bob", "module ranks, 1.0.0\n{\n    interface { " + sorted + " }\n}\n");
    ASSERT_EQ(build("ranks.bob", output), 0) << output;
    write("own.bob", "program own, 1.0.0\nimport ranks;\n{\n    " + rank + "\n    msg main: (args: array) -> int32 { s: Sorted of: int32; return (s r: 1) - 42; }\n}\n");
    ASSERT_EQ(build("own.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("own.exe")).exitCode, 0);

    write("other.bob", "module other, 1.0.0\n{\n    interface { generic [T: type] { class Vector { public { v: T?; } } } }\n}\n");
    ASSERT_EQ(build("other.bob", output), 0) << output;
    write("uses.bob", "program uses, 1.0.0\nimport containers;\nimport other;\n{\n    class Plain { }\n    class Longer inherits containers.Vector of: int32 { }\n"
                      "    msg main: (args: array) -> int32 {\n        a: Vector of: int32;\n        b: Smallest of: [Plain, 3];\n        c: other.Vector of: int32;\n"
                      "        d: other.Vector;\n        return 0;\n    }\n}\n");
    EXPECT_NE(build("uses.bob", output), 0);
    for (const char* expected : {"write 'containers.Vector' or 'other.Vector'", "'Smallest' needs '<', and 'Plain' doesn't have it",
                                 "'Vector of: int32' is a class of module 'containers' made from a generic block, and other modules can't inherit those yet", "'Vector' is generic, so say what fills in T"}) {
        EXPECT_NE(output.find(expected), std::string::npos) << expected << "\n" << output;
    }
}

// A DLL may export a generic block, but not a class made from one: each side would have its own.
TEST_F(Modules, GenericClassesAndBobDlls)
{
    auto buildDll = [&](const std::string& name, std::string& output) {
        bob::driver::DriverOptions options;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.dll = true;
        options.bobDll = true;
        output.clear();
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    const std::string pile = "class Tally { public { n: int32; } msg add { n := n + 1; } }\n"
                             "generic [T: type] { class Pile { private { t: Tally; } msg put: (v: T) -> int32 { t add; return t n; } } }\n";
    std::string output;
    write("piles.bob", "module piles, 1.0.0\n{\n    interface {\n" + pile + "msg make -> Pile of: int32 { p: Pile of: int32; return p; }\n}\n}\n");
    EXPECT_NE(buildDll("piles.bob", output), 0);
    EXPECT_NE(output.find("can't cross a DLL"), std::string::npos) << output;
    write("piles.bob", "module piles, 1.0.0\n{\n    interface {\n" + pile + "}\n}\n");
    ASSERT_EQ(buildDll("piles.bob", output), 0) << output;
    write("app.bob", "program app, 1.0.0\nimport piles;\n{\n    msg main: (args: array) -> int32 { p: Pile of: string; p put: \"a\"; return (p put: \"b\") - 2; }\n}\n");
    ASSERT_EQ(build("app.bob", output), 0) << output;
    EXPECT_EQ(runExe(workPath("app.exe")).exitCode, 0);
}

// Namespaces across modules (design §11.5a): the interface keeps the blocks and qualifies
// every reference; importers qualify, or open them with `use`; dotted module names qualify.
TEST_F(Modules, NamespacesAcrossModules)
{
    std::string output;
    write("io.bob", R"bob(module io, 1.0.0
{
    interface {
        namespace net {
            @[constant] PORT := 80;
            enum Mode { plain; secure; }
            class Socket {
                public { port: int32 := PORT; mode: Mode; }
                msg describe -> string { return "\(port) \(mode name)"; }
            }
            namespace http {
                class Request {
                    public { path: string; }
                    msg open -> Socket { return Socket port: 8080 mode: Mode secure; }
                }
            }
        }
        namespace files {
            class Socket { public { path: string; } }
        }
    }
    implementation {
        namespace net {
            record Hidden { v: int32; }
        }
    }
}
)bob");
    ASSERT_EQ(build("io.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("io.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("namespace net.http {"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg open -> io.net.Socket;"), std::string::npos) << bobi;
    EXPECT_EQ(bobi.find("Hidden"), std::string::npos) << bobi;

    write("kernel.mm.bob", "module kernel.mm, 1.0.0\n{\n    interface {\n        record Page { base: uint64; }\n"
                           "msg size -> int64 { return 4096; }    }\n}\n");
    ASSERT_EQ(build("kernel.mm.bob", output), 0) << output;

    write("app.bob", R"bob(program app, 1.0.0
import io;
import kernel.mm;
use io.net;
use io.net.http { Request };
use f := io.files;
{

        msg main: (args: array) -> int32 {
            s := Socket port: PORT;
            r := Request path: "/";
            t := io.net.Socket mode: io.net.Mode secure;
            g := f.Socket path: "a.txt";
            p := kernel.mm.Page base: 1;
            ok := s describe = "80 plain" and r open describe = "8080 secure" and t port = 80 and g path = "a.txt" and
                  p.base = 1 and kernel.mm size = 4096;
            return if ok { 0 } else { 1 };
        }

}
)bob");
    ASSERT_EQ(build("app.bob", output), 0) << output;
    RunResult run = runExe(workPath("app.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    // Qualified by default; two opened names clash; bad paths and names; misplaced items.
    write("rules.bob", R"bob(program rules, 1.0.0
import io;
use io.net;
use io.files;
use io.nowhere;
use io.net.http { Response };
{
    namespace inner {
        interface { record R { v: int32; } }
msg other -> int32 { return 1; }
    }

        msg main: (args: array) -> int32 {
            a := Request path: "/";
            b := Socket port: 1;
            c := io.net.Missing new;
            d := io;
            return 0;
        }

}
)bob");
    EXPECT_NE(build("rules.bob", output), 0);
    EXPECT_NE(output.find("undeclared identifier 'Request'"), std::string::npos) << output;
    EXPECT_NE(output.find("'Socket' is declared in both 'io.net' and 'io.files'; write 'io.net.Socket' or 'io.files.Socket'"), std::string::npos)
        << output;
    EXPECT_NE(output.find("no namespace 'io.nowhere'"), std::string::npos) << output;
    EXPECT_NE(output.find("namespace 'io.net.http' has no 'Response'"), std::string::npos) << output;
    EXPECT_NE(output.find("namespace 'io.net' has no 'Missing'"), std::string::npos) << output;
    EXPECT_NE(output.find("a section can't be inside a namespace"), std::string::npos) << output;
    EXPECT_NE(output.find("'other' belongs at unit level"), std::string::npos) << output;
}

// An exported @[async] message: the interface says so, and importers' sends call
// the module's `.start` wrapper, so they get a Task.
TEST_F(Modules, AsyncMessagesAcrossModules)
{
    std::string output;
    write("crunch.bob", "module crunch, 1.0.0\n{\n    interface {\n"
                        "        @[async] msg total: (values: array of: int64) -> int64 {\n"
                        "            sum: int64 := 0;\n"
                        "            for v in values { sum := sum + v; }\n"
                        "            return sum;\n"
                        "        }\n"
                        "    }\n"
                        "}\n");
    ASSERT_EQ(build("crunch.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("crunch.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("\n    @[async] msg total: (values: array of: int64) -> int64;"), std::string::npos) << bobi;

    write("user.bob", "program user, 1.0.0\nimport crunch;\n{\n    msg main: (args: array) -> int32 {\n"
                      "        t := async crunch total: [1i64, 2i64, 3i64];\n"
                      "        return if t wait = 6 { 0 } else { 1 };\n"
                      "    }\n}\n");
    ASSERT_EQ(build("user.bob", output), 0) << output;
    RunResult run = runExe(workPath("user.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// @[shareable] classes across modules (design §10.4 decision 6): the interface
// keeps the attribute (so importers take the turn) and the private messages (for
// the vtable layout). An importer's extension is outside code unless the class
// is extensionsInside, when it runs in the object's turn.
TEST_F(Modules, ShareableClassesAcrossModules)
{
    std::string output;
    write("bank.bob", "module bank, 1.0.0\n{\n    interface {\n"
                      "        @[shareable] class Account {\n"
                      "            public { balance: int64; }\n"
                      "            private { msg credit: (n: int64) { balance := balance + n; } }\n"
                      "            msg deposit: (n: int64) { self credit: n; }\n"
                      "            @[async] msg audit -> int64 { return balance; }\n"
                      "        }\n"
                      "        @[shareable, extensionsInside] class Notes {\n"
                      "            public { count: int64; }\n"
                      "            msg add { count := count + 1; }\n"
                      "        }\n"
                      "    }\n"
                      "}\n");
    ASSERT_EQ(build("bank.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("bank.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find(", shareable] class Account"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find(", shareable, extensionsInside] class Notes"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[private] msg credit: (n: int64);"), std::string::npos) << bobi;

    write("teller.bob", "program teller, 1.0.0\nimport bank;\n{\n"
                        "    extends bank.Account { msg double { self deposit: self balance; } }\n"
                        "    extends bank.Notes { msg addTwice { self add; count := count + 1; } }\n"
                        "    msg main: (args: array) -> int32 {\n"
                        "        a := bank.Account balance: 5;\n"
                        "        notes := bank.Notes count: 0;\n"
                        "        Tasks run: { [group]\n"
                        "            for i in 1 to: 4 {\n"
                        "                group start: { for j in 1 to: 1000 { a deposit: 1; notes addTwice; } };\n"
                        "            }\n"
                        "        };\n"
                        "        a double;\n"
                        "        ok := a balance = 8010 and (async a audit) wait = 8010 and notes count = 8000;\n"
                        "        return if ok { 0 } else { 1 };\n"
                        "    }\n}\n");
    ASSERT_EQ(build("teller.bob", output), 0) << output;
    RunResult run = runExe(workPath("teller.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    write("bad.bob", "program bad, 1.0.0\nimport bank;\n{\n"
                     "    extends bank.Account { msg zero { balance := 0; } }\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        a := bank.Account balance: 5;\n"
                     "        a credit: 1;\n"
                     "        return 0;\n"
                     "    }\n}\n");
    EXPECT_NE(build("bad.bob", output), 0);
    EXPECT_NE(output.find("sema.shareableField"), std::string::npos) << output;
    EXPECT_NE(output.find("sema.privateMessage"), std::string::npos) << output;
}

TEST_F(Modules, AbstractMessagesAcrossModules)
{
    std::string output;
    write("shapes.bob", "module shapes, 1.0.0\n{\n    interface {\n"
                        "        class Oops { public { code: int32; } }\n"
                        "        class Shape {\n"
                        "            public { name: string := \"n\"; }\n"
                        "            msg area -> real64;\n"
                        "            msg check: (n: int32) -> int32 { pre { check that: n > 0; } }\n"
                        "            msg load -> int32;\n"
                        "            private { msg secret -> int32; }\n"
                        "            msg reveal -> int32 { return self secret; }\n"
                        "            msg hold: (s: Shape);\n"
                        "            @[static] msg titled: (n: string) -> Self { return self name: n; }\n"
                        "            @[static] msg family -> string { return \"f\"; }\n"
                        "        }\n"
                        "        class Circle inherits Shape {\n"
                        "            msg area -> real64 { return 3.0; }\n"
                        "            msg check: (n: int32) -> int32 { return n; }\n"
                        "            msg load -> int32 { return 1; }\n"
                        "            private { msg secret -> int32 { return 5; } }\n"
                        "            msg hold: (s: Shape) { }\n"
                        "        }\n    }\n"
                        "    implementation {\n"
                        "        class Odd inherits Shape {\n"
                        "            private { kept: Shape?; msg secret -> int32 { return 6; } }\n"
                        "            public { area: real64 := 8.0; }\n"
                        "            msg check: (n: int32) -> int32 { return n + 1; }\n"
                        "            msg load -> int32 { fail Oops code: 9; }\n"
                        "            msg hold: (s: Shape) { kept := s; }\n"
                        "        }\n    }\n"
                        "    interface { msg odd -> Shape { return Odd titled: \"odd\"; } msg kind -> Class of: Shape { return Odd; } }\n"
                        "}\n");
    ASSERT_EQ(build("shapes.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("shapes.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    const std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[abstract] msg area -> real64;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[abstract, keeps: \"s\", holds: \"s\"] msg hold:"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("unbuildable: \"titled:\""), std::string::npos) << bobi;

    write("draw.bob", "program draw, 1.0.0\nimport shapes;\n{\n"
                      "    msg main: (args: array) -> int32 {\n"
                      "        o := shapes odd;\n"
                      "        c: shapes.Circle;\n"
                      "        n := o load ifFailed { 4 };\n"
                      "        k := shapes kind;\n"
                      "        q := k titled: \"z\";\n"
                      "        k := shapes.Circle;\n"
                      "        r := k name: \"r\";\n"
                      "        ok := o area = 8.0 and c area = 3.0 and n = 4 and o reveal = 6 and q area = 8.0 and q name = \"z\" and (o check: 2) = 3;\n"
                      "        ok := ok and r area = 3.0 and shapes.Shape family = \"f\";\n"
                      "        return if ok { 0 } else { 1 };\n"
                      "    }\n}\n");
    ASSERT_EQ(build("draw.bob", output), 0) << output;
    RunResult run = runExe(workPath("draw.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    const std::pair<const char*, const char*> refused[] = {
        {"msg f { s: Shape; }", "sema.abstractClass"},
        {"msg f { s := Shape name: \"a\"; }", "sema.abstractClass"},
        {"msg f { s := Shape titled: \"a\"; }", "sema.abstractClass"},
        {"msg f { k: Class of: Shape := Shape; }", "sema.typeMismatch"},
        {"msg f: (s: Shape) { n := s load; }", "sema.unhandledFailure"},
        {"@[noalloc] msg f: (s: Shape) { n := s area; }", "sema.noalloc.unknownTarget"},
        {"msg f: (s: Shape) { @[stack] c: Circle; s hold: c; }", "sema.stackEscape"},
        {"msg f: (s: Shape) { case s of { Circle: { return; } } }", "any other class that is a 'Shape'"},
    };
    for (const auto& [item, expected] : refused) {
        write("bad.bob", std::string("program bad, 1.0.0\nimport shapes;\nuse shapes { Shape, Circle };\n{\n    ") + item +
                             "\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
        EXPECT_NE(build("bad.bob", output), 0) << item;
        EXPECT_NE(output.find(expected), std::string::npos) << item << "\n" << output;
    }
}

TEST_F(Modules, ReadableFieldsAcrossModules)
{
    std::string output;
    write("stock.bob", "module stock, 1.0.0\n{\n    interface {\n"
                       "        record Spot { x: int32; }\n"
                       "        class Shelf {\n"
                       "            private { secret: int32; }\n"
                       "            readable { count: int32 := 1; items: array of: int32; spot: Spot; @[atomic] hits: int32; }\n"
                       "            public { label: string; }\n"
                       "            msg put: (n: int32) { items add: n; count incr; hits add: 1; }\n"
                       "        }\n    }\n"
                       "    implementation {\n"
                       "        class Odd inherits Shelf { @[override] msg count -> int32 { return super count + 100; } }\n"
                       "    }\n"
                       "    interface { msg odd -> Shelf { return Odd label: \"odd\"; } }\n"
                       "}\n");
    ASSERT_EQ(build("stock.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("stock.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    const std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("readable { @[initialized] count: int32;"), std::string::npos) << bobi;

    write("shop.bob", "program shop, 1.0.0\nimport stock;\n{\n"
                      "    extends stock.Shelf { msg total -> int32 { return count + hits + self count; } msg rename { label := \"new\"; } }\n"
                      "    msg main: (args: array) -> int32 {\n"
                      "        s := stock.Shelf count: 5 label: \"a\";\n"
                      "        s put: 7;\n"
                      "        s rename;\n"
                      "        o := stock odd;\n"
                      "        ok := s count = 6 and (s items at: 0) = 7 and s total = 13 and s label = \"new\" and o count = 101;\n"
                      "        return if ok { 0 } else { 1 };\n"
                      "    }\n}\n");
    ASSERT_EQ(build("shop.bob", output), 0) << output;
    RunResult run = runExe(workPath("shop.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    // An extension of an imported class reaches its public fields by name, but isn't the class's code.
    for (const char* change : {"count := 0;", "count incr;", "items add: 1;", "items removeLast;", "spot.x := 1;", "hits add: 1;", "hits incr;", "self count := 0;",
                               "self items add: 1;", "self hits incr;"}) {
        write("bad.bob", std::string("program bad, 1.0.0\nimport stock;\n{\n    extends stock.Shelf { msg spoil { ") + change +
                             " } }\n    msg main: (args: array) -> int32 { return 0; }\n}\n");
        EXPECT_NE(build("bad.bob", output), 0) << change;
        EXPECT_NE(output.find("'readable { }' section of 'Shelf'"), std::string::npos) << change << "\n" << output;
    }
}

// @[atomic] / @[mutex] fields across modules (design §10.4 decision 7): the interface
// keeps them, so the importer sees a shareable class with the same layout.
TEST_F(Modules, LockFieldsAcrossModules)
{
    std::string output;
    write("meter.bob", "module meter, 1.0.0\n{\n    interface {\n"
                       "        class Meter {\n"
                       "            public { @[atomic] ticks: int64; }\n"
                       "            private { @[mutex] names: array of: string; }\n"
                       "            msg tick { ticks add: 1; }\n"
                       "            msg note: (s: string) { names use: { [n] n add: s; }; }\n"
                       "            msg noted -> int64 { return names use: { [n] return n count; }; }\n"
                       "        }\n"
                       "    }\n"
                       "}\n");
    ASSERT_EQ(build("meter.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("meter.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[atomic] ticks: int64;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[mutex] names: array of: string;"), std::string::npos) << bobi;

    write("reader.bob", "program reader, 1.0.0\nimport meter;\n{\n"
                        "    msg main: (args: array) -> int32 {\n"
                        "        m: meter.Meter;\n"
                        "        Tasks run: { [group]\n"
                        "            for i in 1 to: 4 {\n"
                        "                group start: { for j in 1 to: 1000 { m tick; m ticks add: 1; } m note: \"x\"; };\n"
                        "            }\n"
                        "        };\n"
                        "        ok := m ticks = 8000 and m noted = 4;\n"
                        "        return if ok { 0 } else { 1 };\n"
                        "    }\n}\n");
    ASSERT_EQ(build("reader.bob", output), 0) << output;
    RunResult run = runExe(workPath("reader.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// Extensions across modules (design §4.8): an interface extension reaches every
// importer; one in the implementation stays private; a program can add messages
// to an imported class, called directly.
TEST_F(Modules, ExtensionsAcrossModules)
{
    std::string output;
    write("textkit.bob", "module textkit, 1.0.0\n{\n    interface {\n"
                         "        record Span { first: int32; length: int32; }\n"
                         "        class Counter { public { count: int32; } msg bump { count := count + 1; } }\n"
                         "        extends Span { msg limit -> int32 { return first + length; } @[mutating] msg grow: (n: int32) { length := length + n; }\n"
                         "            msg end -> int32 { return first + length; } msg end := (n: int32) { length := n - first; } }\n"
                         "        class Marked { public { at: Span; } private { own: Span; } msg span -> Span { return own; } msg span := (s: Span) { own := s; } }\n"
                         "        extends string {\n"
                         "            msg shout -> string { return self whispered + \"!\"; }\n"
                         "            @[static] msg banner: (s: string) -> string { return \"** \" + s + \" **\"; }\n"
                         "        }\n"
                         "    }\n"
                         "    implementation { extends string { msg whispered -> string { return self; } } }\n"
                         "}\n");
    ASSERT_EQ(build("textkit.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("textkit.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("extends textkit.Span {\n        msg limit -> int32;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[mutating] msg grow: (n: int32);"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg end := (n: int32);"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[static] msg banner: (s: string) -> string;"), std::string::npos) << bobi;
    EXPECT_EQ(bobi.find("whispered"), std::string::npos) << bobi;

    const std::string head = "program reader, 1.0.0\nimport textkit;\n{\n"
                             "    extends Counter {\n"
                             "        msg bumpTwice { self bump; self bump; }\n"
                             "        msg isBig -> bool { return count > 1; }\n"
                             "    }\n"
                             "    extends int32 { @[mutating] msg up { self := self + 1; } }\n"
                             "    msg main: (args: array) -> int32 {\n";
    write("reader.bob", head + "        s := Span first: 2 length: 1;\n"
                               "        s grow: 2;\n"
                               "        c := Counter count: 0;\n"
                               "        c bumpTwice;\n"
                               "        s end := 9;\n"
                               "        s end up;\n"
                               "        m: Marked;\n"
                               "        m at grow: 3;\n"
                               "        m span grow: 4;\n"
                               "        m span end up;\n"
                               "        if s.length <> 8 or (m at).length <> 3 or (m span).length <> 5 { return 2; }\n"
                               "        s end := 5;\n"
                               "        ok := s limit = 5 and \"hi\" shout = \"hi!\" and (string banner: \"x\") = \"** x **\";\n"
                               "        return if ok and c isBig and c count = 2 { 0 } else { 1 };\n"
                               "    }\n}\n");
    ASSERT_EQ(build("reader.bob", output), 0) << output;
    RunResult run = runExe(workPath("reader.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    write("reader.bob", head + "        n := \"x\" whispered;\n        return 0;\n    }\n}\n");
    EXPECT_NE(build("reader.bob", output), 0);
    EXPECT_NE(output.find("doesn't understand 'whispered'"), std::string::npos) << output;

    write("reader.bob", "program reader, 1.0.0\nimport textkit;\n{\n    @[protocol] class Named { msg name -> string; }\n"
                        "    extends Counter implements Named { msg name -> string { return \"c\"; } msg bump -> int32 { return 0; } }\n"
                        "msg main: (args: array) -> int32 { return 0; }}\n");
    EXPECT_NE(build("reader.bob", output), 0);
    EXPECT_NE(output.find("only its own module can make it implement a protocol"), std::string::npos) << output;
    EXPECT_NE(output.find("'Counter' already understands 'bump'"), std::string::npos) << output;
}

// `i incr` is `i := i + 1`: the same optimized code, in every overflow mode.
TEST_F(Modules, IncrIsTheAssignmentWrittenOut)
{
    auto optimized = [&](const std::string& mode, bool written) {
        const auto step = [&](const std::string& place, const std::string& by) {
            const std::string op = by[0] == '-' ? "decr" : "incr";
            const std::string amount = by.substr(1);
            return written ? place + " := " + place + " " + by[0] + " " + amount + "; " : place + " " + op + (amount == "1" ? "; " : ": " + amount + "; ");
        };
        write("steps.bob", "@[overflow: " + mode + "] program steps, 1.0.0\n{\n"
                           "    class Tally { public { count: int32; ratio: real64; } msg add: (n: int32) { " + step("count", "+1") + step("count", "-n") + "} }\n"
                           "    msg sum: (n: int32) -> int64 { t: int64; i := 0; while i < n { " + step("i", "+1") + step("t", "+3") + "} return t; }\n"
                           "    msg down: (n: uint8) -> uint8 { m := n; " + step("m", "-1") + "return m; }\n"
                           "    msg main: (args: array) -> int32 {\n"
                           "        a: Tally; a add: args count asInt32; n := args count asInt32;\n"
                           "        return (self sum: n) asInt32 + a count + (self down: n asUInt8) asInt32;\n    }\n}\n");
        bob::driver::DriverOptions options;
        options.inputPath = workPath("steps.bob");
        options.outputPath = workPath("steps.obj");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = 2;
        options.compileOnly = true;
        std::string printed;
        std::string errors;
        llvm::raw_string_ostream out(printed);
        llvm::raw_string_ostream err(errors);
        bob::driver::Driver driver(out, err);
        EXPECT_EQ(driver.run(options), 0) << errors;
        auto object = llvm::MemoryBuffer::getFile(workPath("steps.obj"));
        return object ? (*object)->getBuffer().str() : std::string();
    };
    std::set<std::string> different;
    for (const char* mode : {"trap", "wrap", "saturate"}) {
        const std::string sent = optimized(mode, false);
        EXPECT_FALSE(sent.empty());
        EXPECT_TRUE(sent == optimized(mode, true)) << mode;
        different.insert(sent);
    }
    EXPECT_EQ(different.size(), 3u);   // so the comparison does see a difference
}

// Failures across modules (design §5.6 item 4, stage 2): the interface writes what each
// message fails with (`@[fails: T]`), and the calling convention when that differs
// (`@[abiFails: T]`, a non-failing override in a failing family).
TEST_F(Modules, FailuresAcrossModules)
{
    std::string output;
    write("errkit.bob", "module errkit, 1.0.0\n{\n    interface {\n"
                        "        enum Bad { low; high; }\n"
                        "        @[protocol] class Source { @[fails: Bad] msg next -> int32; }\n"
                        "        class Gauge implements Source {\n"
                        "            public { value: int32; }\n"
                        "            msg next -> int32 { if value < 0 { fail Bad low; } return value; }\n"
                        "        }\n"
                        "        class Base { msg run: (n: int32) -> int32 { return n; } }\n"
                        "        class Loud inherits Base { @[override] msg run: (n: int32) -> int32 { if n = 0 { fail Bad high; } return n; } }\n"
                        "        class Quiet inherits Base { @[override] msg run: (n: int32) -> int32 { return n * 2; } }\n"
                        "    }\n"
                        "}\n");
    ASSERT_EQ(build("errkit.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("errkit.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[fails: errkit.Bad] msg next -> int32;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[fails: errkit.Bad] msg run: (n: int32) -> int32;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[override, abiFails: errkit.Bad] msg run: (n: int32) -> int32;"), std::string::npos) << bobi;

    const std::string head = "program reader, 1.0.0\nimport errkit;\n{\n    msg main: (args: array) -> int32 {\n";
    write("reader.bob", head + "        g := Gauge value: -1;\n"
                               "        a := g next ifFailed { [e] (if e = Bad low { 7 } else { 8 }) };\n"
                               "        s: Source := g;\n"
                               "        b := s next ifFailed { 9 };\n"
                               "        q: Quiet;\n"
                               "        d := q run: 5;\n"
                               "        l: Loud;\n"
                               "        base: Base := l;\n"
                               "        f := base run: 0 ifFailed { [e] (if e = Bad high { 11 } else { 12 }) };\n"
                               "        base := q;\n"
                               "        h := base run: 2 ifFailed { 0 };\n"
                               "        return if a = 7 and b = 9 and d = 10 and f = 11 and h = 4 { 0 } else { 1 };\n"
                               "    }\n}\n");
    ASSERT_EQ(build("reader.bob", output), 0) << output;
    RunResult run = runExe(workPath("reader.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    write("reader.bob", head + "        g := Gauge value: 1;\n        return g next;\n    }\n}\n");
    EXPECT_NE(build("reader.bob", output), 0);
    EXPECT_NE(output.find("'next' can fail with 'Bad'"), std::string::npos) << output;
}

// A payload enum error (D9, P20-01) made in one module, read and released in another.
TEST_F(Modules, PayloadErrorsAcrossModules)
{
    std::string output;
    write("loadkit.bob", "module loadkit, 1.0.0\n{\n    interface {\n"
                         "        enum LoadError { missing; status: int32; text: string; }\n"
                         "        class Loader {\n"
                         "            msg load: (n: int32) -> int32 {\n"
                         "                if n = 0 { fail LoadError missing; }\n"
                         "                if n < 0 { fail LoadError text: \"negative \\(n)\"; }\n"
                         "                return n;\n"
                         "            }\n"
                         "        }\n"
                         "    }\n"
                         "}\n");
    ASSERT_EQ(build("loadkit.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("loadkit.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[fails: loadkit.LoadError] msg load: (n: int32) -> int32;"), std::string::npos) << bobi;

    write("reader.bob", "program reader, 1.0.0\nimport loadkit;\n{\n"
                        "    msg tell: (n: int32) -> string {\n"
                        "        l: Loader;\n"
                        "        return \"\\(l load: n)\";\n"
                        "        error { [e] case e of {\n"
                        "            LoadError missing: { return \"missing\"; }\n"
                        "            LoadError status: { [s] return \"\\(s)\"; }\n"
                        "            LoadError text: { [t] return t; }\n"
                        "        } }\n"
                        "    }\n"
                        "    msg main: (args: array) -> int32 {\n"
                        "        Console printLine: (self tell: 0) + \",\" + (self tell: -3) + \",\" + (self tell: 4);\n"
                        "        return 0;\n"
                        "    }\n}\n");
    ASSERT_EQ(build("reader.bob", output), 0) << output;
    RunResult run = runExe(workPath("reader.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
    EXPECT_NE(run.stdOut.find("missing,negative -3,4"), std::string::npos) << run.stdOut;
    EXPECT_EQ(run.stdOut.find("leak"), std::string::npos) << run.stdOut;
}

// Contracts across modules (design §5.6 item 3, decision 6): the protocol's or base class's
// module compiles its pre and post into functions, which implementations and overrides in
// other modules run; pre's locals travel to post in a frame the caller provides.
TEST_F(Modules, ContractsAcrossModules)
{
    std::string output;
    write("meterkit.bob", "module meterkit, 1.0.0\n{\n    interface {\n"
                          "        enum MeterError { badAmount; }\n"
                          "        @[protocol] class Meter {\n"
                          "            msg level -> int32 { post { [r] check that: r >= 0 because: \"a level is never negative\"; } }\n"
                          "            msg bump -> int32 {\n"
                          "                pre { before := self level; tag := \"bump\"; }\n"
                          "                post { [r] check that: r = before + 1 and tag = \"bump\"; }\n"
                          "            }\n"
                          "            @[fails: MeterError] msg take: (n: int32) -> int32 {\n"
                          "                pre { check that: n > 0; error { fail MeterError badAmount; } }\n"
                          "            }\n"
                          "            msg half: (n: int32) -> int32 { pre { check that: n % 2 = 0; error { return -1; } } }\n"
                          "        }\n"
                          "        class Account {\n"
                          "            msg withdraw: (n: int32) -> int32 { pre { check that: n > 0; } return n; }\n"
                          "        }\n"
                          "    }\n"
                          "}\n");
    ASSERT_EQ(build("meterkit.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("meterkit.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[contract: \"post\"] msg level -> int32;"), std::string::npos) << bobi;
    // `before` (an int32 in an 8-byte slot) and `tag` (a 16-byte string).
    EXPECT_NE(bobi.find("contract: \"pre post\", contractFrame: \"24 8\"] msg bump -> int32;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("@[fails: meterkit.MeterError, contract: \"pre fails\"] msg take:"), std::string::npos) << bobi;
    // A class's contract runs only in its own module: classes are closed to it.
    EXPECT_NE(bobi.find("    msg withdraw: (n: int32) -> int32;"), std::string::npos) << bobi;
    EXPECT_EQ(bobi.find("check that"), std::string::npos) << bobi;

    const std::string head = "program reader, 1.0.0\nimport meterkit;\n{\n";
    write("reader.bob", head + "    class Gauge implements Meter {\n"
                               "        private { value: int32; }\n"
                               "        msg level -> int32 { return value; }\n"
                               "        msg bump -> int32 { value := value + 1; return value; }\n"
                               "        msg take: (n: int32) -> int32 { value := value - n; return value; post { [r] check that: r < 1000; } }\n"
                               "        msg half: (n: int32) -> int32 { return n / 2; }\n"
                               "    }\n"
                               // The contract's self sends come back into the object's turn, nested.
                               "    @[shareable] class Shared implements Meter {\n"
                               "        private { value: int32; }\n"
                               "        msg level -> int32 { return value; }\n"
                               "        msg bump -> int32 { value := value + 1; return value; }\n"
                               "        msg take: (n: int32) -> int32 { return n; }\n"
                               "        msg half: (n: int32) -> int32 { return n; }\n"
                               "    }\n"
                               "    msg main: (args: array) -> int32 {\n"
                               "        sh: Shared;\n"
                               "        viaMeter: Meter := sh;\n"
                               "        shared := sh bump = 1 and viaMeter bump = 2 and (sh take: 0 ifFailed { -3 }) = -3;\n"
                               "        g: Gauge;\n"
                               "        ok := shared and g bump = 1 and g bump = 2 and g level = 2;\n"
                               "        a := g take: 1 ifFailed { -5 };\n"
                               "        b := g take: 0 ifFailed { [e] (if e = MeterError badAmount { -7 } else { -8 }) };\n"
                               "        m: Meter := g;\n"
                               "        c := m take: 0 ifFailed { 42 };\n"
                               "        ok := ok and a = 1 and b = -7 and c = 42 and (g half: 4) = 2 and (g half: 3) = -1 and (m half: 5) = -1;\n"
                               "        return if ok { 0 } else { 1 };\n"
                               "    }\n}\n");
    ASSERT_EQ(build("reader.bob", output), 0) << output;
    RunResult run = runExe(workPath("reader.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;

    // The trap is the protocol's: its text and location, from its module.
    write("reader.bob", head + "    class Broken implements Meter {\n"
                               "        msg level -> int32 { return -3; }\n"
                               "        msg bump -> int32 { return 0; }\n"
                               "        msg take: (n: int32) -> int32 { return n; }\n"
                               "        msg half: (n: int32) -> int32 { return n; }\n"
                               "    }\n"
                               "    msg main: (args: array) -> int32 {\n"
                               "        b: Broken;\n        return b level;\n    }\n}\n");
    ASSERT_EQ(build("reader.bob", output), 0) << output;
    run = runExe(workPath("reader.exe"));
    EXPECT_EQ(run.exitCode, 101) << run.stdOut;

    // A direct send to an implementation that inherits a failing guard must handle it.
    write("reader.bob", head + "    class Gauge implements Meter {\n"
                               "        msg level -> int32 { return 0; }\n"
                               "        msg bump -> int32 { return 1; }\n"
                               "        msg take: (n: int32) -> int32 { return n; }\n"
                               "        msg half: (n: int32) -> int32 { return n; }\n"
                               "    }\n"
                               "    msg main: (args: array) -> int32 {\n"
                               "        g: Gauge;\n        return g take: 1;\n    }\n}\n");
    EXPECT_NE(build("reader.bob", output), 0);
    EXPECT_NE(output.find("'take:' can fail with 'MeterError'"), std::string::npos) << output;
}

// The built-in error types (ContractFailure, ContractPart, IoError, FileMode, TraceStep) belong
// to no module: interfaces write them bare and each importer makes its own on first mention.
TEST_F(Modules, BuiltinErrorTypesAcrossModules)
{
    std::string output;
    write("guardkit.bob", "module guardkit, 1.0.0\n{\n    interface {\n"
                          "        @[protocol] class Checked {\n"
                          "            @[fails: ContractFailure] msg take: (n: int32) -> int32 {\n"
                          "                pre { check that: n > 0 because: \"a positive amount\"; error { [e] fail e; } }\n"
                          "            }\n"
                          "        }\n"
                          "        class Tank {\n"
                          "            public { level: int32 := 0; }\n"
                          "            msg fill: (n: int32) -> int32 {\n"
                          "                pre { check that: n < 100 because: \"fits\"; error { [e] fail e; } }\n"
                          "                level := level + n;\n"
                          "                return level;\n"
                          "            }\n"
                          "        }\n"
                          "        msg describe: (f: ContractFailure) -> string { return f.text; }\n"
                          "        msg firstPart -> ContractPart { return ContractPart pre; }\n"
                          "        msg read: (p: string) -> string { return File readText: p; error { [e] fail e; } }\n"
                          "        msg mode -> FileMode { return FileMode read; }\n"
                          "        msg here -> NativeThread { return Thread current duplicateNativeHandle; }\n"
                          "        msg quiet: (o: ThreadOptions) -> ThreadPriority {\n"
                          "            o priority := ThreadPriority low;\n"
                          "            return ({ return ThreadPriority low; } startOnNewThread: o) wait;\n"
                          "        }\n"
                          "        msg steps -> array of: TraceStep { return Console trace; }\n"
                          "    }\n"
                          "}\n");
    ASSERT_EQ(build("guardkit.bob", output), 0) << output;
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> written = llvm::MemoryBuffer::getFile(workPath("guardkit.bobi"));
    ASSERT_TRUE(static_cast<bool>(written));
    std::string bobi = std::string((*written)->getBuffer());
    EXPECT_NE(bobi.find("@[fails: ContractFailure] msg fill:"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg describe: (f: ContractFailure) -> string;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg firstPart -> ContractPart;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("fails: IoError] msg read:"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg mode -> FileMode;"), std::string::npos) << bobi;
    EXPECT_NE(bobi.find("msg quiet: (o: ThreadOptions) -> ThreadPriority;"), std::string::npos) << bobi;
    EXPECT_EQ(bobi.find("guardkit.ContractFailure"), std::string::npos) << bobi;

    write("reader.bob", "program reader, 1.0.0\nimport guardkit;\n{\n"
                        "    class Pump implements Checked {\n"
                        "        msg take: (n: int32) -> int32 { return n * 2; }\n"
                        "    }\n"
                        "    msg main: (args: array) -> int32 {\n"
                        "        t: Tank;\n"
                        "        a := t fill: 5 ifFailed { -1 };\n"
                        "        line: int32 := 0;\n"
                        "        b := 0;\n"
                        "        t fill: 500 ifFailed { [e] line := e.line; b := if e.part = ContractPart pre { -2 } else { -3 }; };\n"
                        "        f := t fill: 200 ifFailed { [e: ContractFailure] (if (guardkit describe: e) = \"fits\" { -6 } else { -7 }) };\n"
                        "        p: Pump;\n"
                        "        c := p take: 4 ifFailed { -1 };\n"
                        "        via: Checked := p;\n"
                        "        d := via take: 0 ifFailed { [e] (if e.text = \"a positive amount\" { -4 } else { -5 }) };\n"
                        "        r := guardkit read: \"no such file here.txt\" ifFailed { [e] (if e = IoError notFound { \"nf\" } else { \"other\" }) };\n"
                        "        ok := a = 5 and b = -2 and line = 12 and c = 8 and d = -4 and r = \"nf\";\n"
                        "        ok := ok and f = -6 and guardkit firstPart = ContractPart pre and guardkit mode = FileMode read;\n"
                        "        o := ThreadOptions name: \"reader\";\n"
                        "        ok := ok and unsafe (guardkit here nativeHandle <> 0);\n"
                        "        ok := ok and (guardkit quiet: o) = ThreadPriority low and o priority <> nil and o name = \"reader\";\n"
                        "        return if ok { 0 } else { 1 };\n"
                        "    }\n}\n");
    ASSERT_EQ(build("reader.bob", output), 0) << output;
    RunResult run = runExe(workPath("reader.exe"));
    EXPECT_EQ(run.exitCode, 0) << run.stdOut;
}

// Error-return traces (design §5.6 item 4): on by default at -O0, off at -O2, and
// `--error-traces=` overrides either. traces.bob exits with its first trace's length.
TEST_F(EndToEnd, ErrorReturnTraces)
{
    const std::string onTrace = "bob: error trace, oldest first:\n"
                                "  traces.bob:9:24 in 'Lexer next:': fails\n"
                                "  traces.bob:17:20 in 'Parser term:': caught\n"
                                "  traces.bob:18:21 in 'Parser term:': passes it on\n"
                                "  traces.bob:25:9 in 'traces main:': caught\n"
                                "bob: error trace, oldest first:\n"
                                "  traces.bob:30:17 in 'File readText:': fails\n"
                                "  traces.bob:30:17 in 'traces main:': caught\n";
    const std::string off = "bob: error traces are off in this build (compile with --error-traces=on)\n";
    struct Case {
        int optLevel;
        std::optional<bool> traces;
        int exitCode;
        std::string stdErr;
    };
    const Case cases[] = {{0, std::nullopt, 4, onTrace}, {2, std::nullopt, 0, off + off}, {2, true, 4, onTrace}, {0, false, 0, off + off}};
    for (const Case& c : cases) {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/traces/traces.bob";
        options.outputPath = workPath("traces.exe");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = c.optLevel;
        options.errorTraces = c.traces;
        std::string diagnostics;
        {
            llvm::raw_string_ostream out(diagnostics);
            llvm::raw_string_ostream err(diagnostics);
            bob::driver::Driver driver(out, err);
            ASSERT_EQ(driver.run(options), 0) << diagnostics;
        }
        std::string outPath = workPath("traces.out");
        std::string errPath = workPath("traces.err");
        llvm::sys::fs::remove(outPath);   // as in runExe
        llvm::sys::fs::remove(errPath);
        std::optional<llvm::StringRef> redirects[] = {std::nullopt, llvm::StringRef(outPath), llvm::StringRef(errPath)};
        llvm::StringRef args[] = {options.outputPath};
        std::string error;
        int exitCode = llvm::sys::ExecuteAndWait(options.outputPath, args, std::nullopt, redirects, 30, 0, &error);
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(errPath);
        std::string stdErr = buffer ? std::string((*buffer)->getBuffer()) : std::string();
        std::string label = "-O" + std::to_string(c.optLevel) + (c.traces ? (*c.traces ? " on" : " off") : " default");
        EXPECT_EQ(exitCode, c.exitCode) << label << "\n" << stdErr << error;
        EXPECT_EQ(stdErr, c.stdErr) << label;
    }
}

// Console, File and Clock (design §10.3): io.bob gets a scratch directory as its
// argument and four lines on standard input; it checks itself and exits 0.
TEST_F(EndToEnd, ConsoleFileAndClock)
{
    std::string input = workPath("input.txt");
    {
        std::error_code ec;
        llvm::raw_fd_ostream file(input, ec);
        file << "first\r\nsecond\n\nlast";
    }
    for (int optLevel : {0, 2}) {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/io/io.bob";
        options.outputPath = workPath(optLevel == 0 ? "io0.exe" : "io2.exe");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = optLevel;
        std::string diagnostics;
        {
            llvm::raw_string_ostream out(diagnostics);
            llvm::raw_string_ostream err(diagnostics);
            bob::driver::Driver driver(out, err);
            ASSERT_EQ(driver.run(options), 0) << diagnostics;
        }
        std::string outPath = workPath("io.out");
        std::string errPath = workPath("io.err");
        llvm::sys::fs::remove(outPath);   // as in runExe
        llvm::sys::fs::remove(errPath);
        std::optional<llvm::StringRef> redirects[] = {llvm::StringRef(input), llvm::StringRef(outPath), llvm::StringRef(errPath)};
        std::string directory(workDir_);
        llvm::StringRef args[] = {options.outputPath, directory, bob::hostSystem == bob::TargetSystem::windows ? "exclusive" : "shared"};
        std::string error;
        int exitCode = llvm::sys::ExecuteAndWait(options.outputPath, args, std::nullopt, redirects, 30, 0, &error);
        auto read = [](const std::string& path) {
            llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
            return buffer ? std::string((*buffer)->getBuffer()) : std::string();
        };
        std::string stdErr = read(errPath);
        EXPECT_EQ(exitCode, 0) << "-O" << optLevel << ": failed check " << exitCode << "\n" << stdErr << error;
        EXPECT_EQ(read(outPath), "out:hello\n");
        EXPECT_EQ(stdErr, "err:hello\n") << "no leak report or trap expected";
    }
}
