#include "driver/driver.h"

#include <gtest/gtest.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#ifdef _WIN32
#include <Windows.h>
#include <psapi.h>
#else
#include <libproc.h>
#endif

#include <chrono>
#include <string>
#include <thread>

namespace {

struct Committed {
    uint64_t now = 0;
    uint64_t peak = 0;
};

// The memory of its own that a process has: on Windows its commit charge, on macOS its footprint, as Activity Monitor
// shows it.
bool readCommitted(const llvm::sys::ProcessInfo& process, Committed& committed)
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(process.Process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)) == 0) {
        return false;
    }
    committed = {counters.PrivateUsage, counters.PeakPagefileUsage};
#else
    rusage_info_v4 usage{};
    if (proc_pid_rusage(process.Pid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&usage)) != 0) {
        return false;
    }
    committed = {usage.ri_phys_footprint, usage.ri_lifetime_max_phys_footprint};
#endif
    return true;
}

}

// The heap gives memory back (design §6.2, docs/benchmarks.md "The object heap"):
// returnMemory.bob builds about 70 MB of objects and strings, frees them, and
// waits. While it waits, its committed memory must be a small part of its peak.
TEST(Memory, FreedChunksGoBackToTheOS)
{
    llvm::SmallString<260> workDir;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobMemory", workDir));
    auto path = [&](const char* name) {
        llvm::SmallString<260> full(workDir);
        llvm::sys::path::append(full, name);
        return std::string(full);
    };
    for (int optLevel : {0, 2}) {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/memory/returnMemory.bob";
        options.outputPath = path("returnMemory.exe");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = optLevel;
        std::string diagnostics;
        {
            llvm::raw_string_ostream out(diagnostics);
            llvm::raw_string_ostream err(diagnostics);
            bob::driver::Driver driver(out, err);
            ASSERT_EQ(driver.run(options), 0) << diagnostics;
        }
        std::string outPath = path("returnMemory.out");
        llvm::sys::fs::remove(outPath);
        std::optional<llvm::StringRef> redirects[] = {std::nullopt, llvm::StringRef(outPath), std::nullopt};
        llvm::StringRef args[] = {options.outputPath};
        std::string error;
        llvm::sys::ProcessInfo process = llvm::sys::ExecuteNoWait(options.outputPath, args, std::nullopt, redirects, 0, &error);
        ASSERT_NE(process.Pid, llvm::sys::ProcessInfo::InvalidPid) << error;

        // Wait for "freed", then give the heap a moment and read the process's commit charge.
        bool freed = false;
        for (int i = 0; i < 200 && !freed; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(outPath);
            freed = buffer && (*buffer)->getBuffer().contains("freed");
        }
        Committed committed;
        const bool read = freed && readCommitted(process, committed);
        llvm::sys::ProcessInfo result = llvm::sys::Wait(process, 30u, &error);
        ASSERT_TRUE(freed) << "-O" << optLevel << ": the program never said it had freed its objects";
        ASSERT_TRUE(read) << "-O" << optLevel;
        EXPECT_EQ(result.ReturnCode, 0) << "-O" << optLevel;
        // Peak commit is well over 70 MB; after the frees, at most the pool's 4 MB
        // and the program's few others should stay.
        EXPECT_GT(committed.peak, uint64_t(60) << 20) << "-O" << optLevel;
        EXPECT_LT(committed.now, committed.peak / 4)
            << "-O" << optLevel << ": " << (committed.now >> 20) << " MB still committed of a " << (committed.peak >> 20)
            << " MB peak";
    }
    llvm::sys::fs::remove_directories(workDir);
}
