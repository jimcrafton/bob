#include "driver/driver.h"
#include "driver/driverOptions.h"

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
#include <string>

namespace {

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

    int build(const std::string& outputPath, int optLevel, std::string& output)
    {
        bob::driver::DriverOptions options;
        options.inputPath = std::string(BOB_TEST_PROGRAMS_DIR) + "/uefi/uefiHello.bob";
        options.outputPath = outputPath;
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.profile = bob::driver::Profile::uefi;
        options.entrySymbol = "efi_main";
        options.optLevel = optLevel;
        llvm::raw_string_ostream out(output);
        llvm::raw_string_ostream err(output);
        bob::driver::Driver driver(out, err);
        return driver.run(options);
    }

    llvm::SmallString<260> workDir_;
};

std::string readFile(const std::string& path)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
    return buffer ? std::string((*buffer)->getBuffer()) : std::string();
}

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

}

// The image an EFI loader accepts: a PE32+ EFI application with no imports at all.
TEST_F(Freestanding, UefiImageIsAnEfiApplicationWithoutImports)
{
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
        std::string pflash = "if=pflash,format=raw,readonly=on,file=" + std::string(firmware);
        std::string drive = "format=raw,file=fat:rw:" + esp;
        std::string serialArg = "file:" + serial;
        llvm::StringRef args[] = {*qemu,       "-nodefaults", "-machine",  "q35",      "-m",     "256",
                                  "-display",  "none",        "-drive",    pflash,     "-drive", drive,
                                  "-serial",   serialArg,     "-device",   "isa-debug-exit,iobase=0xf4,iosize=0x04", "-no-reboot"};
        std::string error;
        int exitCode = llvm::sys::ExecuteAndWait(*qemu, args, std::nullopt, {}, 120, 0, &error);
        std::string text = readFile(serial);
        // isa-debug-exit: (8 << 1) | 1 for the index-out-of-range trap's reason.
        EXPECT_EQ(exitCode, 17) << "-O" << optLevel << " " << error << "\n" << text;
        EXPECT_NE(text.find("hello from bob, 42\n"), std::string::npos) << text;
        EXPECT_NE(text.find("sum 2001000 of 2001\n"), std::string::npos) << text;
        EXPECT_NE(text.find("bob: runtime trap: index out of range\n"), std::string::npos) << text;
    }
}
