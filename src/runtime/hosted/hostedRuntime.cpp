#include "hostedRuntime.h"

#include "abi.h"
#include "bobRuntime.h"
#include "compileThread.h"
#include "objectModel.h"

#include <cstring>
#include <mutex>

#ifdef _WIN32
extern "C" void __chkstk();

namespace {
int fltusedMarker = 0;
}
#endif

namespace {

std::mutex collected;
bob::hosted::RunResult* current = nullptr;

void runOnThread(void (*entry)(void*), void* argument)
{
    bobThreadMain();
    entry(argument);
    bobThreadLocalsRelease();
}

}

extern "C" {

// Compile-time code is the only caller: record the reason and end its thread.
void bobRuntimeTrap(int32_t reason)
{
    {
        std::lock_guard<std::mutex> lock(collected);
        if (current != nullptr) {
            current->trapReason = reason;
        }
    }
    bob::hosted::endCompileThread();
}

void bobRuntimeWrite(int32_t, const uint8_t* bytes, uint64_t count)
{
    std::lock_guard<std::mutex> lock(collected);
    if (current != nullptr && bytes != nullptr) {
        current->output.append(reinterpret_cast<const char*>(bytes), static_cast<size_t>(count));
    }
}

// What a C import stands for at compile time when only the final link supplies it
// (an object or library given to bobc): calling it stops the evaluation and says so.
void bobCompileTimeUnavailable(const char* name)
{
    {
        std::lock_guard<std::mutex> lock(collected);
        if (current != nullptr) {
            current->unavailable = name;
        }
    }
    {
        std::string text = "'" + std::string(name) + "' comes from an object or library linked into the final program, so compile-time code can't call it\n";
        bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::linkedLater));
}

// A false `check that:` in compile-time code: the same report as at run time, then a trap.
void bobContractFailed(int32_t part, const char* message, const char* text, const char* file, int32_t line, int32_t column)
{
    {
        std::string report = part == static_cast<int32_t>(bob::abi::ContractPart::pre)    ? "bob: precondition failed in '"
                             : part == static_cast<int32_t>(bob::abi::ContractPart::post) ? "bob: postcondition failed in '"
                                                                                           : "bob: check failed in '";
        report += std::string(message) + "': " + text + " (" + file + ":" + std::to_string(line) + ":" + std::to_string(column) + ")\n";
        bobRuntimeWrite(static_cast<int32_t>(bob::abi::StreamId::error), reinterpret_cast<const uint8_t*>(report.data()), report.size());
    }
    bobRuntimeTrap(static_cast<int32_t>(bob::abi::TrapReason::contractFailed));
}

// `compiler error: text` and friends; `node` is the AST node of the send.
void bobCompilerDiagnostic(int32_t kind, const BobStr* text, int64_t node)
{
    std::lock_guard<std::mutex> lock(collected);
    if (current != nullptr) {
        bob::hosted::Diagnostic diagnostic;
        diagnostic.kind = kind;
        if (bobStrCount(text) != 0) {
            diagnostic.text.assign(reinterpret_cast<const char*>(bobStrBytes(text)), static_cast<size_t>(bobStrCount(text)));
        }
        diagnostic.node = reinterpret_cast<const void*>(node);
        current->diagnostics.push_back(diagnostic);
    }
}

}

namespace bob::hosted {

RunResult run(void (*entry)(void*), void* argument, uint32_t timeoutMilliseconds)
{
    RunResult result;
    {
        std::lock_guard<std::mutex> lock(collected);
        current = &result;
    }
    // Compile-time code can recurse deeply (table generators, parsers): 64 MB of stack.
    const ThreadEnd end = runCompileThread(runOnThread, entry, argument, 64u << 20, timeoutMilliseconds);
    result.completed = end == ThreadEnd::finished;
    result.stillRunning = end == ThreadEnd::stillRunning;
    result.timedOut = end == ThreadEnd::timedOut || result.stillRunning;
    if (end == ThreadEnd::trapped || end == ThreadEnd::timedOut) {
        bobThreadLocalsForget();
    }
    std::lock_guard<std::mutex> lock(collected);
    if (end == ThreadEnd::notStarted) {
        result.trapReason = static_cast<int32_t>(bob::abi::TrapReason::outOfMemory);
    }
    current = nullptr;
    return result;
}

std::vector<Symbol> runtimeSymbols()
{
    return {
#define BOB_RUNTIME_FUNCTION(name) {#name, reinterpret_cast<void*>(&name)},
#define BOB_RUNTIME_DATA(name) {#name, &name},
#include "runtimeExports.inc"
#undef BOB_RUNTIME_FUNCTION
#undef BOB_RUNTIME_DATA
        {"bobCompilerDiagnostic", reinterpret_cast<void*>(&bobCompilerDiagnostic)},
        {"bobCompileTimeUnavailable", reinterpret_cast<void*>(&bobCompileTimeUnavailable)},
        {"memcpy", reinterpret_cast<void*>(&std::memcpy)},
        {"memmove", reinterpret_cast<void*>(&std::memmove)},
        {"memset", reinterpret_cast<void*>(&std::memset)},
        {"memcmp", reinterpret_cast<void*>(&std::memcmp)},
#ifdef _WIN32
        {"__chkstk", reinterpret_cast<void*>(&__chkstk)},
        // Object files that use floating point refer to this MSVC marker.
        {"_fltused", &fltusedMarker},
#endif
    };
}

}
