// `@[links: "x"]` in programs for Linux: libx.so, then libx.a, by LD6's rule (docs/semantics.md, "Import libraries").
// The C libraries are compiled in WSL, where the programs run.

#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "linuxFixtures.h"

#include <gtest/gtest.h>

#include <llvm/Support/raw_ostream.h>

#include <fstream>
#include <functional>

namespace {

class LinuxLinks : public bob::test::WorkFolder {
protected:
    void SetUp() override
    {
        WorkFolder::SetUp();
        if (bob::hostSystem != bob::TargetSystem::windows) {
            GTEST_SKIP() << "it runs Linux programs through WSL";
        }
        if (const std::string missing = whatIsMissingForLinux(); !missing.empty()) {
            GTEST_SKIP() << missing;
        }
        if (shell("command -v cc && command -v ar") != 0) {
            GTEST_SKIP() << "no C compiler in WSL to make the libraries with";
        }
    }

    void write(const std::string& name, const std::string& text) const { std::ofstream(workPath(name.c_str()), std::ios::binary) << text; }

    // In the work folder, as Linux sees it.
    int shell(const std::string& script) const
    {
        std::string error;
        return execute(bob::test::onLinux(std::string(workDir_), {"timeout", "50", "bash", "-c", "set -e; " + script}), error);
    }

    std::string messages() const { return bob::test::readFileOrEmpty(workPath("stdout.txt")) + bob::test::readFileOrEmpty(workPath("stderr.txt")); }

    int build(const std::string& name, std::string& output, const std::function<void(bob::driver::DriverOptions&)>& configure = {}) const
    {
        bob::driver::DriverOptions options;
        options.target = bob::TargetSystem::linuxGnu;
        options.inputPath = workPath(name.c_str());
        options.runtimeDir = BOB_TEST_LINUX_RUNTIME_DIR;
        if (configure) {
            configure(options);
        }
        output.clear();
        llvm::raw_string_ostream stream(output);
        return bob::driver::Driver(stream, stream).run(options);
    }

    // A program whose exit code is what the C function `answer` of the library `name` returns.
    static std::string answerOf(const std::string& name)
    {
        return "@[links: \"" + name + "\"] program app, 1.0.0\n{\n    @[extern: \"C\"] msg answer -> int32;\n"
               "    msg main: (args: array) -> int32 { return unsafe (self answer); }\n}\n";
    }
};

// A shared library with a run-time name of its own and one without, and an archive; and an imported module's, which is
// in the module's folder. The shared ones call libc functions that bob's stub of libc hasn't.
TEST_F(LinuxLinks, AProgramLinksItsLibrariesAndItsModules)
{
    ASSERT_EQ(shell("mkdir -p lib binding\n"
                    "echo '#include <stdio.h>\n#include <stdlib.h>\nint named(void) { char* text = malloc(8); int n = snprintf(text, 8, \"%d\", 1234); free(text); return n; }' > named.c\n"
                    "echo '#include <string.h>\nint unnamed(const char* text) { return strrchr(text, 47) != 0 ? 30 : 0; }' > unnamed.c\n"
                    "echo 'int archived(void) { return 200; }' > archived.c\n"
                    "echo 'int deep(void) { return 4000; }' > deep.c\n"
                    "cc -shared -fPIC -Wl,-soname,libnamed.so.1 named.c -o libnamed.so.1; cp libnamed.so.1 lib/libnamed.so\n"
                    "cc -shared -fPIC unnamed.c -o libunnamed.so; mv libunnamed.so lib/; cp lib/libunnamed.so .; mv libunnamed.so kept.so\n"
                    "cc -c archived.c; ar rcs lib/libarchived.a archived.o\n"
                    "cc -c deep.c; ar rcs binding/libdeep.a deep.o"),
              0)
        << messages();
    write("binding/binding.bob", "@[links: \"deep\"] module binding, 1.0.0\n{\n    interface { @[extern: \"C\"] msg deep -> int32; }\n}\n");
    write("app.bob", "@[links: \"named, unnamed, archived\"] program app, 1.0.0\nimport binding;\n{\n"
                     "    @[extern: \"C\"] msg named -> int32;\n    @[extern: \"C\"] msg unnamed: (text: string) -> int32;\n    @[extern: \"C\"] msg archived -> int32;\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        sum := unsafe (self named) + unsafe (self unnamed: \"a/b\") + unsafe (self archived) + unsafe (binding deep);\n"
                     "        return if sum = 4234 { 0 } else { 1 };\n    }\n}\n");
    std::string output;
    ASSERT_EQ(build("binding/binding.bob", output), 0) << output;
    for (int level : {0, 2}) {
        ASSERT_EQ(build("app.bob", output,
                        [&](bob::driver::DriverOptions& options) {
                            options.moduleInterfaces = {{"binding", workPath("binding/binding.bobi")}};   // only it says where libdeep is
                            options.modulePaths = {workPath("lib")};
                            options.optLevel = level;
                        }),
                  0)
            << output;
        // It names them as the dynamic linker looks for them, without this machine's folders, and finds them beside itself.
        const std::string image = bob::test::readFileOrEmpty(workPath("app"));
        for (const char* name : {"libnamed.so.1", "libunnamed.so"}) {
            EXPECT_NE(image.find(std::string("\0", 1) + name + std::string("\0", 1)), std::string::npos) << name;
        }
        EXPECT_EQ(shell("mv kept.so libunnamed.so; code=0; ./app || code=$?; mv libunnamed.so kept.so; exit $code"), 0) << messages();
    }
}

// The source's folder, --module-path=, --sdk-lib-path=; in each, the .so before the .a.
TEST_F(LinuxLinks, TheFirstFolderWins)
{
    ASSERT_EQ(shell("mkdir -p second third\n"
                    "make() { echo \"int answer(void) { return $1; }\" > t.c; cc -c -fPIC t.c; }\n"
                    "make 11; cc -shared -Wl,-soname,libpick1.so t.o -o libpick.so; cp libpick.so libpick1.so\n"
                    "make 12; ar rcs libpick.a t.o\n"
                    "make 21; cc -shared -Wl,-soname,libpick2.so t.o -o second/libpick.so; cp second/libpick.so libpick2.so\n"
                    "make 22; ar rcs second/libpick.a t.o\n"
                    "make 31; cc -shared -Wl,-soname,libpick3.so t.o -o third/libpick.so; cp third/libpick.so libpick3.so\n"
                    "make 32; ar rcs third/libpick.a t.o"),
              0)
        << messages();
    write("app.bob", answerOf("pick"));
    const auto configure = [&](bob::driver::DriverOptions& options) {
        options.modulePaths = {workPath("second")};
        options.sdkLibPath = workPath("third");
    };
    std::string output;
    for (const auto& [library, answer] : {std::pair("libpick.so", 11), std::pair("libpick.a", 12), std::pair("second/libpick.so", 21), std::pair("second/libpick.a", 22),
                                          std::pair("third/libpick.so", 31), std::pair("third/libpick.a", 32)}) {
        ASSERT_EQ(build("app.bob", output, configure), 0) << library << "\n" << output;
        EXPECT_EQ(shell("./app"), answer) << library << messages();
        llvm::sys::fs::remove(workPath(library));
    }
    EXPECT_EQ(build("app.bob", output, configure), 1);
    EXPECT_NE(output.find("this unit links 'pick', but there's no libpick.so or .a in " + workPath("").substr(0, workPath("").size() - 1)), std::string::npos) << output;
    EXPECT_NE(output.find(workPath("second") + ", " + workPath("third")), std::string::npos) << output;
}

// One without a run-time name is given to the linker by its name alone. Another library's folder may have one of that name.
TEST_F(LinuxLinks, AnotherLibrarysFolderDoesntCount)
{
    ASSERT_EQ(shell("mkdir lib\n"
                    "echo 'int first(void) { return 1; }' > t.c; cc -shared -fPIC -Wl,-soname,libfirst.so.1 t.c -o libfirst.so.1; cp libfirst.so.1 lib/libfirst.so\n"
                    "echo 'int answer(void) { return 7; }' > t.c; cc -shared -fPIC t.c -o libplain.so\n"
                    "echo 'int wrong(void) { return 9; }' > t.c; cc -shared -fPIC t.c -o lib/libplain.so; cc -c t.c; ar rcs extra.a t.o"),
              0)
        << messages();
    write("app.bob", answerOf("first, plain"));
    std::string output;
    ASSERT_EQ(build("app.bob", output, [&](bob::driver::DriverOptions& options) { options.modulePaths = {workPath("lib")}; }), 0) << output;
    EXPECT_EQ(shell("./app"), 7) << messages();

    // The same through a file, as more libraries than a command line takes need.
    const std::string extra = workPath("extra.a");
    ASSERT_EQ(build("app.bob", output,
                    [&](bob::driver::DriverOptions& options) {
                        options.modulePaths = {workPath("lib")};
                        options.linkInputs.assign(40000 / extra.size(), extra);
                    }),
              0)
        << output;
    EXPECT_EQ(shell("./app"), 7) << messages();
}

// A development package's .so may be a text for the linker that names the real ones, beside it.
TEST_F(LinuxLinks, ALinkerScriptNamesOthers)
{
    ASSERT_EQ(shell("mkdir lib\n"
                    "echo 'int part(void); int answer(void) { return part() + 2; }' > whole.c; echo 'int part(void) { return 40; }' > part.c\n"
                    "cc -shared -fPIC -Wl,-soname,libwhole.so.6 whole.c -o lib/libwhole.so.6; cc -shared -fPIC -Wl,-soname,libpart.so.6 part.c -o lib/libpart.so\n"
                    "cp lib/libwhole.so.6 .; cp lib/libpart.so libpart.so.6\n"
                    "echo 'INPUT(libwhole.so.6 -lpart)' > lib/libwhole.so"),
              0)
        << messages();
    write("app.bob", answerOf("whole"));
    std::string output;
    ASSERT_EQ(build("app.bob", output, [&](bob::driver::DriverOptions& options) { options.modulePaths = {workPath("lib")}; }), 0) << output;
    EXPECT_EQ(shell("./app"), 42) << messages();
}

}
