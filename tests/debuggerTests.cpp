// A real debugger on `bobc -g` programs: dbgeng, WinDbg's engine, which editors host too.

#include "driver/driver.h"
#include "driver/driverOptions.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringExtras.h>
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
class OutputText : public IDebugOutputCallbacks {
public:
    std::string text;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override
    {
        bool known = id == __uuidof(IUnknown) || id == __uuidof(IDebugOutputCallbacks);
        *result = known ? this : nullptr;
        return known ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Output(ULONG, PCSTR part) override
    {
        text += part;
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
        client_->SetOutputCallbacks(&printed);
        control_->Execute(DEBUG_OUTCTL_THIS_CLIENT, text.c_str(), DEBUG_EXECUTE_NOT_LOGGED);
        client_->FlushCallbacks();
        client_->SetOutputCallbacks(nullptr);
        return printed.text;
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
    for (const char* mark : {"stack block", "heap block", "take"}) {
        ASSERT_TRUE(session.breakAt("debugValues.bob", marked(mark))) << mark;
    }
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
    EXPECT_EQ(session.line(), marked("areaOf"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_OVER), S_OK);
    EXPECT_EQ(session.line(), marked("area"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_STEP_OVER), S_OK);
    EXPECT_EQ(session.line(), marked("area") + 1);
    EXPECT_EQ(session.value("area"), "0n12");
    // By the name bob gives it.
    ASSERT_TRUE(session.breakAt("debugShapes!pick:"));
    ASSERT_EQ(session.resume(DEBUG_STATUS_GO), S_OK);
    EXPECT_EQ(session.stack()[0], "pick:");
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
