#include "bob/tooling/version.h"
#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "driver/objectEmitter.h"
#include "driver/programRecord.h"
#include "driver/temporaryFile.h"

#include <llvm/Support/raw_ostream.h>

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

// Tools compare the second line with the front end they were built with.
TEST(DriverOptions, VersionNamesTheFrontEnd)
{
    DriverOptions options;
    ASSERT_FALSE(parse({"--version"}, options));
    std::string output;
    std::string errors;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(errors);
    bob::driver::Driver driver(out, err);
    EXPECT_EQ(driver.run(options), 0);
    EXPECT_EQ(output, std::string("bobc ") + bob::tooling::bobVersion() + "\nfront end " + bob::tooling::frontEndId() + "\n");
    EXPECT_EQ(errors, "");
}

TEST(DriverOptions, ParsesInputAndOutput)
{
    DriverOptions options;
    EXPECT_FALSE(parse({"hello.ll", "-o", "out/hello.exe"}, options));
    EXPECT_EQ(options.inputPath, "hello.ll");
    EXPECT_EQ(options.outputPath, "out/hello.exe");
    EXPECT_FALSE(options.compileOnly);
}

TEST(ProgramRecord, ReadsWhatItWrote)
{
    bob::driver::ProgramRecord record;
    record.built = "O2 cpu=baseline compiler=12";
    record.source = "C:/my programs/app.bob";
    record.edited = -5;
    record.sharesRuntime = true;
    record.links = {"user32", "gdi32"};
    record.modules = {{"geometry", "1.4.11", "ab12", ""}, {"ui", "0.0.0", "cd34", "ui.dll"}};
    const std::string text = bob::driver::formatProgramRecord(record);
    const std::optional<bob::driver::ProgramRecord> read = bob::driver::parseProgramRecord(text);
    ASSERT_TRUE(read);
    EXPECT_EQ(bob::driver::formatProgramRecord(*read), text);
    EXPECT_EQ(read->source, record.source);
    EXPECT_EQ(read->edited, -5);
    EXPECT_TRUE(read->sharesRuntime);
    EXPECT_EQ(read->links, record.links);
    EXPECT_TRUE(read->runs.empty());
    ASSERT_EQ(read->modules.size(), 2u);
    EXPECT_EQ(read->modules[1].dll, "ui.dll");
    for (const std::string& broken : {std::string(), text.substr(0, text.size() - 4), "bob program record 0" + text.substr(20)}) {
        EXPECT_FALSE(bob::driver::parseProgramRecord(broken)) << broken;
    }
}

TEST(DriverOptions, TimePhases)
{
    DriverOptions plain;
    EXPECT_FALSE(parse({"a.bob"}, plain));
    EXPECT_FALSE(plain.timePhases);
    DriverOptions timed;
    EXPECT_FALSE(parse({"--time-phases", "a.bob"}, timed));
    EXPECT_TRUE(timed.timePhases);
}

// CS-02: bobc checks the IR only when asked, or in a debug build; code that fills in the options itself always gets the check.
TEST(DriverOptions, VerifyIr)
{
    EXPECT_TRUE(DriverOptions().verifyIr);
    DriverOptions plain;
    EXPECT_FALSE(parse({"a.bob"}, plain));
#ifdef NDEBUG
    EXPECT_FALSE(plain.verifyIr);
#else
    EXPECT_TRUE(plain.verifyIr);
#endif
    DriverOptions asked;
    EXPECT_FALSE(parse({"--verify-ir", "a.bob"}, asked));
    EXPECT_TRUE(asked.verifyIr);
    // It doesn't change the code, so nothing is rebuilt for it.
    EXPECT_EQ(bob::driver::buildStamp(asked), bob::driver::buildStamp(plain));
}

TEST(DriverOptions, WarningsAsErrors)
{
    DriverOptions plain;
    EXPECT_FALSE(parse({"a.bob"}, plain));
    EXPECT_FALSE(plain.warningsAsErrors);
    DriverOptions strict;
    EXPECT_FALSE(parse({"--warnings-as-errors", "a.bob"}, strict));
    EXPECT_TRUE(strict.warningsAsErrors);
    // What --make kept may have been built with warnings, so it's compiled again.
    EXPECT_NE(bob::driver::buildStamp(strict), bob::driver::buildStamp(plain));
}

TEST(DriverOptions, Subsystem)
{
    DriverOptions console;
    EXPECT_FALSE(parse({"a.bob"}, console));
    EXPECT_FALSE(console.windowsSubsystem);
    DriverOptions gui;
    EXPECT_FALSE(parse({"--target=windows", "--subsystem=windows", "a.bob"}, gui));
    EXPECT_TRUE(gui.windowsSubsystem);
    DriverOptions bad;
    EXPECT_EQ(parse({"--subsystem=posix", "a.bob"}, bad), "--subsystem takes console or windows, not 'posix'");
    DriverOptions freestanding;
    EXPECT_TRUE(parse({"--subsystem=windows", "--profile=uefi", "a.bob"}, freestanding).has_value());
}

// The same from an LLVM without arm64, which --check-targets= can still check macOS programs with.
TEST(DriverOptions, MacosProgramsAreForAnM1)
{
    const bob::TargetProcessor processor = bob::driver::targetProcessor(bob::TargetSystem::macos, "baseline");
    EXPECT_EQ(processor.features, (std::set<std::string>{"hasAes", "hasCrc32", "hasCrc32c", "hasDotProduct", "hasFp16", "hasLse", "hasNeon", "hasSha"}));
    EXPECT_EQ(processor.vectorSize, 16);
}

TEST(DriverOptions, Target)
{
    DriverOptions host;
    EXPECT_FALSE(parse({"a.bob"}, host));
    EXPECT_EQ(host.target, bob::hostSystem);

    DriverOptions windows;
    EXPECT_FALSE(parse({"--target=windows", "out/a.bob"}, windows));
    EXPECT_EQ(defaultOutputPath(windows), "out/a.exe");
    EXPECT_EQ(bob::driver::defaultModulePath(windows), "out/a.lib");
    EXPECT_EQ(bob::driver::buildStamp(windows).find("target="), std::string::npos);

    DriverOptions program;
    EXPECT_FALSE(parse({"--target=linux", "out/a.bob", "b.o", "libc.a"}, program));
    EXPECT_EQ(program.target, bob::TargetSystem::linuxGnu);
    EXPECT_EQ(program.linkInputs, (std::vector<std::string>{"b.o", "libc.a"}));
    EXPECT_EQ(defaultOutputPath(program), "out/a");
    EXPECT_EQ(bob::driver::defaultModulePath(program), "out/liba.a");
    EXPECT_EQ(bob::driver::interfacePathFor(program, "out/liba.a", "a"), "out/a.bobi");
    EXPECT_EQ(bob::driver::interfacePathFor(program, "out/other.a", "a"), "out/other.bobi");
    EXPECT_EQ(bob::driver::interfacePathFor(program, "out/libcore.io.a", "core.io"), "out/core.io.bobi");
    EXPECT_EQ(bob::driver::buildStamp(program), "O0 cpu=baseline profile=hosted target=linux reflect=invoke contracts=on traces=on");
    EXPECT_EQ(bob::targetOfStamp(bob::driver::buildStamp(program)), bob::TargetSystem::linuxGnu);
    EXPECT_EQ(bob::targetOfStamp(bob::driver::buildStamp(windows)), bob::TargetSystem::windows);
    DriverOptions object;
    EXPECT_FALSE(parse({"--target=linux", "-c", "a.bob"}, object));
    EXPECT_EQ(defaultOutputPath(object), "a.o");
    EXPECT_EQ(bob::driver::defaultModulePath(object), "a.o");

    DriverOptions mac;
    EXPECT_FALSE(parse({"--target=macos", "out/a.bob", "b.o"}, mac));
    EXPECT_EQ(mac.target, bob::TargetSystem::macos);
    EXPECT_EQ(defaultOutputPath(mac), "out/a");
    EXPECT_EQ(bob::driver::defaultModulePath(mac), "out/liba.a");
    EXPECT_EQ(bob::driver::buildStamp(mac), "O0 cpu=baseline profile=hosted target=macos reflect=invoke contracts=on traces=on");
    EXPECT_EQ(bob::targetOfStamp(bob::driver::buildStamp(mac)), bob::TargetSystem::macos);

    // A module --make compiles is for the same system.
    DriverOptions module = bob::driver::moduleOptions(program, "b.bob", "libb.a", {});
    DriverOptions child;
    EXPECT_FALSE(parse(bob::driver::moduleArguments(module, "units/list.txt"), child));
    EXPECT_EQ(child.target, bob::TargetSystem::linuxGnu);

    // Freestanding images have no system, and keep the Windows object format everywhere.
    DriverOptions uefi;
    EXPECT_FALSE(parse({"--profile=uefi", "a.bob"}, uefi));
    EXPECT_EQ(uefi.target, bob::TargetSystem::windows);

    auto refused = [](std::vector<std::string> args, const char* text) {
        DriverOptions options;
        const std::string message = parse(args, options).value_or("");
        EXPECT_NE(message.find(text), std::string::npos) << message;
    };
    DriverOptions checked;
    EXPECT_FALSE(parse({"--check-targets=linux,windows,linux", "--module-path=lib", "a.bob"}, checked));
    EXPECT_EQ(checked.checkTargets, (std::vector<bob::TargetSystem>{bob::TargetSystem::linuxGnu, bob::TargetSystem::windows}));
    DriverOptions ownFolder;
    EXPECT_FALSE(parse({"--check-targets=linux,macos", "platform/unix/a.bob"}, ownFolder));
    refused({"--check-targets=windows,solaris", "a.bob"}, "--check-targets takes windows, linux and macos, with commas between them, not 'solaris'");
    refused({"--check-targets=", "a.bob"}, "with commas between them, not ''");
    refused({"--check-targets=windows", "--target=linux", "a.bob"}, "so it can't be combined with --target");
    refused({"--check-targets=windows", "--make", "a.bob"}, "so it can't be combined with --make");
    refused({"--check-targets=windows", "-o", "a.exe", "a.bob"}, "so it can't be combined with -o");
    refused({"--check-targets=windows", "--profile=uefi", "a.bob"}, "so it can't be combined with --profile");
    refused({"--check-targets=windows"}, "--check-targets needs a .bob input");
    refused({"--check-targets=windows,macos", "--cpu=v3", "a.bob"}, "--cpu=v3 isn't a processor that --target=macos runs on");
    refused({"--check-targets=windows,linux", "lib/platform/linux/a.bob"}, "is in platform/linux, which isn't for windows; check a program that imports it");
    refused({"--target=solaris", "a.bob"}, "--target takes windows, linux or macos, not 'solaris'");
    refused({"--target=linux", "--profile=uefi", "a.bob"}, "--target=linux is for hosted programs");
    refused({"--target=linux", "--dll", "a.bob"}, "--dll isn't supported for --target=linux yet");
    refused({"--target=linux", "--subsystem=windows", "a.bob"}, "--subsystem=windows is for Windows programs");
    refused({"--target=linux", "a.bob", "user32.lib"}, "'user32.lib' isn't for --target=linux");
    refused({"--target=linux", "a.bob", "user32.def"}, "'user32.def' lists a Windows DLL's exports");
    refused({"--target=windows", "a.bob", "b.o"}, "'b.o' isn't for --target=windows");
    refused({"--target=macos", "--profile=uefi", "a.bob"}, "--target=macos is for hosted programs");
    refused({"--target=macos", "--subsystem=windows", "a.bob"}, "--subsystem=windows is for Windows programs, not --target=macos");
    refused({"--target=macos", "a.bob", "user32.lib"}, "'user32.lib' isn't for --target=macos");
    refused({"--target=macos", "--cpu=v3", "a.bob"}, "--cpu=v3 isn't a processor that --target=macos runs on");
    refused({bob::isX64(bob::hostSystem) ? "--target=macos" : "--target=linux", "--cpu=native", "a.bob"}, "--cpu=native isn't a processor that");
}

TEST(DriverOptions, Dll)
{
    DriverOptions dll;
    EXPECT_FALSE(parse({"--target=windows", "--dll", "mathlib.bob"}, dll));
    EXPECT_TRUE(dll.dll);
    EXPECT_EQ(bob::driver::defaultOutputPath(dll), "mathlib.dll");
    DriverOptions macos;
    EXPECT_FALSE(parse({"--target=macos", "--dll=bob", "libs/math.bob"}, macos));
    const std::string library = bob::driver::defaultOutputPath(macos);
    EXPECT_EQ(library, "libs/libmath.dylib");
    EXPECT_EQ(bob::driver::interfacePathFor(macos, library, "math"), "libs/math.bobi");
    EXPECT_EQ(bob::driver::interfacePathFor(macos, library, "math", ".h"), "libs/math.h");
    DriverOptions compileOnly;
    EXPECT_EQ(parse({"--target=windows", "--dll", "-c", "mathlib.bob"}, compileOnly), "--dll links a DLL, so it can't be combined with -c");
}

TEST(DriverOptions, Make)
{
    DriverOptions plain;
    EXPECT_FALSE(parse({"app.bob"}, plain));
    EXPECT_FALSE(plain.make);
    EXPECT_EQ(plain.jobs, 0u);

    DriverOptions make;
    EXPECT_FALSE(parse({"--make", "-j", "3", "--unit-output-dir=out/units", "--depfile=app.d", "app.bob"}, make));
    EXPECT_TRUE(make.make);
    EXPECT_FALSE(make.buildAll);
    EXPECT_EQ(make.jobs, 3u);
    EXPECT_EQ(make.unitOutputDir, "out/units");
    EXPECT_EQ(make.depFile, "app.d");

    DriverOptions all;
    EXPECT_FALSE(parse({"--build-all", "-j8", "app.bob"}, all));
    EXPECT_TRUE(all.make);
    EXPECT_TRUE(all.buildAll);
    EXPECT_EQ(all.jobs, 8u);
    DriverOptions jobs;
    EXPECT_FALSE(parse({"--make", "--jobs=2", "app.bob"}, jobs));
    EXPECT_EQ(jobs.jobs, 2u);

    DriverOptions zero;
    EXPECT_EQ(parse({"--make", "-j0", "app.bob"}, zero), "-j takes how many modules to compile at once, at least 1, not '0'");
    DriverOptions missing;
    EXPECT_EQ(parse({"app.bob", "-j"}, missing), "-j requires how many modules to compile at once");
    DriverOptions ir;
    EXPECT_EQ(parse({"--make", "app.ll"}, ir), "--make builds the modules a .bob file imports, so it needs a .bob input, not 'app.ll'");
    DriverOptions outputOnly;
    EXPECT_EQ(parse({"--unit-output-dir=units", "app.bob"}, outputOnly), "--unit-output-dir is where --make writes the modules it builds; add --make");
    DriverOptions compared;
    EXPECT_FALSE(parse({"--target=windows", "--dll=bob", "--compare-interface=old/kit.bobi", "kit.bob"}, compared));
    EXPECT_EQ(compared.compareInterface, "old/kit.bobi");
    DriverOptions comparedStatic;
    EXPECT_NE(parse({"--compare-interface=old/kit.bobi", "kit.bob"}, comparedStatic).value_or("").find("add --dll=bob"), std::string::npos);

    DriverOptions pinned;
    EXPECT_FALSE(parse({"--module-interface=geometry=out/geometry.bobi", "app.bob"}, pinned));
    ASSERT_EQ(pinned.moduleInterfaces.size(), 1u);
    EXPECT_EQ(pinned.moduleInterfaces[0].first, "geometry");
    EXPECT_EQ(pinned.moduleInterfaces[0].second, "out/geometry.bobi");
    DriverOptions badPin;
    EXPECT_TRUE(parse({"--module-interface=geometry", "app.bob"}, badPin).has_value());
}

// `--link-list=`, `--module-path-list=` and `--module-interface-list=`: a file with an entry on each line, which counts
// as if it stood in the option's place.
TEST(DriverOptions, ListsAreReadFromFiles)
{
    bob::driver::TemporaryFile links;
    bob::driver::TemporaryFile paths;
    bob::driver::TemporaryFile interfaces;
    ASSERT_FALSE(links.write("\xEF\xBB\xBF" "libs/one.obj\r\n\r\nwith spaces/caf\xC3\xA9.lib\r\nuser32.def", "txt"));
    ASSERT_FALSE(paths.write("second\nthird\n", "txt"));
    ASSERT_FALSE(interfaces.write("a=out/a.bobi\nb=out/x=y/b.bobi\n", "txt"));
    DriverOptions options;
    EXPECT_EQ(parse({"--target=windows", "first.obj", "--link-list=" + links.path(), "last.obj", "--module-path=first", "--module-path-list=" + paths.path(), "--module-path=fourth",
                     "--module-interface-list=" + interfaces.path(), "--module-interface=c=c.bobi", "app.bob"},
                    options),
              std::nullopt);
    EXPECT_EQ(options.inputPath, "app.bob");
    EXPECT_EQ(options.linkInputs, (std::vector<std::string>{"first.obj", "libs/one.obj", "with spaces/caf\xC3\xA9.lib", "last.obj"}));
    EXPECT_EQ(options.defInputs, std::vector<std::string>{"user32.def"});
    EXPECT_EQ(options.modulePaths, (std::vector<std::string>{"first", "second", "third", "fourth"}));
    EXPECT_EQ(options.moduleInterfaces, (std::vector<std::pair<std::string, std::string>>{{"a", "out/a.bobi"}, {"b", "out/x=y/b.bobi"}, {"c", "c.bobi"}}));
    EXPECT_EQ(options.listFiles, (std::vector<std::string>{links.path(), paths.path(), interfaces.path()}));

    const auto errorOf = [](const std::string& option) {
        DriverOptions ignored;
        return parse({option, "app.bob"}, ignored).value_or("");
    };
    EXPECT_EQ(errorOf("--link-list="), "--link-list needs a file with an .obj, .lib, .def, .o or .a file on each line");
    EXPECT_EQ(errorOf("--module-path-list=nowhere/list.txt"), "--module-path-list: cannot read 'nowhere/list.txt'");
    EXPECT_EQ(errorOf("--link-list=" + paths.path()), paths.path() + ":1: --link-list takes an .obj, .lib, .def, .o or .a file on each line, not 'second'");
    bob::driver::TemporaryFile bad;
    ASSERT_FALSE(bad.write("a=a.bobi\n\nb\n", "txt"));
    EXPECT_EQ(errorOf("--module-interface-list=" + bad.path()),
              bad.path() + ":3: --module-interface-list takes a module and its interface, as in geometry=out/geometry.bobi, on each line, not 'b'");
    bob::driver::TemporaryFile wide;
    ASSERT_FALSE(wide.write(std::string("\xFF\xFE" "a\0", 4), "txt"));
    EXPECT_EQ(errorOf("--link-list=" + wide.path()), "--link-list: '" + wide.path() + "' isn't UTF-8 text");
}

// What a module compiled by --make gets: the options its code depends on, never --make itself.
TEST(DriverOptions, ModuleArguments)
{
    DriverOptions options;
    EXPECT_FALSE(parse({"--target=windows", "--make", "--verify-ir", "-O2", "--cpu=v3", "--contracts=off", "--module-path=libs", "--subsystem=windows", "app.bob"}, options));
    options.runtimeDir = "rt";
    EXPECT_EQ(bob::driver::buildStamp(options), "O2 cpu=v3 profile=hosted reflect=invoke contracts=off traces=off");
    DriverOptions module = bob::driver::moduleOptions(options, "libs/geometry.bob", "units/geometry.lib", {{"base", "units/base.bobi"}});
    EXPECT_FALSE(module.make);
    EXPECT_FALSE(module.windowsSubsystem);
    EXPECT_EQ(bob::driver::buildStamp(module), bob::driver::buildStamp(options));
    std::vector<std::string> expected = {"libs/geometry.bob", "-o", "units/geometry.lib", "-O2", "--cpu=v3", "--reflect-max=invoke", "--contracts=off", "--verify-ir",
                                         "--runtime-dir=rt", "--module-path=libs", "--module-interface-list=units/list.txt"};
    if (bob::hostSystem != bob::TargetSystem::windows) {
        expected.insert(std::find(expected.begin(), expected.end(), "--reflect-max=invoke"), "--target=windows");
    }
    EXPECT_EQ(bob::driver::moduleArguments(module, "units/list.txt"), expected);
    // The child parses them back into the same options.
    bob::driver::TemporaryFile interfaces;
    ASSERT_FALSE(interfaces.write(bob::driver::moduleInterfaceList(module), "txt"));
    DriverOptions child;
    EXPECT_FALSE(parse(bob::driver::moduleArguments(module, interfaces.path()), child));
    EXPECT_EQ(bob::driver::buildStamp(child), bob::driver::buildStamp(options));
    EXPECT_EQ(child.moduleInterfaces, module.moduleInterfaces);
    EXPECT_TRUE(child.verifyIr);

    // A module that is a bob DLL is built as one again.
    module.dll = true;
    module.bobDll = true;
    DriverOptions dllChild;
    EXPECT_FALSE(parse(bob::driver::moduleArguments(module, interfaces.path()), dllChild));
    EXPECT_TRUE(dllChild.dll && dllChild.bobDll);

    // Debug info is one of them.
    EXPECT_FALSE(options.debugInfo);
    options.debugInfo = true;
    EXPECT_EQ(bob::driver::buildStamp(options), "O2 cpu=v3 profile=hosted reflect=invoke contracts=off traces=off debug=on");
    module = bob::driver::moduleOptions(options, "libs/geometry.bob", "units/geometry.lib", {});
    DriverOptions debugChild;
    EXPECT_FALSE(parse(bob::driver::moduleArguments(module, "units/list.txt"), debugChild));
    EXPECT_TRUE(debugChild.debugInfo);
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
    EXPECT_FALSE(parse({"--target=windows", "switch.OBJ", "kernel.bob", "user32.lib", "gdi32.def"}, options));
    EXPECT_EQ(options.inputPath, "kernel.bob");
    EXPECT_EQ(options.linkInputs, (std::vector<std::string>{"switch.OBJ", "user32.lib"}));
    EXPECT_EQ(options.defInputs, (std::vector<std::string>{"gdi32.def"}));

    DriverOptions compileOnly;
    std::optional<std::string> error = parse({"--target=windows", "-c", "kernel.bob", "switch.obj"}, compileOnly);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("-c doesn't link"), std::string::npos) << *error;

    DriverOptions alone;
    error = parse({"--target=windows", "switch.obj"}, alone);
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

TEST(DriverOptions, HelpSaysWhatLinuxLacks)
{
    const std::string usage = bob::driver::driverUsage();
    EXPECT_NE(usage.find("; --dll isn't supported for Linux yet"), std::string::npos) << usage;
    EXPECT_NE(usage.find("(DWARF in it for Linux"), std::string::npos) << usage;
    EXPECT_EQ(usage.find("-g aren't supported"), std::string::npos) << usage;
}

TEST(DriverOptions, DefaultOutputPath)
{
    DriverOptions options;
    options.target = bob::TargetSystem::windows;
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
