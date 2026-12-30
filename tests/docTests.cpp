#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "syntaxTestSupport.h"

#include <gtest/gtest.h>

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// The documentation keeps up with the compiler (docs/building.md, "The documentation's tests").
//
// In the current documents every code block names its language after the ``` that opens it:
//   ```bob           a whole unit is compiled and linked; statements, declarations, and code with `…` are parsed
//   ```bob excerpt   parsed only: a unit that leaves out what it needs to compile
//   ```text          not bob: commands and output
// The units of one document are in one folder, so one can import a module shown before it.

namespace {

namespace fs = std::filesystem;

const fs::path repository = BOB_TEST_REPOSITORY_DIR;
constexpr std::string_view ellipsis = "\xE2\x80\xA6";   // …

struct Document {
    fs::path path;
    std::string name;   // for messages: docs/bob.md
    std::vector<std::string> lines;
};

struct CodeBlock {
    size_t line = 0;   // of the opening fence, from 1
    std::string info;
    std::string text;
};

std::string readText(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

Document readDocument(const fs::path& path)
{
    Document document;
    document.path = path;
    document.name = path.lexically_relative(repository).generic_string();
    std::istringstream text(readText(path));
    for (std::string line; std::getline(text, line);) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        document.lines.push_back(line);
    }
    return document;
}

// README.md, and everything in docs/.
std::vector<fs::path> allDocuments()
{
    std::vector<fs::path> paths = {repository / "README.md"};
    for (const auto& entry : fs::directory_iterator(repository / "docs")) {
        if (entry.path().extension() == ".md") {
            paths.push_back(entry.path());
        }
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

// The dated proposals and reviews, and the record of decisions, keep the syntax of their time.
bool isCurrent(const fs::path& path)
{
    const std::string name = path.filename().string();
    return !name.starts_with("bob-") && !name.starts_with("proposals") && name != "design.md";
}

std::vector<fs::path> currentDocuments()
{
    std::vector<fs::path> paths = allDocuments();
    std::erase_if(paths, [](const fs::path& path) { return !isCurrent(path); });
    return paths;
}

std::string_view trimmed(std::string_view text)
{
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

bool isFence(std::string_view line)
{
    return trimmed(line).starts_with("```");
}

std::vector<CodeBlock> codeBlocks(const Document& document)
{
    std::vector<CodeBlock> blocks;
    bool isInside = false;
    for (size_t i = 0; i < document.lines.size(); ++i) {
        const std::string& line = document.lines[i];
        if (isFence(line)) {
            isInside = !isInside;
            if (isInside) {
                blocks.push_back({i + 1, std::string(trimmed(trimmed(line).substr(3))), {}});
            }
        }
        else if (isInside) {
            blocks.back().text += line + "\n";
        }
    }
    EXPECT_FALSE(isInside) << document.name << ": a code block isn't closed";
    return blocks;
}

// The lines outside code blocks, without their `code`; the others are empty.
std::vector<std::string> prose(const Document& document)
{
    std::vector<std::string> lines;
    bool isInside = false;
    for (const std::string& line : document.lines) {
        std::string text;
        if (isFence(line)) {
            isInside = !isInside;
        }
        else if (!isInside) {
            bool isCode = false;
            for (char c : line) {
                if (c == '`') {
                    isCode = !isCode;
                }
                else if (!isCode) {
                    text += c;
                }
            }
        }
        lines.push_back(text);
    }
    return lines;
}

// `…` stands for code left out: a value after `:=`, otherwise nothing.
std::string withoutEllipses(std::string_view code)
{
    std::string result;
    while (!code.empty()) {
        if (code.starts_with(ellipsis)) {
            result += trimmed(result).ends_with(":=") ? "nil" : "";
            code.remove_prefix(ellipsis.size());
        }
        else {
            result += code.front();
            code.remove_prefix(1);
        }
    }
    return result;
}

// The errors of a block's code as a unit of its own, or nothing. `linesBefore`: how many lines `source` has ahead of
// the block's first.
std::string syntaxErrors(const Document& document, const CodeBlock& block, const std::string& source, size_t linesBefore)
{
    const std::unique_ptr<bobTest::Parsed> parsed = bobTest::parse(source);
    std::string errors;
    for (const bob::Diagnostic& diagnostic : parsed->diagnostics.diagnostics()) {
        // A message shown without its class.
        if (diagnostic.severity != bob::Severity::error || diagnostic.code == "parse.messageOutsideClass") {
            continue;
        }
        const size_t line = static_cast<size_t>(std::count(source.begin(), source.begin() + diagnostic.range.begin, '\n'));
        errors += document.name + ":" + std::to_string(block.line + 1 + line - linesBefore) + ": " + diagnostic.message + " [" + diagnostic.code + "]\n";
    }
    return errors;
}

bool isWord(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The anchors GitHub gives a document's headings, but for letters outside ASCII, which are left out.
std::set<std::string> anchors(const Document& document)
{
    std::set<std::string> result;
    std::map<std::string, int> seen;
    bool isInside = false;
    for (const std::string& line : document.lines) {
        isInside = isInside != isFence(line);
        const size_t level = line.find_first_not_of('#');
        if (isInside || level == 0 || level == std::string::npos || level > 6 || line[level] != ' ') {
            continue;
        }
        std::string anchor;
        std::string_view heading = trimmed(std::string_view(line).substr(level));
        for (size_t i = 0; i < heading.size(); ++i) {
            const char c = heading[i];
            if (heading.substr(i).starts_with("](")) {
                i = std::min(heading.find(')', i), heading.size());
            }
            else if (isWord(c) || c == '-') {
                anchor += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            else if (c == ' ') {
                anchor += '-';
            }
        }
        const int count = seen[anchor]++;
        result.insert(count == 0 ? anchor : anchor + "-" + std::to_string(count));
    }
    return result;
}

// The diagnostic codes in `text`, such as sema.unknownType.
std::set<std::string> diagnosticCodes(std::string_view text)
{
    std::set<std::string> codes;
    for (std::string_view prefix : {"lex.", "parse.", "sema.", "compiletime.", "lint."}) {
        for (size_t at = text.find(prefix); at != std::string_view::npos; at = text.find(prefix, at + 1)) {
            size_t end = at + prefix.size();
            // Some have a second dot: sema.noalloc.allocates.
            while (end < text.size() && (isWord(text[end]) || (text[end] == '.' && end + 1 < text.size() && isWord(text[end + 1])))) {
                ++end;
            }
            const std::string code(text.substr(at, end - at));
            const bool isWhole = at == 0 || (!isWord(text[at - 1]) && text[at - 1] != '.' && text[at - 1] != '/');
            // Not a file's name.
            if (isWhole && code.size() > prefix.size() && !code.ends_with(".h") && !code.ends_with(".cpp")) {
                codes.insert(code);
            }
        }
    }
    return codes;
}

// The codes the front end reports: those that are string literals in src/.
std::set<std::string> reportedCodes()
{
    std::set<std::string> codes;
    for (const auto& entry : fs::recursive_directory_iterator(BOB_TEST_SOURCE_DIR)) {
        if (entry.path().extension() != ".cpp" && entry.path().extension() != ".h") {
            continue;
        }
        std::istringstream text(readText(entry.path()));
        for (std::string line; std::getline(text, line);) {
            if (trimmed(line).starts_with("//")) {
                continue;
            }
            for (const std::string& code : diagnosticCodes(line)) {
                if (line.find('"' + code + '"') != std::string::npos) {
                    codes.insert(code);
                }
            }
        }
    }
    return codes;
}

// The long options in `text`, such as --make.
std::set<std::string> longOptions(std::string_view text)
{
    std::set<std::string> options;
    for (size_t at = text.find("--"); at != std::string_view::npos; at = text.find("--", at + 2)) {
        size_t end = at + 2;
        while (end < text.size() && (std::islower(static_cast<unsigned char>(text[end])) || text[end] == '-')) {
            ++end;
        }
        if (end > at + 2 && text[at + 2] != '-' && (at == 0 || (!isWord(text[at - 1]) && text[at - 1] != '-'))) {
            options.insert(std::string(text.substr(at, end - at)));
        }
        at = end - 2;
    }
    return options;
}

std::string documentName(const ::testing::TestParamInfo<fs::path>& info)
{
    std::string name = info.param.parent_path() == repository ? "top_" : "docs_";
    for (char c : info.param.stem().string()) {
        name += isWord(c) ? c : '_';
    }
    return name;
}

class DocExamples : public ::testing::TestWithParam<fs::path> {
protected:
    void SetUp() override
    {
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobDocs", workDir_));
    }

    void TearDown() override
    {
        llvm::sys::fs::remove_directories(workDir_);
    }

    // Compiles a whole unit, and links it if it's a program. Its file has its name, as `import` expects.
    std::string compile(const std::string& unitName, const std::string& source) const
    {
        const fs::path path = fs::path(workDir_.str().str()) / (unitName.substr(unitName.rfind('.') + 1) + ".bob");
        std::ofstream(path, std::ios::binary) << source;
        bob::driver::DriverOptions options;
        options.inputPath = path.string();
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        std::string output;
        llvm::raw_string_ostream out(output);
        bob::driver::Driver driver(out, out);
        return driver.run(options) == 0 ? "" : output + "bobc failed\n";
    }

    llvm::SmallString<260> workDir_;
};

}

TEST_P(DocExamples, BobCodeIsRight)
{
    const Document document = readDocument(GetParam());
    for (const CodeBlock& block : codeBlocks(document)) {
        const std::string where = document.name + ":" + std::to_string(block.line);
        EXPECT_FALSE(block.info.empty()) << where << ": say what the code block holds, as in ```bob or ```text";
        const bool isExcerpt = block.info == "bob excerpt";
        if (block.info != "bob" && !isExcerpt) {
            EXPECT_FALSE(block.info.starts_with("bob")) << where << ": '" << block.info << "' isn't ```bob or ```bob excerpt";
            continue;
        }
        const std::string code = withoutEllipses(block.text);
        const std::unique_ptr<bobTest::Parsed> parsed = bobTest::parse(code);
        if (parsed->unit.unit->unitKind != bob::ast::UnitKind::fragment) {
            const std::string errors = syntaxErrors(document, block, code, 0);
            EXPECT_TRUE(errors.empty()) << where << "\n" << errors;
            if (errors.empty() && !isExcerpt && code == block.text) {
                const std::string output = compile(parsed->unit.unit->name, code);
                EXPECT_TRUE(output.empty()) << where << "\n" << output;
            }
            continue;
        }
        // Declarations, or the inside of a message or of a generic block.
        const std::string errors = syntaxErrors(document, block, "{\n" + code + "}\n", 1);
        const bool isRight = errors.empty() || syntaxErrors(document, block, "{ class C { msg m {\n" + code + "} } }\n", 1).empty() ||
                             syntaxErrors(document, block, "{ generic [T: type] {\n" + code + "} }\n", 1).empty();
        EXPECT_TRUE(isRight) << where << "\n" << errors;
    }
}

INSTANTIATE_TEST_SUITE_P(Docs, DocExamples, ::testing::ValuesIn(currentDocuments()), documentName);

TEST(Docs, LinksLeadSomewhere)
{
    std::map<std::string, std::set<std::string>> anchorsByPath;
    size_t count = 0;
    for (const fs::path& path : allDocuments()) {
        const Document document = readDocument(path);
        const std::vector<std::string> lines = prose(document);
        for (size_t i = 0; i < lines.size(); ++i) {
            const std::string& line = lines[i];
            for (size_t at = line.find("]("); at != std::string::npos; at = line.find("](", at + 2)) {
                const size_t end = line.find(')', at);
                const std::string link = line.substr(at + 2, end == std::string::npos ? end : end - at - 2);
                if (link.empty() || link.find("://") != std::string::npos || link.starts_with("mailto:")) {
                    continue;
                }
                ++count;
                const std::string where = document.name + ":" + std::to_string(i + 1) + ": " + link;
                const size_t hash = link.find('#');
                const std::string file = link.substr(0, hash);
                const fs::path target = file.empty() ? path : (path.parent_path() / file).lexically_normal();
                if (!fs::exists(target)) {
                    ADD_FAILURE() << where << ": no such file";
                }
                else if (hash != std::string::npos && target.extension() == ".md") {
                    auto [entry, isNew] = anchorsByPath.try_emplace(target.string());
                    if (isNew) {
                        entry->second = anchors(readDocument(target));
                    }
                    EXPECT_TRUE(entry->second.contains(link.substr(hash + 1))) << where << ": no such heading";
                }
            }
        }
    }
    EXPECT_GE(count, 200u);
}

TEST(Docs, IndexListsEveryDocument)
{
    const std::string index = readText(repository / "docs" / "README.md");
    for (const auto& entry : fs::directory_iterator(repository / "docs")) {
        const std::string name = entry.path().filename().string();
        if (entry.is_regular_file() && name != "README.md") {
            EXPECT_NE(index.find("(" + name + ")"), std::string::npos) << "docs/README.md doesn't list " << name;
        }
    }
}

TEST(Docs, EveryDiagnosticCodeIsExplained)
{
    std::set<std::string> explained;
    for (const char* name : {"semantics.md", "tooling.md", "bob.md"}) {
        explained.merge(diagnosticCodes(readText(repository / "docs" / name)));
    }
    const std::set<std::string> reported = reportedCodes();
    EXPECT_GE(reported.size(), 250u);
    for (const std::string& code : reported) {
        EXPECT_TRUE(explained.contains(code)) << code << " isn't in semantics.md, tooling.md or bob.md";
    }
    // And none is explained that's gone. The other documents may name codes that are only planned.
    for (const std::string& code : explained) {
        EXPECT_TRUE(reported.contains(code)) << code << " is documented, but nothing in src/ reports it";
    }
}

TEST(Docs, EveryBobcOptionIsExplained)
{
    const std::set<std::string> options = longOptions(bob::driver::driverUsage());
    EXPECT_GE(options.size(), 25u);
    const std::set<std::string> explained = longOptions(readText(repository / "docs" / "building.md"));
    for (const std::string& option : options) {
        EXPECT_TRUE(explained.contains(option)) << option << " is in bobc --help, but not in docs/building.md";
    }
    // And the commands shown use options that bobc has.
    for (const fs::path& path : currentDocuments()) {
        const Document document = readDocument(path);
        for (size_t i = 0; i < document.lines.size(); ++i) {
            const std::string_view line = document.lines[i];
            const size_t at = line.find("bobc -");
            if (at == std::string_view::npos) {
                continue;
            }
            const std::string_view command = line.substr(at, line.find_first_of("`#;|", at) - at);
            for (const std::string& option : longOptions(command)) {
                EXPECT_TRUE(options.contains(option)) << document.name << ":" << i + 1 << ": bobc has no " << option;
            }
        }
    }
}
