#pragma once

// What the tests of Linux programs share: running commands in WSL, in a folder of their own (docs/building.md, "Linux").

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bob::test {

inline std::string readFileOrEmpty(const std::string& path)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
    return buffer ? std::string((*buffer)->getBuffer()) : std::string();
}

// A command line that runs `command` on Linux in `directory`, a path of this system's.
inline std::vector<std::string> onLinux(const std::string& directory, const std::vector<std::string>& command)
{
    llvm::SmallString<260> native(directory);
    llvm::sys::path::native(native);
    llvm::ErrorOr<std::string> wsl = llvm::sys::findProgramByName("wsl");
    std::vector<std::string> line = {wsl ? *wsl : "wsl.exe", "--cd", std::string(native), "--exec"};
    line.insert(line.end(), command.begin(), command.end());
    return line;
}

class WorkFolder : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobRun", workDir_));
    }

    void TearDown() override
    {
        llvm::sys::fs::remove_directories(workDir_);
    }

    std::string workPath(const char* name) const
    {
        llvm::SmallString<260> path(workDir_);
        llvm::sys::path::append(path, name);
        return std::string(path);
    }

    // What running programs for Linux needs and this machine hasn't, or nothing.
    std::string findWhatIsMissing() const
    {
        const std::string runtime = std::string(BOB_TEST_LINUX_RUNTIME_DIR) + "/libbobrt.a";
        if (!llvm::sys::fs::exists(runtime)) {
            return "no runtime for Linux at " + runtime + " (docs/building.md, \"Linux\")";
        }
        // The dynamic linker programs name, with glibc's version. It fails without WSL, a distribution or glibc.
        std::string error;
        if (execute(onLinux(std::string(workDir_), {"/lib64/ld-linux-x86-64.so.2", "--version"}), error) != 0) {
            return "no WSL distribution with glibc " + error;
        }
        return "";
    }

    // The same, found once.
    std::string whatIsMissingForLinux() const
    {
        static const std::string missing = findWhatIsMissing();
        return missing;
    }

    // Runs `command` with its output in the work directory's stdout.txt and stderr.txt, and `input`, a file, as its input.
    int execute(const std::vector<std::string>& command, std::string& error, const std::string& input = {}, unsigned seconds = 60) const
    {
        const std::string stdoutPath = workPath("stdout.txt");
        const std::string stderrPath = workPath("stderr.txt");
        const std::optional<llvm::StringRef> redirects[] = {input.empty() ? std::nullopt : std::optional(llvm::StringRef(input)), llvm::StringRef(stdoutPath), llvm::StringRef(stderrPath)};
        const std::vector<llvm::StringRef> args(command.begin(), command.end());
        return llvm::sys::ExecuteAndWait(command[0], args, std::nullopt, redirects, seconds, 0, &error);
    }

    llvm::SmallString<260> workDir_;
};

}
