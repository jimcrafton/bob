// `bobc -g --target=linux`: DWARF, checked by llvm-dwarfdump and used by gdb and lldb in WSL (docs/debugging.md).

#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "linuxFixtures.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/raw_ostream.h>

#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace bob::test;

namespace {

std::string debugProgram(const std::string& name)
{
    return std::string(BOB_TEST_PROGRAMS_DIR) + "/debug/" + name + ".bob";
}

// Where a program says `# at: <mark>`, as `name.bob:12`.
std::string marked(const std::string& name, const std::string& mark)
{
    const std::string text = readFileOrEmpty(debugProgram(name));
    llvm::SmallVector<llvm::StringRef> lines;
    llvm::StringRef(text).split(lines, '\n');
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rtrim().ends_with("# at: " + mark)) {
            return name + ".bob:" + std::to_string(i + 1);
        }
    }
    ADD_FAILURE() << "no '# at: " << mark << "' in " << name;
    return "";
}

class LinuxDebugInfo : public WorkFolder {
protected:
    // `bobc -g --target=linux <input> -o <work>/<output>`
    void build(const std::string& input, const std::string& output, const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        bob::driver::DriverOptions options;
        options.target = bob::TargetSystem::linuxGnu;
        options.inputPath = input;
        options.outputPath = workPath(output.c_str());
        options.runtimeDir = BOB_TEST_LINUX_RUNTIME_DIR;
        options.debugInfo = true;
        if (configure) {
            configure(options);
        }
        std::string printed;
        llvm::raw_string_ostream out(printed);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << input << "\n" << printed;
    }

    std::vector<std::string> debugSections(const std::string& name) const
    {
        std::vector<std::string> names;
        llvm::Expected<llvm::object::OwningBinary<llvm::object::ObjectFile>> file = llvm::object::ObjectFile::createObjectFile(workPath(name.c_str()));
        if (!file) {
            ADD_FAILURE() << llvm::toString(file.takeError());
            return names;
        }
        for (const llvm::object::SectionRef& section : file->getBinary()->sections()) {
            const llvm::StringRef sectionName = llvm::cantFail(section.getName());
            if (sectionName.starts_with(".debug") || sectionName.contains("natvis")) {
                names.push_back(sectionName.str());
            }
        }
        return names;
    }
};

// One command, and what the debugger's answer has to contain, in this order.
struct Step {
    std::string command;
    std::vector<std::string> shown;
};

// What differs between the debuggers: the same commands move the program, but not the rest.
struct Debugger {
    std::string name;
    std::string program;
    std::vector<std::string> arguments;
    std::string setup;
    std::function<std::string(const std::string&, const std::string&)> breakAtLine;
    std::string breakAtMessage;
    std::string stack;
    std::string variables;
    std::string print;
};

std::vector<Debugger> debuggers()
{
    // The sources are at D:/… for bobc and at /mnt/d/… in WSL.
    const std::string drive(1, BOB_TEST_PROGRAMS_DIR[0]);
    const std::string mounted = "/mnt/" + llvm::StringRef(drive).lower() + "/";
    return {{"gdb", BOB_TEST_GDB, {"-q", "-nx", "-batch", "-x", "script"},
             "set confirm off\nset debuginfod enabled off\nset width 0\nset substitute-path " + drive + ":/ " + mounted + "\n",
             [](const std::string& file, const std::string& line) { return "break " + file + ":" + line; }, "break -function ", "backtrace",
             "info args\ninfo locals", "print "},
            {"lldb", BOB_TEST_LLDB, {"--no-lldbinit", "-b", "-s", "script"},
             "settings set target.source-map " + drive + ":/ " + mounted + "\n",
             [](const std::string& file, const std::string& line) { return "breakpoint set -f " + file + " -l " + line; }, "breakpoint set -n ",
             "thread backtrace", "frame variable", "frame variable "}};
}

class LinuxDebugger : public LinuxDebugInfo, public ::testing::WithParamInterface<Debugger> {
protected:
    void SetUp() override
    {
        LinuxDebugInfo::SetUp();
        if (const std::string missing = whatIsMissingForLinux(); !missing.empty()) {
            GTEST_SKIP() << missing;
        }
        std::string error;
        if (execute(onLinux(std::string(workDir_), {GetParam().program, "--version"}), error) != 0) {
            GTEST_SKIP() << "no " << GetParam().program << " in WSL";
        }
    }

    static std::string breakAt(const std::string& place)
    {
        const auto [file, line] = llvm::StringRef(place).split(':');
        return GetParam().breakAtLine(file.str(), line.str());
    }

    // Builds `name` and gives the debugger the commands one after another.
    void session(const std::string& name, const std::vector<Step>& steps, int optLevel = 0)
    {
        const Debugger& debugger = GetParam();
        ASSERT_NO_FATAL_FAILURE(build(debugProgram(name), "program", [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }));
        std::string script = debugger.setup;
        const auto mark = [](size_t i) { return "==step " + std::to_string(i) + "=="; };
        for (size_t i = 0; i <= steps.size(); ++i) {
            script += (debugger.name == "gdb" ? "echo " + mark(i) + "\\n" : "script print('" + mark(i) + "')") + "\n";
            script += i < steps.size() ? steps[i].command + "\n" : "";
        }
        std::ofstream(workPath("script"), std::ios::binary) << script;
        // `timeout` ends the debugger: ending wsl.exe would leave it running.
        std::vector<std::string> command = {"timeout", "50", debugger.program};
        command.insert(command.end(), debugger.arguments.begin(), debugger.arguments.end());
        command.push_back("./program");
        std::string error;
        execute(onLinux(std::string(workDir_), command), error);
        const std::string output = readFileOrEmpty(workPath("stdout.txt"));
        const std::string everything = "\n" + output + readFileOrEmpty(workPath("stderr.txt")) + error;
        for (size_t i = 0; i < steps.size(); ++i) {
            // lldb repeats each command, the marks too, so it's the line that's the mark.
            const size_t from = output.find("\n" + mark(i) + "\n");
            const size_t to = output.find("\n" + mark(i + 1) + "\n");
            ASSERT_TRUE((i == 0 || from != std::string::npos) && to != std::string::npos) << steps[i].command << everything;
            const std::string answer = output.substr(i == 0 ? 0 : from, to - (i == 0 ? 0 : from));
            size_t at = 0;
            for (const std::string& shown : steps[i].shown) {
                at = answer.find(shown, at);
                ASSERT_NE(at, std::string::npos) << "'" << shown << "' isn't in the answer to '" << steps[i].command << "':" << answer << "\nThe whole session:" << everything;
                at += shown.size();
            }
        }
    }
};

}

TEST_F(LinuxDebugInfo, ObjectsPassTheVerifier)
{
    if (llvm::StringRef(BOB_TEST_DWARFDUMP).empty()) {
        GTEST_SKIP() << "no llvm-dwarfdump";
    }
    for (const char* name : {"debugValues", "debugShapes", "debugLoops", "debugNatvis", "debugGenerics"}) {
        for (int optLevel : {0, 2}) {
            ASSERT_NO_FATAL_FAILURE(build(debugProgram(name), "program.o", [&](bob::driver::DriverOptions& options) {
                options.compileOnly = true;
                options.optLevel = optLevel;
            }));
            std::string error;
            EXPECT_EQ(execute({BOB_TEST_DWARFDUMP, "--verify", workPath("program.o")}, error), 0)
                << name << " -O" << optLevel << "\n" << error << readFileOrEmpty(workPath("stdout.txt"));
        }
    }
}

// DWARF in the object and the program, and no Natvis; without -g nothing, the runtime's own left out too.
TEST_F(LinuxDebugInfo, OnlyWithTheOption)
{
    const auto compileOnly = [](bob::driver::DriverOptions& options) { options.compileOnly = true; };
    ASSERT_NO_FATAL_FAILURE(build(debugProgram("debugShapes"), "with.o", compileOnly));
    const std::vector<std::string> sections = debugSections("with.o");
    EXPECT_TRUE(std::ranges::count(sections, ".debug_info") == 1 && std::ranges::count(sections, ".debug_line") == 1);
    EXPECT_EQ(std::ranges::count_if(sections, [](const std::string& name) { return name.find("natvis") != std::string::npos; }), 0);
    ASSERT_NO_FATAL_FAILURE(build(debugProgram("debugShapes"), "without.o", [&](bob::driver::DriverOptions& options) {
        compileOnly(options);
        options.debugInfo = false;
    }));
    EXPECT_EQ(debugSections("without.o"), std::vector<std::string>());
    if (!llvm::sys::fs::exists(std::string(BOB_TEST_LINUX_RUNTIME_DIR) + "/libbobrt.a")) {
        GTEST_SKIP() << "no runtime for Linux";
    }
    ASSERT_NO_FATAL_FAILURE(build(debugProgram("debugShapes"), "with"));
    EXPECT_FALSE(debugSections("with").empty());
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("with.natvis")));
    ASSERT_NO_FATAL_FAILURE(build(debugProgram("debugShapes"), "without", [](bob::driver::DriverOptions& options) { options.debugInfo = false; }));
    EXPECT_EQ(debugSections("without"), std::vector<std::string>());
}

// A module's library carries its debug info into the program that links it, and --make passes -g on.
TEST_F(LinuxDebugInfo, Modules)
{
    if (llvm::StringRef(BOB_TEST_DWARFDUMP).empty() || !llvm::sys::fs::exists(std::string(BOB_TEST_LINUX_RUNTIME_DIR) + "/libbobrt.a")) {
        GTEST_SKIP() << "no llvm-dwarfdump, or no runtime for Linux";
    }
    for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
        ASSERT_FALSE(llvm::sys::fs::copy_file(std::string(BOB_TEST_PROGRAMS_DIR) + "/modules/" + name, workPath(name)));
    }
    ASSERT_NO_FATAL_FAILURE(build(workPath("app.bob"), "app", [](bob::driver::DriverOptions& options) {
        options.make = true;
        options.jobs = 1;
    }));
    std::string error;
    ASSERT_EQ(execute({BOB_TEST_DWARFDUMP, "--debug-info", workPath("app")}, error), 0) << error;
    const std::string dump = readFileOrEmpty(workPath("stdout.txt"));
    for (const char* name : {"\"geometry.bob\"", "\"shapes.bob\"", "\"app.bob\"", "\"Square>>area\"", "\"geometry.Point\"", "\"[] in scaler:\""}) {
        EXPECT_NE(dump.find(name), std::string::npos) << name;
    }
}

TEST_P(LinuxDebugger, BreaksStepsAndShowsTheStack)
{
    const Debugger& debugger = GetParam();
    const auto at = [](const char* mark) { return marked("debugShapes", mark); };
    session("debugShapes", {
        {breakAt(at("call")), {}},
        {breakAt(at("more")), {}},
        {debugger.breakAtMessage + "pick:", {}},
        {"run", {at("call")}},
        // Into the message: its parameters are there.
        {"step", {"Shape>>areaOf:scale:", at("area")}},
        {debugger.variables, {"scale = 2"}},
        {"next", {}},
        {"next", {}},
        {debugger.stack, {"Shape>>areaOf:scale:", at("areaOf return"), "main", at("call")}},
        {debugger.variables, {"area = 12", "scaled = 24"}},
        // An object, through the reference, and a record.
        {debugger.print + "self->sides", {"= 4"}},
        {debugger.print + "size.h", {"= 4"}},
        // A block, and the message that sent it.
        {"continue", {at("more")}},
        {debugger.stack, {"[] in main", at("more"), "apply:to:", "main", at("block")}},
        {debugger.variables, {"k = 24"}},
        {"continue", {"pick:"}},
        {debugger.variables, {"n = 1"}},
    });
}

// Parameters passed by address, variables a block captures, and those of the message around it.
TEST_P(LinuxDebugger, ReadsVariablesWhereverTheyAre)
{
    const Debugger& debugger = GetParam();
    const auto at = [](const char* mark) { return marked("debugValues", mark); };
    session("debugValues", {
        {breakAt(at("widen")), {}},
        {breakAt(at("bump")), {}},
        {breakAt(at("stack block")), {}},
        {breakAt(at("heap block")), {}},
        {breakAt(at("captures")), {}},
        {breakAt(at("values")), {}},
        {breakAt(at("take")), {}},
        {"run", {"Size>>widen:", at("widen")}},
        {debugger.print + "self", {"w = 5, h = 2"}},
        {"continue", {"int64>>bump:"}},
        {debugger.print + "self", {"13"}},
        {"continue", {at("stack block")}},
        {debugger.variables, {"k = 10", "shared = 11", "copied = 5"}},
        {"continue", {at("heap block")}},
        {debugger.variables, {"shared = 12", "copied = 5"}},
        {"continue", {at("captures")}},
        {debugger.variables, {"start = 1", "shared = 12", "added = 16", "after = 17"}},
        {"continue", {at("values")}},
        {debugger.print + "wide", {"= 7"}},
        {debugger.print + "whole", {"= 2.25"}},
        {debugger.print + "suit", {"spades"}},
        {debugger.print + "far", {"= 12"}},
        {debugger.print + "maybe.value", {"= 6"}},
        {debugger.print + "leaf->size.h", {"= 4"}},
        {debugger.print + "numbers.storage->count", {"= 3"}},
        {"continue", {at("take")}},
        {debugger.print + "size", {"w = 3, h = 4"}},
        {debugger.print + "flags.high", {"= 9"}},
        {debugger.print + "maybe.hasValue", {"false"}},
    });
}

TEST_P(LinuxDebugger, StopsOnceAtALoopHeader)
{
    std::vector<Step> steps;
    std::vector<Step> stops;
    for (const char* mark : {"fixed", "array", "string", "dictionary", "enum", "set", "do", "inlined", "ends in an if", "captured", "continues", "end"}) {
        const std::string place = marked("debugLoops", mark);
        steps.push_back({breakAt(place), {}});
        stops.push_back({steps.size() == 1 ? "run" : "continue", {place}});
    }
    steps.insert(steps.end(), stops.begin(), stops.end());
    session("debugLoops", steps);
}

// A trap's caller is the line that trapped, at -O2 too.
TEST_P(LinuxDebugger, StopsWhereAProgramTraps)
{
    const Debugger& debugger = GetParam();
    for (int optLevel : {0, 2}) {
        session("debugOverflow", {
            {debugger.breakAtMessage + "bobRuntimeTrap", {}},
            {"run", {"bobRuntimeTrap"}},
            {"print bobTrapReasonText[reason]", {"integer overflow"}},
            {debugger.stack, {"bobRuntimeTrap", "double:", marked("debugOverflow", "overflow"), "main"}},
        }, optLevel);
    }
}

INSTANTIATE_TEST_SUITE_P(Linux, LinuxDebugger, ::testing::ValuesIn(debuggers()),
                         [](const ::testing::TestParamInfo<Debugger>& info) { return info.param.name; });
