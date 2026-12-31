#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "hostSystem.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <cstdint>
#include <optional>
#include <fstream>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace {

std::string readFile(const std::string& path)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
    return buffer ? std::string((*buffer)->getBuffer()) : std::string();
}

class Freestanding : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobUefi", workDir_));
    }

    void TearDown() override
    {
        llvm::sys::fs::remove_directories(workDir_);
    }

    std::string workPath(const std::string& name) const
    {
        llvm::SmallString<260> path(workDir_);
        llvm::sys::path::append(path, name);
        return std::string(path);
    }

    int build(const std::string& outputPath, int optLevel, std::string& output, const std::string& program = "uefiHello",
              std::vector<std::string> linkInputs = {})
    {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/uefi/" + program + ".bob";
        options.linkInputs = std::move(linkInputs);
        options.outputPath = outputPath;
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.profile = bob::driver::Profile::uefi;
        options.entrySymbol = "efi_main";
        options.optLevel = optLevel;
        options.modulePaths.push_back(workPath("modules"));
        if (int result = buildModules({"pcBoot"}, {}, optLevel, output); result != 0) {
            return result;
        }
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    }

    // tests/programs/boot/<program>.bob: the loader (uefi) or the kernel (freestanding, entry kernelStart).
    int buildBoot(const std::string& program, bool kernel, const std::string& outputPath, int optLevel, std::string& output)
    {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/boot/" + program + ".bob";
        options.outputPath = outputPath;
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.profile = kernel ? bob::driver::Profile::freestanding : bob::driver::Profile::uefi;
        options.entrySymbol = kernel ? "kernelStart" : "efi_main";
        options.optLevel = optLevel;
        options.modulePaths.push_back(workPath("modules"));
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    }

    // Modules of tests/programs/boot into <work>/modules: static ones, then bob DLLs
    // built for Windows with `--dll=bob` like any other.
    int buildModules(const std::vector<std::string>& statics, const std::vector<std::string>& dlls, int optLevel, std::string& output)
    {
        std::string directory = workPath("modules");
        llvm::sys::fs::create_directories(directory);
        std::vector<std::string> names = statics;
        names.insert(names.end(), dlls.begin(), dlls.end());
        for (size_t i = 0; i < names.size(); ++i) {
            std::string source = directory + "/" + names[i] + ".bob";
            if (llvm::sys::fs::copy_file(std::string(BOB_TEST_PROGRAMS_DIR) + "/boot/" + names[i] + ".bob", source)) {
                output = "can't copy " + names[i] + ".bob";
                return 1;
            }
            bob::driver::DriverOptions options;
            options.inputPath = source;
            options.runtimeDir = BOB_TEST_RUNTIME_DIR;
            options.optLevel = optLevel;
            options.dll = i >= statics.size();
            options.bobDll = options.dll;
            llvm::raw_string_ostream out(output);
            bob::driver::Driver driver(out, out);
            if (int result = driver.run(options); result != 0) {
                return result;
            }
        }
        return 0;
    }

    // Builds tests/programs/boot/<program>.bob as a Windows program over `module` and runs it:
    // its exit code, and what it printed (or why it didn't build) in `output`.
    int runHosted(const std::string& program, const std::string& module, const std::vector<std::string>& arguments, int optLevel, std::string& output)
    {
        if (int result = buildModules({module}, {}, optLevel, output); result != 0) {
            return result;
        }
        std::string exe = workPath(program + ".exe");
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/boot/" + program + ".bob";
        options.outputPath = exe;
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = optLevel;
        options.modulePaths.push_back(workPath("modules"));
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        if (int result = driver.run(options); result != 0) {
            return result;
        }
        std::string printed = workPath(program + ".txt");
        llvm::StringRef printedRef(printed);
        std::optional<llvm::StringRef> redirects[] = {std::nullopt, printedRef, printedRef};
        std::vector<llvm::StringRef> args = {exe};
        args.insert(args.end(), arguments.begin(), arguments.end());
        std::string error;
        int exitCode = llvm::sys::ExecuteAndWait(exe, args, std::nullopt, redirects, 60, 0, &error);
        output += error + readFile(printed);
        return exitCode;
    }

    llvm::SmallString<260> workDir_;
};

uint32_t readU32(const std::string& bytes, size_t offset)
{
    uint32_t value = 0;
    for (size_t i = 0; i < 4 && offset + i < bytes.size(); ++i) {
        value |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + i])) << (8 * i);
    }
    return value;
}

std::optional<std::string> findQemu()
{
    llvm::ErrorOr<std::string> found = llvm::sys::findProgramByName("qemu-system-x86_64", {"C:/Program Files/qemu"});
    if (!found) {
        return std::nullopt;
    }
    return *found;
}

// Boots the EFI system partition `esp` with OVMF; COM1 goes to `serial`. The exit
// code is isa-debug-exit's (value << 1) | 1.
int boot(const std::string& qemu, const std::string& firmware, const std::string& esp, const std::string& serial, std::string& error)
{
    std::string pflash = "if=pflash,format=raw,readonly=on,file=" + firmware;
    std::string drive = "format=raw,file=fat:rw:" + esp;
    std::string serialArg = "file:" + serial;
    llvm::StringRef args[] = {qemu,       "-nodefaults", "-machine", "q35",  "-m",     "256",
                              "-display", "none",        "-drive",   pflash, "-drive", drive,
                              "-serial",  serialArg,     "-device",  "isa-debug-exit,iobase=0xf4,iosize=0x04", "-no-reboot"};
    return llvm::sys::ExecuteAndWait(qemu, args, std::nullopt, {}, 120, 0, &error);
}

}

// A DLL a kernel loads (P12-20) imports runtime functions by name, and the kernel resolves
// them from runtimeExports.inc. Every runtime name codegen uses must be listed there,
// apart from those no DLL can import.
TEST(RuntimeExports, ListEveryRuntimeFunctionCodegenCalls)
{
    std::string listText = readFile(std::string(BOB_TEST_SOURCE_DIR) + "/runtime/core/runtimeExports.inc");
    ASSERT_FALSE(listText.empty());
    std::set<std::string> listed;
    std::regex entry(R"(BOB_RUNTIME_(?:FUNCTION|DATA)\((\w+)\))");
    for (auto it = std::sregex_iterator(listText.begin(), listText.end(), entry); it != std::sregex_iterator(); ++it) {
        listed.insert((*it)[1].str());
    }
    // The program entry's, a macOS library's start, compile-time code's, and the freestanding loader itself.
    const std::set<std::string> notImported = {"bobRunProgram", "bobStartImage", "bobLibraryImage", "bobCompilerDiagnostic", "bobLibraryLoadImage"};
    std::regex name(R"re("(bob[A-Z_]\w*)")re");
    std::error_code ec;
    size_t files = 0;
    for (llvm::sys::fs::directory_iterator it(std::string(BOB_TEST_SOURCE_DIR) + "/compiler/codegen", ec), end; it != end && !ec; it.increment(ec)) {
        if (llvm::sys::path::extension(it->path()) != ".cpp") {
            continue;
        }
        ++files;
        std::string text = readFile(it->path());
        for (auto match = std::sregex_iterator(text.begin(), text.end(), name); match != std::sregex_iterator(); ++match) {
            std::string symbol = (*match)[1].str();
            EXPECT_TRUE(listed.count(symbol) != 0 || notImported.count(symbol) != 0)
                << symbol << " (" << llvm::sys::path::filename(it->path()).str() << ") is missing from runtimeExports.inc";
        }
    }
    EXPECT_GT(files, 5u);
}

// A module's source can serve hosted and freestanding programs: what needs a system goes on a side that isn't used here.
TEST_F(Freestanding, UnusedSidesMayUseTheSystem)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    const std::string source = workPath("both.bob");
    std::ofstream(source) << R"(program both, 1.0.0
{
    @[extern: "C"] unsafe msg hostOnly: (n: int32) -> int32;
    extends Platform {
        unsafe msg allocatePages: (count: uint64) -> [pointer to: uint8]? { return nil; }
        unsafe msg freePages: (p: pointer to: uint8) count: (count: uint64) { }
        msg write: (b: slice of: uint8) stream: (s: int32) { }
        msg halt: (reason: int32) { }
    }
    msg save: (text: string) -> bool {
        if Target profile = TargetProfile hosted {
            file := File open: "a" mode: FileMode read ifFailed { return false; };
            _ := file;
            File write: text to: "log.txt" ifFailed { return false; };
            _ := { return 1; } startOnNewThread: (ThreadOptions name: "a" apartment: ComApartment sta);
            _ := unsafe (Thread current duplicateNativeHandle);
            return unsafe (self hostOnly: 1) = 1;
        }
        return false;
    }
    @[extern: "C"] msg kernelStart: (info: uint64) -> uint64 {
        return if self save: "x" { info } else { 0 };
    }
}
)";
    for (int level : {0, 2}) {
        bob::driver::DriverOptions options;
        options.inputPath = source;
        options.outputPath = workPath("both.exe");
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.profile = bob::driver::Profile::freestanding;
        options.entrySymbol = "kernelStart";
        options.optLevel = level;
        std::string output;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        EXPECT_EQ(driver.run(options), 0) << output;
    }
}

// The image an EFI loader accepts: a PE32+ EFI application with no imports at all.
TEST_F(Freestanding, UefiImageIsAnEfiApplicationWithoutImports)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    for (int optLevel : {0, 2}) {
        std::string image = workPath("hello" + std::to_string(optLevel) + ".efi");
        std::string output;
        ASSERT_EQ(build(image, optLevel, output), 0) << output;
        std::string bytes = readFile(image);
        ASSERT_GT(bytes.size(), 0x200u);
        uint32_t pe = readU32(bytes, 0x3C);
        ASSERT_EQ(readU32(bytes, pe), 0x00004550u);
        size_t optional = pe + 24;
        EXPECT_EQ(readU32(bytes, optional) & 0xFFFF, 0x20Bu) << "PE32+";
        EXPECT_EQ(readU32(bytes, optional + 68) & 0xFFFF, 10u) << "IMAGE_SUBSYSTEM_EFI_APPLICATION";
        EXPECT_EQ(readU32(bytes, optional + 124), 0u) << "import directory size";
        EXPECT_NE(readU32(bytes, optional + 156), 0u) << "base relocations, for a loader that places it anywhere";
    }
}

// Phase 9's exit criterion: a UEFI "hello" boots under QEMU. It allocates through
// the runtime (pages from its `allocatePages:` hook), writes to COM1, and the trap
// it ends with goes through the `write:` and `halt:` hooks (isa-debug-exit).
TEST_F(Freestanding, UefiHelloBootsUnderQemu)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    std::optional<std::string> qemu = findQemu();
    if (!qemu) {
        GTEST_SKIP() << "qemu-system-x86_64 not found";
    }
    llvm::SmallString<260> firmware(llvm::sys::path::parent_path(*qemu));
    llvm::sys::path::append(firmware, "share", "edk2-x86_64-code.fd");
    if (!llvm::sys::fs::exists(firmware)) {
        GTEST_SKIP() << "no UEFI firmware at " << std::string(firmware);
    }
    for (int optLevel : {0, 2}) {
        std::string esp = workPath("esp" + std::to_string(optLevel));
        ASSERT_FALSE(llvm::sys::fs::create_directories(esp + "/EFI/BOOT"));
        std::string output;
        ASSERT_EQ(build(esp + "/EFI/BOOT/BOOTX64.EFI", optLevel, output), 0) << output;

        std::string serial = workPath("serial" + std::to_string(optLevel) + ".txt");
        std::string error;
        int exitCode = boot(*qemu, std::string(firmware), esp, serial, error);
        std::string text = readFile(serial);
        // isa-debug-exit: (8 << 1) | 1 for the index-out-of-range trap's reason.
        EXPECT_EQ(exitCode, 17) << "-O" << optLevel << " " << error << "\n" << text;
        EXPECT_NE(text.find("hello from bob, 42\n"), std::string::npos) << text;
        EXPECT_NE(text.find("sum 2001000 of 2001\n"), std::string::npos) << text;
        EXPECT_NE(text.find("supports husky woof quiet\n"), std::string::npos) << text;
        EXPECT_NE(text.find("bob: runtime trap: index out of range\n"), std::string::npos) << text;
    }
}

// The bootloader sketch (docs/boot.md): a bob UEFI loader reads a bob kernel off the
// disk, relocates it, leaves boot services and jumps to it; the kernel installs its
// own IDT and takes real local-APIC timer interrupts through a bound handler. It also
// loads two bob DLLs the loader read (`Library loadImage:`, P12-20): doubler.dll imports
// tally.dll and the runtime, and its plugin class runs on the kernel's heap and Console.
TEST_F(Freestanding, BootLoaderStartsTheKernel)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    std::optional<std::string> qemu = findQemu();
    if (!qemu) {
        GTEST_SKIP() << "qemu-system-x86_64 not found";
    }
    llvm::SmallString<260> firmware(llvm::sys::path::parent_path(*qemu));
    llvm::sys::path::append(firmware, "share", "edk2-x86_64-code.fd");
    if (!llvm::sys::fs::exists(firmware)) {
        GTEST_SKIP() << "no UEFI firmware at " << std::string(firmware);
    }
    for (int optLevel : {0, 2}) {
        std::string esp = workPath("boot" + std::to_string(optLevel));
        ASSERT_FALSE(llvm::sys::fs::create_directories(esp + "/EFI/BOOT"));
        std::string output;
        ASSERT_EQ(buildModules({"pcBoot", "bootInfo", "peLoader", "pluginApi"}, {"tally", "doubler"}, optLevel, output), 0) << output;
        for (const char* dll : {"tally.dll", "doubler.dll"}) {
            ASSERT_FALSE(llvm::sys::fs::copy_file(workPath("modules") + "/" + dll, esp + "/" + dll)) << dll;
        }
        ASSERT_EQ(buildBoot("kernel", true, esp + "/kernel.efi", optLevel, output), 0) << output;
        ASSERT_EQ(buildBoot("bootLoader", false, esp + "/EFI/BOOT/BOOTX64.EFI", optLevel, output), 0) << output;
        std::string serial = workPath("bootSerial" + std::to_string(optLevel) + ".txt");
        std::string error;
        int exitCode = boot(*qemu, std::string(firmware), esp, serial, error);
        std::string text = readFile(serial);
        // The kernel writes its failure count to isa-debug-exit: 0 failures exits with 1.
        EXPECT_EQ(exitCode, 1) << "-O" << optLevel << " " << error << "\n" << text;
        EXPECT_NE(text.find("loader: leaving boot services\n"), std::string::npos) << text;
        EXPECT_NE(text.find("kernel: started at "), std::string::npos) << text;
        EXPECT_NE(text.find("plugin: doubling 21\n"), std::string::npos) << text;
        EXPECT_NE(text.find("kernel: plugins said doubler, made in a DLL 42 242;\n"), std::string::npos) << text;
        EXPECT_NE(text.find("kernel: made and dropped 16 MB of strings\n"), std::string::npos) << text;
        EXPECT_NE(text.find("kernel: tick 5\n"), std::string::npos) << text;
        EXPECT_NE(text.find("kernel: boot ok\n"), std::string::npos) << text;
    }
}

// The loader's PE module (tests/programs/boot/peLoader.bob) over damaged copies of a real
// image, as an ordinary program: each is refused for the right reason, and none makes it
// read or write outside the file and the image.
TEST_F(Freestanding, PeLoaderRefusesDamagedImages)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    for (int optLevel : {0, 2}) {
        std::string output;
        std::string image = workPath("damaged.efi");
        ASSERT_EQ(build(image, optLevel, output), 0) << output;
        EXPECT_EQ(runHosted("peLoaderCheck", "peLoader", {image}, optLevel, output), 0) << "-O" << optLevel << " " << output;
    }
}

TEST_F(Freestanding, PageHeapReusesAndJoinsPages)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    for (int optLevel : {0, 2}) {
        std::string output;
        EXPECT_EQ(runHosted("pageHeapCheck", "pcBoot", {}, optLevel, output), 0) << "-O" << optLevel << " " << output;
    }
}

// The boot loader says why it can't load a damaged or missing kernel, and stops.
TEST_F(Freestanding, BootLoaderRefusesADamagedKernel)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    std::optional<std::string> qemu = findQemu();
    if (!qemu) {
        GTEST_SKIP() << "qemu-system-x86_64 not found";
    }
    llvm::SmallString<260> firmware(llvm::sys::path::parent_path(*qemu));
    llvm::sys::path::append(firmware, "share", "edk2-x86_64-code.fd");
    if (!llvm::sys::fs::exists(firmware)) {
        GTEST_SKIP() << "no UEFI firmware at " << std::string(firmware);
    }
    std::string esp = workPath("damaged");
    ASSERT_FALSE(llvm::sys::fs::create_directories(esp + "/EFI/BOOT"));
    std::string output;
    ASSERT_EQ(buildModules({"pcBoot", "bootInfo", "peLoader"}, {}, 2, output), 0) << output;
    ASSERT_EQ(buildBoot("bootLoader", false, esp + "/EFI/BOOT/BOOTX64.EFI", 2, output), 0) << output;
    // The loader itself is an image like any other: half of it stands in for the kernel.
    std::string kernel = readFile(esp + "/EFI/BOOT/BOOTX64.EFI");
    std::error_code ec;
    {
        llvm::raw_fd_ostream file(esp + "/kernel.efi", ec);
        ASSERT_FALSE(ec);
        file << kernel.substr(0, kernel.size() / 2);
    }
    auto bootDamaged = [&](const std::string& name, const std::string& reason) {
        std::string serial = workPath(name + "Serial.txt");
        std::string error;
        int exitCode = boot(*qemu, std::string(firmware), esp, serial, error);
        std::string text = readFile(serial);
        EXPECT_EQ(exitCode, (3 << 1) | 1) << error << "\n" << text;
        EXPECT_NE(text.find("loader: can't load kernel.efi: " + reason + "\n"), std::string::npos) << text;
    };
    bootDamaged("damaged", "LoadError badImage: BadImage badSection");
    ASSERT_FALSE(llvm::sys::fs::remove(esp + "/kernel.efi"));
    bootDamaged("missing", "LoadError notFound: 14");
}

// Interrupt handlers that own their data (design §6.8 decision 8), in ring 0 under
// QEMU: a bound Keyboard's handler fills a @[spinLock] record and queues @[deferred]
// work; `Interrupts runDeferred` runs it once however often it was queued. The
// handler is entered the way the CPU would (raiseInterrupt.asm), with a real iretq.
TEST_F(Freestanding, BoundInterruptHandlersUnderQemu)
{
    BOB_ONLY_ON_WINDOWS("MSVC builds the freestanding runtime");
    std::optional<std::string> qemu = findQemu();
    if (!qemu) {
        GTEST_SKIP() << "qemu-system-x86_64 not found";
    }
    llvm::SmallString<260> firmware(llvm::sys::path::parent_path(*qemu));
    llvm::sys::path::append(firmware, "share", "edk2-x86_64-code.fd");
    if (!llvm::sys::fs::exists(firmware)) {
        GTEST_SKIP() << "no UEFI firmware at " << std::string(firmware);
    }
    for (int optLevel : {0, 2}) {
        std::string esp = workPath("irq" + std::to_string(optLevel));
        ASSERT_FALSE(llvm::sys::fs::create_directories(esp + "/EFI/BOOT"));
        std::string output;
        ASSERT_EQ(build(esp + "/EFI/BOOT/BOOTX64.EFI", optLevel, output, "uefiInterrupts", {BOB_TEST_INTERRUPT_OBJECT}), 0) << output;
        std::string serial = workPath("irqSerial" + std::to_string(optLevel) + ".txt");
        std::string error;
        int exitCode = boot(*qemu, std::string(firmware), esp, serial, error);
        std::string text = readFile(serial);
        // The program writes its failure count to isa-debug-exit: 0 failures exits with 1.
        EXPECT_EQ(exitCode, 1) << "-O" << optLevel << " " << error << "\n" << text;
        EXPECT_NE(text.find("interrupts ok\n"), std::string::npos) << text;
    }
}
