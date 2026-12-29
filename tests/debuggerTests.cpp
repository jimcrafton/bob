// A real debugger on `bobc -g` programs: dbgeng, WinDbg's engine, which editors host too.

#include "abi.h"
#include "driver/driver.h"
#include "driver/driverOptions.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/ConvertUTF.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/raw_ostream.h>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <dbgeng.h>
#include <wrl/client.h>

#include <algorithm>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

// Lives on the stack of the call it serves: not reference counted.
class OutputText : public IDebugOutputCallbacksWide {
public:
    std::string text;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override
    {
        bool known = id == __uuidof(IUnknown) || id == __uuidof(IDebugOutputCallbacksWide);
        *result = known ? this : nullptr;
        return known ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Output(ULONG, PCWSTR part) override
    {
        std::string utf8;
        llvm::convertWideToUTF8(part, utf8);
        text += utf8;
        return S_OK;
    }
};

// One program under the engine, from its first instruction. Everything runs on the test's thread.
class DebugSession {
public:
    ~DebugSession()
    {
        if (client_ != nullptr) {
            client_->TerminateProcesses();
            client_->EndSession(DEBUG_END_ACTIVE_TERMINATE);
        }
    }

    // Why the engine can't be used here, or "".
    static std::string unavailable()
    {
        return create() != nullptr ? "" : "no dbgeng.dll from the Windows SDK's Debugging Tools";
    }

    // Starts `exe` and stops before it runs. Symbols come from `symbols` alone, never a server.
    HRESULT start(const std::string& exe, const std::string& symbols)
    {
        auto debugCreate = create();
        HRESULT result = debugCreate != nullptr ? debugCreate(__uuidof(IDebugClient5), reinterpret_cast<void**>(client_.GetAddressOf())) : E_FAIL;
        if (FAILED(result) || FAILED(result = client_.As(&control_)) || FAILED(result = client_.As(&symbols_))) {
            return result;
        }
        control_->AddEngineOptions(DEBUG_ENGOPT_INITIAL_BREAK);
        symbols_->SetSymbolPath(symbols.c_str());
        symbols_->AddSymbolOptions(0x10);   // SYMOPT_LOAD_LINES
        control_->SetCodeLevel(DEBUG_LEVEL_SOURCE);
        std::string command = "\"" + exe + "\"";
        result = client_->CreateProcess(0, command.data(), DEBUG_ONLY_THIS_PROCESS | CREATE_NO_WINDOW);
        if (FAILED(result)) {
            return result;
        }
        if (FAILED(result = wait())) {
            return result;
        }
        // Loaded only when something asks by module name otherwise.
        return symbols_->Reload(("/f " + llvm::sys::path::filename(exe).str()).c_str());
    }

    // Wherever the line has code: a defer body is compiled at each exit of its scope, and an inlined
    // message at each send. (GetOffsetByLine gives one address, perhaps of code that never runs.)
    // The engine lists ordinary and inlined places in separate calls.
    size_t breakAt(const std::string& file, uint32_t line)
    {
        std::set<ULONG64> places;
        for (ULONG inlined : {0ul, static_cast<ULONG>(DEBUG_GSEL_INLINE_CALLSITE)}) {
            DEBUG_SYMBOL_SOURCE_ENTRY entries[32] = {};
            ULONG count = 0;
            if (FAILED(symbols_->GetSourceEntriesByLine(line, file.c_str(), DEBUG_GSEL_NO_SYMBOL_LOADS | inlined, entries, 32, &count))) {
                continue;
            }
            for (ULONG i = 0; i < std::min(count, 32ul); ++i) {
                if (entries[i].StartLine <= line && line <= entries[i].EndLine) {
                    places.insert(entries[i].Offset);
                }
            }
        }
        for (ULONG64 address : places) {
            if (!breakAtAddress(address)) {
                return 0;
            }
        }
        return places.size();
    }

    bool breakAt(const std::string& name)
    {
        // Quoted: `>>` and `:` mean something in the engine's expressions.
        DEBUG_VALUE value = {};
        std::string expression = "@!\"" + name + "\"";
        return SUCCEEDED(control_->Evaluate(expression.c_str(), DEBUG_VALUE_INT64, &value, nullptr)) && breakAtAddress(value.I64);
    }

    // DEBUG_STATUS_GO, _STEP_OVER or _STEP_INTO, up to where it stops next.
    HRESULT resume(ULONG how)
    {
        HRESULT result = control_->SetExecutionStatus(how);
        return FAILED(result) ? result : wait();
    }

    // The line of a frame of the stack: 0 is where it stopped.
    uint32_t line(size_t index = 0)
    {
        DEBUG_STACK_FRAME_EX frames[16] = {};
        ULONG count = 0;
        ULONG found = 0;
        control_->GetStackTraceEx(0, 0, 0, frames, 16, &count);
        if (index >= count) {
            return 0;
        }
        HRESULT result = symbols_->GetLineByInlineContext(frames[index].InstructionOffset, frames[index].InlineFrameContext, &found, nullptr, 0, nullptr, nullptr);
        return SUCCEEDED(result) ? found : 0;
    }

    // The functions on the stack, innermost first and inlined ones too, without their module: "Shape>>areaOf:scale:".
    std::vector<std::string> stack()
    {
        DEBUG_STACK_FRAME_EX frames[16] = {};
        ULONG count = 0;
        control_->GetStackTraceEx(0, 0, 0, frames, 16, &count);
        std::vector<std::string> names;
        for (ULONG i = 0; i < count; ++i) {
            char name[512] = {};
            symbols_->GetNameByInlineContext(frames[i].InstructionOffset, frames[i].InlineFrameContext, name, sizeof(name), nullptr, nullptr);
            names.push_back(llvm::StringRef(name).split('!').second.str());
        }
        return names;
    }

    // What a command of the engine's prints: `dx size`.
    std::string command(const std::string& text)
    {
        OutputText printed;
        client_->SetOutputCallbacksWide(&printed);
        control_->Execute(DEBUG_OUTCTL_THIS_CLIENT, text.c_str(), DEBUG_EXECUTE_NOT_LOGGED);
        client_->FlushCallbacks();
        client_->SetOutputCallbacksWide(nullptr);
        return printed.text;
    }

    // The first line of `dx <expression>` without its name and type: "{count = 3}".
    std::string shown(const std::string& expression)
    {
        std::string text = command("dx " + expression);
        return llvm::StringRef(text).split('\n').first.split(" : ").second.rsplit(" [Type: ").first.str();
    }

    // What expanding `expression` shows below that line, each as "name = value".
    std::vector<std::string> parts(const std::string& expression)
    {
        std::string text = command("dx " + expression);
        llvm::SmallVector<llvm::StringRef> lines;
        llvm::StringRef(text).split(lines, '\n', -1, false);
        std::vector<std::string> found;
        for (llvm::StringRef line : llvm::drop_begin(lines)) {
            auto [name, value] = line.rsplit(" [Type: ").first.split(" : ");
            name = name.trim();
            // A field of a struct: `[+0x018] title`.
            if (name.starts_with("[+")) {
                name = name.split(' ').second.trim();
            }
            if (name != "[<Raw View>]") {
                found.push_back((name + " = " + value.trim()).str());
            }
        }
        return found;
    }

    // Looks at another frame of the stack: 1 is the caller.
    void frame(size_t index)
    {
        command(".frame " + std::to_string(index));
    }

    // The text the engine shows for a variable of the current frame, or for a field: "self.size.h". "*" is what a reference refers to.
    std::string value(const std::string& path)
    {
        symbols_->SetScopeFromStoredEvent();
        ComPtr<IDebugSymbolGroup2> group;
        if (FAILED(symbols_->GetScopeSymbolGroup2(DEBUG_SCOPE_GROUP_ALL, nullptr, group.GetAddressOf()))) {
            return "<no scope>";
        }
        llvm::SmallVector<llvm::StringRef> names;
        llvm::StringRef(path).split(names, '.');
        ULONG first = 0;
        ULONG depth = 0;
        for (size_t i = 0; i < names.size(); ++i) {
            ULONG count = 0;
            group->GetNumberSymbols(&count);
            ULONG at = first;
            for (; at < count; ++at) {
                DEBUG_SYMBOL_PARAMETERS parameters = {};
                char name[256] = {};
                group->GetSymbolParameters(at, 1, &parameters);
                group->GetSymbolName(at, name, sizeof(name), nullptr);
                if ((parameters.Flags & DEBUG_SYMBOL_EXPANSION_LEVEL_MASK) == depth && (names[i] == name || names[i] == "*")) {
                    break;
                }
            }
            if (at == count) {
                return "<no " + names[i].str() + ">";
            }
            if (i + 1 == names.size()) {
                char text[512] = {};
                return SUCCEEDED(group->GetSymbolValueText(at, text, sizeof(text), nullptr)) ? text : "<no value>";
            }
            // Its fields are the entries after it, one level deeper.
            group->ExpandSymbol(at, TRUE);
            first = at + 1;
            ++depth;
        }
        return "";
    }

private:
    using DebugCreateFunction = HRESULT(STDAPICALLTYPE*)(REFIID, void**);

    static DebugCreateFunction create()
    {
        static const DebugCreateFunction function = [] {
            std::string directory = BOB_TEST_DEBUGGERS_DIR;
            if (directory.empty()) {
                return DebugCreateFunction(nullptr);
            }
            std::replace(directory.begin(), directory.end(), '/', '\\');
            // Its own dbghelp, before anything finds the older one of Windows.
            LoadLibraryExA((directory + "\\dbghelp.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            HMODULE engine = LoadLibraryExA((directory + "\\dbgeng.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            return engine != nullptr ? reinterpret_cast<DebugCreateFunction>(reinterpret_cast<void*>(GetProcAddress(engine, "DebugCreate"))) : nullptr;
        }();
        return function;
    }

    bool breakAtAddress(ULONG64 address)
    {
        // Owned by the engine: not reference counted.
        IDebugBreakpoint2* breakpoint = nullptr;
        return SUCCEEDED(control_->AddBreakpoint2(DEBUG_BREAKPOINT_CODE, DEBUG_ANY_ID, &breakpoint)) && SUCCEEDED(breakpoint->SetOffset(address)) &&
               SUCCEEDED(breakpoint->AddFlags(DEBUG_BREAKPOINT_ENABLED));
    }

    HRESULT wait()
    {
        HRESULT result = control_->WaitForEvent(DEBUG_WAIT_DEFAULT, 30000);
        return result == S_FALSE ? E_PENDING : result;
    }

    ComPtr<IDebugClient5> client_;
    ComPtr<IDebugControl5> control_;
    ComPtr<IDebugSymbols4> symbols_;
};

class Debugger : public ::testing::Test {
protected:
    void SetUp() override
    {
        std::string reason = DebugSession::unavailable();
        if (!reason.empty()) {
            GTEST_SKIP() << reason;
        }
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobDebuggerTests", workDir_));
    }

    void TearDown() override
    {
        if (!workDir_.empty()) {
            llvm::sys::fs::remove_directories(workDir_);
        }
    }

    // Builds tests/programs/debug/<name>.bob with -g and stops at its start.
    void start(DebugSession& session, const std::string& name, int optLevel = 0, const std::function<void(const std::string&)>& beforeStart = {})
    {
        source_ = std::string(BOB_TEST_PROGRAMS_DIR) + "/debug/" + name + ".bob";
        bob::driver::DriverOptions options;
        options.inputPath = source_;
        options.outputPath = std::string(workDir_) + "\\" + name + ".exe";
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.debugInfo = true;
        options.optLevel = optLevel;
        std::string output;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        ASSERT_EQ(driver.run(options), 0) << output;
        if (beforeStart) {
            beforeStart(options.outputPath);
        }
        ASSERT_EQ(session.start(options.outputPath, std::string(workDir_)), S_OK);
    }

    uint32_t marked(const std::string& mark) const
    {
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(source_);
        llvm::SmallVector<llvm::StringRef> lines;
        if (buffer) {
            (*buffer)->getBuffer().split(lines, '\n');
        }
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].rtrim().ends_with("# at: " + mark)) {
                return static_cast<uint32_t>(i + 1);
            }
        }
        ADD_FAILURE() << "no '# at: " << mark << "' in " << source_;
        return 0;
    }

    llvm::SmallString<260> workDir_;
    std::string source_;
};

}

TEST_F(Debugger, BreaksStepsAndReadsVariables)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugValues"));
    ASSERT_TRUE(session.breakAt("debugValues.bob", marked("grow")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.line(), marked("grow"));
    std::vector<std::string> stack = session.stack();
    ASSERT_GE(stack.size(), 4u);
    EXPECT_EQ(std::vector<std::string>(stack.begin(), stack.begin() + 4), (std::vector<std::string>{"Node>>grow:", "values", "main", "bobMain"}));
    EXPECT_EQ(session.value("by"), "0n2");
    EXPECT_EQ(session.value("total"), "0n6");
    // An object's field, and a record's inside it.
    EXPECT_EQ(session.value("self.size.w"), "0n3");
    EXPECT_EQ(session.value("self.size.h"), "0n4");
    // Out of the message, back on the line that sent it.
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_OVER), S_OK);
    EXPECT_EQ(session.stack()[0], "values");
    EXPECT_EQ(session.line(), marked("values"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_OVER), S_OK);
    EXPECT_EQ(session.line(), marked("values") + 1);
    EXPECT_EQ(session.value("maybe.value"), "0n6");
    EXPECT_EQ(session.value("token.payload.number"), "0n42");
    EXPECT_EQ(session.value("leaf.size.h"), "0n4");
}

// Parameters that aren't in a register's worth of bytes, and variables that live outside the frame.
TEST_F(Debugger, ReadsReferences)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugValues"));
    for (const char* mark : {"widen", "bump", "stack block", "heap block", "take"}) {
        ASSERT_TRUE(session.breakAt("debugValues.bob", marked(mark))) << mark;
    }
    // What a @[mutating] message has changed so far.
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "Size>>widen:");
    EXPECT_EQ(session.value("self.w"), "0n5");
    EXPECT_EQ(session.value("self.h"), "0n2");
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "int64>>bump:");
    EXPECT_EQ(session.value("self.*"), "0n13");
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "[] in captures:");
    EXPECT_EQ(session.value("k"), "0n10");
    EXPECT_EQ(session.value("shared.*"), "0n11");
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.line(), marked("heap block"));
    EXPECT_EQ(session.value("shared.*"), "0n12");
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "take:text:flags:maybe:");
    EXPECT_EQ(session.value("size.h"), "0n4");
    EXPECT_NE(session.value("text.inlineBytes").find("four"), std::string::npos) << session.value("text.inlineBytes");
}

TEST_F(Debugger, StepsOverAndIntoStatements)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugShapes"));
    ASSERT_TRUE(session.breakAt("debugShapes.bob", marked("call")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "main");
    // Into the message, then statement by statement.
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_INTO), S_OK);
    EXPECT_EQ(session.stack()[0], "Shape>>areaOf:scale:");
    EXPECT_EQ(session.line(), marked("area"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_OVER), S_OK);
    EXPECT_EQ(session.line(), marked("area") + 1);
    EXPECT_EQ(session.value("area"), "0n12");
    // By the name bob gives it.
    ASSERT_TRUE(session.breakAt("debugShapes!pick:"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "pick:");
}

TEST_F(Debugger, StopsOnceAtALoopHeader)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugLoops"));
    const std::vector<std::string> marks = {"counting", "fixed",  "array",   "string",        "dictionary", "enum",
                                            "set",      "do",     "inlined", "ends in an if", "captured",   "continues", "end"};
    for (const std::string& mark : marks) {
        ASSERT_TRUE(session.breakAt("debugLoops.bob", marked(mark))) << mark;
    }
    for (const std::string& mark : marks) {
        ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK) << mark;
        ASSERT_EQ(session.line(), marked(mark)) << mark;
    }
}

TEST_F(Debugger, StepsThroughALoop)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugLoops"));
    auto step = [&](const char* mark) {
        ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_OVER), S_OK) << mark;
        ASSERT_EQ(session.line(), marked(mark));
    };
    ASSERT_TRUE(session.breakAt("debugLoops.bob", marked("counting")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    // From the body's last line back to the header, once for each pass.
    for (const char* i : {"0n1", "0n2", "0n3"}) {
        ASSERT_NO_FATAL_FAILURE(step("counting first"));
        EXPECT_EQ(session.value("i"), i);
        ASSERT_NO_FATAL_FAILURE(step("counting last"));
        ASSERT_NO_FATAL_FAILURE(step("counting"));
    }
    ASSERT_NO_FATAL_FAILURE(step("count return"));
    // The end of a body that ends in an `if` isn't the end of the arm that didn't run.
    ASSERT_TRUE(session.breakAt("debugLoops.bob", marked("ends in an if")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    ASSERT_EQ(session.line(), marked("ends in an if"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_OVER), S_OK);
    EXPECT_EQ(session.line(), marked("arm") - 1);
    ASSERT_NO_FATAL_FAILURE(step("loop end"));
    ASSERT_NO_FATAL_FAILURE(step("ends in an if"));
}

// The first stop is where the message's variables can be read.
TEST_F(Debugger, StepsIntoTheFirstStatement)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugLoops"));
    ASSERT_TRUE(session.breakAt("debugLoops.bob", marked("call")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_INTO), S_OK);
    EXPECT_EQ(session.stack()[0], "count:by:");
    EXPECT_EQ(session.line(), marked("count first"));
    EXPECT_EQ(session.value("limit"), "0n3");
    std::string locals = session.command("dv");
    EXPECT_NE(locals.find("limit = 0n3"), std::string::npos) << locals;
    EXPECT_NE(locals.find("scale = 0n2"), std::string::npos) << locals;
    EXPECT_EQ(locals.find("unavailable"), std::string::npos) << locals;
}

// The Natvis bobc writes, read from the PDB alone: debuggers need no setup.
TEST_F(Debugger, ShowsTypesByTheEmbeddedNatvis)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugValues", 0, [](const std::string& exe) {
        llvm::SmallString<260> natvis(exe);
        llvm::sys::path::replace_extension(natvis, ".natvis");
        ASSERT_FALSE(llvm::sys::fs::remove(natvis, false));
    }));
    ASSERT_TRUE(session.breakAt("debugValues.bob", marked("values")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_NE(session.command("dx size").find(" : (w = 3, h = 4) [Type: Size]"), std::string::npos) << session.command("dx size");
    EXPECT_NE(session.command("dx leaf").find(" : Leaf [Type: Leaf *]"), std::string::npos) << session.command("dx leaf");
    EXPECT_NE(session.command("dv size").find("size = (w = 3, h = 4)"), std::string::npos) << session.command("dv size");
}

TEST_F(Debugger, ShowsBuiltInTypes)
{
    DebugSession session;
    std::string natvis;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugNatvis", 0, [&](const std::string& exe) {
        llvm::SmallString<260> path(exe);
        llvm::sys::path::replace_extension(path, ".natvis");
        natvis = std::string(path);
    }));
    ASSERT_TRUE(session.breakAt("debugNatvis!look:"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    // The engine takes every entry: it says which names it can't read.
    std::string loaded = session.command(".nvload " + natvis);
    EXPECT_NE(loaded.find("Successfully loaded"), std::string::npos) << loaded;
    EXPECT_EQ(loaded.find("Error"), std::string::npos) << loaded;
    session.frame(1);
    using Parts = std::vector<std::string>;

    // An int8 first: it must not turn text into numbers (codegenDebugTypes.cpp, debugInteger).
    EXPECT_EQ(session.shown("tiny"), "-5");
    EXPECT_EQ(session.shown("none"), "\"\"");
    EXPECT_EQ(session.shown("inlined"), "\"short\"");
    EXPECT_EQ(session.shown("buffered"), "\"longer than fifteen bytes\"");
    // `dx` prints a '.' for a character beyond Latin-1; `dv` has the text the Natvis gives.
    EXPECT_NE(session.command("dv accents").find("accents = \"\u00e9\u2192\""), std::string::npos) << session.command("dv accents");
    EXPECT_EQ(session.shown("accents"), "\"\u00e9.\"");
    EXPECT_NE(session.command("dv accentsBuffered").find("= \"na\u00efve caf\u00e9, d\u00e9j\u00e0 vu \u20ac\""), std::string::npos)
        << session.command("dv accentsBuffered");
    EXPECT_EQ(session.parts("accents"), (Parts{"[count] = 5", "[bytes] = {count = 5}"}));
    EXPECT_NE(session.command("dx -r2 cut").find("[2]              : 0x62"), std::string::npos) << session.command("dx -r2 cut");

    EXPECT_EQ(session.shown("empty"), "{count = 0}");
    EXPECT_EQ(session.parts("empty"), Parts());
    EXPECT_EQ(session.shown("full"), "{count = 3}");
    EXPECT_EQ(session.parts("full"), (Parts{"[capacity] = 4", "[0] = 10", "[1] = 20", "[2] = 30"}));
    EXPECT_EQ(session.parts("words"), (Parts{"[capacity] = 4", "[0] = \"one\"", "[1] = \"two\""}));

    // In the order of the slots, which the hashes decide. A removed entry isn't one.
    EXPECT_EQ(session.shown("ages"), "{count = 2}");
    Parts ages = session.parts("ages");
    for (std::string& entry : ages) {
        entry = llvm::StringRef(entry).split(" = ").second.str();
    }
    std::sort(ages.begin(), ages.end());
    EXPECT_EQ(ages, (Parts{"\"bo\" = 7", "\"cy\" = 9"}));
    EXPECT_EQ(session.shown("noAges"), "{count = 0}");
    EXPECT_EQ(session.parts("noAges"), Parts());
    EXPECT_EQ(session.parts("codes"), (Parts{"[0x0] = 404 = \"missing\""}));
    EXPECT_EQ(session.shown("seen"), "{count = 1}");
    EXPECT_EQ(session.parts("seen"), (Parts{"[0x0] = 7"}));
    EXPECT_EQ(session.shown("suits"), "clubs | hearts (0x5)");

    EXPECT_EQ(session.shown("maybe"), "6");
    EXPECT_EQ(session.shown("nothing"), "nil");
    EXPECT_EQ(session.parts("nothing"), Parts());
    EXPECT_EQ(session.shown("maybeText"), "\"yes\"");

    EXPECT_EQ(session.shown("size"), "(w = 3, h = 4)");
    EXPECT_EQ(session.shown("odd"), "(short = 65, class = true)");
    EXPECT_EQ(session.shown("pair"), "(1, \"two\")");
    EXPECT_EQ(session.shown("bounds"), "(low = 1, high = 9)");

    EXPECT_EQ(session.shown("point"), "point");
    EXPECT_EQ(session.shown("circle"), "circle: (radius = 2.500000)");
    EXPECT_EQ(session.parts("circle"), (Parts{"circle = (radius = 2.500000)"}));
    EXPECT_EQ(session.shown("box"), "box: (w = 3, h = 4)");
    EXPECT_EQ(session.shown("label"), "label: \"tag\"");
    EXPECT_EQ(session.shown("doubled"), "double: 8");

    EXPECT_EQ(session.shown("part"), "{count = 3}");
    EXPECT_EQ(session.parts("part"), (Parts{"[0] = 0x7", "[1] = 0x8", "[2] = 0x9"}));
    EXPECT_EQ(session.shown("action"), "debugNatvis![] in main+0x0");
    EXPECT_NE(session.command("dx action").find("[environment]"), std::string::npos) << session.command("dx action");
    // Typedefs need nothing.
    EXPECT_EQ(session.shown("far"), "12");
    EXPECT_EQ(session.shown("percent"), "0x28");
}

TEST_F(Debugger, ShowsAnObjectAsItsOwnClass)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugNatvis"));
    ASSERT_TRUE(session.breakAt("debugNatvis!look:"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    session.frame(1);
    auto withoutAddress = [&](const std::string& expression) { return llvm::StringRef(session.shown(expression)).split(" : ").second.str(); };
    // The fields, without [refs], which depends on what else holds the object.
    auto fields = [&](const std::string& expression) {
        std::vector<std::string> parts = session.parts(expression);
        EXPECT_TRUE(std::any_of(parts.begin(), parts.end(), [](llvm::StringRef part) { return part.starts_with("[refs] = "); })) << expression;
        llvm::erase_if(parts, [](llvm::StringRef part) { return part.starts_with("[refs] = "); });
        return parts;
    };
    using Parts = std::vector<std::string>;
    EXPECT_EQ(withoutAddress("plain"), "Animal");
    EXPECT_EQ(fields("plain"), (Parts{"[class] = Animal", "legs = 3", "title = \"animal\""}));
    // Two levels below the variable's type.
    EXPECT_EQ(withoutAddress("animal"), "Puppy");
    EXPECT_EQ(fields("animal"), (Parts{"[class] = Puppy", "legs = 4", "title = \"animal\"", "owner = \"Bo\"", "weeks = 8"}));
    EXPECT_EQ(fields("dog"), (Parts{"[class] = Dog", "legs = 4", "title = \"animal\"", "owner = \"Al\""}));
    EXPECT_EQ(fields("stray"), (Parts{"[class] = Stray", "legs = 3", "title = \"animal\""}));
    EXPECT_EQ(fields("ghost"), (Parts{"[class] = Ghost", "legs = 4", "title = \"animal\"", "seen = true"}));
    EXPECT_EQ(withoutAddress("protocol"), "Dog");
    EXPECT_EQ(fields("protocol"), (Parts{"[class] = Dog", "legs = 4", "title = \"animal\"", "owner = \"Cy\""}));
    EXPECT_EQ(session.shown("noDog"), "0x0");
    std::vector<std::string> zoo = session.parts("zoo");
    ASSERT_EQ(zoo.size(), 4u);
    EXPECT_TRUE(llvm::StringRef(zoo[2]).ends_with(" : Puppy")) << zoo[2];
    // A class with many below it keeps them one level down: conditions cost time in every list (codegen/natvis.cpp).
    EXPECT_EQ(withoutAddress("busy"), "Kind17");
    EXPECT_EQ(fields("busy"), (Parts{"[object] = Kind17", "[class] = Kind17", "id = 1"}));
    EXPECT_NE(session.command("dx -r2 busy").find("] extra17 "), std::string::npos) << session.command("dx -r2 busy");
}

// Types of one name in two namespaces of a program keep their own fields.
TEST_F(Debugger, TellsNamespacesApart)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugNatvis"));
    ASSERT_TRUE(session.breakAt("debugNatvis!look:"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    session.frame(1);
    EXPECT_EQ(session.shown("header"), "(length = 20)");
    EXPECT_EQ(session.shown("tcpHeader"), "(window = 64, flags = 1)");
    auto has = [&](const std::string& command, const char* text) {
        std::string printed = session.command(command);
        EXPECT_NE(printed.find(text), std::string::npos) << printed;
    };
    has("dx tcpHeader", "[Type: net.tcp.Header]");
    has("dx socket", "[Type: net.Socket *]");
    has("dx socket", "port             : 8080");
    has("dx sockets", "[Type: array<net.Socket>]");
    // Through a protocol, by the class each object has.
    has("dx tcpSocket", "state            : \"closed\"");
    EXPECT_EQ(session.command("dx tcpSocket").find("port "), std::string::npos) << session.command("dx tcpSocket");
}

// Classes made from generic ones, named as C++ would name them, with the fields of what each object is.
TEST_F(Debugger, ShowsGenericClasses)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugGenerics"));
    ASSERT_TRUE(session.breakAt("debugGenerics.bob", marked("add")));
    ASSERT_TRUE(session.breakAt("debugGenerics.bob", marked("look")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "Vector of: int32>>add:");
    EXPECT_EQ(session.value("v"), "0n5");
    while (session.line() != marked("look")) {
        ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    }
    auto has = [&](const std::string& command, const char* text) {
        std::string printed = session.command(command);
        EXPECT_NE(printed.find(text), std::string::npos) << command << "\n" << printed;
    };
    has("dx ints", "[Type: Vector<int32> *]");
    has("dx ints", "count            : 1");
    has("dx dates", "[Type: Vector<other.Date> *]");
    has("dx dates", "(day = 3)");
    has("dx nested", "[Type: Vector<Vector<int32>> *]");
    has("dx pair", "[Type: Pair<string, int32> *]");
    has("dx pair", "key              : \"k\"");
    // Records and enums too.
    has("dx week", "[Type: Span<int32>]");
    has("dx week", "(from = 1, to = 7)");
    has("dx trip", "[Type: Span<other.Date>]");
    has("dx trips", "[Type: Vector<Span<int32>> *]");
    has("dx found", "[Type: Found<int32>]");
    has("dx sizeof(Span<int32>)", "0x8");
    has("dx *(Span<int32>*)&week", "(from = 1, to = 7)");
    // By what the object is: a subclass, and through a protocol a generic class and an ordinary one.
    has("dx above", "name             : \"none\"");
    has("dx sized", "count            : 1");
    has("dx plain", "width            : 9");
}

// The call that reports a trap never returns, and its frame still shows the line that failed.
TEST_F(Debugger, StopsWhereAProgramTraps)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugTraps"));
    ASSERT_TRUE(session.breakAt("debugTraps!bobContractFailed"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    std::vector<std::string> stack = session.stack();
    ASSERT_GE(stack.size(), 3u);
    EXPECT_EQ(std::vector<std::string>(stack.begin(), stack.begin() + 3), (std::vector<std::string>{"bobContractFailed", "half:", "main"}));
    EXPECT_EQ(session.line(1), marked("trap"));
    EXPECT_EQ(session.line(2), marked("caller"));
}

// The runtime says a trap's reason by number; its texts are in the program.
TEST_F(Debugger, ReadsTheTextOfATrap)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugOverflow"));
    EXPECT_EQ(session.shown("debugOverflow!bobTrapReasonCount"), std::to_string(bob::abi::trapReasonCount));
    auto text = [&](const std::string& index) { return session.shown("debugOverflow!bobTrapReasonText[" + index + "]"); };
    EXPECT_NE(text(std::to_string(static_cast<int>(bob::abi::TrapReason::divideByZero))).find("\"division by zero\""), std::string::npos) << text("2");
    EXPECT_NE(text(std::to_string(static_cast<int>(bob::abi::TrapReason::executorBusy))).find("\"an executor was run twice"), std::string::npos);
    // As a debugger does it: stopped in the runtime, from the argument.
    ASSERT_TRUE(session.breakAt("debugOverflow!bobRuntimeTrap"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "bobRuntimeTrap");
    EXPECT_EQ(session.line(1), marked("overflow"));
    EXPECT_NE(text("@ecx").find("\"integer overflow\""), std::string::npos) << text("@ecx");
}

TEST_F(Debugger, BreaksInADeferAtEveryExit)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugShapes"));
    EXPECT_EQ(session.breakAt("debugShapes.bob", marked("defer")), 2u);
    // `pick: 1` falls off its end and `pick: 3` returns early.
    for (const char* n : {"0n1", "0n3"}) {
        ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
        EXPECT_EQ(session.line(), marked("defer"));
        EXPECT_EQ(session.stack()[0], "pick:");
        EXPECT_EQ(session.value("n"), n);
    }
}

// -g -O2: a breakpoint by line still stops on its line, and inlined messages are frames of their own.
TEST_F(Debugger, OptimizedPrograms)
{
    DebugSession session;
    ASSERT_NO_FATAL_FAILURE(start(session, "debugShapes", 2));
    ASSERT_TRUE(session.breakAt("debugShapes.bob", marked("defer")));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.line(), marked("defer"));
    std::vector<std::string> stack = session.stack();
    ASSERT_GE(stack.size(), 3u);
    EXPECT_EQ(std::vector<std::string>(stack.begin(), stack.begin() + 3), (std::vector<std::string>{"pick:", "main", "bobMain"}));
}
