#include "driver/driver.h"
#include "import/headerImporter.h"

#include <gtest/gtest.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <fstream>
#include <string>

using bob::import::ImportManifest;
using bob::import::ImportResult;

namespace {

std::string programsDir()
{
    return std::string(BOB_TEST_PROGRAMS_DIR);
}

class Import : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobImport", workDir_)); }
    void TearDown() override { llvm::sys::fs::remove_directories(workDir_); }

    std::string path(const std::string& name) const
    {
        llvm::SmallString<260> full(workDir_);
        llvm::sys::path::append(full, name);
        return std::string(full);
    }

    void write(const std::string& name, const std::string& text) const
    {
        std::ofstream out(path(name), std::ios::binary);
        out << text;
    }

    int build(const std::string& name, std::string& output, std::vector<std::string> linkInputs = {}) const
    {
        bob::driver::DriverOptions options;
        options.inputPath = path(name);
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.linkInputs = std::move(linkInputs);
        output.clear();
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    }

    llvm::SmallString<260> workDir_;
};

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

std::string joined(const std::vector<std::string>& lines)
{
    std::string text;
    for (const std::string& line : lines) {
        text += line + "\n";
    }
    return text;
}

}

TEST(ImportManifest, ParsesDirectivesAndReportsProblems)
{
    std::vector<bob::import::ManifestProblem> problems;
    ImportManifest manifest = bob::import::parseManifest("# bindings\nmodule win32, 2.1.0\nheader windows.h\ndefine UNICODE\n"
                                                         "argument -IC:/include\nlibrary user32\n    function CreateWindowExW\n"
                                                         "    function Get*\nconstant WM_*\ntype RECT\nrawStrings Load*\n",
                                                         problems);
    EXPECT_TRUE(problems.empty());
    EXPECT_EQ(manifest.module, "win32");
    EXPECT_EQ(manifest.version, "2.1.0");
    ASSERT_EQ(manifest.libraries.size(), 1u);
    EXPECT_EQ(manifest.libraries[0].name, "user32");
    EXPECT_EQ(manifest.libraries[0].functions.size(), 2u);
    EXPECT_EQ(manifest.defines, std::vector<std::string>{"UNICODE"});
    EXPECT_EQ(manifest.arguments, std::vector<std::string>{"-IC:/include"});
    EXPECT_EQ(manifest.constants, std::vector<std::string>{"WM_*"});
    EXPECT_EQ(manifest.types, std::vector<std::string>{"RECT"});
    EXPECT_EQ(manifest.rawStrings, std::vector<std::string>{"Load*"});

    bob::import::parseManifest("function Early\nfrobnicate x\nheader\n", problems);
    ASSERT_EQ(problems.size(), 5u);
    EXPECT_EQ(problems[0].line, 1);
    EXPECT_TRUE(has(problems[0].message, "before any 'library'"));
    EXPECT_TRUE(has(problems[1].message, "unknown directive 'frobnicate'"));
    EXPECT_TRUE(has(problems[2].message, "'header' needs a value"));
    EXPECT_TRUE(has(problems[3].message, "no 'module"));
    EXPECT_TRUE(has(problems[4].message, "no 'header'"));
}

TEST(ImportManifest, PatternsMatchWithStars)
{
    EXPECT_TRUE(bob::import::matchesPattern("WM_*", "WM_PAINT"));
    EXPECT_TRUE(bob::import::matchesPattern("*Window*", "CreateWindowExW"));
    EXPECT_TRUE(bob::import::matchesPattern("RECT", "RECT"));
    EXPECT_FALSE(bob::import::matchesPattern("RECT", "RECTL"));
    EXPECT_FALSE(bob::import::matchesPattern("WM_*", "WS_VISIBLE"));
    EXPECT_TRUE(bob::import::matchesPattern("*", ""));
}

// One of each case in tests/programs/import/sample.h: what's bound, how, and what's
// left out with a note. The generated module must compile.
TEST_F(Import, SampleHeaderBecomesABobModule)
{
    ImportManifest manifest;
    manifest.module = "sample";
    manifest.headers = {"sample.h"};
    manifest.arguments = {"-I" + programsDir() + "/import"};
    manifest.libraries = {{"sample", {"Sample*"}}};
    manifest.constants = {"SAMPLE_*", "COLOR_*"};
    manifest.types = {"PACKED", "FLAGS"};
    manifest.rawStrings = {"SampleLoad"};
    ImportResult result = bob::import::importHeaders(manifest, "sample.bobimport");
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    const std::string& bob = result.moduleSource;

    // Handles are opaque, used as optionals (C allows NULL anywhere), and a handle typedef
    // of a handle is the same handle; integer typedefs are aliases; callbacks are cFunctions.
    EXPECT_TRUE(has(bob, "type HWND := opaque;")) << bob;
    EXPECT_TRUE(has(bob, "type HINSTANCE := opaque;")) << bob;
    EXPECT_TRUE(has(bob, "@[alias] type HMODULE := HINSTANCE;")) << bob;
    EXPECT_TRUE(has(bob, "type HANDLE := opaque;")) << bob;
    EXPECT_TRUE(has(bob, "@[alias] type DWORD := uint32;")) << bob;
    EXPECT_TRUE(has(bob, "@[alias] type WNDPROC := cFunction { HWND?, uint32, uint64, int64 -> int64 };")) << bob;
    EXPECT_FALSE(has(bob, "HWND__")) << bob;
    EXPECT_TRUE(has(bob, "msg SampleModule: instance:[HINSTANCE?] file: file:[HANDLE?] -> HMODULE?;")) << bob;
    // Records keep their typedef names, fixed arrays and nullable pointers; packing is detected.
    EXPECT_TRUE(has(bob, "record POINT { x: int32; y: int32; }")) << bob;
    EXPECT_TRUE(has(bob, "record WINDOW_INFO { cbSize: DWORD; hwnd: HWND?; origin: POINT; lpfnProc: [WNDPROC]?; "
                         "title: array of: WCHAR by: [0 to: 31]; lpszName: [pointer to: WCHAR]?; }"))
        << bob;
    EXPECT_TRUE(has(bob, "@[packed] record PACKED { tag: uint8; value: DWORD; }")) << bob;
    // Constants: clang's values, untyped so they adapt where used as C's do; pointers as
    // addresses; function-like macros aren't constants.
    EXPECT_TRUE(has(bob, "@[constant] SAMPLE_COUNT := 42;")) << bob;
    EXPECT_TRUE(has(bob, "@[constant] SAMPLE_NEGATIVE := -2147483648;")) << bob;
    EXPECT_TRUE(has(bob, "@[constant] SAMPLE_UNSIGNED := 4294967295;")) << bob;
    EXPECT_TRUE(has(bob, "@[constant] SAMPLE_RATIO := 1.5;")) << bob;
    EXPECT_TRUE(has(bob, "@[constant] SAMPLE_HANDLE := 18446744073709551615;")) << bob;
    EXPECT_TRUE(has(bob, "@[constant] COLOR_BIG := 300;")) << bob;
    EXPECT_FALSE(has(bob, "SAMPLE_MACRO")) << bob;
    // Functions: one class per DLL, labels without Hungarian prefixes.
    EXPECT_TRUE(has(bob, "class Sample {")) << bob;
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleMove\"] msg SampleMove: wnd:[HWND?] point: point:[[pointer to: POINT]?] flags: flags:DWORD -> BOOL;"))
        << bob;
    // Strings: const wchar_t* parameters take strings converted to UTF-16 at the call, const
    // char* ones UTF-8; byte and WORD pointers are data; rawStrings keeps the pointers.
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleCreate\", strings: utf16] msg SampleCreate: className:[string?] wndProc: "
                         "wndProc:[[WNDPROC]?] param: param:uint64 -> HWND?;"))
        << bob;
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleLog\"] msg SampleLog: text:[string?] data: data:[[pointer to: uint8]?] "
                         "words: words:[[pointer to: uint16]?] -> int32;"))
        << bob;
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleLoad\"] msg SampleLoad: instance:[HINSTANCE?] name: name:[[pointer to: WCHAR]?] -> HANDLE?;"))
        << bob;
    EXPECT_TRUE(has(bob, "msg SampleCount -> DWORD;")) << bob;
    EXPECT_TRUE(has(bob, "msg SampleColor: color:COLOR -> COLOR;")) << bob;
    // What's left out, and why.
    std::string notes = joined(result.notes);
    EXPECT_TRUE(has(notes, "function 'SampleStore': 'VALUE' is a union")) << notes;
    EXPECT_TRUE(has(notes, "function 'SamplePrint' takes a variable number of arguments")) << notes;
    EXPECT_TRUE(has(notes, "type 'FLAGS': 'FLAGS' has a bit-field ('ready')")) << notes;
    EXPECT_FALSE(has(bob, "SampleStore")) << bob;
    // The .def for llvm-dlltool.
    ASSERT_EQ(result.libraries.size(), 1u);
    EXPECT_EQ(result.libraries[0].className, "Sample");
    EXPECT_TRUE(has(result.libraries[0].defText, "LIBRARY sample.dll\nEXPORTS\n")) << result.libraries[0].defText;
    EXPECT_TRUE(has(result.libraries[0].defText, "    SampleMove\n")) << result.libraries[0].defText;
    EXPECT_EQ(result.functionCount, 8);

    write("sample.bob", bob);
    std::string output;
    EXPECT_EQ(build("sample.bob", output), 0) << output << bob;
}

TEST_F(Import, NamesThatMatchNothingAreErrors)
{
    ImportManifest manifest;
    manifest.module = "sample";
    manifest.headers = {"sample.h"};
    manifest.arguments = {"-I" + programsDir() + "/import"};
    manifest.libraries = {{"sample", {"Nothing*"}}};
    manifest.constants = {"NO_SUCH_*"};
    manifest.types = {"NOPE"};
    ImportResult result = bob::import::importHeaders(manifest, "sample.bobimport");
    std::string errors = joined(result.errors);
    EXPECT_TRUE(has(errors, "library 'sample': no function in the headers matches 'Nothing*'")) << errors;
    EXPECT_TRUE(has(errors, "no constant in the headers matches 'NO_SUCH_*'")) << errors;
    EXPECT_TRUE(has(errors, "no type in the headers matches 'NOPE'")) << errors;

    manifest.headers = {"missing.h"};
    result = bob::import::importHeaders(manifest, "sample.bobimport");
    EXPECT_TRUE(has(joined(result.errors), "missing.h")) << joined(result.errors);
}

// windows.h through bobimport, then bobc: a program calls kernel32 and user32 through
// the generated bindings and import libraries made from the generated .def files.
TEST_F(Import, WindowsHeadersEndToEnd)
{
    ImportManifest manifest;
    manifest.module = "win32";
    manifest.headers = {"windows.h"};
    manifest.defines = {"UNICODE", "WIN32_LEAN_AND_MEAN"};
    manifest.libraries = {{"kernel32", {"GetCurrentProcessId", "GetTickCount64", "GetModuleHandleW", "SetEnvironmentVariableW", "GetEnvironmentVariableW"}},
                          {"user32", {"GetSystemMetrics"}}};
    manifest.constants = {"SM_CXSCREEN", "SM_CYSCREEN"};
    ImportResult result = bob::import::importHeaders(manifest, "win32.bobimport");
    if (!result.errors.empty() && has(joined(result.errors), "'windows.h' file not found")) {
        GTEST_SKIP() << "no Windows SDK headers on this machine";
    }
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    EXPECT_TRUE(has(result.moduleSource, "@[alias] type HMODULE := HINSTANCE;")) << result.moduleSource;
    EXPECT_TRUE(has(result.moduleSource, "@[constant] SM_CXSCREEN := 0;")) << result.moduleSource;
    EXPECT_TRUE(has(result.moduleSource, "strings: utf16] msg SetEnvironmentVariableW: name:[string?] value: value:[string?] -> BOOL;"))
        << result.moduleSource;

    write("win32.bob", result.moduleSource);
    std::string output;
    ASSERT_EQ(build("win32.bob", output), 0) << output << result.moduleSource;
    std::vector<std::string> libraries;
    for (const auto& library : result.libraries) {
        write(library.name + ".def", library.defText);
        std::string lib = path(library.name + ".lib");
        std::string def = path(library.name + ".def");
        llvm::StringRef args[] = {BOB_TEST_DLLTOOL, "-m", "i386:x86-64", "-d", def, "-l", lib};
        std::string error;
        ASSERT_EQ(llvm::sys::ExecuteAndWait(BOB_TEST_DLLTOOL, args, std::nullopt, {}, 30, 0, &error), 0) << error;
        libraries.push_back(lib);
    }
    write("caller.bob", "program caller, 1.0.0\nimport win32;\n{\n    extends caller {\n        @[static] msg main: args:array -> int32 {\n"
                        "            @[unsafe] {\n"
                        "                width := User32 GetSystemMetrics: SM_CXSCREEN;\n"
                        "                process := Kernel32 GetCurrentProcessId;\n"
                        "                ticks := Kernel32 GetTickCount64;\n"
                        "                module := Kernel32 GetModuleHandleW: nil;\n"
                        "                text := \"h\\u{E9}llo \\u{1F642}\";\n"
                        "                stored := Kernel32 SetEnvironmentVariableW: \"BOB_P12_03\" value: text;\n"
                        "                buffer: array of: uint16 by: [0 to: 63];\n"
                        "                units: pointer to: uint16 := (buffer address) asPointer;\n"
                        "                n := Kernel32 GetEnvironmentVariableW: \"BOB_P12_03\" buffer: units size: 64;\n"
                        "                back := string fromUtf16: units count: n;\n"
                        "                same := stored <> 0 and n = text utf16Count and back = text;\n"
                        "                return (width > 0 and process > SM_CYSCREEN and ticks > 0 and module <> nil and same) ifTrue: { 0 } ifFalse: { 1 };\n"
                        "            }\n        }\n    }\n}\n");
    ASSERT_EQ(build("caller.bob", output, libraries), 0) << output;
    std::string exe = path("caller.exe");
    llvm::StringRef runArgs[] = {exe};
    std::string error;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, runArgs, std::nullopt, {}, 30, 0, &error), 0) << error;
}
