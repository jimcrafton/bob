// `bobc -g` on macOS, under lldb: what debugInfoTests.cpp and debuggerTests.cpp check on Windows, with the same programs.
// lldb runs each test's commands in one go (docs/debugging.md, "On Linux and macOS").
#include "driver/driver.h"
#include "driver/driverOptions.h"

#include <gtest/gtest.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using Answers = std::vector<std::string>;

// `where`: the function, and its line in the source. `stack`: the functions' names, to where the runtime's begin.
constexpr const char* commands = R"PY(
def where(debugger, command, result, _):
    process = debugger.GetSelectedTarget().GetProcess()
    if process.GetState() != 5:
        print("exited %d" % process.GetExitStatus())
        return
    frame = process.GetSelectedThread().GetSelectedFrame()
    print("%s %d" % (frame.GetFunctionName(), frame.GetLineEntry().GetLine()))

def stack(debugger, command, result, _):
    names = [frame.GetFunctionName() or "?" for frame in debugger.GetSelectedTarget().GetProcess().GetSelectedThread()]
    print("|".join(names[:names.index("bobMain") + 1] if "bobMain" in names else names))

def __lldb_init_module(debugger, _):
    for name in ("where", "stack"):
        debugger.HandleCommand("command script add -f %s.%s %s" % (__name__, name, name))
)PY";

class Lldb : public testing::Test {
protected:
    void SetUp() override
    {
        lldb_ = llvm::sys::findProgramByName("lldb");
        if (!lldb_) {
            GTEST_SKIP() << "no lldb";
        }
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobLldb", workDir_));
        write("commands.py", commands);
    }

    void TearDown() override
    {
        if (!workDir_.empty()) {
            llvm::sys::fs::remove_directories(workDir_);
        }
    }

    std::string workPath(const std::string& name) const
    {
        llvm::SmallString<260> path(workDir_);
        llvm::sys::path::append(path, name);
        return std::string(path);
    }

    void write(const std::string& name, const std::string& text) const { std::ofstream(workPath(name), std::ios::binary) << text; }

    static std::string programPath(const std::string& name) { return std::string(BOB_TEST_PROGRAMS_DIR) + "/debug/" + name + ".bob"; }

    // Compiles a program of tests/programs/debug, or one in the work folder, with -g.
    void build(const std::string& name, int optLevel = 0, const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        source_ = llvm::sys::fs::exists(workPath(name + ".bob")) ? workPath(name + ".bob") : programPath(name);
        bob::driver::DriverOptions options;
        options.inputPath = source_;
        options.outputPath = workPath(name);
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = optLevel;
        options.debugInfo = true;
        if (configure) {
            configure(options);
        }
        std::string printed;
        std::string errors;
        llvm::raw_string_ostream out(printed);
        llvm::raw_string_ostream err(errors);
        ASSERT_EQ(bob::driver::Driver(out, err).run(options), 0) << errors;
        program_ = name;
    }

    // What each command answers, in the program that was built, whose own script is loaded.
    Answers ask(const Answers& asked)
    {
        std::string script = "settings set target.load-script-from-symbol-file true\n"
                             "settings set stop-line-count-before 0\nsettings set stop-line-count-after 0\n"
                             "command script import \"" + workPath("commands.py") + "\"\n"
                             "target create \"" + workPath(program_) + "\"\n";
        for (const std::string& command : asked) {
            script += "script print('@@@')\n" + command + "\n";
        }
        script += "script print('@@@')\nscript lldb.process.Kill() if lldb.process.is_alive else None\n";
        write("script.lldb", script);
        const std::string printed = workPath("lldb.txt");
        const std::string commandsPath = workPath("script.lldb");
        llvm::sys::fs::remove(printed);   // what's there would only be written over
        llvm::StringRef printedRef(printed);
        std::optional<llvm::StringRef> redirects[] = {llvm::StringRef(""), printedRef, printedRef};
        std::string error;
        const int code = llvm::sys::ExecuteAndWait(*lldb_, {*lldb_, "--no-lldbinit", "--batch", "--source", commandsPath}, std::nullopt, redirects, 120, 0, &error);
        EXPECT_EQ(code, 0) << error;
        // Without the commands, which lldb repeats.
        std::string all;
        std::istringstream lines(read(printed));
        for (std::string line; std::getline(lines, line);) {
            if (!line.starts_with("(lldb) ")) {
                all += line + "\n";
            }
        }
        llvm::SmallVector<llvm::StringRef> parts;
        llvm::StringRef(all).split(parts, "@@@\n");
        EXPECT_EQ(parts.size(), asked.size() + 2) << all;
        EXPECT_EQ(all.find("Traceback"), std::string::npos) << all;
        Answers answers;
        for (size_t i = 1; i <= asked.size(); ++i) {
            answers.push_back(i < parts.size() ? parts[i].trim().str() : "");
        }
        return answers;
    }

    // `asked` has a command and the answer it should give, exactly.
    void expect(const std::vector<std::pair<std::string, std::string>>& asked)
    {
        Answers all;
        for (const auto& [command, answer] : asked) {
            all.push_back(command);
        }
        const Answers answers = ask(all);
        for (size_t i = 0; i < asked.size(); ++i) {
            if (asked[i].second != any) {
                EXPECT_EQ(answers[i], asked[i].second) << i << ": " << asked[i].first;
            }
        }
    }

    static std::string read(const std::string& path)
    {
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
        return buffer ? (*buffer)->getBuffer().str() : std::string();
    }

    // The line that ends with `# at: <mark>`.
    std::string marked(const std::string& mark) const
    {
        const std::string text = read(source_);
        llvm::SmallVector<llvm::StringRef> lines;
        llvm::StringRef(text).split(lines, '\n');
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].rtrim().ends_with("# at: " + mark)) {
                return std::to_string(i + 1);
            }
        }
        ADD_FAILURE() << "no '# at: " << mark << "' in " << source_;
        return "0";
    }

    std::string breakAt(const std::string& mark) const
    {
        return "breakpoint set -f " + llvm::sys::path::filename(source_).str() + " -l " + marked(mark);
    }

    static constexpr const char* any = "(any)";

private:
    llvm::ErrorOr<std::string> lldb_ = std::error_code();
    llvm::SmallString<260> workDir_;
    std::string source_;
    std::string program_;
};

}

TEST_F(Lldb, BreaksStepsAndReadsVariables)
{
    ASSERT_NO_FATAL_FAILURE(build("debugValues"));
    const std::string next = std::to_string(std::stoi(marked("values")) + 1);
    expect({{breakAt("grow"), any},
            {"run", any},
            {"where", "Node>>grow: " + marked("grow")},
            {"stack", "Node>>grow:|values|main|bobMain"},
            {"frame variable by", "(int32) by = 2"},
            {"frame variable total", "(int64) total = 6"},
            {"frame variable self->size.w", "(int32) self->size.w = 3"},
            // Through lldb's C++ compiler, which lays the object out itself.
            {"p self->size.h + 1", "(int64) 5"},
            {"thread step-over", any},
            {"where", "values " + marked("values")},
            {"thread step-over", any},
            {"where", "values " + next},
            {"frame variable maybe", "(optional<int32>) maybe = 6"},
            {"frame variable token", "(Token) token = number: 42"},
            {"frame variable leaf->size.h", "(int64) leaf->size.h = 4"},
            {"frame variable far part half", "(Meters) far = 12\n(Percent) part = 40\n(real32) half = 0.5"}});
}

TEST_F(Lldb, ReadsReferences)
{
    ASSERT_NO_FATAL_FAILURE(build("debugValues"));
    expect({{breakAt("widen"), any},
            {breakAt("bump"), any},
            {breakAt("stack block"), any},
            {breakAt("heap block"), any},
            {breakAt("take"), any},
            {"run", any},
            {"where", "Size>>widen: " + marked("widen")},
            {"frame variable self", "(Size) self = (w = 5, h = 2)"},
            {"continue", any},
            {"where", "int64>>bump: " + marked("bump")},
            {"frame variable self", "(int64) self = 13"},
            {"continue", any},
            {"where", "[] in captures: " + marked("stack block")},
            {"frame variable k shared", "(int64) k = 10\n(int64) shared = 11"},
            {"continue", any},
            {"where", "[] in captures: " + marked("heap block")},
            {"frame variable shared copied", "(int64) shared = 12\n(int32) copied = 5"},
            {"continue", any},
            {"where", "take:text:flags:maybe: " + marked("take")},
            {"frame variable", "(Size) size = (w = 3, h = 4)\n(string) text = \"four\"\n"
                               "(Flags) flags = (low = 5, high = 9, whole = 1)\n(optional<int64>) maybe = nil"}});
}

TEST_F(Lldb, StepsOverAndIntoStatements)
{
    ASSERT_NO_FATAL_FAILURE(build("debugShapes"));
    const std::string second = std::to_string(std::stoi(marked("area")) + 1);
    expect({{breakAt("call"), any},
            {"run", any},
            {"where", "main " + marked("call")},
            {"thread step-in", any},
            {"where", "Shape>>areaOf:scale: " + marked("area")},
            {"thread step-over", any},
            {"where", "Shape>>areaOf:scale: " + second},
            {"frame variable area", "(int32) area = 12"},
            {"breakpoint set -n pick:", any},
            {"continue", any},
            {"stack", "pick:|main|bobMain"}});
}

TEST_F(Lldb, StopsOnceAtALoopHeader)
{
    ASSERT_NO_FATAL_FAILURE(build("debugLoops"));
    std::vector<std::pair<std::string, std::string>> asked;
    const Answers marks = {"counting", "fixed", "array", "string", "dictionary", "enum", "set", "do", "inlined", "ends in an if", "captured", "continues", "end"};
    for (const std::string& mark : marks) {
        asked.push_back({breakAt(mark), any});
    }
    for (const std::string& mark : marks) {
        asked.push_back({mark == marks.front() ? "run" : "continue", any});
        asked.push_back({"where", (mark == marks.front() ? "count:by: " : "main ") + marked(mark)});
    }
    asked.push_back({"continue", any});
    asked.push_back({"where", "exited 0"});
    expect(asked);
}

TEST_F(Lldb, StepsThroughALoop)
{
    ASSERT_NO_FATAL_FAILURE(build("debugLoops"));
    std::vector<std::pair<std::string, std::string>> asked = {{breakAt("counting"), any}, {"run", any}};
    auto step = [&](const std::string& where) {
        asked.push_back({"thread step-over", any});
        asked.push_back({"where", where});
    };
    for (const char* i : {"1", "2", "3"}) {
        step("count:by: " + marked("counting first"));
        asked.push_back({"frame variable i", std::string("(int32) i = ") + i});
        step("count:by: " + marked("counting last"));
        step("count:by: " + marked("counting"));
    }
    step("count:by: " + marked("count return"));
    asked.push_back({breakAt("ends in an if"), any});
    asked.push_back({"continue", any});
    step("main " + std::to_string(std::stoi(marked("arm")) - 1));
    step("main " + marked("loop end"));
    step("main " + marked("ends in an if"));
    expect(asked);
}

TEST_F(Lldb, StepsIntoTheFirstStatement)
{
    ASSERT_NO_FATAL_FAILURE(build("debugLoops"));
    expect({{breakAt("call"), any},
            {"run", any},
            {"thread step-in", any},
            {"where", "count:by: " + marked("count first")},
            {"frame variable limit scale", "(int32) limit = 3\n(int32) scale = 2"}});
}

TEST_F(Lldb, ShowsBuiltInTypes)
{
    ASSERT_NO_FATAL_FAILURE(build("debugNatvis"));
    const std::vector<std::pair<std::string, std::string>> values = {
        {"tiny", "(int8) tiny = -5"},
        {"none", "(string) none = \"\""},
        {"inlined", "(string) inlined = \"short\""},
        {"buffered", "(string) buffered = \"longer than fifteen bytes\""},
        {"accents", "(string) accents = \"\u00e9\u2192\""},
        {"accentsBuffered", "(string) accentsBuffered = \"na\u00efve caf\u00e9, d\u00e9j\u00e0 vu \u20ac\""},
        {"cut", "(string) cut = \"a\\0b\""},
        {"empty", "(array<int32>) empty = {count = 0} {}"},
        {"full", "(array<int32>) full = {count = 3} {\n  [0] = 10\n  [1] = 20\n  [2] = 30\n}"},
        {"words", "(array<string>) words = {count = 2} {\n  [0] = \"one\"\n  [1] = \"two\"\n}"},
        {"full[2]", "(int32) full[2] = 30"},
        {"noAges", "(dictionary<string, int32>) noAges = {count = 0} {}"},
        {"codes", "(hashtable<int64, string>) codes = {count = 1} {\n  [0] = 404 = \"missing\"\n}"},
        {"seen", "(set<int32>) seen = {count = 1} {\n  [0] = 7\n}"},
        {"suits", "(set<Suit>) suits = clubs | hearts (0x5)"},
        {"maybe", "(optional<int32>) maybe = 6"},
        {"nothing", "(optional<int32>) nothing = nil"},
        {"maybeText", "(optional<string>) maybeText = \"yes\""},
        {"size", "(Size) size = (w = 3, h = 4)"},
        {"odd", "(Odd) odd = (short = 65, class = true)"},
        {"pair", "(tuple<int32, string>) pair = (1, \"two\")"},
        {"bounds", "(tuple<int32 low, int32 high>) bounds = (low = 1, high = 9)"},
        {"point", "(Form) point = point"},
        {"circle", "(Form) circle = circle: (radius = 2.5)"},
        {"box", "(Form) box = box: (w = 3, h = 4)"},
        {"label", "(Form) label = label: \"tag\""},
        {"doubled", "(Form) doubled = double: 8"},
        {"bytes", "(uint8[4]) bytes = (7, 8, 9, 10)"},
        {"part", "(slice<uint8>) part = {count = 3} {\n  [0] = 7\n  [1] = 8\n  [2] = 9\n}"},
        {"action", "(block<int64(int64)>) action = [] in main"},
        // Types of one name in two namespaces.
        {"header", "(net.Header) header = (length = 20)"},
        {"tcpHeader", "(net.tcp.Header) tcpHeader = (window = 64, flags = 1)"},
    };
    std::vector<std::pair<std::string, std::string>> asked = {{breakAt("look"), any}, {"run", any}};
    for (const auto& [name, shown] : values) {
        asked.push_back({"frame variable " + name, shown});
    }
    expect(asked);
    // In the order of the slots, which the hashes decide. A removed entry isn't one.
    const std::string ages = ask({breakAt("look"), "run", "frame variable ages"})[2];
    EXPECT_NE(ages.find("{count = 2}"), std::string::npos) << ages;
    EXPECT_NE(ages.find("\"bo\" = 7"), std::string::npos) << ages;
    EXPECT_NE(ages.find("\"cy\" = 9"), std::string::npos) << ages;
    EXPECT_EQ(ages.find("ann"), std::string::npos) << ages;
}

TEST_F(Lldb, ShowsAnObjectAsItsOwnClass)
{
    ASSERT_NO_FATAL_FAILURE(build("debugNatvis"));
    const Answers names = {"plain", "animal", "dog", "stray", "ghost", "protocol", "busy", "socket", "tcpSocket"};
    const Answers objects = {
        "(Animal) *plain = Animal {\n  legs = 3\n  title = \"animal\"\n",
        "(Animal) *animal = Puppy {\n  legs = 4\n  title = \"animal\"\n  owner = \"Bo\"\n  weeks = 8\n",
        "(Dog) *dog = Dog {\n  legs = 4\n  title = \"animal\"\n  owner = \"Al\"\n",
        "(Animal) *stray = Stray {\n  legs = 3\n  title = \"animal\"\n",
        "(Animal) *ghost = Ghost {\n  legs = 4\n  title = \"animal\"\n  seen = true\n",
        "(Named) *protocol = Dog {\n  legs = 4\n  title = \"animal\"\n  owner = \"Cy\"\n",
        "(Kind) *busy = Kind17 {\n  id = 1\n  extra17 = 17\n",
        "(net.Socket) *socket = Socket {\n  port = 8080\n",
        "(Named) *tcpSocket = Socket {\n  state = \"closed\"\n",
    };
    Answers asked = {breakAt("look"), "run", "frame variable noDog", "frame variable zoo[1]"};
    for (const std::string& name : names) {
        asked.push_back("frame variable *" + name);
    }
    const Answers answers = ask(asked);
    EXPECT_EQ(answers[2], "(Dog *) noDog = nullptr");
    EXPECT_TRUE(llvm::StringRef(answers[3]).ends_with(" Puppy")) << answers[3];
    for (size_t i = 0; i < names.size(); ++i) {
        // Then how many hold it, which depends on what else does.
        EXPECT_TRUE(llvm::StringRef(answers[i + 4]).starts_with(objects[i] + "  [refs] = ")) << answers[i + 4];
    }
}

TEST_F(Lldb, ShowsGenericClasses)
{
    ASSERT_NO_FATAL_FAILURE(build("debugGenerics"));
    const Answers answers = ask({breakAt("add"), breakAt("look"), "run", "where", "breakpoint delete 1", "continue", "frame variable *ints", "frame variable *dates", "frame variable *nested",
                                 "frame variable *pair", "frame variable week trip found", "frame variable *above", "frame variable *sized"});
    EXPECT_EQ(answers[3], "Vector of: int32>>add: " + marked("add"));
    auto has = [&](size_t i, const char* text) { EXPECT_NE(answers[i].find(text), std::string::npos) << answers[i]; };
    has(6, "(Vector<int32>) *ints = Vector<int32> {\n  count = 1\n  last = 5\n");
    has(7, "(Vector<other.Date>) *dates = Vector<other.Date> {\n  count = 1\n  last = (day = 3)\n");
    has(8, "(Vector<Vector<int32>>) *nested = Vector<Vector<int32>> {");
    has(9, "key = \"k\"\n  value = 1\n");
    has(10, "(Span<int32>) week = (from = 1, to = 7)\n(Span<other.Date>) trip = (from = (day = 0), to = (day = 0))\n(Found<int32>) found = at: 4");
    has(11, "= Named<int32> {");
    has(11, "name = \"none\"");
    has(12, "(Sized) *sized = Vector<int32> {\n  count = 1\n");
}

// The call that reports a trap never returns, and its frame still shows the line that failed.
TEST_F(Lldb, StopsWhereAProgramTraps)
{
    ASSERT_NO_FATAL_FAILURE(build("debugTraps"));
    expect({{"breakpoint set -n bobContractFailed", any},
            {"run", any},
            {"frame select 1", any},
            {"where", "half: " + marked("trap")},
            {"frame select 2", any},
            {"where", "main " + marked("caller")},
            {"continue", any},
            {"where", "exited 101"}});
    ASSERT_NO_FATAL_FAILURE(build("debugOverflow"));
    const Answers answers = ask({"breakpoint set -n bobRuntimeTrap", "run", "p bobTrapReasonText[(int)$x0]", "frame select 1", "where"});
    EXPECT_NE(answers[2].find("\"integer overflow\""), std::string::npos) << answers[2];
    EXPECT_TRUE(llvm::StringRef(answers[4]).ends_with(" " + marked("overflow"))) << answers[4];
}

// `pick: 1` falls off its end and `pick: 3` returns early. Optimized too, where they are inlined.
TEST_F(Lldb, BreaksInADeferAtEveryExit)
{
    for (int level : {0, 2}) {
        ASSERT_NO_FATAL_FAILURE(build("debugShapes", level));
        expect({{breakAt("defer"), "Breakpoint 1: 2 locations."},
                {"run", any},
                {"where", "pick: " + marked("defer")},
                {"frame variable", "(int32) n = 1"},
                {"continue", any},
                {"where", "pick: " + marked("defer")},
                {"continue", any},
                {"where", "exited 0"}});
    }
}

// Variables aligned past 16 bytes, which codegen/arm64Workarounds.cpp moves. Some frames of `deeper:` have one where its room
// starts, and the others don't.
TEST_F(Lldb, ReadsAlignedVariables)
{
    write("aligned.bob", R"(program aligned, 1.0.0
{
    record Line { @[align: 256] first: int32; second: int32; }
    msg deeper: (n: int32) -> int32 {
        line := Line first: n second: n + 10;
        wide := real32x8 all: 2.5;
        if n = 0 {
            return line.second - 10;   # at: look
        }
        return (self deeper: n - 1) + line.first - n;
    }
    msg main -> int32 { return self deeper: 7; }
}
)");
    ASSERT_NO_FATAL_FAILURE(build("aligned"));
    std::vector<std::pair<std::string, std::string>> asked = {{breakAt("look"), any}, {"run", any}};
    for (int i = 0; i < 8; ++i) {
        asked.push_back({"frame select " + std::to_string(i), any});
        asked.push_back({"frame variable line", "(Line) line = (first = " + std::to_string(i) + ", second = " + std::to_string(i + 10) + ")"});
        asked.push_back({"frame variable wide[7]", "(real32) wide[7] = 2.5"});
    }
    expect(asked);
}

// A module's archive carries its debug info into the program's bundle, and --make passes -g on.
TEST_F(Lldb, Modules)
{
    for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
        ASSERT_FALSE(llvm::sys::fs::copy_file(std::string(BOB_TEST_PROGRAMS_DIR) + "/modules/" + name, workPath(name)));
    }
    ASSERT_NO_FATAL_FAILURE(build("app", 0, [](bob::driver::DriverOptions& options) {
        options.make = true;
        options.jobs = 1;
    }));
    const Answers answers = ask({"breakpoint set -n manhattan:to:", "breakpoint set -n Square>>area", "run", "stack", "frame variable", "breakpoint delete 1", "continue", "stack", "frame variable *self"});
    EXPECT_TRUE(llvm::StringRef(answers[3]).starts_with("manhattan:to:|main:|bobMain")) << answers[3];
    EXPECT_EQ(answers[4], "(geometry.Point) a = (x = -2, y = 5)\n(geometry.Point) b = (x = 0, y = 0)");
    EXPECT_TRUE(llvm::StringRef(answers[7]).starts_with("Square>>area|")) << answers[7];
    EXPECT_NE(answers[8].find("(geometry.Square) *self = Square {"), std::string::npos) << answers[8];
    // From the command line tools, as lldb is. It ends with 1 when it finds a fault.
    if (llvm::ErrorOr<std::string> dwarfdump = llvm::sys::findProgramByName("dwarfdump")) {
        EXPECT_EQ(llvm::sys::ExecuteAndWait(*dwarfdump, {*dwarfdump, "--verify", "--quiet", workPath("app.dSYM")}), 0);
    }
}

// A bob library has a bundle of its own. An object of the program's class is shown as that in the library too.
TEST_F(Lldb, BobLibraries)
{
    write("shapes.bob", "lib shapes, 1.0.0\n{\n    interface {\n        @[open] class Shape { public { name: string := \"shape\"; } @[open] msg area -> int32 { return 0; } }\n"
                        "        msg measure: (s: Shape) -> int32 {\n            return s area;   # at: measure\n        }\n    }\n}\n");
    write("app.bob", "program app, 1.0.0\nimport shapes;\n{\n    class Square inherits Shape { public { side: int32; } @[override] msg area -> int32 { return side * side; } }\n"
                     "    msg main -> int32 { s := Square side: 3; return (shapes measure: s) - 9; }\n}\n");
    ASSERT_NO_FATAL_FAILURE(build("shapes", 0, [&](bob::driver::DriverOptions& options) {
        options.dll = true;
        options.bobDll = true;
        options.outputPath = workPath("libshapes.dylib");
    }));
    const std::string measure = breakAt("measure");
    const std::string line = marked("measure");
    ASSERT_NO_FATAL_FAILURE(build("app"));
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("libshapes.dylib.dSYM/Contents/Resources/Python/libshapes.py")));
    const Answers answers = ask({measure, "run", "where", "stack", "frame variable *s", "continue", "where"});
    EXPECT_EQ(answers[2], "measure: " + line);
    EXPECT_TRUE(llvm::StringRef(answers[3]).starts_with("measure:|main|bobMain")) << answers[3];
    EXPECT_NE(answers[4].find("= Square {\n  name = \"shape\"\n  side = 3\n"), std::string::npos) << answers[4];
    EXPECT_EQ(answers[6], "exited 0");
}

TEST_F(Lldb, OnlyWithTheOption)
{
    ASSERT_NO_FATAL_FAILURE(build("debugShapes", 0, [](bob::driver::DriverOptions& options) { options.debugInfo = false; }));
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("debugShapes.dSYM")));
    ASSERT_NO_FATAL_FAILURE(build("debugShapes"));
    EXPECT_TRUE(llvm::sys::fs::exists(workPath("debugShapes.dSYM/Contents/Resources/Python/debugShapes.py")));
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("debugShapes.natvis")));
}
