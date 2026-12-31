#include "ast/ast.h"
#include "bob/tooling/workspace.h"
#include "builtinMessages.h"
#include "query.h"
#include "repair.h"
#include "workspaceImpl.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// Workspace::complete while a statement is being typed (docs/tooling.md), and the built-in messages it offers.
namespace {

using bob::tooling::Completions;
using bob::tooling::Position;
using bob::tooling::Workspace;
using bob::tooling::WorkspaceInternals;
using Names = std::vector<std::string>;

const std::string kPath = "C:/bobToolingNowhere/p.bob";

// `text` with the caret where it has a `|`.
struct Typed {
    std::string text;
    Position caret{1, 1};
};

Typed typed(std::string text)
{
    Typed result;
    const size_t at = text.find('|');
    EXPECT_NE(at, std::string::npos) << text;
    for (size_t i = 0; i < at; ++i) {
        if (text[i] == '\n') {
            ++result.caret.line;
            result.caret.column = 1;
        }
        else {
            ++result.caret.column;
        }
    }
    text.erase(at, 1);
    result.text = std::move(text);
    return result;
}

Completions completionsAt(const std::string& marked, const std::string& profile = "")
{
    const Typed at = typed(marked);
    Workspace workspace;
    bob::tooling::Options options;
    options.profile = profile;
    workspace.open(kPath, at.text, 1, options);
    return workspace.complete(kPath, at.caret);
}

Names namesOf(const Completions& completions)
{
    Names result;
    for (const bob::tooling::Completion& item : completions.items) {
        result.push_back(item.name);
    }
    return result;
}

bool has(const Completions& completions, const std::string& name)
{
    const Names names = namesOf(completions);
    return std::find(names.begin(), names.end(), name) != names.end();
}

// The demo of the proposal's §4.4, with `line` typed before `return 0;`.
std::string demo(const std::string& line, const std::string& more = "")
{
    return "program p\n"
           "{\n"
           "    enum Color { red; green; blue; }\n"
           "    class Canvas\n"
           "    {\n"
           "        public { width: int64 := 1; }\n"
           "        msg areaOf: (n: int64) -> int64 { return n; }\n"
           "        msg summary -> string { return \"\"; }\n"
           "    }\n"
           "    msg main: (args: array) -> int32\n"
           "    {\n"
           "        canvas: Canvas;\n"
           "        " + line + "\n"
           "        return 0;\n"
           "    }\n" + more +
           "    class Later { msg after -> int32 { return 1; } }\n"
           "}\n";
}

const Names kCanvas{"areaOf:", "copy", "summary"};
const Names kConsole{"error:", "print:", "printLine:", "readLine", "trace", "writeTrace"};

TEST(Completion, WithAndWithoutTheSemicolon)
{
    for (const std::string end : {"", ";"}) {
        EXPECT_EQ(namesOf(completionsAt(demo("canvas |" + end))), kCanvas) << end;
        EXPECT_EQ(namesOf(completionsAt(demo("Color |" + end))), Names({"blue", "green", "red"})) << end;
        EXPECT_EQ(namesOf(completionsAt(demo("can|" + end))), Names({"canvas"})) << end;
        const Completions console = completionsAt(demo("Console |" + end));
        EXPECT_EQ(namesOf(console), kConsole) << end;
        EXPECT_EQ(console.receiver, "Console");
        EXPECT_EQ(namesOf(completionsAt(demo("Con|" + end))), Names({"Console"})) << end;
    }
}

TEST(Completion, Executors)
{
    const std::string executors = "    @[executor] ui;\n    namespace deep { @[executor] files; }\n";
    const Names messages{"assume:", "run:", "run:wakeWith:", "runPending", "runUntilStopped", "stop"};
    EXPECT_EQ(namesOf(completionsAt(demo("ui |", executors))), messages);
    EXPECT_EQ(namesOf(completionsAt(demo("deep.files |;", executors))), messages);
    EXPECT_EQ(completionsAt(demo("ui |", executors)).receiver, "executor");
}

TEST(Completion, InheritedClassSideMessages)
{
    const std::string pets = "    class Animal { @[static] msg kind -> int32 { return 1; } @[static] msg named: (n: string) -> Self { return self title: n; }\n"
                             "        @[static, extern: \"C\"] msg abs: (n: int32) -> int32; public { title: string; } }\n"
                             "    class Dog inherits Animal { @[static] msg bark { } @[static, override] msg kind -> int32 { return 2; } }\n";
    EXPECT_EQ(namesOf(completionsAt(demo("Dog |", pets))), Names({"bark", "kind", "named:"}));
    // A class value has these, then what every class understands.
    const Completions value = completionsAt(demo("c := Dog;\nc |", pets));
    EXPECT_EQ(value.receiver, "Class of: Dog");
    EXPECT_TRUE(has(value, "bark") && has(value, "kind") && has(value, "named:") && has(value, "superclass"));
    EXPECT_FALSE(has(value, "abs:") || has(value, "title"));
}

TEST(Completion, PrivateMessagesWhereTheyCanBeSent)
{
    const auto pets = [](const std::string& animal, const std::string& dog) {
        return "    class Animal { private { msg key -> int32 { return 1; } @[static] msg seed -> int32 { return 1; } } msg walk { }\n"
               "        msg f: (o: Animal) { " + animal + " } }\n"
               "    class Dog inherits Animal { msg g: (o: Animal) { " + dog + " } }\n";
    };
    EXPECT_TRUE(has(completionsAt(demo("", pets("self |", ""))), "key"));
    EXPECT_TRUE(has(completionsAt(demo("", pets("o |", ""))), "key"));
    EXPECT_TRUE(has(completionsAt(demo("", pets("", "self |"))), "key"));
    EXPECT_TRUE(has(completionsAt(demo("", pets("", "Animal |"))), "seed"));
    const Completions other = completionsAt(demo("", pets("", "o |")));
    EXPECT_TRUE(has(other, "walk") && !has(other, "key"));
    EXPECT_FALSE(has(completionsAt(demo("a: Animal;\na |", pets("", ""))), "key"));
    EXPECT_FALSE(has(completionsAt(demo("Animal |", pets("", ""))), "seed"));
}

TEST(Completion, WhatSupportsProved)
{
    const std::string pets = "    @[protocol] class Barker { msg bark; }\n    @[protocol] class Loud inherits Barker { msg shout; }\n"
                             "    class Animal { public { title: string := \"\"; } msg walk { } }\n    class Dog inherits Animal implements Loud { msg bark { } msg shout { } }\n"
                             "    class Cat inherits Animal { msg purr { } }\n";
    const Completions loud = completionsAt(demo("p: Animal;\nif p supports: Loud { p | }", pets));
    EXPECT_TRUE(has(loud, "bark") && has(loud, "shout") && has(loud, "walk")) << loud.receiver;
    const Completions cat = completionsAt(demo("p: Animal;\nif p supports: Cat { p | }", pets));
    EXPECT_EQ(cat.receiver, "Cat");
    EXPECT_TRUE(has(cat, "purr") && has(cat, "walk"));
    const Completions entry = completionsAt(demo("p: Animal;\ncase p of { Cat: { p | } } else { }", pets));
    EXPECT_TRUE(has(entry, "purr") && has(entry, "walk"));
    EXPECT_TRUE(has(completionsAt(demo("p: Animal;\ncase p of { Loud: { [l] l | } } else { }", pets)), "shout"));
    EXPECT_FALSE(has(completionsAt(demo("p: Animal;\nif p supports: Cat { }\np |", pets)), "purr"));
}

TEST(Completion, WhereverTheStatementStops)
{
    const char* lines[] = {
        "canvas |",
        "x := canvas |",
        "Console printLine: canvas |",
        "Console printLine: canvas |;",
        "Console printLine: (canvas |",
        "Console printLine: (canvas |);",
        "Console printLine: (canvas |)",
        "n := (1 + (canvas |",
        "n := [1, canvas |",
        "n := 2 + canvas |",
        "Console printLine: \"width \\(canvas |",
        "Console printLine: \"width \\(canvas |)\";",
        "return canvas |",
        "n: int64 := canvas |",
        "(1 = 1) ifTrue: { canvas |",
        "(1 = 1) ifTrue: { canvas | };",
        "(1 = 1) ifTrue: { canvas | }",
        "(1 = 1) ifTrue: {\n            canvas |\n        };",
        "(1 = 1) ifTrue: {\n            canvas |\n",
        "(1 = 1) ifTrue: { 1 to: 3 do: { [i] canvas |",
        "if canvas |",
        "if (canvas |) { }",
        "while canvas |",
        "for x in canvas |",
        "if 1 = 1 { canvas |",
        "if 1 = 1 {\n            canvas |\n        }",
        "canvas areaOf: canvas |",
        "canvas | # what is it",
        "(canvas) |",
        "( (canvas) ) |;",
        "canvas areaOf: (canvas) |",
    };
    for (const char* line : lines) {
        const Completions found = completionsAt(demo(line));
        EXPECT_EQ(namesOf(found), kCanvas) << line;
        EXPECT_EQ(found.receiver, "Canvas") << line;
    }
    EXPECT_EQ(completionsAt(demo("(1 + canvas width) |")).receiver, "int64");
    EXPECT_EQ(namesOf(completionsAt(demo("canvas a|"))), Names({"areaOf:"}));
    EXPECT_EQ(namesOf(completionsAt(demo("canvas a|re"))), Names({"areaOf:"}));
    // The last line of a message, with nothing after it.
    EXPECT_EQ(namesOf(completionsAt("program p\n{\n    msg main: (args: array) -> int32\n    {\n        Console |\n    }\n}\n")), kConsole);
    EXPECT_EQ(namesOf(completionsAt("program p\n{\n    msg main: (args: array) -> int32\n    {\n        Console |")), kConsole);
}

TEST(Completion, NamesWhereAnExpressionIsMissing)
{
    for (const char* line : {"|", "x := |", "x := |;", "Console printLine: |", "Console printLine: (|", "return |", "n := 1 + |", "if |",
                             "(1 = 1) ifTrue: { |", "canvas areaOf: |;"}) {
        const Completions found = completionsAt(demo(line));
        EXPECT_TRUE(found.receiver.empty()) << line;
        for (const char* name : {"canvas", "args", "Canvas", "Later", "Color", "Console", "string"}) {
            EXPECT_TRUE(has(found, name)) << line << ": " << name;
        }
    }
    EXPECT_TRUE(has(completionsAt(demo("t := { return 1; } |")), "start"));
    EXPECT_FALSE(has(completionsAt(demo("b := { return 1; }; b |")), "start"));
    EXPECT_TRUE(has(completionsAt(demo("n := Thread current |")), "duplicateNativeHandle"));
    EXPECT_FALSE(has(completionsAt(demo("home := Thread current; home |")), "duplicateNativeHandle"));
    EXPECT_TRUE(has(completionsAt(demo("(1 = 1) ifTrue: { inner := 1; in|")), "inner"));
}

TEST(Completion, WithSyntaxErrorsElsewhere)
{
    const char* broken[] = {
        "    msg other -> int32 { return (1; }\n",
        "    msg other -> int32 { a := 1 b := 2; return 1; }\n",
        "    msg other: (a int32) -> int32 { return 1; }\n",
        "    class Half { width int32; msg go { } }\n",
        "    msg other -> int32 { x ifTrue: { return 1; \n",
        "    } }\n",
        "    msg other { Console printLine: \"open; }\n",
    };
    for (const char* member : broken) {
        EXPECT_EQ(namesOf(completionsAt(demo("canvas |", member))), kCanvas) << member;
        EXPECT_EQ(namesOf(completionsAt(demo("can|", member))), Names({"canvas"})) << member;
    }
    // Before the caret too: an earlier statement without its `;`, and one that can't be read.
    EXPECT_EQ(namesOf(completionsAt(demo("n: int32 := 1\n        k: int32 := 2;\n        canvas |"))), kCanvas);
    EXPECT_EQ(namesOf(completionsAt(demo("n := (1 + ;\n        canvas |"))), kCanvas);
}

TEST(Completion, NothingInAStringOrAComment)
{
    EXPECT_TRUE(completionsAt(demo("Console printLine: \"can|")).items.empty());
    EXPECT_TRUE(completionsAt(demo("x := ( # can|")).items.empty());
}

TEST(Completion, LeavesNoTrace)
{
    const Typed at = typed(demo("Console printLine: canvas |"));
    Workspace workspace;
    workspace.open(kPath, at.text, 7);
    const auto state = [&] {
        std::ostringstream out;
        out << workspace.version(kPath) << workspace.hasSyntaxError(kPath);
        for (const auto& problem : workspace.diagnostics(kPath)) {
            out << '\n' << problem.code << ' ' << problem.message << ' ' << problem.range.offset << ' ' << problem.range.endOffset;
        }
        for (const auto& c : workspace.classes(kPath)) {
            out << '\n' << c.name;
        }
        return out.str();
    };
    const std::string before = state();
    EXPECT_EQ(namesOf(workspace.complete(kPath, at.caret)), kCanvas);
    EXPECT_EQ(state(), before);

    Workspace fresh;
    fresh.open(kPath, at.text, 7);
    EXPECT_EQ(namesOf(fresh.complete(kPath, at.caret)), kCanvas);
    workspace = std::move(fresh);
    EXPECT_EQ(state(), before);
}

TEST(Completion, TypingAWordAnalyzesOneCopy)
{
    Workspace workspace;
    int copies = 0;
    std::string word;
    workspace.open(kPath, typed(demo("canvas |")).text, 1);
    WorkspaceInternals::of(workspace).onAnalyze_ = [&](const std::string&) { ++copies; };
    for (const char* line : {"canvas |", "canvas a|", "canvas ar|", "canvas are|"}) {
        const Typed at = typed(demo(line));
        workspace.change(kPath, at.text, 2);
        EXPECT_TRUE(has(workspace.complete(kPath, at.caret), "areaOf:")) << line;
    }
    // Each text's own analysis (its parse, as it has a syntax error) and the one copy.
    EXPECT_EQ(copies, 4 + 1);
}

TEST(Completion, SeesAChangeOfWhatItImports)
{
    const std::string shapes = "C:/bobToolingNowhere/shapes.bob";
    const auto module = [](const std::string& message) {
        return "module shapes, 1.0.0\n{\n    interface { class Shape { msg " + message + " -> int32; } }\n    class Shape { msg " + message +
               " -> int32 { return 1; } }\n}\n";
    };
    const Typed at = typed("program p\nimport shapes, 1.0.0;\n{\n    msg main: (args: array) -> int32\n    {\n        s: Shape;\n        s |\n"
                           "        return 0;\n    }\n}\n");
    Workspace workspace;
    workspace.open(shapes, module("sides"), 1);
    workspace.open(kPath, at.text, 1);
    const Completions first = workspace.complete(kPath, at.caret);
    ASSERT_TRUE(has(first, "sides")) << (workspace.diagnostics(shapes).empty() ? "" : workspace.diagnostics(shapes)[0].message);
    workspace.change(shapes, module("corners"), 2);
    const Completions second = workspace.complete(kPath, at.caret);
    EXPECT_TRUE(has(second, "corners"));
    EXPECT_FALSE(has(second, "sides"));
}

TEST(Completion, BuiltInMessagesSayTheirTypes)
{
    const auto detail = [](const std::string& line, const std::string& name) {
        for (const auto& item : completionsAt(demo(line)).items) {
            if (item.name == name) {
                return item.detail;
            }
        }
        return std::string("not offered");
    };
    EXPECT_EQ(detail("Console |", "readLine"), "Console>>readLine -> string?");
    EXPECT_EQ(detail("Console |", "print:"), "Console>>print:");
    EXPECT_EQ(detail("a := [1, 2]; a |", "first").substr(0, 9), "array of:");
    EXPECT_EQ(detail("5 |", "seconds"), "int32>>seconds -> Duration");
    EXPECT_EQ(detail("5 |", "min:"), "int32>>min: -> int32");
    EXPECT_EQ(detail("5 |", "shl"), "int32>>shl -> int32");
    EXPECT_EQ(detail("true |", "isFalse"), "bool>>isFalse -> bool");
    EXPECT_EQ(detail("char |", "fromValue:"), "char>>fromValue: -> char?");
    EXPECT_EQ(detail("\"a\" |", "split:"), "string>>split: -> array of: string");
    EXPECT_EQ(detail("canvas width |", "asInt32"), "int64>>asInt32 -> int32");
}

TEST(Completion, OnlyWhatTheProgramCanUse)
{
    EXPECT_TRUE(has(completionsAt(demo("Library |")), "load:"));
    EXPECT_FALSE(has(completionsAt(demo("Library |")), "loadImage:"));
    EXPECT_TRUE(has(completionsAt(demo("|")), "File"));
    EXPECT_FALSE(has(completionsAt(demo("|")), "Interrupts"));
    EXPECT_TRUE(has(completionsAt(demo("|"), "freestanding"), "Interrupts"));
    EXPECT_FALSE(has(completionsAt(demo("|"), "freestanding"), "File"));
}

TEST(Completion, LockedFieldsOfferTheirOwnMessages)
{
    const std::string text = "program p\n{\n    class Stats\n    {\n        private { @[atomic] hits: int64; @[mutex] names: array of: string; }\n"
                             "        msg go { LINE }\n    }\n    msg main: (args: array) -> int32 { return 0; }\n}\n";
    const auto at = [&](const std::string& line) {
        std::string with = text;
        with.replace(with.find("LINE"), 4, line);
        return namesOf(completionsAt(with));
    };
    EXPECT_EQ(at("hits |"), Names({"add:", "compare:swap:", "exchange:", "subtract:"}));
    EXPECT_EQ(at("names |"), Names({"use:", "waitUntil:then:"}));
}

// Every prefix of a real program, completed at its end.
class HalfTyped : public testing::TestWithParam<const char*> {};

TEST_P(HalfTyped, NeverThrows)
{
    const char* name = GetParam();
    const std::filesystem::path path = std::filesystem::path(BOB_TEST_PROGRAMS_DIR) / "run" / name;
    std::ifstream in(path, std::ios::binary);
    std::ostringstream read;
    read << in.rdbuf();
    const std::string text = read.str().substr(0, 2500);
    ASSERT_FALSE(text.empty()) << path;
    Workspace workspace;
    workspace.open(kPath, "", 1);
    Position caret{1, 1};
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n') {
            ++caret.line;
            caret.column = 1;
        }
        else if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
            ++caret.column;
        }
        workspace.change(kPath, text.substr(0, i + 1), static_cast<int64_t>(i));
        ASSERT_NO_THROW(workspace.complete(kPath, caret)) << name << " at " << i;
    }
}

INSTANTIATE_TEST_SUITE_P(Completion, HalfTyped, testing::Values("classes.bob", "payloadEnums.bob", "strings.bob"));

// A receiver of each kind the table has, and what makes a message to it whole.
struct Sample {
    std::string setup;
    std::string receiver;
    std::map<std::string, std::string> sends;   // selector -> the whole statement, where the arguments below don't do
    bool freestanding = false;
    std::string after;   // closes what `setup` opened
};

std::string argumentFor(const std::string& type)
{
    static const std::map<std::string, std::string> known{
        {"string", "\"a\""}, {"bytes", "\"a\""}, {"block", "{ }"}, {"bool", "true"}, {"real64", "1.0"}, {"real32", "1.0"},
        {"FileMode", "FileMode read"}, {"TaskPool", "(TaskPool threads: 1)"}, {"Duration", "(1 seconds)"},
        {"array of: string", "[\"a\"]"}, {"array of: uint8", "[1, 2]"}, {"slice of: uint8", "buffer"}, {"slice of: uint16", "units"},
        {"real64x2", "(real64x2 all: 1.0)"}, {"real64x4", "(real64x4 all: 1.0)"}, {"real32x4", "(real32x4 all: 1.0)"},
        {"real32x8", "(real32x8 all: 1.0)"}, {"pointer to: uint8", "bytes"}, {"pointer to: uint16", "wide"}, {"type", "uint8"},
        {"Color", "Color red"}, {"Class", "(Canvas class)"}, {"protocol", "Plugin"}, {"Meters", "(Meters fromValue: 1)"}, {"ThreadOptions", "(ThreadOptions name: \"a\")"}, {"Digit", "digit"}};
    const auto found = known.find(type);
    return found != known.end() ? found->second : "1";
}

const char* const kSampleTypes =
    "    enum Color { red; green; blue; }\n    enum Shape { none; round: int32; }\n    type Meters := int64;\n    type Digit := 0 to: 9;\n"
    "    type Warm := Color red to: Color green;\n    type Handle := opaque;\n"
    "    @[protocol] class Plugin { msg go; }\n    @[reflect: invoke] class Canvas { public { width: int64 := 1; } msg go { } }\n";

const char* const kSampleLocals =
    "        buffer: array of: uint8 by: [0 to: 3];\n        units: array of: uint16 by: [0 to: 3];\n        digit: Digit := 1;\n"
    "        canvas: Canvas;\n        u8: uint8 := 1;\n        u16: uint16 := 1;\n        bytes := u8 address;\n        wide := u16 address;\n";

std::string sampleText(const Sample& sample, const std::string& statement)
{
    const std::string main = sample.freestanding ? "    @[extern: \"C\"] msg start: (n: int32) -> int32\n" : "    msg main: (args: array) reflector: (reflector: Reflector) -> int32\n";
    return "program p\n{\n" + std::string(sample.freestanding ? "" : "    @[executor] ui;\n") + kSampleTypes + "    unsafe msg check\n    {\n" + kSampleLocals + "        " + sample.setup + "\n" +
           "            " + statement + sample.after + "\n        error { [e] }\n    }\n" + main + "    {\n        return 0;\n    }\n}\n";
}

std::vector<Sample> samples()
{
    const std::map<std::string, std::string> loop{{"do:", "r do: { [e] };"}};
    return {
        {"", "Console"},
        {"", "Clock", {{"nanosecondsToRun:", "Clock nanosecondsToRun: { digit := 2; };"}}},
        {"", "Thread"},
        {"r := Thread current;", "r",
         {{"nativeHandle", "h := Thread current nativeHandle;"}, {"duplicateNativeHandle", "h := Thread current duplicateNativeHandle;"},
          {"to:do:", "r to: r do: { [i] };"}, {"asPort", "q: port of: uint8 := r asPort;"},
          {"asPointer", "q: pointer to: int8 := r asPointer;"}}},
        {"r := Thread current duplicateNativeHandle;", "r"},
        {"", "File"},
        {"r := File open: \"a\" mode: FileMode read;", "r"},
        {"", "Library"},
        {"", "Library", {{"loadImage:", "b := Library loadImage: (bytes slice: 1);"}}, true},
        {"r := Library load: \"a\";", "r"},
        {"", "Tasks", {{"run:", "Tasks run: { [group] };"}, {"run:on:", "Tasks run: { [group] } on: (TaskPool threads: 1);"}}},
        {"Tasks run: { [r]", "r", {}, false, " };"},
        {"", "ui",
         {{"run:", "ui run: { };"}, {"run:wakeWith:", "ui run: { } wakeWith: { };"}, {"runUntilStopped", "ui run: { ui runUntilStopped; };"},
          {"runPending", "ui run: { more := ui runPending; };"}}},
        {"", "TaskPool"},
        {"r := TaskPool threads: 1;", "r"},
        {"r := { return 1; } start;", "r", {{"wait:ifTimedOut:", "r wait: (1 seconds) ifTimedOut: { return 0; };"}}},
        {"", "Semaphore"},
        {"r := Semaphore count: 1;", "r"},
        {"", "Interrupts", {}, true},
        {"", "Cpu"},
        {"", "Target"},
        {"r: port of: uint8 := unsafe (0x3F8 asPort);", "r", {{"asPort", "q: port of: uint16 := r asPort;"}}},
        {"r := u8 address;", "r", {{"asPointer", "q: pointer to: int8 := r asPointer;"}}},
        {"r := unsafe (bytes slice: 1);", "r"},
        {"", "string"},
        {"r := \"a\";", "r"},
        {"r := \"a\";", "r bytes", {{"do:", "r bytes do: { [e] };"}}},
        {"r := \"a\";", "r codepoints", {{"do:", "r codepoints do: { [e] };"}}},
        {"", "char"},
        {"r := 'a';", "r"},
        {"r := [1, 2];", "r", loop},
        {"r: array of: int32 by: [0 to: 3];", "r", loop},
        {"r: dictionary of: int32;", "r",
         {{"do:", "r do: { [e] };"}, {"keysDo:", "r keysDo: { [k] };"}, {"keysAndValuesDo:", "r keysAndValuesDo: { [k, v] };"},
          {"at:ifAbsent:", "r at: \"a\" ifAbsent: { return 1; };"}}},
        {"r: set of: int32;", "r", loop},
        {"r: set of: Color;", "r"},
        {"", "(set of: Color)"},
        {"", "Color", {{"do:", "Color do: { [e] };"}}},
        {"", "Warm", {{"do:", "Warm do: { [e] };"}}},
        {"", "Shape"},
        {"", "Digit", {{"do:", "Digit do: { [e] };"}}},
        {"r := Color red;", "r"},
        {"r := Shape none;", "r", {{"is:", "r is: Shape round;"}}},
        {"", "Meters"},
        {"r := Meters fromValue: 1;", "r", {{"to:do:", "r to: r do: { [i] };"}, {"asPort", "q: port of: uint8 := r asPort;"}}},
        {"", "Handle", {{"fromValue:", "h := Handle fromValue: 1;"}}},
        {"r := 1 seconds;", "r", {{"to:do:", "r to: r do: { [i] };"}, {"asPort", "q: port of: uint8 := r asPort;"}}},
        {"r := 1;", "r", {{"to:do:", "r to: 3 do: { [i] };"}, {"asPort", "q: port of: uint8 := r asPort;"}}},
        {"r: uint64 := 1;", "r",
         {{"to:do:", "r to: 3 do: { [i] };"}, {"asPort", "q: port of: uint8 := r asPort;"}, {"asPointer", "q: pointer to: int8 := r asPointer;"}}},
        {"r := digit;", "r", {{"to:do:", "r to: 3 do: { [i] };"}, {"asPort", "q: port of: uint8 := r asPort;"}}},
        {"r: real64 := 1.0;", "r"},
        {"r := true;", "r"},
        {"", "real64x2"},
        {"", "real64x4"},
        {"", "real32x4"},
        {"", "real32x8"},
        {"r := real64x2 all: 1.0;", "r"},
        {"r := real64x4 all: 1.0;", "r"},
        {"r := real32x4 all: 1.0;", "r"},
        {"r := real32x8 all: 1.0;", "r"},
        {"r: int32? := nil;", "r",
         {{"ifNil:", "r ifNil: { };"},
          {"ifNotNil:", "r ifNotNil: { [v] };"},
          {"ifNil:ifNotNil:", "r ifNil: { } ifNotNil: { [v] };"},
          {"ifNotNil:ifNil:", "r ifNotNil: { [v] } ifNil: { };"}}},
        {"r := { return 1; };", "r", {{"start", "{ return 1; } start;"}, {"startOnNewThread", "{ return 1; } startOnNewThread;"},
          {"startOnNewThread:", "{ return 1; } startOnNewThread: (ThreadOptions name: \"a\");"}}},
        {"r := { [a: int32] return a; };", "r"},
        {"", "Class"},
        {"r := canvas class;", "r",
         {{"new", "q: Canvas := r new;"}, {"get:of:", "q: int64 := r get: \"width\" of: canvas;"}, {"set:of:to:", "r set: \"width\" of: canvas to: 1;"},
          {"perform:on:", "r perform: \"go\" on: canvas;"}}},
        {"", "compiler", {{"error:", ""}, {"warning:", ""}, {"note:", ""}}},   // only in compile-time code: tests/semanticTests.cpp
    };
}

TEST(BuiltinMessages, TheAnalyzerAcceptsEveryOne)
{
    using namespace bob;
    std::set<const sema::BuiltinMessages*> met;
    for (const Sample& sample : samples()) {
        sema::AnalyzeOptions options;
        options.freestanding = sample.freestanding;
        const auto analyze = [&](const std::string& statement) {
            return query::Session::analyzeSource(sampleText(sample, statement), kPath, options);
        };
        const std::string label = sample.setup + " " + sample.receiver;
        const std::string statement = sample.receiver + ";";
        const std::shared_ptr<query::Session> session = analyze(statement);
        const std::string text(session->file().text());
        uint32_t end = static_cast<uint32_t>(text.find("            " + statement) + 12 + sample.receiver.size());
        end -= sample.receiver.back() == ')' ? 1 : 0;   // parentheses aren't in the tree
        const sema::Type* type = nullptr;
        for (const ast::Node* node = ast::findInnermostNode(const_cast<ast::Unit*>(session->unit()), end - 1);
             node != nullptr && node->range.end == end; node = node->parent) {
            const auto found = session->model().expressionTypes.find(node->id);
            type = found != session->model().expressionTypes.end() ? found->second : type;
        }
        if (sample.receiver == "compiler") {
            for (const sema::BuiltinMessages& group : sema::builtinMessageTable()) {
                if (std::string(group.name) == "compiler") {
                    met.insert(&group);
                }
            }
            continue;
        }
        if (type == nullptr || type->kind == sema::TypeKind::error) {
            ADD_FAILURE() << label << '\n' << session->diagnostics().format(session->file());
            continue;
        }
        const bool classSide = type->kind == sema::TypeKind::meta;
        const sema::Type* instance = sema::canonical(classSide ? type->instance : type);
        for (const sema::BuiltinMessages& group : sema::builtinMessageTable()) {
            if (group.classSide == classSide && group.isReceiver(instance)) {
                met.insert(&group);
            }
        }
        for (const sema::BuiltinMessage* message : sema::builtinMessagesOf(type)) {
            if (message->hosting != sema::Hosting::any && (message->hosting == sema::Hosting::freestanding) != sample.freestanding) {
                continue;
            }
            const std::string selector = message->selector;
            const std::vector<std::string> parameters = sema::parameterTypes(*message, type);
            EXPECT_EQ(parameters.size(), static_cast<size_t>(std::count(selector.begin(), selector.end(), ':'))) << label << ' ' << selector;
            std::string send = sample.receiver;
            size_t part = 0;
            for (const std::string& parameter : parameters) {
                const size_t colon = selector.find(':', part);
                const bool setter = selector.size() > colon + 1 && selector[colon + 1] == '=';
                send += " " + selector.substr(part, colon - part) + (setter ? " := " : ": ") + argumentFor(parameter);
                part = colon + 1;
            }
            send += parameters.empty() ? " " + selector + ";" : ";";
            const auto whole = sample.sends.find(selector);
            const std::shared_ptr<query::Session> sent = analyze(whole != sample.sends.end() ? whole->second : send);
            EXPECT_EQ(sent->diagnostics().errorCount(), 0u) << label << ' ' << selector << '\n' << sent->diagnostics().format(sent->file());
        }
    }
    for (const sema::BuiltinMessages& group : sema::builtinMessageTable()) {
        EXPECT_EQ(met.count(&group), 1u) << "no sample is a '" << group.name << "'" << (group.classSide ? " class side" : "");
    }
}

}
