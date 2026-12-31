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

// D:/… is /mnt/d/… in WSL.
std::string mountedDrive(const std::string& path)
{
    return "/mnt/" + llvm::StringRef(path).take_front(1).lower() + "/";
}

std::vector<Debugger> debuggers()
{
    // The sources are at D:/… for bobc.
    const std::string drive(1, BOB_TEST_PROGRAMS_DIR[0]);
    const std::string mounted = mountedDrive(drive);
    return {{"gdb", BOB_TEST_GDB, {"-q", "-nx", "-batch", "-ix", "before", "-x", "script"},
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
        // By `env`, as converse does: it looks in the whole PATH, and wsl.exe doesn't.
        if (execute(onLinux(std::string(workDir_), {"env", GetParam().program, "--version"}), error) != 0) {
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
        ASSERT_NO_FATAL_FAILURE(build(debugProgram(name), "program", [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }));
        converse(steps);
    }

    // The same with bobDebug.py: gdb finds it in the program, once it trusts the folder, and lldb is told where it is.
    void scriptedSession(const std::string& name, const std::vector<Step>& steps, int optLevel = 0)
    {
        ASSERT_NO_FATAL_FAILURE(build(debugProgram(name), "program", [&](bob::driver::DriverOptions& options) { options.optLevel = optLevel; }));
        converse(steps, true);
    }

    void converse(const std::vector<Step>& steps, bool withScript = false)
    {
        const Debugger& debugger = GetParam();
        std::string script = debugger.setup;
        const std::string runtime = BOB_TEST_LINUX_RUNTIME_DIR;
        std::ofstream(workPath("before"), std::ios::binary) << (withScript ? "add-auto-load-safe-path /mnt\n" : "set auto-load python-scripts off\n");
        if (withScript && debugger.name == "lldb") {
            script += "command script import \"" + mountedDrive(runtime) + runtime.substr(3) + "/bobDebug.py\"\n";
        }
        const auto mark = [](size_t i) { return "==step " + std::to_string(i) + "=="; };
        for (size_t i = 0; i <= steps.size(); ++i) {
            script += (debugger.name == "gdb" ? "echo " + mark(i) + "\\n" : "script print('" + mark(i) + "')") + "\n";
            script += i < steps.size() ? steps[i].command + "\n" : "";
        }
        std::ofstream(workPath("script"), std::ios::binary) << script;
        // `timeout` ends the debugger: ending wsl.exe would leave it running. The seed decides the order in a dictionary.
        std::vector<std::string> command = {"env", "BOB_HASH_SEED=0", "timeout", "50", debugger.program};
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
            const std::string answer = output.substr(i == 0 ? 0 : from, to + 1 - (i == 0 ? 0 : from));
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
    EXPECT_EQ(std::ranges::count(debugSections("with"), ".debug_gdb_scripts"), 1);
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

// bobDebug.py shows what the Natvis shows on Windows (Debugger.ShowsBuiltInTypes), in each debugger's own form.
TEST_P(LinuxDebugger, ShowsBuiltInTypes)
{
    const Debugger& debugger = GetParam();
    const bool isGdb = debugger.name == "gdb";
    std::vector<Step> steps = {{breakAt(marked("debugNatvis", "look")), {}}, {"run", {marked("debugNatvis", "look")}}};
    // `lldb`: when it says it another way.
    const auto shows = [&](const std::string& name, const std::string& gdb, const std::vector<std::string>& lldb = {}) {
        std::vector<std::string> shown = {"= " + gdb + "\n"};
        if (!isGdb && !lldb.empty()) {
            shown = lldb;
        }
        steps.push_back({debugger.print + name, shown});
    };
    shows("tiny", "-5");
    shows("none", "\"\"");
    shows("inlined", "\"short\"");
    shows("buffered", "\"longer than fifteen bytes\"");
    shows("accents", "\"\u00e9\u2192\"");
    shows("accentsBuffered", "\"na\u00efve caf\u00e9, d\u00e9j\u00e0 vu \u20ac\"");
    shows("cut", "\"a\\000b\"", {"= \"a\\0b\"\n"});
    shows("empty", "{count = 0}", {"= {count = 0} {}\n"});
    shows("full", "{count = 3} = {10, 20, 30}", {"= {count = 3} {\n", "[0] = 10\n", "[1] = 20\n", "[2] = 30\n}"});
    shows("words", "{count = 2} = {\"one\", \"two\"}", {"= {count = 2} {\n", "[0] = \"one\"\n", "[1] = \"two\"\n}"});
    // In the order that converse's seed gives. A removed entry isn't shown.
    shows("ages", "{count = 2} = {[\"bo\"] = 7, [\"cy\"] = 9}", {"= {count = 2} {\n", "[0] = \"bo\" = 7\n", "[1] = \"cy\" = 9\n}"});
    shows("noAges", "{count = 0}", {"= {count = 0} {}\n"});
    shows("codes", "{count = 1} = {[404] = \"missing\"}", {"= {count = 1} {\n", "[0] = 404 = \"missing\"\n}"});
    shows("seen", "{count = 1} = {7}", {"= {count = 1} {\n", "[0] = 7\n}"});
    shows("suits", "clubs | hearts (0x5)");
    shows("noSuits", "(0x0)");
    shows("maybe", "6");
    shows("nothing", "nil");
    shows("maybeText", "\"yes\"");
    shows("size", "{w = 3, h = 4}", {"= (w = 3, h = 4)\n"});
    shows("odd", "{short = 65, class = true}", {"= (short = 65, class = true)\n"});
    shows("pair", "{_0 = 1, _1 = \"two\"}", {"= (1, \"two\")\n"});
    shows("bounds", "{low = 1, high = 9}", {"= (low = 1, high = 9)\n"});
    shows("point", "point");
    shows("circle", "circle: (radius = 2.5)");
    shows("box", "box: (w = 3, h = 4)");
    shows("label", "label: \"tag\"");
    shows("doubled", "double: 8");
    shows("bytes", "{7, 8, 9, 10}", {"= (7, 8, 9, 10)\n"});
    shows("part", "{count = 3} = {7, 8, 9}", {"= {count = 3} {\n", "[0] = 7\n", "[1] = 8\n", "[2] = 9\n}"});
    shows("far", "12");
    shows("percent", "40");
    shows("action", "[] in main");
    shows("header", "{length = 20}", {"= (length = 20)\n"});
    shows("tcpHeader", "{window = 64, flags = 1}", {"= (window = 64, flags = 1)\n"});
    scriptedSession("debugNatvis", steps);
}

TEST_P(LinuxDebugger, ShowsAnObjectAsItsOwnClass)
{
    const Debugger& debugger = GetParam();
    const bool isGdb = debugger.name == "gdb";
    std::vector<Step> steps = {{breakAt(marked("debugNatvis", "look")), {}}, {"run", {marked("debugNatvis", "look")}}};
    // The class's name and every field, in order and with nothing between them.
    const auto shows = [&](const std::string& name, const std::string& className, const std::vector<std::string>& fields) {
        std::string shown = className + (isGdb ? " = {" : " {\n");
        for (const std::string& field : fields) {
            shown += isGdb ? field + ", " : "  " + field + "\n";
        }
        steps.push_back({debugger.print + "*" + name, {"= " + shown + (isGdb ? "" : "  ") + "[refs] = "}});
    };
    shows("plain", "Animal", {"legs = 3", "title = \"animal\""});
    // Two levels below the variable's type.
    shows("animal", "Puppy", {"legs = 4", "title = \"animal\"", "owner = \"Bo\"", "weeks = 8"});
    shows("stray", "Stray", {"legs = 3", "title = \"animal\""});
    shows("ghost", "Ghost", {"legs = 4", "title = \"animal\"", "seen = true"});
    shows("protocol", "Dog", {"legs = 4", "title = \"animal\"", "owner = \"Cy\""});
    shows("busy", "Kind17", {"id = 1", "extra17 = 17"});
    shows("socket", "Socket", {"port = 8080"});
    shows("tcpSocket", "Socket", {"state = \"closed\""});
    // The variable itself is the class and the address.
    steps.push_back({debugger.print + "animal", {isGdb ? "= Puppy @ 0x" : "= 0x", isGdb ? "\n" : " Puppy\n"}});
    steps.push_back({debugger.print + "noDog", {isGdb ? "= nil\n" : "= nullptr\n"}});
    steps.push_back({debugger.print + "zoo", {"{count = 3}", "Animal", "Puppy", "Dog"}});
    // Fields by name, as without the script.
    steps.push_back({debugger.print + "dog->owner", {"= \"Al\"\n"}});
    scriptedSession("debugNatvis", steps);
}

TEST_P(LinuxDebugger, ShowsGenericClasses)
{
    const Debugger& debugger = GetParam();
    for (int optLevel : {0, 2}) {
        std::vector<Step> steps = {
            {breakAt(marked("debugGenerics", "look")), {}},
            {"run", {marked("debugGenerics", "look")}},
            {debugger.print + "*ints", {"= Vector<int32> ", "count = 1", "last = 5"}},
            {debugger.print + "*sized", {"= Vector<int32> ", "count = 1", "last = 5"}},
            {debugger.print + "*plain", {"= Plain ", "width = 9"}},
            {debugger.print + "*pair", {"= Pair<string, int32> ", "key = \"k\"", "value = 1"}},
        };
        if (optLevel == 0) {
            steps.push_back({debugger.print + "*dates", {"= Vector<other.Date> ", "last = (day = 3)"}});
            steps.push_back({debugger.print + "*above", {"= Named<int32> ", "last = nil", "name = \"none\""}});
            steps.push_back({debugger.print + "found", {"= at: 4\n"}});
        }
        scriptedSession("debugGenerics", steps, optLevel);
    }
}

// Classes of modules, each described in its own library.
TEST_P(LinuxDebugger, ShowsObjectsOfModules)
{
    const Debugger& debugger = GetParam();
    for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
        ASSERT_FALSE(llvm::sys::fs::copy_file(std::string(BOB_TEST_PROGRAMS_DIR) + "/modules/" + name, workPath(name)));
    }
    ASSERT_NO_FATAL_FAILURE(build(workPath("app.bob"), "program", [](bob::driver::DriverOptions& options) {
        options.make = true;
        options.jobs = 1;
    }));
    const llvm::StringRef text = "shape describe = ";
    const std::string source = readFileOrEmpty(workPath("app.bob"));
    const std::string place = "app.bob:" + std::to_string(1 + llvm::StringRef(source).take_front(source.find(text)).count('\n'));
    converse({
        {breakAt(place), {}},
        {"run", {place}},
        {debugger.print + "p", {"x = -2, y = 5"}},
        {debugger.print + "*sq", {"Square", "side = 4", "cachedArea = 16"}},
        {debugger.print + "*shape", {"Rectangle", "corner = ", "x = 0, y = 0", "width = 5", "height = 2"}},
    }, true);
}

// Every variable is listed from the start, with whatever is in memory: no errors, and no hang.
TEST_P(LinuxDebugger, ShowsVariablesThatAreNotSet)
{
    const Debugger& debugger = GetParam();
    const std::string first = "debugNatvis.bob:95";
    scriptedSession("debugNatvis", {{breakAt(first), {}}, {"run", {first}}, {debugger.variables, {"tiny = -5", "zoo = ", "total = "}}});
    const std::string output = readFileOrEmpty(workPath("stdout.txt")) + readFileOrEmpty(workPath("stderr.txt"));
    EXPECT_EQ(output.find("Traceback"), std::string::npos) << output;
    EXPECT_EQ(output.find("Error"), std::string::npos) << output;
}

INSTANTIATE_TEST_SUITE_P(Linux, LinuxDebugger, ::testing::ValuesIn(debuggers()),
                         [](const ::testing::TestParamInfo<Debugger>& info) { return info.param.name; });
