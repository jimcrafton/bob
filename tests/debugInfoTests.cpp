// `bobc -g`: CodeView in the objects and a PDB beside the image, read back with llvm-pdbutil.

#include "driver/driver.h"
#include "driver/driverOptions.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/InstrTypes.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Object/COFF.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace {

struct Procedure {
    uint64_t address = 0;
    uint64_t size = 0;
    // The lines its code comes from, by address.
    std::map<uint64_t, uint32_t> lines;

    uint32_t firstLine() const
    {
        return lines.empty() ? 0 : lines.begin()->second;
    }
    uint32_t lastLine() const
    {
        uint32_t last = 0;
        for (const auto& entry : lines) {
            last = std::max(last, entry.second);
        }
        return last;
    }
    bool hasLine(uint32_t line) const
    {
        return std::any_of(lines.begin(), lines.end(), [&](const auto& entry) { return entry.second == line; });
    }
};

std::string readFile(const std::string& path)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
    return buffer ? std::string((*buffer)->getBuffer()) : std::string();
}

class DebugInfo : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobDebugTests", workDir_));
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

    static std::string programPath(const std::string& name)
    {
        return std::string(BOB_TEST_PROGRAMS_DIR) + "/" + name;
    }

    // `bobc -g <input> -o <work>/<output>`: what it printed on stdout.
    std::string build(const std::string& input, const std::string& output, const std::function<void(bob::driver::DriverOptions&)>& configure = {})
    {
        bob::driver::DriverOptions options;
        options.inputPath = input;
        options.outputPath = workPath(output);
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.debugInfo = true;
        if (configure) {
            configure(options);
        }
        std::string printed;
        std::string errors;
        llvm::raw_string_ostream out(printed);
        llvm::raw_string_ostream err(errors);
        bob::driver::Driver driver(out, err);
        EXPECT_EQ(driver.run(options), 0) << input << "\n" << errors;
        EXPECT_EQ(errors, "") << input;
        return printed;
    }

    int runExe(const std::string& name)
    {
        std::string path = workPath(name);
        llvm::StringRef args[] = {path};
        std::string error;
        return llvm::sys::ExecuteAndWait(path, args, std::nullopt, {}, 30, 0, &error);
    }

    std::string pdbutil(const std::vector<std::string>& arguments)
    {
        std::string printed = workPath("pdbutil.txt");
        llvm::StringRef printedRef(printed);
        std::optional<llvm::StringRef> redirects[] = {std::nullopt, printedRef, printedRef};
        std::vector<llvm::StringRef> args = {BOB_TEST_PDBUTIL};
        args.insert(args.end(), arguments.begin(), arguments.end());
        std::string error;
        int exitCode = llvm::sys::ExecuteAndWait(BOB_TEST_PDBUTIL, args, std::nullopt, redirects, 60, 0, &error);
        std::string text = readFile(printed);
        EXPECT_EQ(exitCode, 0) << error << text;
        return text;
    }

    // The procedures of every module of the PDB, by name.
    std::map<std::string, Procedure> procedures(const std::string& pdb)
    {
        std::map<std::string, Procedure> found;
        std::string text = pdbutil({"dump", "--symbols", workPath(pdb)});
        llvm::SmallVector<llvm::StringRef> lines;
        llvm::StringRef(text).split(lines, '\n');
        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            if (!lines[i].contains("PROC32 [")) {
                continue;
            }
            // `48 | S_GPROC32 [size = 48] `name``, then `parent = 0, end = 144, addr = 0001:0048, code size = 87`.
            llvm::StringRef name = lines[i].split('`').second.rsplit('`').first;
            llvm::StringRef address = lines[i + 1].split("addr = 0001:").second.split(',').first;
            llvm::StringRef size = lines[i + 1].split("code size = ").second.trim();
            Procedure procedure;
            EXPECT_FALSE(address.getAsInteger(10, procedure.address)) << lines[i + 1].str();
            EXPECT_FALSE(size.getAsInteger(10, procedure.size)) << lines[i + 1].str();
            found[name.str()] = procedure;
        }
        text = pdbutil({"dump", "--l", workPath(pdb)});
        lines.clear();
        llvm::StringRef(text).split(lines, '\n');
        for (llvm::StringRef line : lines) {
            // `   13 00000030 !   13 0000003D !`: line and address pairs.
            llvm::SmallVector<llvm::StringRef> words;
            line.split(words, ' ', -1, false);
            llvm::erase_if(words, [](llvm::StringRef word) { return word.trim().empty() || word.trim() == "!"; });
            for (size_t i = 0; i + 1 < words.size(); i += 2) {
                uint32_t number = 0;
                uint64_t address = 0;
                if (words[i].getAsInteger(10, number) || words[i + 1].size() != 8 || words[i + 1].getAsInteger(16, address)) {
                    break;
                }
                for (auto& [name, procedure] : found) {
                    if (address >= procedure.address && address < procedure.address + procedure.size) {
                        procedure.lines[address] = number;
                    }
                }
            }
        }
        return found;
    }

    // The PDB the image's debug directory names ("" without one).
    std::string pdbOf(const std::string& image)
    {
        llvm::Expected<llvm::object::OwningBinary<llvm::object::ObjectFile>> file = llvm::object::ObjectFile::createObjectFile(workPath(image));
        if (!file) {
            ADD_FAILURE() << llvm::toString(file.takeError());
            return "";
        }
        const llvm::codeview::DebugInfo* info = nullptr;
        llvm::StringRef name;
        llvm::cantFail(llvm::cast<llvm::object::COFFObjectFile>(file->getBinary())->getDebugPDBInfo(info, name));
        if (info == nullptr) {
            return "";
        }
        EXPECT_EQ(static_cast<uint32_t>(info->Signature.CVSignature), 0x53445352u);   // "RSDS"
        return name.str();
    }

    void expectPdb(const std::string& image, const std::string& pdb)
    {
        EXPECT_TRUE(llvm::sys::fs::exists(workPath(pdb))) << pdb;
        std::string named = pdbOf(image);
        EXPECT_TRUE(llvm::sys::fs::equivalent(named, workPath(pdb))) << image << " names '" << named << "'";
    }

    // The line of a program marked `# at: <mark>`.
    static uint32_t markedLine(const std::string& program, const std::string& mark)
    {
        std::string text = readFile(programPath(program));
        llvm::SmallVector<llvm::StringRef> lines;
        llvm::StringRef(text).split(lines, '\n');
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].rtrim().ends_with("# at: " + mark)) {
                return static_cast<uint32_t>(i + 1);
            }
        }
        ADD_FAILURE() << "no '# at: " << mark << "' in " << program;
        return 0;
    }

    std::unique_ptr<llvm::Module> ir(llvm::LLVMContext& context, const std::string& program, bool debugInfo)
    {
        std::string text = build(programPath(program), "unused", [&](bob::driver::DriverOptions& options) {
            options.debugInfo = debugInfo;
            options.dumpLlvm = true;
        });
        llvm::SMDiagnostic error;
        std::unique_ptr<llvm::Module> module = llvm::parseIR(llvm::MemoryBufferRef(text, "ir"), error, context);
        EXPECT_NE(module, nullptr) << error.getMessage().str();
        return module;
    }

    llvm::SmallString<260> workDir_;
};

const char* const shapes = "debug/debugShapes.bob";

bool hasPdbutil()
{
    return llvm::StringRef(BOB_TEST_PDBUTIL) != "";
}

}

TEST_F(DebugInfo, EveryMessageIsAProcedureWithItsLines)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    build(programPath(shapes), "shapes.exe");
    EXPECT_EQ(runExe("shapes.exe"), 0);
    expectPdb("shapes.exe", "shapes.pdb");

    std::map<std::string, Procedure> found = procedures("shapes.pdb");
    auto at = [&](const char* mark) { return markedLine(shapes, mark); };
    for (const char* name : {"Shape>>areaOf:scale:", "Shape class>>named:", "Shape>><", "Shape>>init", "Shape>>label", "Shape>>copy",
                             "Shape field initializers", "int32>>squared", "pick:", "apply:to:", "main", "[] in main", "bobMain"}) {
        EXPECT_EQ(found.count(name), 1u) << name;
        EXPECT_FALSE(found[name].lines.empty()) << name;
    }
    const Procedure& area = found["Shape>>areaOf:scale:"];
    EXPECT_EQ(area.firstLine(), at("areaOf"));
    EXPECT_EQ(area.lastLine(), at("areaOf return"));
    EXPECT_TRUE(area.hasLine(at("area")));
    EXPECT_EQ(found["main"].firstLine(), at("main"));
    EXPECT_EQ(found["main"].lastLine(), at("main return"));
    EXPECT_EQ(found["Shape>>init"].lastLine(), at("init end"));
    EXPECT_TRUE(found["main"].hasLine(at("call")));
    EXPECT_FALSE(found["main"].hasLine(at("more")));
    EXPECT_EQ(found["[] in main"].firstLine(), at("block"));
    EXPECT_TRUE(found["[] in main"].hasLine(at("more")));
    EXPECT_TRUE(found["Shape field initializers"].hasLine(at("field")));
    EXPECT_EQ(found["int32>>squared"].firstLine(), at("squared"));
    EXPECT_TRUE(found["Shape>><"].hasLine(at("less")));
    // A defer body has its own lines, in the message it is in.
    EXPECT_TRUE(found["pick:"].hasLine(at("defer")));
    EXPECT_TRUE(found["pick:"].hasLine(at("early")));
    EXPECT_TRUE(found["pick:"].hasLine(at("else end")));

    // The runtime's debug info is in its library: its procedures have lines too.
    ASSERT_EQ(found.count("bobStart"), 1u);
    EXPECT_FALSE(found["bobStart"].lines.empty());
    // Generated glue has a symbol, and nothing to step into.
    for (const auto& [name, procedure] : found) {
        EXPECT_FALSE(llvm::StringRef(name).starts_with("bob.")) << name;
    }
}

TEST_F(DebugInfo, OptimizedBuilds)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    build(programPath(shapes), "shapes.exe", [](bob::driver::DriverOptions& options) { options.optLevel = 2; });
    EXPECT_EQ(runExe("shapes.exe"), 0);
    expectPdb("shapes.exe", "shapes.pdb");
    std::map<std::string, Procedure> found = procedures("shapes.pdb");
    EXPECT_FALSE(found["bobMain"].lines.empty());
}

// Without -g nothing changes: no debug sections, no PDB, and -g adds only metadata and unwind tables to the code.
TEST_F(DebugInfo, OnlyWithTheOption)
{
    auto debugSections = [&](const std::string& object) {
        std::vector<std::string> names;
        llvm::Expected<llvm::object::OwningBinary<llvm::object::ObjectFile>> file = llvm::object::ObjectFile::createObjectFile(workPath(object));
        if (!file) {
            ADD_FAILURE() << llvm::toString(file.takeError());
            return names;
        }
        for (const llvm::object::SectionRef& section : file->getBinary()->sections()) {
            llvm::StringRef name = llvm::cantFail(section.getName());
            if (name.starts_with(".debug")) {
                names.push_back(name.str());
            }
        }
        return names;
    };
    build(programPath(shapes), "with.obj", [](bob::driver::DriverOptions& options) { options.compileOnly = true; });
    EXPECT_FALSE(debugSections("with.obj").empty());
    build(programPath(shapes), "without.obj", [](bob::driver::DriverOptions& options) {
        options.compileOnly = true;
        options.debugInfo = false;
    });
    EXPECT_EQ(debugSections("without.obj"), std::vector<std::string>());
    build(programPath(shapes), "without.exe", [](bob::driver::DriverOptions& options) { options.debugInfo = false; });
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("without.pdb")));
    EXPECT_EQ(pdbOf("without.exe"), "");

    llvm::LLVMContext context;
    std::unique_ptr<llvm::Module> plain = ir(context, shapes, false);
    std::unique_ptr<llvm::Module> debug = ir(context, shapes, true);
    ASSERT_TRUE(plain != nullptr && debug != nullptr);
    EXPECT_FALSE(llvm::StripDebugInfo(*plain));
    EXPECT_TRUE(llvm::StripDebugInfo(*debug));
    // Each function's instructions, in no order: a `return` releases the locals in an order that varies from run to run.
    auto instructions = [](llvm::Module& module) {
        std::map<std::string, std::vector<std::string>> functions;
        for (llvm::Function& function : module) {
            std::vector<std::string>& names = functions[function.getName().str()];
            for (llvm::Instruction& instruction : llvm::instructions(function)) {
                auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
                llvm::Function* callee = call != nullptr ? call->getCalledFunction() : nullptr;
                names.push_back(std::string(instruction.getOpcodeName()) + (callee != nullptr ? " " + callee->getName().str() : ""));
            }
            std::sort(names.begin(), names.end());
        }
        return functions;
    };
    EXPECT_EQ(instructions(*plain), instructions(*debug));
    for (llvm::Function& function : *plain) {
        EXPECT_FALSE(function.hasFnAttribute(llvm::Attribute::UWTable)) << function.getName().str();
    }
}

// A module's library carries its debug info into the PDB of the program that links it, and --make passes -g on.
TEST_F(DebugInfo, Modules)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
        ASSERT_FALSE(llvm::sys::fs::copy_file(programPath(std::string("modules/") + name), workPath(name)));
    }
    build(workPath("app.bob"), "app.exe", [](bob::driver::DriverOptions& options) {
        options.make = true;
        options.jobs = 1;
    });
    EXPECT_EQ(runExe("app.exe"), 0);
    expectPdb("app.exe", "app.pdb");
    std::map<std::string, Procedure> found = procedures("app.pdb");
    for (const char* name : {"Square>>area", "manhattan:to:", "[] in scaler:", "Rectangle>>area", "main:"}) {
        EXPECT_EQ(found.count(name), 1u) << name;
        EXPECT_FALSE(found[name].lines.empty()) << name;
    }
}

TEST_F(DebugInfo, IrInput)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    std::string text = build(programPath(shapes), "unused", [](bob::driver::DriverOptions& options) { options.dumpLlvm = true; });
    {
        std::error_code error;
        llvm::raw_fd_ostream file(workPath("shapes.ll"), error);
        ASSERT_FALSE(error);
        file << text;
    }
    build(workPath("shapes.ll"), "shapes.exe");
    EXPECT_EQ(runExe("shapes.exe"), 0);
    expectPdb("shapes.exe", "shapes.pdb");
    EXPECT_TRUE(procedures("shapes.pdb")["Shape>>areaOf:scale:"].hasLine(markedLine(shapes, "area")));
}

TEST_F(DebugInfo, DllsAndFreestandingImages)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    {
        std::error_code error;
        llvm::raw_fd_ostream file(workPath("api.bob"), error);
        ASSERT_FALSE(error);
        file << "lib api, 1.0.0\n{\n    interface {\n        @[extern: \"C\"] msg twice: (n: int32) -> int32 { return n * 2; }\n    }\n}\n";
    }
    for (bool bobDll : {false, true}) {
        std::string name = bobDll ? "bobApi" : "cApi";
        build(workPath("api.bob"), name + ".dll", [&](bob::driver::DriverOptions& options) {
            options.dll = true;
            options.bobDll = bobDll;
        });
        expectPdb(name + ".dll", name + ".pdb");
        EXPECT_FALSE(procedures(name + ".pdb")["twice:"].lines.empty()) << name;
    }

    // Copies: --make writes the modules it builds beside their sources.
    for (const char* name : {"uefi/uefiHello.bob", "boot/kernel.bob", "boot/pcBoot.bob", "boot/bootInfo.bob", "boot/pluginApi.bob"}) {
        ASSERT_FALSE(llvm::sys::fs::copy_file(programPath(name), workPath(llvm::sys::path::filename(name).str())));
    }
    auto freestanding = [](bob::driver::Profile profile, const char* entry) {
        return [profile, entry](bob::driver::DriverOptions& options) {
            options.make = true;
            options.jobs = 1;
            options.profile = profile;
            options.entrySymbol = entry;
        };
    };
    build(workPath("uefiHello.bob"), "hello.efi", freestanding(bob::driver::Profile::uefi, "efi_main"));
    expectPdb("hello.efi", "hello.pdb");
    EXPECT_FALSE(procedures("hello.pdb").empty());
    build(workPath("kernel.bob"), "kernel.exe", freestanding(bob::driver::Profile::freestanding, "kernelStart"));
    expectPdb("kernel.exe", "kernel.pdb");
    EXPECT_FALSE(procedures("kernel.pdb").empty());
}
