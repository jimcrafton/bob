#include "driver/driver.h"
#include "import/headerImporter.h"
#include "import/importNames.h"
#include "import/metadataImporter.h"
#include "hostSystem.h"

#include <gtest/gtest.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <cstring>
#include <fstream>
#include <iterator>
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

    problems.clear();
    manifest = bob::import::parseManifest("module com, 1.0.0\nheader windows.h\nanyThread ID2D1*\n", problems);
    EXPECT_EQ(manifest.anyThread, std::vector<std::string>{"ID2D1*"});
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_TRUE(has(problems[0].message, "only a 'metadata' manifest binds"));

    problems.clear();
    manifest = bob::import::parseManifest("module com, 1.0.0\nmetadata x\nlibrary ole32\nfunction CoCreateInstance makes IShellItem, IStream\n"
                                          "function CoFoo owns\nfunction Co* makes IStream\n",
                                          problems);
    ASSERT_EQ(manifest.libraries.size(), 1u);
    EXPECT_EQ(manifest.libraries[0].functions, std::vector<std::string>{"CoCreateInstance"});
    ASSERT_EQ(manifest.libraries[0].factories.size(), 1u);
    EXPECT_EQ(manifest.libraries[0].factories[0].interfaces, (std::vector<std::string>{"IShellItem", "IStream"}));
    ASSERT_EQ(problems.size(), 2u);
    EXPECT_TRUE(has(problems[0].message, "only 'owned', or 'makes' and the COM interfaces it makes, can follow the name"));
    EXPECT_TRUE(has(problems[1].message, "'makes' needs one function's name"));

    problems.clear();
    manifest = bob::import::parseManifest("module gdi, 1.0.0\nmetadata x\nlibrary gdi32\nfunction CreateFontW owned\nfunction Create* owned\n", problems);
    EXPECT_EQ(manifest.libraries[0].owned, std::vector<std::string>{"CreateFontW"});
    EXPECT_EQ(manifest.libraries[0].functions, std::vector<std::string>{"CreateFontW"});
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_TRUE(has(problems[0].message, "'owned' needs one function's name"));

    problems.clear();
    bob::import::parseManifest("module gdi, 1.0.0\nheader windows.h\nlibrary gdi32\nfunction CreateFontW owned\n", problems);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_TRUE(has(problems[0].message, "'owned' needs a 'metadata' manifest"));
}

TEST(ImportNames, MessagesStartWithALowerCaseWord)
{
    using bob::import::messageName;
    EXPECT_EQ(messageName("GetMessageW"), "getMessageW");
    EXPECT_EQ(messageName("SHCreateItemFromParsingName"), "shCreateItemFromParsingName");
    EXPECT_EQ(messageName("D3D11CreateDevice"), "d3d11CreateDevice");
    EXPECT_EQ(messageName("OMSetRenderTargets"), "omSetRenderTargets");
    EXPECT_EQ(messageName("GetDC"), "getDC");
    EXPECT_EQ(messageName("waveOutOpen"), "waveOutOpen");
    EXPECT_EQ(messageName("_lopen"), "lopen");
    EXPECT_EQ(messageName("Return"), "returnValue");
    EXPECT_EQ(messageName("Copy"), "copyMethod");
}

TEST(ImportNames, LabelsDropPrefixes)
{
    using Names = std::vector<std::string>;
    using bob::import::parameterLabels;
    EXPECT_EQ(parameterLabels({"lpClassName", "dwFlags", "ppIFactory", "pcbRead", "ppvObject", "hWnd"}),
              (Names{"className", "flags", "factory", "read", "object", "wnd"}));
    EXPECT_EQ(parameterLabels({"wParam", "lParam", "cItems", "rgItems", "pID", "lpUNCServerName"}),
              (Names{"wParam", "lParam", "cItems", "rgItems", "id", "uncServerName"}));
    // Only the ones that would be alike keep their prefixes.
    EXPECT_EQ(parameterLabels({"hFile", "lpBuffer", "cbBuffer"}), (Names{"file", "lpBuffer", "cbBuffer"}));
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
    manifest.types = {"PACKED", "FLAGS", "QUAD"};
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
    EXPECT_TRUE(has(bob, "msg sampleModule: (instance: HINSTANCE?) file: (HANDLE?) -> HMODULE?;")) << bob;
    // Records keep their typedef names, fixed arrays and nullable pointers; packing is detected.
    EXPECT_TRUE(has(bob, "record POINT { x: int32; y: int32; }")) << bob;
    EXPECT_TRUE(has(bob, "record WINDOW_INFO { cbSize: DWORD; hwnd: HWND?; origin: POINT; lpfnProc: WNDPROC?; "
                         "title: array of: WCHAR by: [0 to: 31]; lpszName: [pointer to: WCHAR]?; }"))
        << bob;
    EXPECT_TRUE(has(bob, "@[packed] record PACKED { tag: uint8; value: DWORD; }")) << bob;
    // Unions: every field at offset 0; a nameless member is left out when a named one covers it,
    // and an unnamed struct type is named after where it sits.
    EXPECT_TRUE(has(bob, "@[union] record VALUE { integer: int64; real: real64; }")) << bob;
    EXPECT_TRUE(has(bob, "@[union] record QUAD { u: QUAD_u; quadPart: int64; }")) << bob;
    EXPECT_TRUE(has(bob, "record QUAD_u { lowPart: DWORD; highPart: int32; }")) << bob;
    EXPECT_TRUE(has(bob, "msg sampleStore: (value: VALUE) -> int64;")) << bob;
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
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleMove\"] msg sampleMove: (wnd: HWND?) point: ([pointer to: POINT]?) flags: (DWORD) -> BOOL;"))
        << bob;
    // Strings: const wchar_t* parameters take strings converted to UTF-16 at the call, const
    // char* ones UTF-8; byte and WORD pointers are data; rawStrings keeps the pointers.
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleCreate\", strings: utf16] msg sampleCreate: (className: string?) wndProc: "
                         "(WNDPROC?) param: (uint64) -> HWND?;"))
        << bob;
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleLog\"] msg sampleLog: (text: string?) data: ([pointer to: uint8]?) "
                         "words: ([pointer to: uint16]?) -> int32;"))
        << bob;
    EXPECT_TRUE(has(bob, "@[extern: \"C\", symbol: \"SampleLoad\"] msg sampleLoad: (instance: HINSTANCE?) name: ([pointer to: WCHAR]?) -> HANDLE?;"))
        << bob;
    EXPECT_TRUE(has(bob, "msg sampleCount -> DWORD;")) << bob;
    EXPECT_TRUE(has(bob, "msg sampleColor: (color: COLOR) -> COLOR;")) << bob;
    // What's left out, and why.
    std::string notes = joined(result.notes);
    EXPECT_TRUE(has(notes, "function 'SamplePrint' takes a variable number of arguments")) << notes;
    EXPECT_TRUE(has(bob, "record FLAGS { @[bits: 1] ready: uint32; @[bits: 7] count: uint32; }")) << bob;
    // The .def for llvm-dlltool.
    ASSERT_EQ(result.libraries.size(), 1u);
    EXPECT_EQ(result.libraries[0].className, "Sample");
    EXPECT_TRUE(has(result.libraries[0].defText, "LIBRARY sample.dll\nEXPORTS\n")) << result.libraries[0].defText;
    EXPECT_TRUE(has(result.libraries[0].defText, "    SampleMove\n")) << result.libraries[0].defText;
    EXPECT_EQ(result.functionCount, 9);
    EXPECT_TRUE(has(bob, "@[links: \"sample\"] module sample, 1.0.0")) << bob;

    BOB_ONLY_ON_WINDOWS("records by value to C on macOS are MX-07");
    write("sample.bob", bob);
    write("sample.def", result.libraries[0].defText);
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
    manifest.libraries = {{"kernel32", {"GetCurrentProcessId", "GetTickCount64", "GetModuleHandleW", "SetEnvironmentVariableW", "GetEnvironmentVariableW",
                                        "QueryPerformanceFrequency"}},
                          {"user32", {"GetSystemMetrics"}}};
    manifest.constants = {"SM_CXSCREEN", "SM_CYSCREEN"};
    ImportResult result = bob::import::importHeaders(manifest, "win32.bobimport");
    if (!result.errors.empty() && has(joined(result.errors), "'windows.h' file not found")) {
        GTEST_SKIP() << "no Windows SDK headers on this machine";
    }
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    EXPECT_TRUE(has(result.moduleSource, "@[alias] type HMODULE := HINSTANCE;")) << result.moduleSource;
    EXPECT_TRUE(has(result.moduleSource, "@[constant] SM_CXSCREEN := 0;")) << result.moduleSource;
    EXPECT_TRUE(has(result.moduleSource, "@[union] record LARGE_INTEGER { u: LARGE_INTEGER_u; quadPart: LONGLONG; }")) << result.moduleSource;
    EXPECT_TRUE(has(result.moduleSource, "strings: utf16] msg setEnvironmentVariableW: (name: string?) value: (string?) -> BOOL;"))
        << result.moduleSource;

    // The module says what it links; bobc makes each import library from the .def beside it,
    // and the program links them through the interface, with no libraries named.
    EXPECT_TRUE(has(result.moduleSource, "@[links: \"kernel32, user32\"] module win32, 1.0.0")) << result.moduleSource;
    write("win32.bob", result.moduleSource);
    for (const auto& library : result.libraries) {
        write(library.name + ".def", library.defText);
    }
    std::string output;
    ASSERT_EQ(build("win32.bob", output), 0) << output << result.moduleSource;
    EXPECT_TRUE(llvm::sys::fs::exists(path("user32.lib")));
    write("caller.bob", "program caller, 1.0.0\nimport win32;\n{\n    msg main: (args: array) -> int32 {\n"
                        "        unsafe {\n"
                        "            width := User32 getSystemMetrics: SM_CXSCREEN;\n"
                        "            process := Kernel32 getCurrentProcessId;\n"
                        "            ticks := Kernel32 getTickCount64;\n"
                        "            module := Kernel32 getModuleHandleW: nil;\n"
                        "            text := \"h\\u{E9}llo \\u{1F642}\";\n"
                        "            stored := Kernel32 setEnvironmentVariableW: \"BOB_P12_03\" value: text;\n"
                        "            buffer: array of: uint16 by: [0 to: 63];\n"
                        "            units: pointer to: uint16 := (buffer address) asPointer;\n"
                        "            n := Kernel32 getEnvironmentVariableW: \"BOB_P12_03\" buffer: units size: 64;\n"
                        "            back := string fromUtf16: units count: n;\n"
                        "            same := stored <> 0 and n = text utf16Count and back = text;\n"
                        "            frequency: LARGE_INTEGER;\n"
                        "            counted := Kernel32 queryPerformanceFrequency: frequency address;\n"
                        "            same := same and counted <> 0 and frequency.quadPart > 0 and frequency.quadPart = (frequency.u.highPart asInt64 shl 32) + frequency.u.lowPart;\n"
                        "            return if width > 0 and process > SM_CYSCREEN and ticks > 0 and module <> nil and same { 0 } else { 1 };\n"
                        "        }\n    }\n}\n");
    ASSERT_EQ(build("caller.bob", output), 0) << output;
    std::string exe = path("caller.exe");
    llvm::StringRef runArgs[] = {exe};
    std::string error;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, runArgs, std::nullopt, {}, 30, 0, &error), 0) << error;
}

// Phase 12's exit criterion (design §6.9): examples/win32, from its own manifest, is a GUI
// program (a window, a message loop, GDI text) built from the generated module alone, with
// the import libraries bobc makes, linked for the Windows subsystem. It closes itself.
TEST_F(Import, Win32WindowProgram)
{
    std::string examples = programsDir() + "/../../examples/win32";
    std::ifstream manifestFile(examples + "/win32.bobimport", std::ios::binary);
    ASSERT_TRUE(manifestFile.good()) << examples;
    std::string manifestText((std::istreambuf_iterator<char>(manifestFile)), std::istreambuf_iterator<char>());
    std::vector<bob::import::ManifestProblem> problems;
    ImportManifest manifest = bob::import::parseManifest(manifestText, problems);
    ASSERT_TRUE(problems.empty()) << problems.front().message;
    ImportResult result = bob::import::importHeaders(manifest, "win32.bobimport");
    if (!result.errors.empty() && has(joined(result.errors), "'windows.h' file not found")) {
        GTEST_SKIP() << "no Windows SDK headers on this machine";
    }
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    write("win32.bob", result.moduleSource);
    for (const auto& library : result.libraries) {
        write(library.name + ".def", library.defText);
    }
    std::string output;
    ASSERT_EQ(build("win32.bob", output), 0) << output;

    const auto buildExample = [&](const std::string& name) {
        std::ifstream file(examples + "/" + name, std::ios::binary);
        write(name, std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>()));
        bob::driver::DriverOptions options;
        options.inputPath = path(name);
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.windowsSubsystem = true;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options);
    };
    ASSERT_EQ(buildExample("hello.bob"), 0) << output;
    ASSERT_EQ(buildExample("worker.bob"), 0) << output;

    // The PE optional header's Subsystem field: 2 is IMAGE_SUBSYSTEM_WINDOWS_GUI.
    std::string exe = path("hello.exe");
    std::ifstream image(exe, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(image)), std::istreambuf_iterator<char>());
    ASSERT_GT(bytes.size(), 0x40u);
    uint32_t peOffset = 0;
    std::memcpy(&peOffset, bytes.data() + 0x3C, 4);
    uint16_t subsystem = 0;
    ASSERT_GT(bytes.size(), peOffset + 24u + 70u);
    std::memcpy(&subsystem, bytes.data() + peOffset + 24 + 68, 2);
    EXPECT_EQ(subsystem, 2u);

    llvm::StringRef runArgs[] = {exe};
    std::string error;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, runArgs, std::nullopt, {}, 60, 0, &error), 0) << error;
    // Its window is updated by another thread (`@[runsOn: ui]`).
    exe = path("worker.exe");
    llvm::StringRef workerArgs[] = {exe};
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, workerArgs, std::nullopt, {}, 60, 0, &error), 0) << error;
}

namespace {

bool haveMetadata()
{
    return llvm::sys::fs::exists(BOB_TEST_WIN32_METADATA);
}

}

// The metadata front end (P12-19): handles with their AlsoUsableFor bases, a COM interface
// with its base chain, GUID, function table and wrappers, enum constants, and a function
// matched to its DLL. The module compiles.
TEST_F(Import, MetadataBindsComInterfaces)
{
    if (!haveMetadata()) {
        GTEST_SKIP() << "no Windows.Win32.winmd (BOB_FETCH_WIN32_METADATA downloads it)";
    }
    std::vector<bob::import::ManifestProblem> problems;
    ImportManifest manifest = bob::import::parseManifest("module brushes, 1.0.0\n"
                                                         "metadata x\n"
                                                         "library gdi32\n"
                                                         "    function CreateSolidBrush\n"
                                                         "library kernel32\n"
                                                         "    function GetModuleHandleW\n"
                                                         "library d2d1\n"
                                                         "    function D2D1CreateFactory\n"
                                                         "type ID2D1SolidColorBrush\n"
                                                         "constant D2D1_FACTORY_TYPE_*\n",
                                                         problems);
    ASSERT_TRUE(problems.empty()) << problems.front().message;
    manifest.metadata = BOB_TEST_WIN32_METADATA;
    ImportResult result = bob::import::importMetadata(manifest, "brushes.bobimport");
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    const std::string& text = result.moduleSource;
    EXPECT_TRUE(has(text, "type HGDIOBJ := opaque;")) << text;
    EXPECT_TRUE(has(text, "type HBRUSH := opaque inherits HGDIOBJ;")) << text;
    EXPECT_TRUE(has(text, "msg createSolidBrush: (color: COLORREF) -> HBRUSH?;")) << text;
    EXPECT_TRUE(has(text, "type ID2D1SolidColorBrush := opaque inherits ID2D1Brush;")) << text;
    EXPECT_TRUE(has(text, "type ID2D1Brush := opaque inherits ID2D1Resource;")) << text;
    EXPECT_TRUE(has(text, "type IUnknown := opaque;")) << text;
    EXPECT_TRUE(has(text, "record ID2D1SolidColorBrushVtbl inherits ID2D1BrushVtbl { setColor:")) << text;
    EXPECT_TRUE(has(text, "record IUnknownVtbl { queryInterface:")) << text;
    // IUnknown is 00000000-0000-0000-C000-000000000046.
    EXPECT_TRUE(has(text, "@[static] msg iid -> GUID { return GUID data1: 0 data2: 0 data3: 0 data4: 192 data5: 1174405120; }")) << text;
    // A struct answer comes back through a pointer after `this`, as MSVC's member ABI has it.
    EXPECT_TRUE(has(text, "getColor: cFunction { ID2D1SolidColorBrush, [pointer to: D2D1_COLOR_F]? -> [pointer to: D2D1_COLOR_F]? }?;")) << text;
    EXPECT_TRUE(has(text, "unsafe msg getColor -> D2D1_COLOR_F {")) << text;
    // A const struct pointer is taken by value; the object C hands back is the answer.
    EXPECT_TRUE(has(text, "unsafe msg setColor: (color: D2D1_COLOR_F) {")) << text;
    // Each interface has a class that owns its object; the reference counting isn't a message.
    EXPECT_TRUE(has(text, "class Unknown {")) << text;
    EXPECT_TRUE(has(text, "class D2D1SolidColorBrush inherits D2D1Brush {")) << text;
    EXPECT_TRUE(has(text, "@[static] unsafe msg owning: (handle: ID2D1SolidColorBrush) -> D2D1SolidColorBrush {")) << text;
    EXPECT_TRUE(has(text, "@[static] msg borrowedFrom: (owner: D2D1SolidColorBrush) -> ID2D1SolidColorBrush {")) << text;
    EXPECT_FALSE(has(text, "msg release")) << text;
    EXPECT_FALSE(has(text, "msg addRef")) << text;
    EXPECT_TRUE(has(text, "@[constant] D2D1_FACTORY_TYPE_MULTI_THREADED := 1;")) << text;
    EXPECT_TRUE(has(text, "@[links: \"gdi32, kernel32, d2d1\"]")) << text;
    // C's HMODULE and HINSTANCE are one type and name each other: the second bound is an alias.
    EXPECT_TRUE(has(text, "type HINSTANCE := opaque;")) << text;
    EXPECT_TRUE(has(text, "@[alias] type HMODULE := HINSTANCE;")) << text;
    write("brushes.bob", text);
    for (const auto& library : result.libraries) {
        write(library.name + ".def", library.defText);
    }
    std::string output;
    EXPECT_EQ(build("brushes.bob", output), 0) << output << text;

    ImportManifest wrong = bob::import::parseManifest("module wrong, 1.0.0\nmetadata x\nlibrary user32\n    function D2D1CreateFactory\n", problems);
    wrong.metadata = BOB_TEST_WIN32_METADATA;
    ImportResult misplaced = bob::import::importMetadata(wrong, "wrong.bobimport");
    EXPECT_TRUE(has(joined(misplaced.errors), "library 'user32': no function in the metadata matches 'D2D1CreateFactory' ('D2D1CreateFactory' is in d2d1.dll)"))
        << joined(misplaced.errors);
}

// The classes' ownership (P21-02), counted by a COM object the program makes itself: released
// with the last reference on success and failure, and used on another thread only when the
// manifest says so.
TEST_F(Import, ComClassesOwnTheirObjects)
{
    if (!haveMetadata()) {
        GTEST_SKIP() << "no Windows.Win32.winmd (BOB_FETCH_WIN32_METADATA downloads it)";
    }
    std::ifstream programFile(programsDir() + "/import/ownership.bob", std::ios::binary);
    ASSERT_TRUE(programFile.good());
    write("ownership.bob", std::string((std::istreambuf_iterator<char>(programFile)), std::istreambuf_iterator<char>()));
    for (bool anyThread : {false, true}) {
        std::vector<bob::import::ManifestProblem> problems;
        ImportManifest manifest = bob::import::parseManifest(
            std::string("module brushes, 1.0.0\nmetadata x\ntype ID2D1SolidColorBrush\n") + (anyThread ? "anyThread IUnk*\n" : ""), problems);
        ASSERT_TRUE(problems.empty()) << problems.front().message;
        manifest.metadata = BOB_TEST_WIN32_METADATA;
        ImportResult result = bob::import::importMetadata(manifest, "brushes.bobimport");
        ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
        write("brushes.bob", result.moduleSource);
        std::string output;
        ASSERT_EQ(build("brushes.bob", output), 0) << output;
        ASSERT_EQ(build("ownership.bob", output), 0) << output;

        std::string exe = path("ownership.exe");
        std::string errors = path("errors.txt");
        std::string error;
        llvm::StringRef runArgs[] = {exe};
        EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, runArgs, std::nullopt, {}, 60, 0, &error), 0) << error;
        llvm::StringRef crossArgs[] = {exe, "cross"};
        std::optional<llvm::StringRef> redirects[] = {std::nullopt, std::nullopt, llvm::StringRef(errors)};
        EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, crossArgs, std::nullopt, redirects, 60, 0, &error), anyThread ? 11 : 101) << error;
        std::ifstream reported(errors, std::ios::binary);
        std::string report((std::istreambuf_iterator<char>(reported)), std::istreambuf_iterator<char>());
        EXPECT_EQ(has(report, "a COM object is used or released on another thread"), !anyThread) << report;
    }
}

// Interfaces that repeat an inherited selector, and ones that don't come from IUnknown.
TEST_F(Import, ComClassesForLargerInterfaces)
{
    if (!haveMetadata()) {
        GTEST_SKIP() << "no Windows.Win32.winmd (BOB_FETCH_WIN32_METADATA downloads it)";
    }
    std::vector<bob::import::ManifestProblem> problems;
    ImportManifest manifest = bob::import::parseManifest("module big, 1.0.0\nmetadata x\ntype ID2D1DeviceContext\ntype IXAudio2SourceVoice\ntype IStream\n", problems);
    ASSERT_TRUE(problems.empty()) << problems.front().message;
    manifest.metadata = BOB_TEST_WIN32_METADATA;
    ImportResult result = bob::import::importMetadata(manifest, "big.bobimport");
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    const std::string& text = result.moduleSource;
    // The device context's own overload of the render target's message: not an override.
    EXPECT_TRUE(has(text, "unsafe msg createBitmapBrush: (bitmap: D2D1Bitmap?)")) << text;
    EXPECT_TRUE(has(text, "unsafe msg createBitmapBrush2: (bitmap: D2D1Bitmap?)")) << text;
    // A voice has no Release: the class only holds the pointer.
    EXPECT_TRUE(has(text, "@[static] unsafe msg sharing: (handle: IXAudio2Voice) -> XAudio2Voice {")) << text;
    EXPECT_FALSE(has(text, "msg owning: (handle: IXAudio2Voice)")) << text;
    write("big.bob", text);
    std::string output;
    EXPECT_EQ(build("big.bob", output), 0) << output;

    manifest.anyThread = {"INothing*"};
    ImportResult unmatched = bob::import::importMetadata(manifest, "big.bobimport");
    EXPECT_TRUE(has(joined(unmatched.errors), "anyThread: no bound COM interface matches 'INothing*'")) << joined(unmatched.errors);
}

// Factory functions (P21-01): the interface's ID and the place for the object aren't
// parameters, the object is the answer, and a failure is the HRESULT.
TEST_F(Import, FactoryFunctionsAnswerTheirObjects)
{
    if (!haveMetadata()) {
        GTEST_SKIP() << "no Windows.Win32.winmd (BOB_FETCH_WIN32_METADATA downloads it)";
    }
    std::vector<bob::import::ManifestProblem> problems;
    ImportManifest manifest = bob::import::parseManifest("module shellItems, 1.0.0\n"
                                                         "metadata x\n"
                                                         "library ole32\n"
                                                         "    function CoInitializeEx\n"
                                                         "    function CoCreateInstance makes IShellItem, IFileOpenDialog\n"
                                                         "    function CreateStreamOnHGlobal makes IStream\n"
                                                         "    function RoGetAgileReference makes IAgileReference\n"
                                                         "library dxgi\n"
                                                         "    function CreateDXGIFactory1 makes IDXGIFactory1\n"
                                                         "library shell32\n"
                                                         "    function SHCreateItemFromParsingName makes IShellItem\n"
                                                         "constant CLSID_FileOpenDialog\n",
                                                         problems);
    ASSERT_TRUE(problems.empty()) << problems.front().message;
    manifest.metadata = BOB_TEST_WIN32_METADATA;
    ImportResult result = bob::import::importMetadata(manifest, "shellItems.bobimport");
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    const std::string& text = result.moduleSource;
    EXPECT_TRUE(has(text, "msg makeShellItem: (rclsid: GUID) unkOuter: (Unknown?) clsContext: (CLSCTX) -> ShellItem {")) << text;
    EXPECT_TRUE(has(text, "msg makeShellItem: (path: string) pbc: (BindCtx?) -> ShellItem {")) << text;
    // This ID is the argument's interface, not the answer's, so it stays a parameter.
    EXPECT_TRUE(has(text, "msg makeAgileReferenceObject: (options: AgileReferenceOptions) riid: (GUID) unk: (Unknown) -> AgileReferenceObject {")) << text;
    EXPECT_TRUE(has(text, "@[constant] E_POINTER := -2147467261;")) << text;
    EXPECT_TRUE(has(text, "fail E_POINTER;")) << text;
    write("shellItems.bob", text);
    for (const auto& library : result.libraries) {
        write(library.name + ".def", library.defText);
    }
    std::string output;
    ASSERT_EQ(build("shellItems.bob", output), 0) << output;
    std::ifstream programFile(programsDir() + "/import/factories.bob", std::ios::binary);
    ASSERT_TRUE(programFile.good());
    write("factories.bob", std::string((std::istreambuf_iterator<char>(programFile)), std::istreambuf_iterator<char>()));
    ASSERT_EQ(build("factories.bob", output), 0) << output;
    std::string exe = path("factories.exe");
    llvm::StringRef runArgs[] = {exe};
    std::string error;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, runArgs, std::nullopt, {}, 60, 0, &error), 0) << error;

    // An out interface is owned whether or not the metadata marks it as a COM pointer.
    EXPECT_TRUE(has(text, "unsafe msg getResult -> ShellItem {")) << text;
    // Binding RoGetAgileReference writes the class that carries an object to another thread (P21-06).
    EXPECT_TRUE(has(text, "class AgileReference {")) << text;
    EXPECT_TRUE(has(text, "class AgileReferenceObject inherits Unknown {")) << text;
    std::ifstream agileFile(programsDir() + "/import/agile.bob", std::ios::binary);
    ASSERT_TRUE(agileFile.good());
    write("agile.bob", std::string((std::istreambuf_iterator<char>(agileFile)), std::istreambuf_iterator<char>()));
    ASSERT_EQ(build("agile.bob", output), 0) << output;
    exe = path("agile.exe");
    llvm::StringRef agileArgs[] = {exe};
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, agileArgs, std::nullopt, {}, 60, 0, &error), 0) << error;

    manifest = bob::import::parseManifest("module wrong, 1.0.0\nmetadata x\nlibrary ole32\n    function CoInitializeEx makes IStream\n"
                                          "    function CoCreateInstance makes IBogus\nlibrary user32\n    function GetDC makes IStream\n",
                                          problems);
    manifest.metadata = BOB_TEST_WIN32_METADATA;
    std::string errors = joined(bob::import::importMetadata(manifest, "wrong.bobimport").errors);
    EXPECT_TRUE(has(errors, "function 'CoInitializeEx' makes 'IStream': the function hands back no such object")) << errors;
    EXPECT_TRUE(has(errors, "function 'CoCreateInstance' makes 'IBogus': there's no such COM interface in the metadata")) << errors;
    EXPECT_TRUE(has(errors, "function 'GetDC' makes 'IStream': the function doesn't return an HRESULT to fail with")) << errors;
}

// Owned handles (P21-03): the function answers an object whose destroy calls the function the
// metadata names for the handle, or for this function's own; it fails when there's no handle.
TEST_F(Import, OwnedHandlesFreeThemselves)
{
    if (!haveMetadata()) {
        GTEST_SKIP() << "no Windows.Win32.winmd (BOB_FETCH_WIN32_METADATA downloads it)";
    }
    std::vector<bob::import::ManifestProblem> problems;
    ImportManifest manifest = bob::import::parseManifest("module ownedHandles, 1.0.0\n"
                                                         "metadata x\n"
                                                         "library gdi32\n"
                                                         "    function Create*Brush\n"
                                                         "    function CreateFontW owned\n"
                                                         "    function CreateSolidBrush owned\n"
                                                         "    function GetObjectType\n"
                                                         "    function DeleteObject\n"
                                                         "library kernel32\n"
                                                         "    function CreateFileW owned\n"
                                                         "    function FindFirstFileW owned\n"
                                                         "    function LoadLibraryW owned\n"
                                                         "    function GetFileType\n"
                                                         "    function GetHandleInformation\n"
                                                         "library shell32\n"
                                                         "    function ExtractIconW owned\n"
                                                         "constant OBJ_FONT\n"
                                                         "constant GENERIC_READ\n"
                                                         "constant FILE_SHARE_READ\n"
                                                         "constant OPEN_EXISTING\n",
                                                         problems);
    ASSERT_TRUE(problems.empty()) << problems.front().message;
    manifest.metadata = BOB_TEST_WIN32_METADATA;
    ImportResult result = bob::import::importMetadata(manifest, "ownedHandles.bobimport");
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    const std::string& text = result.moduleSource;
    EXPECT_TRUE(has(text, "@[static] unsafe msg createSolidBrush: (color: COLORREF) -> OwnedHBRUSH {")) << text;
    // A pattern beside it binds the others as they are.
    EXPECT_TRUE(has(text, "symbol: \"CreateHatchBrush\"] msg createHatchBrush: ")) << text;
    EXPECT_TRUE(has(text, "symbol: \"DeleteObject\"] msg winFree: (handle: HGDIOBJ) -> BOOL;")) << text;
    // Two handles of one type that are freed differently.
    EXPECT_TRUE(has(text, "-> OwnedHANDLE {")) << text;
    EXPECT_TRUE(has(text, "-> OwnedHANDLE_FindClose {")) << text;
    // The function that frees an icon is in a DLL the manifest doesn't name.
    EXPECT_TRUE(has(text, "@[links: \"gdi32, kernel32, shell32, user32\"]")) << text;
    write("ownedHandles.bob", text);
    for (const auto& library : result.libraries) {
        write(library.name + ".def", library.defText);
    }
    std::string output;
    ASSERT_EQ(build("ownedHandles.bob", output), 0) << output;
    std::ifstream programFile(programsDir() + "/import/handles.bob", std::ios::binary);
    ASSERT_TRUE(programFile.good());
    write("handles.bob", std::string((std::istreambuf_iterator<char>(programFile)), std::istreambuf_iterator<char>()));
    ASSERT_EQ(build("handles.bob", output), 0) << output;
    std::string exe = path("handles.exe");
    llvm::StringRef runArgs[] = {exe};
    std::string error;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, runArgs, std::nullopt, {}, 60, 0, &error), 0) << error;

    manifest = bob::import::parseManifest("module wrong, 1.0.0\nmetadata x\nlibrary kernel32\n    function GetModuleHandleW owned\n"
                                          "    function GetTickCount owned\n    function BeginUpdateResourceW owned\n"
                                          "library gdi32\n    function CreateCompatibleDC owned\n    function CreateMetaFileW owned\n",
                                          problems);
    manifest.metadata = BOB_TEST_WIN32_METADATA;
    std::string errors = joined(bob::import::importMetadata(manifest, "wrong.bobimport").errors);
    EXPECT_TRUE(has(errors, "function 'GetModuleHandleW' owned: the function only lends its handle")) << errors;
    EXPECT_TRUE(has(errors, "function 'GetTickCount' owned: the function doesn't answer a handle")) << errors;
    EXPECT_TRUE(has(errors, "function 'BeginUpdateResourceW' owned: 'EndUpdateResourceW', which frees the handle, takes more than the handle")) << errors;
    EXPECT_TRUE(has(errors, "function 'CreateCompatibleDC' owned: the metadata names no function that frees 'HDC'")) << errors;
    EXPECT_TRUE(has(errors, "'DeleteMetaFile', which the metadata names to free the handle, doesn't take 'HDC'")) << errors;
}

// P12-19's exit criterion: examples/direct2d, a window drawn with Direct2D and text laid out
// by DirectWrite, through COM bindings generated from the metadata. It answers EndDraw's HRESULT.
TEST_F(Import, Direct2DWindowProgram)
{
    if (!haveMetadata()) {
        GTEST_SKIP() << "no Windows.Win32.winmd (BOB_FETCH_WIN32_METADATA downloads it)";
    }
    std::string examples = programsDir() + "/../../examples/direct2d";
    std::ifstream manifestFile(examples + "/direct2d.bobimport", std::ios::binary);
    ASSERT_TRUE(manifestFile.good()) << examples;
    std::string manifestText((std::istreambuf_iterator<char>(manifestFile)), std::istreambuf_iterator<char>());
    std::vector<bob::import::ManifestProblem> problems;
    ImportManifest manifest = bob::import::parseManifest(manifestText, problems);
    ASSERT_TRUE(problems.empty()) << problems.front().message;
    manifest.metadata = BOB_TEST_WIN32_METADATA;
    ImportResult result = bob::import::importMetadata(manifest, "direct2d.bobimport");
    ASSERT_TRUE(result.errors.empty()) << joined(result.errors);
    write("direct2d.bob", result.moduleSource);
    for (const auto& library : result.libraries) {
        write(library.name + ".def", library.defText);
    }
    std::string output;
    ASSERT_EQ(build("direct2d.bob", output), 0) << output;

    std::ifstream programFile(examples + "/text.bob", std::ios::binary);
    write("text.bob", std::string((std::istreambuf_iterator<char>(programFile)), std::istreambuf_iterator<char>()));
    bob::driver::DriverOptions options;
    options.inputPath = path("text.bob");
    options.runtimeDir = BOB_TEST_RUNTIME_DIR;
    options.windowsSubsystem = true;
    llvm::raw_string_ostream out(output);
    bob::driver::Driver driver(out, out);
    ASSERT_EQ(driver.run(options), 0) << output;

    std::string exe = path("text.exe");
    llvm::StringRef runArgs[] = {exe};
    std::string error;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(exe, runArgs, std::nullopt, {}, 60, 0, &error), 0) << error;
}
