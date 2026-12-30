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
#include <llvm/Support/ConvertUTF.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>

#define NOMINMAX
#include <windows.h>

#include <shlwapi.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <vector>

namespace {

struct Procedure {
    uint64_t address = 0;
    uint64_t size = 0;
    // The lines its code comes from, by address.
    std::map<uint64_t, uint32_t> lines;
    // Where code starts that a debugger never stops in.
    std::set<uint64_t> hidden;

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
        return addressesOf(line) != 0;
    }
    int addressesOf(uint32_t line) const
    {
        return static_cast<int>(std::count_if(lines.begin(), lines.end(), [&](const auto& entry) { return entry.second == line; }));
    }
};

struct Variable {
    std::string name;
    std::string type;
    bool isParameter = false;
    // How many blocks of its procedure it is in, and which one (0: the procedure itself).
    int depth = 0;
    int block = 0;

    bool operator==(const Variable&) const = default;
};

std::ostream& operator<<(std::ostream& out, const Variable& variable)
{
    return out << variable.name << ": " << variable.type << (variable.isParameter ? " (param)" : "") << " depth " << variable.depth << " block "
               << variable.block;
}

struct Field {
    std::string name;
    uint64_t offset = 0;

    bool operator==(const Field&) const = default;
};

std::ostream& operator<<(std::ostream& out, const Field& field)
{
    return out << field.name << "@" << field.offset;
}

struct StructInfo {
    uint64_t size = 0;
    std::vector<Field> fields;
};

// `name` in a line of llvm-pdbutil's output.
std::string quoted(llvm::StringRef line)
{
    return line.split('`').second.split('`').first.str();
}

std::string readFile(const std::string& path)
{
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer = llvm::MemoryBuffer::getFile(path);
    return buffer ? std::string((*buffer)->getBuffer()) : std::string();
}

bool hasPdbutil()
{
    return llvm::StringRef(BOB_TEST_PDBUTIL) != "";
}

// The names of the <Type> elements of a file, which has to be well-formed XML.
std::vector<std::string> natvisTypes(const std::string& path)
{
    std::vector<std::string> types;
    Microsoft::WRL::ComPtr<IStream> stream;
    Microsoft::WRL::ComPtr<IXmlReader> reader;
    if (FAILED(SHCreateStreamOnFileA(path.c_str(), STGM_READ, stream.GetAddressOf())) ||
        FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.GetAddressOf()), nullptr)) || FAILED(reader->SetInput(stream.Get()))) {
        ADD_FAILURE() << "can't read " << path;
        return types;
    }
    XmlNodeType kind = XmlNodeType_None;
    HRESULT result = S_OK;
    while ((result = reader->Read(&kind)) == S_OK) {
        const wchar_t* text = nullptr;
        if (kind != XmlNodeType_Element || FAILED(reader->GetLocalName(&text, nullptr)) || std::wstring(text) != L"Type" ||
            reader->MoveToAttributeByName(L"Name", nullptr) != S_OK || FAILED(reader->GetValue(&text, nullptr))) {
            continue;
        }
        std::string name;
        llvm::convertWideToUTF8(text, name);
        types.push_back(name);
    }
    EXPECT_EQ(result, S_FALSE) << path << " isn't well-formed";
    return types;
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
        // The programs have variables that are only there to be shown.
        std::istringstream lines(errors);
        for (std::string line; std::getline(lines, line);) {
            EXPECT_TRUE(line.starts_with("    ") || line.ends_with("[sema.unusedLocal]")) << errors;
        }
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
                // "Always step into": the line 0xFEEFEE.
                const bool hidden = words[i] == "ASI";
                if ((!hidden && words[i].getAsInteger(10, number)) || words[i + 1].size() != 8 || words[i + 1].getAsInteger(16, address)) {
                    break;
                }
                for (auto& [name, procedure] : found) {
                    if (address < procedure.address || address >= procedure.address + procedure.size) {
                        continue;
                    }
                    if (hidden) {
                        procedure.hidden.insert(address);
                    }
                    else {
                        procedure.lines[address] = number;
                    }
                }
            }
        }
        return found;
    }

    // The variables of the first unit's procedures, by procedure.
    std::map<std::string, std::vector<Variable>> variables(const std::string& pdb)
    {
        std::map<std::string, std::vector<Variable>> found;
        std::string text = pdbutil({"dump", "--symbols", "--modi=0", workPath(pdb)});
        llvm::SmallVector<llvm::StringRef> lines;
        llvm::StringRef(text).split(lines, '\n');
        std::string procedure;
        int depth = 0;
        int blocks = 0;
        std::vector<int> open;
        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            if (lines[i].contains("PROC32 [")) {
                procedure = lines[i].split('`').second.rsplit('`').first.str();
                depth = 0;
                blocks = 0;
                open = {0};
            }
            else if (lines[i].contains("S_BLOCK32 [")) {
                ++depth;
                open.push_back(++blocks);
            }
            else if (lines[i].contains("S_END [") && depth > 0) {
                --depth;
                open.pop_back();
            }
            else if (lines[i].contains("S_LOCAL [")) {
                // `S_LOCAL [size = 16] `k``, then `type=0x0013 (__int64), flags = param`.
                llvm::StringRef type = lines[i + 1].split(" (").second.rsplit("), flags = ").first;
                bool isParameter = lines[i + 1].rsplit("flags = ").second.contains("param");
                found[procedure].push_back({quoted(lines[i]), type.str(), isParameter, depth, open.back()});
            }
        }
        return found;
    }

    // The complete structs and unions of a PDB, by name.
    std::map<std::string, StructInfo> structs(const std::string& pdb)
    {
        std::map<std::string, StructInfo> found;
        std::map<std::string, std::vector<Field>> lists;
        std::string text = pdbutil({"dump", "--types", workPath(pdb)});
        llvm::SmallVector<llvm::StringRef> lines;
        llvm::StringRef(text).split(lines, '\n');
        std::string list;
        std::string name;
        std::string fieldList;
        for (llvm::StringRef line : lines) {
            if (line.contains(" | LF_")) {
                list = line.contains("LF_FIELDLIST") ? line.split(" | ").first.trim().str() : "";
                name = line.contains("LF_STRUCTURE") || line.contains("LF_UNION") ? quoted(line) : "";
            }
            else if (!list.empty() && line.contains("- LF_MEMBER")) {
                Field field{quoted(line)};
                EXPECT_FALSE(line.split("offset = ").second.split(',').first.getAsInteger(10, field.offset)) << line.str();
                lists[list].push_back(field);
            }
            else if (!name.empty() && line.contains("field list: ")) {
                fieldList = line.split("field list: ").second.trim().str();
            }
            else if (!name.empty() && line.contains("sizeof ") && !line.contains("forward ref")) {
                StructInfo& info = found[name];
                line.split("sizeof ").second.trim().getAsInteger(10, info.size);
                info.fields = lists[fieldList];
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
        // The Natvis is beside it and in it.
        std::string natvis = llvm::sys::path::stem(pdb).str() + ".natvis";
        natvisTypes(workPath(natvis));
        if (hasPdbutil()) {
            std::string streams = pdbutil({"dump", "--streams", workPath(pdb)});
            EXPECT_NE(streams.find(llvm::StringRef(natvis).lower()), std::string::npos) << streams;
        }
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
            options.optLevel = 2;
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
const char* const values = "debug/debugValues.bob";
const char* const loops = "debug/debugLoops.bob";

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
    EXPECT_EQ(area.firstLine(), at("area"));
    EXPECT_EQ(area.lastLine(), at("areaOf return"));
    EXPECT_TRUE(area.hasLine(at("area")));
    EXPECT_EQ(found["main"].firstLine(), at("main") + 1);
    EXPECT_EQ(found["main"].lastLine(), at("main return"));
    EXPECT_EQ(found["Shape>>init"].lastLine(), at("init end"));
    EXPECT_TRUE(found["main"].hasLine(at("call")));
    EXPECT_FALSE(found["main"].hasLine(at("more")));
    EXPECT_EQ(found["[] in main"].firstLine(), at("more"));
    EXPECT_TRUE(found["[] in main"].hasLine(at("more")));
    EXPECT_TRUE(found["Shape field initializers"].hasLine(at("field")));
    EXPECT_EQ(found["int32>>squared"].firstLine(), at("squared"));
    EXPECT_TRUE(found["Shape>><"].hasLine(at("less")));
    // A defer body has its own lines, in the message it is in.
    EXPECT_TRUE(found["pick:"].hasLine(at("defer")));
    EXPECT_TRUE(found["pick:"].hasLine(at("early")));
    EXPECT_TRUE(found["pick:"].hasLine(at("arm end")));

    // The runtime's debug info is in its library: its procedures have lines too.
    ASSERT_EQ(found.count("bobStart"), 1u);
    EXPECT_FALSE(found["bobStart"].lines.empty());
    // Generated glue has a symbol, and nothing to step into.
    for (const auto& [name, procedure] : found) {
        EXPECT_FALSE(llvm::StringRef(name).starts_with("bob.")) << name;
    }
}

// A debugger sets a breakpoint at every address a line has, so a header with a second one would stop on every pass.
TEST_F(DebugInfo, ALoopHeaderHasOneAddress)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    build(programPath(loops), "loops.exe");
    EXPECT_EQ(runExe("loops.exe"), 0);
    std::map<std::string, Procedure> found = procedures("loops.pdb");
    EXPECT_EQ(found["count:by:"].addressesOf(markedLine(loops, "counting")), 1);
    for (const char* mark : {"fixed", "array", "string", "dictionary", "enum", "set", "do", "inlined", "ends in an if", "captured", "continues"}) {
        EXPECT_EQ(found["main"].addressesOf(markedLine(loops, mark)), 1) << mark;
    }
}

// Before the first statement a parameter isn't in its variable yet, so there's no line to stop on.
TEST_F(DebugInfo, ThePrologueHasNoLine)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    build(programPath(loops), "loops.exe");
    std::map<std::string, Procedure> found = procedures("loops.pdb");
    const Procedure& count = found["count:by:"];
    ASSERT_FALSE(count.lines.empty());
    EXPECT_GT(count.lines.begin()->first, count.address);
    // Said rather than left out: stepping into code that has no line at all stops there.
    EXPECT_EQ(count.hidden, std::set<uint64_t>{count.address});
    EXPECT_EQ(count.firstLine(), markedLine(loops, "count first"));
    EXPECT_FALSE(count.hasLine(markedLine(loops, "count")));
    // Not in a block's either.
    build(programPath(shapes), "shapes.exe");
    const Procedure block = procedures("shapes.pdb")["[] in main"];
    ASSERT_FALSE(block.lines.empty());
    EXPECT_GT(block.lines.begin()->first, block.address);
    EXPECT_EQ(block.hidden, std::set<uint64_t>{block.address});
    EXPECT_EQ(block.firstLine(), markedLine(shapes, "more"));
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

TEST_F(DebugInfo, ParametersAndLocals)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    build(programPath(values), "values.exe");
    EXPECT_EQ(runExe("values.exe"), 0);
    std::map<std::string, std::vector<Variable>> found = variables("values.pdb");
    using Variables = std::vector<Variable>;
    EXPECT_EQ(found["Node>>grow:"], (Variables{{"self", "Node*", true}, {"by", "int", true}, {"total", "__int64"}}));
    EXPECT_EQ(found["Size>>area:"], (Variables{{"self", "Size&", true}, {"scale", "__int64", true}, {"result", "__int64"}}));
    // A @[mutating] message's `self` is the caller's variable, whatever its size.
    EXPECT_EQ(found["Size>>widen:"], (Variables{{"self", "Size&", true}, {"by", "int", true}}));
    EXPECT_EQ(found["int64>>bump:"], (Variables{{"self", "__int64&", true}, {"by", "__int64", true}}));
    EXPECT_EQ(found["take:text:flags:maybe:"],
              (Variables{{"size", "Size&", true}, {"text", "string&", true}, {"flags", "Flags", true}, {"maybe", "optional<int64>&", true}}));
    // One variable of a name in each scope.
    EXPECT_EQ(found["scopes:"], (Variables{{"count", "int", true},
                                           {"sum", "__int64"},
                                           {"i", "int", false, 1, 1},
                                           {"step", "__int64", false, 2, 2},
                                           {"step", "string", false, 2, 3},
                                           {"i", "int", false, 1, 4}}));
    EXPECT_EQ(found["values"], (Variables{{"tiny", "char"},
                                          {"wide", "unsigned __int64"},
                                          {"half", "float"},
                                          {"whole", "double"},
                                          {"yes", "bool"},
                                          {"letter", "char32_t"},
                                          {"far", "__int64"},
                                          {"part", "unsigned char"},
                                          {"suit", "Suit"},
                                          {"size", "Size"},
                                          {"flags", "Flags"},
                                          {"bits", "Bits"},
                                          {"token", "Token"},
                                          {"maybe", "optional<int32>"},
                                          {"leaf", "Leaf*"},
                                          {"node", "Node*"},
                                          {"named", "Named*"},
                                          {"numbers", "array<int32>"},
                                          {"short", "string"},
                                          {"long", "string"},
                                          {"pair", "tuple<int32, string>"},
                                          {"ages", "dictionary<string, int32>"},
                                          {"account", "Account*"},
                                          {"store", "Store*"}}));
    // Shared with blocks: a reference to where it lives, in the message and in each block.
    EXPECT_EQ(found["captures:"], (Variables{{"start", "__int64", true},
                                             {"shared", "__int64&"},
                                             {"copied", "int&"},
                                             {"added", "__int64"},
                                             {"kept", "block<int64()>"},
                                             {"after", "__int64"}}));
}

TEST_F(DebugInfo, FieldsAreWhereTheCodePutsThem)
{
    if (!hasPdbutil()) {
        GTEST_SKIP() << "no llvm-pdbutil";
    }
    build(programPath(values), "values.exe");
    std::map<std::string, StructInfo> found = structs("values.pdb");
    using Fields = std::vector<Field>;
    EXPECT_EQ(found["Size"].fields, (Fields{{"w", 0}, {"h", 8}}));
    EXPECT_EQ(found["Size"].size, 16u);
    EXPECT_EQ(found["Leaf"].fields, (Fields{{"label", 16}, {"size", 32}, {"next", 48}, {"suit", 56}}));
    EXPECT_EQ(found["Leaf"].size, 64u);
    EXPECT_EQ(found["Named"].fields, Fields());
    // After the header and the turn; after the lock.
    EXPECT_EQ(found["Account"].fields, (Fields{{"total", 56}}));
    EXPECT_EQ(found["Store"].fields, (Fields{{"kind", 16}, {"items", 72}}));
    // Bit-fields share the unit at 0.
    EXPECT_EQ(found["Flags"].fields, (Fields{{"low", 0}, {"high", 0}, {"whole", 4}}));
    EXPECT_EQ(found["Bits"].fields, (Fields{{"word", 0}, {"real", 0}}));
    EXPECT_EQ(found["Token"].fields, (Fields{{"tag", 0}, {"payload", 8}}));
    EXPECT_EQ(found["Token"].size, 24u);
    EXPECT_EQ(found["Token.payload"].fields, (Fields{{"number", 0}, {"word", 0}}));
    EXPECT_EQ(found["optional<int32>"].fields, (Fields{{"hasValue", 0}, {"value", 4}}));
    EXPECT_EQ(found["tuple<int32, string>"].fields, (Fields{{"_0", 0}, {"_1", 8}}));
    EXPECT_EQ(found["array<int32>"].fields, (Fields{{"storage", 0}}));
    EXPECT_EQ(found["array<int32>"].size, 8u);
    EXPECT_EQ(found["arrayStorage<int32>"].fields, (Fields{{"count", 16}, {"capacity", 24}, {"elements", 40}}));
    EXPECT_EQ(found["tableEntry<string, int32>"].fields, (Fields{{"hash", 0}, {"key", 8}, {"value", 24}}));
    EXPECT_EQ(found["tableEntries<string, int32>"].fields, (Fields{{"items", 16}}));
    EXPECT_EQ(found["objectHeader"].fields, (Fields{{"isa", 0}, {"refs", 8}, {"flags", 12}}));
    // What each class adds.
    EXPECT_EQ(found["Node__fields"].fields, (Fields{{"label", 16}, {"size", 32}, {"next", 48}}));
    EXPECT_EQ(found["Leaf__fields"].fields, (Fields{{"suit", 56}}));
    EXPECT_EQ(found["string"].size, 16u);
}

// Without -g nothing changes: no debug sections and no PDB. With it, optimized code is what it was but for metadata and
// unwind tables; unoptimized code also keeps slots for the variables that debuggers couldn't reach otherwise.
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
            if (name.starts_with(".debug") || name == ".natvis") {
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
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("without.natvis")));
    EXPECT_EQ(pdbOf("without.exe"), "");

    llvm::LLVMContext context;
    std::unique_ptr<llvm::Module> plain = ir(context, values, false);
    std::unique_ptr<llvm::Module> debug = ir(context, values, true);
    ASSERT_TRUE(plain != nullptr && debug != nullptr);
    EXPECT_FALSE(llvm::StripDebugInfo(*plain));
    EXPECT_TRUE(llvm::StripDebugInfo(*debug));
    auto instructions = [](llvm::Module& module) {
        std::map<std::string, std::vector<std::string>> functions;
        for (llvm::Function& function : module) {
            std::vector<std::string>& names = functions[function.getName().str()];
            for (llvm::Instruction& instruction : llvm::instructions(function)) {
                auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
                llvm::Function* callee = call != nullptr ? call->getCalledFunction() : nullptr;
                names.push_back(std::string(instruction.getOpcodeName()) + (callee != nullptr ? " " + callee->getName().str() : ""));
            }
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

// One Natvis file for the image, with the types of its modules, whose sources the link doesn't need.
TEST_F(DebugInfo, NatvisOfAnImage)
{
    for (const char* name : {"geometry.bob", "shapes.bob", "app.bob"}) {
        ASSERT_FALSE(llvm::sys::fs::copy_file(programPath(std::string("modules/") + name), workPath(name)));
    }
    build(workPath("geometry.bob"), "geometry.lib");
    build(workPath("shapes.bob"), "shapes.lib");
    EXPECT_FALSE(llvm::sys::fs::exists(workPath("geometry.natvis")));
    ASSERT_FALSE(llvm::sys::fs::remove(workPath("geometry.bob")));
    ASSERT_FALSE(llvm::sys::fs::remove(workPath("shapes.bob")));
    build(workPath("app.bob"), "app.exe");
    std::string text = readFile(workPath("app.natvis"));
    std::vector<std::string> types = natvisTypes(workPath("app.natvis"));
    for (const char* name : {"geometry.Square", "shapes.Rectangle", "geometry.Point", "Point"}) {
        EXPECT_NE(std::find(types.begin(), types.end(), name), types.end()) << name << "\n" << text;
    }
    // Each module that uses Square describes it, and the file has it once.
    EXPECT_EQ(std::count(types.begin(), types.end(), "geometry.Square"), 1) << text;
    // The program's own Point beside geometry's.
    EXPECT_NE(text.find("<DisplayString>(a = {a,d})</DisplayString>"), std::string::npos) << text;
    EXPECT_NE(text.find("<DisplayString>(x = {x}, y = {y})</DisplayString>"), std::string::npos) << text;
    // A protocol shows the classes of the image that implement it, whichever module they are in.
    llvm::StringRef shape = llvm::StringRef(text).split("<Type Name=\"geometry.Shape\">").second.split("</Type>").first;
    EXPECT_TRUE(shape.contains("isa == &amp;class_geometry_Square")) << text;
    EXPECT_TRUE(shape.contains("isa == &amp;class_shapes_Rectangle")) << text;
    if (hasPdbutil()) {
        std::string streams = pdbutil({"dump", "--streams", workPath("app.pdb")});
        EXPECT_NE(streams.find("app.natvis"), std::string::npos) << streams;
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

TEST_F(DebugInfo, WindowsPrograms)
{
    build(programPath(shapes), "gui.exe", [](bob::driver::DriverOptions& options) { options.windowsSubsystem = true; });
    expectPdb("gui.exe", "gui.pdb");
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
