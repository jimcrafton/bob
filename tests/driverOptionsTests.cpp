#include "driver/driverOptions.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using bob::driver::DriverOptions;
using bob::driver::defaultOutputPath;
using bob::driver::parseDriverArguments;

namespace {

std::optional<std::string> parse(std::vector<std::string> args, DriverOptions& options)
{
    return parseDriverArguments(args, options);
}

}

TEST(DriverOptions, ParsesInputAndOutput)
{
    DriverOptions options;
    EXPECT_FALSE(parse({"hello.ll", "-o", "out/hello.exe"}, options));
    EXPECT_EQ(options.inputPath, "hello.ll");
    EXPECT_EQ(options.outputPath, "out/hello.exe");
    EXPECT_FALSE(options.compileOnly);
}

TEST(DriverOptions, Subsystem)
{
    DriverOptions console;
    EXPECT_FALSE(parse({"a.bob"}, console));
    EXPECT_FALSE(console.windowsSubsystem);
    DriverOptions gui;
    EXPECT_FALSE(parse({"--subsystem=windows", "a.bob"}, gui));
    EXPECT_TRUE(gui.windowsSubsystem);
    DriverOptions bad;
    EXPECT_EQ(parse({"--subsystem=posix", "a.bob"}, bad), "--subsystem takes console or windows, not 'posix'");
    DriverOptions freestanding;
    EXPECT_TRUE(parse({"--subsystem=windows", "--profile=uefi", "a.bob"}, freestanding).has_value());
}

TEST(DriverOptions, Dll)
{
    DriverOptions dll;
    EXPECT_FALSE(parse({"--dll", "mathlib.bob"}, dll));
    EXPECT_TRUE(dll.dll);
    EXPECT_EQ(bob::driver::defaultOutputPath(dll), "mathlib.dll");
    DriverOptions compileOnly;
    EXPECT_EQ(parse({"--dll", "-c", "mathlib.bob"}, compileOnly), "--dll links a DLL, so it can't be combined with -c");
}

TEST(DriverOptions, Lint)
{
    DriverOptions off;
    EXPECT_FALSE(parse({"a.bob"}, off));
    EXPECT_EQ(off.lint, bob::driver::LintMode::off);
    DriverOptions warn;
    EXPECT_FALSE(parse({"--lint", "a.bob"}, warn));
    EXPECT_EQ(warn.lint, bob::driver::LintMode::warn);
    DriverOptions fix;
    EXPECT_FALSE(parse({"--lint=fix", "a.bob"}, fix));
    EXPECT_EQ(fix.lint, bob::driver::LintMode::fix);
}

TEST(DriverOptions, ObjectsAndLibrariesAreLinkInputs)
{
    DriverOptions options;
    EXPECT_FALSE(parse({"switch.OBJ", "kernel.bob", "user32.lib", "gdi32.def"}, options));
    EXPECT_EQ(options.inputPath, "kernel.bob");
    EXPECT_EQ(options.linkInputs, (std::vector<std::string>{"switch.OBJ", "user32.lib"}));
    EXPECT_EQ(options.defInputs, (std::vector<std::string>{"gdi32.def"}));

    DriverOptions compileOnly;
    std::optional<std::string> error = parse({"-c", "kernel.bob", "switch.obj"}, compileOnly);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("-c doesn't link"), std::string::npos) << *error;

    DriverOptions alone;
    error = parse({"switch.obj"}, alone);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("no .bob or .ll input"), std::string::npos) << *error;
}

TEST(DriverOptions, ContractsSwitch)
{
    DriverOptions options;
    EXPECT_FALSE(options.contractsOff);
    EXPECT_FALSE(parse({"--contracts=off", "a.bob"}, options));
    EXPECT_TRUE(options.contractsOff);
    DriverOptions bad;
    std::optional<std::string> error = parse({"--contracts=debug", "a.bob"}, bad);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("--contracts takes off or on"), std::string::npos) << *error;
}

TEST(DriverOptions, ParsesValueOptions)
{
    DriverOptions options;
    EXPECT_FALSE(parse({"--linker=C:/llvm/lld-link.exe", "--runtime-dir=D:/rt", "--sdk-lib-path=D:/sdk", "-c", "-v", "a.ll"}, options));
    EXPECT_EQ(options.linkerPath, "C:/llvm/lld-link.exe");
    EXPECT_EQ(options.runtimeDir, "D:/rt");
    EXPECT_EQ(options.sdkLibPath, "D:/sdk");
    EXPECT_TRUE(options.compileOnly);
    EXPECT_TRUE(options.verbose);
}

TEST(DriverOptions, RejectsUnknownOption)
{
    DriverOptions options;
    std::optional<std::string> error = parse({"--frobnicate", "a.ll"}, options);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("--frobnicate"), std::string::npos);
}

TEST(DriverOptions, RequiresInput)
{
    DriverOptions options;
    EXPECT_TRUE(parse({"-v"}, options));
}

TEST(DriverOptions, RejectsSecondInput)
{
    DriverOptions options;
    EXPECT_TRUE(parse({"a.ll", "b.ll"}, options));
}

TEST(DriverOptions, MissingOutputValue)
{
    DriverOptions options;
    EXPECT_TRUE(parse({"a.ll", "-o"}, options));
}

TEST(DriverOptions, HelpNeedsNoInput)
{
    DriverOptions options;
    EXPECT_FALSE(parse({"--help"}, options));
    EXPECT_TRUE(options.showHelp);
}

TEST(DriverOptions, DefaultOutputPath)
{
    DriverOptions options;
    options.inputPath = "dir.v2/prog.ll";
    EXPECT_EQ(defaultOutputPath(options), "dir.v2/prog.exe");
    options.compileOnly = true;
    EXPECT_EQ(defaultOutputPath(options), "dir.v2/prog.obj");
    options.inputPath = "dir.v2/noext";
    EXPECT_EQ(defaultOutputPath(options), "dir.v2/noext.obj");
    options.outputPath = "x.obj";
    EXPECT_EQ(defaultOutputPath(options), "x.obj");
}

TEST(DriverOptions, Profiles)
{
    DriverOptions hosted;
    EXPECT_FALSE(parse({"kernel.bob"}, hosted));
    EXPECT_EQ(hosted.profile, bob::driver::Profile::hosted);
    EXPECT_FALSE(bob::driver::isFreestanding(hosted));

    DriverOptions uefi;
    EXPECT_FALSE(parse({"--profile=uefi", "boot.bob"}, uefi));
    EXPECT_EQ(uefi.profile, bob::driver::Profile::uefi);
    EXPECT_EQ(uefi.entrySymbol, "efi_main");
    EXPECT_EQ(defaultOutputPath(uefi), "boot.efi");

    DriverOptions freestanding;
    EXPECT_FALSE(parse({"--profile=freestanding", "--entry=kernelStart", "kernel.bob"}, freestanding));
    EXPECT_TRUE(bob::driver::isFreestanding(freestanding));
    EXPECT_EQ(freestanding.entrySymbol, "kernelStart");
    EXPECT_EQ(defaultOutputPath(freestanding), "kernel.exe");

    struct Case {
        std::vector<std::string> args;
        const char* expected;
    };
    const Case cases[] = {
        {{"--profile=freestanding", "kernel.bob"}, "needs --entry=<symbol>"},
        {{"--entry=start", "kernel.bob"}, "--entry is for --profile=freestanding"},
        {{"--profile=embedded", "kernel.bob"}, "--profile takes hosted, freestanding or uefi"},
    };
    for (const Case& c : cases) {
        DriverOptions options;
        std::optional<std::string> error = parse(c.args, options);
        ASSERT_TRUE(error) << c.expected;
        EXPECT_NE(error->find(c.expected), std::string::npos) << *error;
    }
    DriverOptions object;
    EXPECT_FALSE(parse({"--profile=freestanding", "-c", "kernel.bob"}, object));
}
