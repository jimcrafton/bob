// Runs the program beside it (program.cpp) and checks its output, its errors and how it ends.
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

#ifdef __APPLE__
// A file that's always there and isn't a library, one of the system's libraries, and what a library's name ends with.
const char* const systemFile = "/etc/hosts";
const char* const systemLibrary = "libSystem.B.dylib";
const char* const librarySuffix = ".dylib";
#else
const char* const systemFile = "/proc/version";
const char* const systemLibrary = "libm.so.6";
const char* const librarySuffix = ".so";
#endif

const char* program = nullptr;
int failures = 0;

struct Result {
    std::string output;
    std::string errors;
    // The exit code, or minus the signal that ended it.
    int code = 0;
};

enum class Reader { all, none, interrupting };

// `none` closes the pipe the program writes to; `interrupting` leaves it full for a while and sends signals,
// which a write must survive.
Result run(const std::vector<std::string>& arguments, Reader reader = Reader::all, const char* input = "/dev/null")
{
    int out[2];
    int err[2];
    if (pipe(out) != 0 || pipe(err) != 0) {
        std::perror("pipe");
        std::exit(2);
    }
    const pid_t child = fork();
    if (child == 0) {
        signal(SIGPIPE, SIG_DFL);
        dup2(open(input, O_RDONLY), 0);
        dup2(out[1], 1);
        dup2(err[1], 2);
        for (int file : {out[0], out[1], err[0], err[1]}) {
            close(file);
        }
        std::vector<char*> argv = {const_cast<char*>(program)};
        for (const std::string& argument : arguments) {
            argv.push_back(const_cast<char*>(argument.c_str()));
        }
        argv.push_back(nullptr);
        execv(program, argv.data());
        _exit(127);
    }
    close(out[1]);
    close(err[1]);
    if (reader == Reader::none) {
        close(out[0]);
        out[0] = -1;
    }
    if (reader == Reader::interrupting) {
        for (int i = 0; i < 20; ++i) {
            usleep(5000);
            kill(child, SIGSTOP);
            kill(child, SIGCONT);
        }
    }
    Result result;
    pollfd files[] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
    while (files[0].fd >= 0 || files[1].fd >= 0) {
        poll(files, 2, -1);
        for (int i = 0; i < 2; ++i) {
            if (files[i].fd < 0 || files[i].revents == 0) {
                continue;
            }
            char buffer[65536];
            const ssize_t count = read(files[i].fd, buffer, sizeof(buffer));
            if (count <= 0) {
                close(files[i].fd);
                files[i].fd = -1;
            }
            else {
                (i == 0 ? result.output : result.errors).append(buffer, static_cast<size_t>(count));
            }
        }
    }
    int status = 0;
    waitpid(child, &status, 0);
    result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    return result;
}

void check(const char* name, const Result& result, int code, const std::string& output, const std::string& errors)
{
    if (result.code == code && result.output == output && result.errors == errors) {
        std::printf("ok      %s\n", name);
        return;
    }
    ++failures;
    std::printf("FAILED  %s: ended with %d, not %d\n  output (%zu bytes): %.200s\n  errors: %s\n", name, result.code, code, result.output.size(),
                result.output.c_str(), result.errors.c_str());
}

std::string contentsOf(const char* path)
{
    std::string text;
    if (FILE* file = std::fopen(path, "r")) {
        for (int c = std::fgetc(file); c != EOF; c = std::fgetc(file)) {
            text += static_cast<char>(c);
        }
        std::fclose(file);
    }
    return text;
}

// The program's `files` in a new folder: `folder/locked` and `secret` can't be used, `loop` leads to itself.
Result runFiles()
{
    char name[] = "/tmp/bobRuntimeTestsXXXXXX";
    if (mkdtemp(name) == nullptr) {
        std::perror("mkdtemp");
        std::exit(2);
    }
    const std::filesystem::path folder(name);
    std::filesystem::create_directories(folder / "folder" / "locked");
    std::filesystem::create_symlink("loop", folder / "loop");
    close(open((folder / "secret").c_str(), O_WRONLY | O_CREAT, 0));
    chmod((folder / "folder" / "locked").c_str(), 0500);
    Result result = run({"files", name, geteuid() == 0 ? "root" : "user"});
    chmod((folder / "folder" / "locked").c_str(), 0700);
    std::filesystem::remove_all(folder);
    return result;
}

// The program's `hash`, with BOB_HASH_SEED set to `seed`, or not set (null).
Result runHash(const char* seed)
{
    if (seed != nullptr) {
        setenv("BOB_HASH_SEED", seed, 1);
    }
    else {
        unsetenv("BOB_HASH_SEED");
    }
    Result result = run({"hash"});
    unsetenv("BOB_HASH_SEED");
    return result;
}

void checkDifferent(const char* name, const Result& a, const Result& b)
{
    check(name, {a.output == b.output ? "the same: " + a.output : "", a.errors + b.errors, a.code | b.code}, 0, "", "");
}

}

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: bobRuntimeTests <program>\n");
        return 2;
    }
    program = argv[1];
    const std::string end = "cleaned up\n";
    check("starts and ends", run({}), 0, "no arguments\n" + end, "");
    check("arguments", run({"arguments", "", "two words", "h\u00e9llo \u4e16\u754c, longer than an inline string", "\"q\\"}), 0,
          "[][two words][h\u00e9llo \u4e16\u754c, longer than an inline string][\"q\\]\n" + end, "");
    check("arguments that aren't UTF-8", run({"arguments", "a\xFF" "b\xC3"}), 0, "[a\uFFFD" "b\uFFFD]\n" + end, "");
    check("main's result", run({"result"}), 42, end, "");
    check("trap", run({"trap"}), 101, "before\n", "bob: runtime trap: index out of range\n");
    const Result leak = run({"leak"});
    check("leak report", {leak.output, leak.errors.substr(0, 23), leak.code}, 3, end, "bob: leak: 1 object(s),");
    const std::string mebibyte(1 << 20, 'x');
    check("large write", run({"write"}), 7, mebibyte + end, "");
    check("write to a pipe that stops and starts", run({"write"}, Reader::interrupting), 7, mebibyte + end, "");
    check("write to a closed pipe", run({"write"}, Reader::none), 7, "", "");
    check("memory", run({"memory"}), 0, end, "");
    check("messages and the class registry", run({"classes"}), 0, end, "");
    check("reference counts stop at their limit", run({"counts"}), 0, end, "");
    checkDifferent("hashes differ between runs", runHash(nullptr), runHash(nullptr));
    checkDifferent("and between seeds", runHash("7"), runHash("8"));
    check("the same seed repeats them", runHash("7"), 0, runHash("7").output, "");
    check("an empty seed is none", {"", runHash("").errors, 0}, 0, "", "");
    const Result badSeed = runHash("seven");
    check("a seed that isn't a number", {"", badSeed.errors, badSeed.code}, 0, "",
          "bob: BOB_HASH_SEED isn't a whole number from 0 to 18446744073709551615, so this run has a random seed\n");
    check("a message the class doesn't have", run({"unknown"}), 101, "",
          "bob: '(unnamed class: reflect level 'none')' doesn't understand 'x'\nbob: runtime trap: message not understood\n");
    check("files", runFiles(), 0, end, "");
    check("clocks", run({"clocks"}), 0, end, "");
    check("threads", run({"threads"}), 0, end, "");
    check("threads that C started", run({"foreign"}), 0, end, "");
    check("one that's still there at the end", run({"foreign stays"}), 0, end, "");
    const Result foreignLeak = run({"foreign leaks"});
    check("a leak on one", {foreignLeak.output, foreignLeak.errors.substr(0, 23), foreignLeak.code}, 0, end, "bob: leak: 1 object(s),");
    check("a trap on one", run({"foreign traps"}), 101, "", "bob: runtime trap: index out of range\n");
    check("a stack overflow", run({"overflow"}), 101, "", "bob: runtime trap: stack overflow\n");
    check("one on another thread", run({"overflow there"}), 101, "", "bob: runtime trap: stack overflow\n");
    check("a bad address isn't one", run({"bad address"}), -SIGSEGV, "", "");
    check("nor is a signal that's sent", run({"sent signal"}), -SIGSEGV, "", "");
    check("input", run({"input"}, Reader::all, systemFile), 0, contentsOf(systemFile) + end, "");
    check("no input", run({"input"}), 0, end, "");
    const std::string beside = std::filesystem::path(program).parent_path().string() + "/";
    check("libraries",
          run({"libraries", beside + "libbobTestPlugin" + librarySuffix, beside + "nothing" + librarySuffix,
               beside + "libbobTestPluginNeedsFunction" + librarySuffix, beside + "libbobTestPluginNeedsLibrary" + librarySuffix, systemFile, "",
               systemLibrary}),
          0, "plugin loaded\nloaded\nnotFound\nnotFound\nnotFound\nother\nnotFound\nloaded\n" + end, "");
    return failures == 0 ? 0 : 1;
}
