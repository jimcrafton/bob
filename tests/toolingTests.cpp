#include "bob/tooling/internalError.h"
#include "bob/tooling/workspace.h"
#include "query.h"
#include "workspaceImpl.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

std::string toolingClient17(const std::string& path, const std::string& text);

// bobTooling (src/tooling), the library editors and tools link.
namespace {

using bob::tooling::InternalError;
using bob::tooling::Workspace;
using bob::tooling::WorkspaceInternals;

const char* kProgram = "program p, 1.0.0\n"
                       "{\n"
                       "    class Item { public { price: int64 := 0; } }\n"
                       "    msg main: (args: array) -> int32 { return 0; }\n"
                       "}\n";

const char* kBroken = "program p, 1.0.0\n"
                      "{\n"
                      "    class Item { public { price: int64 := 0; } }\n"
                      "    msg main: (args: array) -> int32 { return (0; }\n"
                      "}\n";

const char* kWrongType = "program p, 1.0.0\n"
                         "{\n"
                         "    msg main: (args: array) -> int32 { return \"no\"; }\n"
                         "}\n";

const char* kModule = "module shapes, 1.0.0\n"
                      "{\n"
                      "    interface { class Shape { public { sides: int32 := 0; } } }\n"
                      "}\n";

TEST(Tooling, Cpp17ClientSeesOnlyThePublicHeaders)
{
    EXPECT_EQ(toolingClient17("C:/bobToolingNowhere/p.bob", kProgram), "class Item\n");
    EXPECT_EQ(toolingClient17("C:/bobToolingNowhere/p.bob", kWrongType).rfind("error sema.", 0), 0u);
}

TEST(Tooling, WorkspaceMovesAndDoesNotCopy)
{
    static_assert(std::is_nothrow_move_constructible_v<Workspace> && std::is_nothrow_move_assignable_v<Workspace>);
    static_assert(!std::is_copy_constructible_v<Workspace> && !std::is_copy_assignable_v<Workspace>);
    Workspace workspace;
    workspace.open("a.bob", kProgram, 7);
    Workspace other;
    other = std::move(workspace);
    EXPECT_EQ(other.version("a.bob"), 7);
    workspace = Workspace();
    EXPECT_FALSE(workspace.isOpen("a.bob"));
}

TEST(Tooling, OpenPathsAreAsGiven)
{
    Workspace workspace;
    EXPECT_TRUE(workspace.openPaths().empty());
    workspace.open("C:/work/B.bob", kProgram, 1);
    workspace.open("C:/work/a.bob", kProgram, 1);
    EXPECT_EQ(workspace.openPaths(), (std::vector<std::string>{"C:/work/a.bob", "C:/work/B.bob"}));
    workspace.close("c:\\work\\b.bob");
    EXPECT_EQ(workspace.openPaths(), (std::vector<std::string>{"C:/work/a.bob"}));
}

TEST(Tooling, SyntaxErrorsAreToldFromOtherErrors)
{
    Workspace workspace;
    workspace.open("p.bob", kProgram, 1);
    EXPECT_FALSE(workspace.hasSyntaxError("p.bob"));
    workspace.change("p.bob", kWrongType, 2);
    EXPECT_FALSE(workspace.diagnostics("p.bob").empty());
    EXPECT_FALSE(workspace.hasSyntaxError("p.bob"));
    workspace.change("p.bob", kBroken, 3);
    EXPECT_TRUE(workspace.hasSyntaxError("p.bob"));
    EXPECT_EQ(workspace.classes("p.bob").size(), 1u);
    EXPECT_THROW(workspace.hasSyntaxError("other.bob"), std::out_of_range);
}

TEST(Tooling, InvariantSaysWhatAndWhere)
{
    BOB_INVARIANT(1 + 1 == 2, "arithmetic");
    try {
        const int line = __LINE__ + 1;
        BOB_INVARIANT(line < 0, "the model has a type for it");
        FAIL() << "didn't throw";
    }
    catch (const InternalError& error) {
        const std::string what = error.what();
        EXPECT_EQ(what.rfind("the model has a type for it (", 0), 0u) << what;
        EXPECT_NE(what.find("toolingTests.cpp:" + std::to_string(error.line())), std::string::npos) << what;
        EXPECT_NE(std::string(error.file()).find("toolingTests.cpp"), std::string::npos);
    }
}

TEST(Tooling, BrokenInvariantLeavesTheWorkspaceUsable)
{
    const std::string shapes = "C:/bobToolingNowhere/shapes.bob";
    const std::string app = "C:/bobToolingNowhere/app.bob";
    Workspace workspace;
    workspace.open(shapes, kModule, 1);
    workspace.open(app, kProgram, 1);
    bool broken = true;
    WorkspaceInternals::of(workspace).onAnalyze_ = [&](const std::string& path) { BOB_INVARIANT(!broken || path != shapes, "test"); };

    EXPECT_THROW(workspace.diagnostics(shapes), InternalError);
    EXPECT_THROW(workspace.classes(shapes), InternalError);
    // Its analysis goes through the broken document too.
    EXPECT_TRUE(workspace.diagnostics(app).empty());
    EXPECT_EQ(workspace.classes(app).size(), 1u);

    broken = false;
    workspace.change(shapes, kModule, 2);
    EXPECT_EQ(workspace.importersOf(shapes).size(), 0u);
    EXPECT_TRUE(workspace.diagnostics(shapes).empty());
    EXPECT_EQ(workspace.classes(shapes).size(), 1u);
}

// A module whose analysis failed once is found by its importer after its next change.
TEST(Tooling, ImporterRecoversAfterABrokenInvariant)
{
    const std::string shapes = "C:/bobToolingNowhere/shapes.bob";
    const std::string app = "C:/bobToolingNowhere/app.bob";
    const std::string text = "program app, 1.0.0\n"
                             "import shapes, 1.0;\n"
                             "{\n"
                             "    msg main: (args: array) -> int32 { shape: Shape; return shape sides; }\n"
                             "}\n";
    Workspace workspace;
    workspace.open(shapes, kModule, 1);
    workspace.open(app, text, 1);
    bool broken = true;
    WorkspaceInternals::of(workspace).onAnalyze_ = [&](const std::string& path) { BOB_INVARIANT(!broken || path != shapes, "test"); };
    const std::vector<bob::tooling::Problem> missing = workspace.diagnostics(app);
    ASSERT_FALSE(missing.empty());
    EXPECT_EQ(missing[0].code, "sema.importNotFound");

    broken = false;
    workspace.change(shapes, kModule, 2);
    EXPECT_EQ(workspace.importersOf(shapes), (std::vector<std::string>{app}));
    for (const bob::tooling::Problem& problem : workspace.diagnostics(app)) {
        ADD_FAILURE() << problem.code << ": " << problem.message;
    }
}

struct Word {
    std::string text;
    std::string line;    // the line it's on
    bool called = false; // a `(` follows
};

// The identifiers in C++ source, comments and literals aside.
std::vector<Word> wordsOf(const std::string& text)
{
    const auto isWord = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    std::vector<Word> words;
    size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (text.compare(i, 2, "//") == 0) {
            i = std::min(text.find('\n', i), text.size());
        }
        else if (text.compare(i, 2, "/*") == 0) {
            const size_t close = text.find("*/", i + 2);
            i = close == std::string::npos ? text.size() : close + 2;
        }
        else if (c == '"' || c == '\'') {
            ++i;
            while (i < text.size() && text[i] != c && text[i] != '\n') {
                i += text[i] == '\\' ? 2 : 1;
            }
            ++i;
        }
        else if (isWord(c)) {
            // A number too, with its digit separators (1'000).
            const size_t start = i;
            while (i < text.size() && (isWord(text[i]) || (text[i] == '\'' && std::isdigit(static_cast<unsigned char>(c)) != 0))) {
                ++i;
            }
            const size_t next = text.find_first_not_of(" \t\r\n", i);
            const size_t lineStart = start == 0 ? 0 : text.rfind('\n', start - 1) + 1;
            words.push_back(Word{text.substr(start, i - start), text.substr(lineStart, text.find('\n', start) - lineStart),
                                 next != std::string::npos && text[next] == '('});
        }
        else {
            ++i;
        }
    }
    return words;
}

TEST(Tooling, SourceScanSeesCodeOnly)
{
    std::string calls;
    for (const Word& word : wordsOf("// abort()\n/* exit() */ x = \"abort(\\\"\"; y = '\"'; n = 1'000; std::abort (); static_assert(true);")) {
        calls += word.called ? word.text + " " : "";
    }
    EXPECT_EQ(calls, "abort static_assert ");
}

// docs/tooling.md: bad input gives problems or an exception, and never ends the process.
TEST(Tooling, FrontEndHasNothingThatEndsTheProcess)
{
    const std::set<std::string> ends{"abort", "exit", "_exit", "quick_exit", "terminate", "assert", "_ASSERT", "_ASSERTE",
                                     "__fastfail", "__debugbreak", "set_new_handler"};
    int files = 0;
    for (const char* library : {"syntax", "semantic", "tooling"}) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(std::filesystem::path(BOB_TEST_SOURCE_DIR) / library)) {
            const std::string extension = entry.path().extension().string();
            if (extension != ".cpp" && extension != ".h") {
                continue;
            }
            ++files;
            std::ifstream in(entry.path(), std::ios::binary);
            std::ostringstream read;
            read << in.rdbuf();
            for (const Word& word : wordsOf(read.str())) {
                EXPECT_FALSE(word.called && ends.count(word.text) > 0) << entry.path().string() << ": " << word.line;
                // The workspace's moves only move a pointer; anything else that throws through noexcept would terminate.
                if (word.text == "noexcept") {
                    EXPECT_NE(word.line.find("Workspace&& other"), std::string::npos) << entry.path().string() << ": " << word.line;
                }
            }
        }
    }
    EXPECT_GT(files, 40);
}

}
