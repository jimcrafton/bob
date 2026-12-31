#include "bob/tooling/internalError.h"
#include "bob/tooling/version.h"
#include "bob/tooling/workspace.h"
#include "query.h"
#include "toolingFixtures.h"
#include "workspaceImpl.h"

#include <gtest/gtest.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <process.h>
#else
#include <pthread.h>
#endif

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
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

TEST(Tooling, SaysWhichFrontEndItIs)
{
    const std::string id = bob::tooling::frontEndId();
    EXPECT_EQ(id.size(), 16u);
    EXPECT_EQ(id.find_first_not_of("0123456789abcdef"), std::string::npos) << id;
    EXPECT_NE(std::string(bob::tooling::bobVersion()), "");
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
    EXPECT_TRUE(workspace.diagnostics(app).empty());
    EXPECT_EQ(workspace.classes(app).size(), 1u);

    broken = false;
    EXPECT_TRUE(workspace.change(shapes, kModule, 2).empty());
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
    EXPECT_EQ(workspace.change(shapes, kModule, 2), (std::vector<std::string>{app}));
    for (const bob::tooling::Problem& problem : workspace.diagnostics(app)) {
        ADD_FAILURE() << problem.code << ": " << problem.message;
    }
}

const std::string kFolder = "C:/bobToolingNowhere/";

std::string pathOf(const std::string& name)
{
    return kFolder + name + ".bob";
}

// Module `name` with one class, whose field's type is each imported module's class.
std::string moduleText(const std::string& name, const std::vector<std::string>& imports, const std::string& field = "size")
{
    std::string text = "module " + name + ", 1.0.0\n";
    std::string fields = field + ": int32 := 1; ";
    for (const std::string& import : imports) {
        text += "import " + import + ", 1.0;\n";
        fields += import + "Part: C" + import + "; ";
    }
    return text + "{\n    interface { class C" + name + " { public { " + fields + "} } }\n}\n";
}

// A program that reads `field` of module `name`'s class.
std::string programText(const std::string& name, const std::string& field = "size")
{
    return "program app, 1.0.0\nimport " + name + ", 1.0;\n{\n    msg main: (args: array) -> int32 { c: C" + name + "; return c " + field +
           "; }\n}\n";
}

// The answers about a document that depend on others, as text.
std::string answersOf(Workspace& workspace, const std::string& path)
{
    std::string result;
    for (const bob::tooling::Problem& problem : workspace.diagnostics(path)) {
        result += std::to_string(problem.range.offset) + " " + problem.code + ": " + problem.message + "\n";
    }
    for (const bob::tooling::TypeItem& type : workspace.classes(path)) {
        result += type.kind + " " + type.name + "\n";
        for (const bob::tooling::FieldItem& field : type.fields) {
            result += "  " + field.name + ": " + field.type.module + "." + field.type.name + (field.type.resolved ? "\n" : " ?\n");
        }
    }
    return result;
}

// Every order of opening and, apart from it, of asking gives each document the same answers. Returns them by name.
std::map<std::string, std::string> sameInEveryOrder(const std::map<std::string, std::string>& texts)
{
    std::vector<std::string> names;
    for (const auto& [name, text] : texts) {
        names.push_back(name);
    }
    std::map<std::string, std::string> expected;
    std::vector<std::string> opening = names;
    do {
        std::vector<std::string> asking = names;
        do {
            Workspace workspace;
            for (const std::string& name : opening) {
                workspace.open(pathOf(name), texts.at(name), 1);
            }
            for (const std::string& name : asking) {
                const std::string answers = answersOf(workspace, pathOf(name));
                const auto [first, added] = expected.emplace(name, answers);
                EXPECT_EQ(answers, first->second) << name << ", first opened " << opening[0] << ", first asked " << asking[0];
            }
        } while (std::next_permutation(asking.begin(), asking.end()));
    } while (std::next_permutation(opening.begin(), opening.end()));
    return expected;
}

TEST(ToolingOrder, AModuleAndItsImporter)
{
    const auto answers = sameInEveryOrder({{"shapes", moduleText("shapes", {})}, {"app", programText("shapes")}});
    EXPECT_EQ(answers.at("app"), "");
    EXPECT_EQ(answers.at("shapes"), "class Cshapes\n  size: .int32\n");
}

TEST(ToolingOrder, AChainOfThree)
{
    const auto answers = sameInEveryOrder({{"a", moduleText("a", {})}, {"b", moduleText("b", {"a"})}, {"c", moduleText("c", {"b"})}});
    EXPECT_EQ(answers.at("c"), "class Cc\n  size: .int32\n  bPart: b.Cb\n");
}

TEST(ToolingOrder, AnImportCycleEndsAndDoesNotDependOnTheOrder)
{
    // c is outside the cycle and imports into it.
    const auto answers = sameInEveryOrder({{"a", moduleText("a", {"b"})}, {"b", moduleText("b", {"a"})}, {"c", moduleText("c", {"a"})}});
    EXPECT_NE(answers.at("a").find("sema.importNotFound"), std::string::npos) << answers.at("a");
    EXPECT_NE(answers.at("b").find("sema.importNotFound"), std::string::npos) << answers.at("b");
    sameInEveryOrder({{"a", moduleText("a", {"a"})}, {"b", programText("a")}});
}

TEST(ToolingOrder, OfTwoWithOneNameTheLastPathWins)
{
    const std::string app = pathOf("app");
    for (const bool lastFirst : {false, true}) {
        Workspace workspace;
        workspace.open(app, programText("shapes", "late"), 1);
        workspace.open(kFolder + (lastFirst ? "z.bob" : "b.bob"), moduleText("shapes", {}, lastFirst ? "late" : "early"), 1);
        workspace.open(kFolder + (lastFirst ? "b.bob" : "z.bob"), moduleText("shapes", {}, lastFirst ? "early" : "late"), 1);
        EXPECT_EQ(answersOf(workspace, app), "");
        EXPECT_EQ(workspace.close(kFolder + "z.bob"), (std::vector<std::string>{app}));
        EXPECT_NE(answersOf(workspace, app), "") << "back to the other one";
    }
}

// Of the versions of a platform module, each document gets its own platform's (docs/semantics.md "Platform folders").
TEST(ToolingOrder, OfAPlatformsVersionsTheRightOneIsMeant)
{
    const std::string host = bob::targetName(bob::hostSystem);
    const std::string other = host == "linux" ? "windows" : "linux";
    const auto in = [](const std::string& system, const char* name) { return kFolder + "platform/" + system + "/" + name + ".bob"; };
    const std::string app = pathOf("app");
    for (const bool hostFirst : {false, true}) {
        Workspace workspace;
        workspace.open(app, programText("shapes"), 1);
        workspace.open(in(hostFirst ? host : other, "shapes"), moduleText("shapes", {}, hostFirst ? "size" : "late"), 1);
        workspace.open(in(hostFirst ? other : host, "shapes"), moduleText("shapes", {}, hostFirst ? "late" : "size"), 1);
        workspace.open(pathOf("shapes"), moduleText("shapes", {}, "plain"), 1);
        workspace.open(in(other, "user"), programText("shapes", "late"), 1);
        EXPECT_EQ(answersOf(workspace, app), "");
        EXPECT_EQ(answersOf(workspace, in(other, "user")), "") << "a file of the other platform gets that one's";
        workspace.close(in(host, "shapes"));
        EXPECT_NE(answersOf(workspace, app), "") << "the plain folder's";
        workspace.close(pathOf("shapes"));
        EXPECT_NE(answersOf(workspace, app).find("sema.importNotFound"), std::string::npos) << "the other platform's doesn't count";
    }
}

using Paths = std::vector<std::string>;

TEST(ToolingChanges, ReturnTheDocumentsThatImportThem)
{
    Workspace workspace;
    const Paths none;
    EXPECT_EQ(workspace.open(pathOf("other"), kProgram, 1), none);
    EXPECT_EQ(workspace.open(pathOf("app"), programText("b"), 1), none);
    EXPECT_NE(answersOf(workspace, pathOf("app")), "");
    // Missing until now, and nothing has asked about `b` yet when `a` opens.
    EXPECT_EQ(workspace.open(pathOf("b"), moduleText("b", {"a"}), 1), (Paths{pathOf("app")}));
    EXPECT_EQ(workspace.open(pathOf("a"), moduleText("a", {}), 1), (Paths{pathOf("b"), pathOf("app")}));
    EXPECT_EQ(answersOf(workspace, pathOf("app")), "");

    EXPECT_EQ(workspace.change(pathOf("app"), programText("b"), 2), none);
    // Two changes with no question between them.
    const Paths both{pathOf("b"), pathOf("app")};
    EXPECT_EQ(workspace.change(pathOf("a"), moduleText("a", {}, "width"), 2), both);
    EXPECT_EQ(workspace.change(pathOf("a"), moduleText("a", {}, "height"), 3), both);

    // Renamed: who imported the old name; back: who imports the new one.
    EXPECT_EQ(workspace.change(pathOf("b"), moduleText("bb", {"a"}), 2), (Paths{pathOf("app")}));
    EXPECT_NE(answersOf(workspace, pathOf("app")).find("sema.importNotFound"), std::string::npos);
    EXPECT_EQ(workspace.change(pathOf("a"), moduleText("a", {}), 4), (Paths{pathOf("b")}));
    EXPECT_EQ(workspace.change(pathOf("b"), moduleText("b", {"a"}), 3), (Paths{pathOf("app")}));
    EXPECT_EQ(answersOf(workspace, pathOf("app")), "");

    EXPECT_EQ(workspace.close(pathOf("b")), (Paths{pathOf("app")}));
    EXPECT_NE(answersOf(workspace, pathOf("app")).find("sema.importNotFound"), std::string::npos);
    EXPECT_EQ(workspace.close(pathOf("other")), none);
    EXPECT_THROW(workspace.close(pathOf("other")), std::out_of_range);
    EXPECT_THROW(workspace.change(pathOf("other"), kProgram, 2), std::out_of_range);
}

// app imports closed.bobi, which imports `inner`, which is open: its open text counts, as if app imported it.
TEST(ToolingChanges, ReachThroughAModuleThatIsNotOpen)
{
    const std::filesystem::path folder = fixtures::temporaryFolder("bobToolingClosed");
    std::filesystem::create_directories(folder);
    const std::string inner = moduleText("inner", {});
    const std::string closed = "module closed, 1.0.0\nimport inner, 1.0;\n{\n    interface { class Cclosed { public { part: Cinner; } } }\n}\n";
    const auto build = [&](const std::string& name, const std::string& text) {
        bob::sema::AnalyzeOptions options;
        options.modulePaths.push_back(folder.string());
        const auto session = bob::query::Session::analyzeSource(text, (folder / (name + ".bob")).string(), options);
        EXPECT_EQ(session->diagnostics().errorCount(), 0u) << session->diagnostics().format(session->file());
        std::string fingerprint;
        std::ofstream(folder / (name + ".bobi"), std::ios::binary) << bob::sema::writeInterface(session->unit(), session->model(), fingerprint);
    };
    build("inner", inner);
    build("closed", closed);

    const std::string appPath = (folder / "app.bob").string();
    const std::string innerPath = (folder / "inner.bob").string();
    std::vector<std::string> seen;
    for (const bool innerFirst : {false, true}) {
        Workspace workspace;
        if (innerFirst) {
            workspace.open(innerPath, inner, 1);
            workspace.diagnostics(innerPath);
        }
        workspace.open(appPath, programText("closed", "part size"), 1);
        EXPECT_EQ(answersOf(workspace, appPath), "");
        if (!innerFirst) {
            EXPECT_EQ(workspace.open(innerPath, inner, 1), (Paths{appPath}));
        }
        const std::string renamed = moduleText("inner", {}, "width");
        EXPECT_EQ(workspace.change(innerPath, renamed, 2), (Paths{appPath}));
        EXPECT_EQ(workspace.change(innerPath, renamed, 3), (Paths{appPath})) << "with no question in between";
        seen.push_back(answersOf(workspace, appPath));
        EXPECT_NE(seen.back(), "");
        EXPECT_EQ(workspace.close(innerPath), (Paths{appPath}));
        EXPECT_EQ(answersOf(workspace, appPath), "");
    }
    EXPECT_EQ(seen[0], seen[1]);
}

TEST(ToolingPlan, OnlyWhatAQuestionNeedsIsAnalyzed)
{
    Workspace workspace;
    std::vector<std::string> analyzed;
    WorkspaceInternals::of(workspace).onAnalyze_ = [&](const std::string& path) { analyzed.push_back(path); };
    for (int i = 0; i < 1000; ++i) {
        const std::string name = "m" + std::to_string(i);
        workspace.open(pathOf(name), moduleText(name, {}), 1);
    }
    workspace.open(pathOf("app"), programText("m7"), 1);
    EXPECT_TRUE(analyzed.empty());
    workspace.diagnostics(pathOf("m500"));
    EXPECT_EQ(analyzed, (Paths{pathOf("m500")}));
    analyzed.clear();
    workspace.diagnostics(pathOf("app"));
    workspace.classes(pathOf("app"));
    workspace.diagnostics(pathOf("m7"));
    EXPECT_EQ(analyzed, (Paths{pathOf("m7"), pathOf("app")}));
}

// Runs on a thread with the stack docs/tooling.md asks of callers.
void onToolStack(std::function<void()> run)
{
#if defined(_WIN32)
    const auto start = [](void* data) -> unsigned {
        (*static_cast<std::function<void()>*>(data))();
        return 0;
    };
    const uintptr_t thread = _beginthreadex(nullptr, 8 * 1024 * 1024, start, &run, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    ASSERT_NE(thread, 0u);
    WaitForSingleObject(reinterpret_cast<HANDLE>(thread), INFINITE);
    CloseHandle(reinterpret_cast<HANDLE>(thread));
#else
    const auto start = [](void* data) -> void* {
        (*static_cast<std::function<void()>*>(data))();
        return nullptr;
    };
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 8 * 1024 * 1024);
    pthread_t thread;
    const int started = pthread_create(&thread, &attributes, start, &run);
    pthread_attr_destroy(&attributes);
    ASSERT_EQ(started, 0);
    pthread_join(thread, nullptr);
#endif
}

TEST(ToolingPlan, AChainOfAHundredModules)
{
    onToolStack([] {
        Workspace workspace;
        for (int i = 0; i < 100; ++i) {
            const std::string name = "m" + std::to_string(i);
            workspace.open(pathOf(name), moduleText(name, i > 0 ? Paths{"m" + std::to_string(i - 1)} : Paths{}), 1);
        }
        EXPECT_EQ(answersOf(workspace, pathOf("m99")), "class Cm99\n  size: .int32\n  m98Part: m98.Cm98\n");
        EXPECT_EQ(workspace.change(pathOf("m0"), moduleText("m0", {}), 2).size(), 99u);
    });
}

// Longer chains than can be analyzed in a test's time: the plan alone, and one importer loading them all.
TEST(ToolingPlan, LongChainsArePlannedWithoutRecursion)
{
    onToolStack([] {
        constexpr int kCount = 10000;
        Workspace workspace;
        for (int i = 0; i < kCount; ++i) {
            const std::string name = "m" + std::to_string(i);
            workspace.open(pathOf(name), moduleText(name, i > 0 ? Paths{"m" + std::to_string(i - 1)} : Paths{}), 1);
        }
        auto& impl = WorkspaceInternals::of(workspace);
        const auto plan = impl.planFor(impl.document(pathOf("m" + std::to_string(kCount - 1))));
        ASSERT_EQ(plan.order.size(), static_cast<size_t>(kCount));
        for (int i = 0; i < kCount; ++i) {
            ASSERT_EQ(plan.order[i]->moduleName, "m" + std::to_string(i));
        }
        EXPECT_EQ(workspace.change(pathOf("m0"), moduleText("m0", {}), 2).size(), static_cast<size_t>(kCount - 1));
        // The first now imports the last but one: all but the last are one cycle.
        workspace.change(pathOf("m0"), moduleText("m0", {"m" + std::to_string(kCount - 2)}), 3);
        const auto cycle = impl.planFor(impl.document(pathOf("m5")));
        EXPECT_EQ(cycle.order.size(), 1u);
        EXPECT_EQ(cycle.cycles.size(), static_cast<size_t>(kCount - 1));
    });
}

TEST(ToolingPlan, AThousandInterfacesDeepLoads)
{
    onToolStack([] {
        bob::sema::AnalyzeOptions options;
        for (int i = 0; i < 1000; ++i) {
            const std::string name = "m" + std::to_string(i);
            const std::string text = "@[interface: \"" + name + "\"]\n" + moduleText(name, i > 0 ? Paths{"m" + std::to_string(i - 1)} : Paths{});
            options.interfaces[name] = bob::sema::InterfaceText{kFolder + name + ".bobi", text, pathOf(name)};
        }
        const auto session = bob::query::Session::analyzeSource(programText("m999"), pathOf("app"), options);
        EXPECT_EQ(session->diagnostics().errorCount(), 0u) << session->diagnostics().format(session->file()).substr(0, 500);
        EXPECT_EQ(session->model().modules.size(), 1000u);
    });
}

std::string repeated(const std::string& text, int count)
{
    std::string all;
    all.reserve(text.size() * count);
    for (int i = 0; i < count; ++i) {
        all += text;
    }
    return all;
}

std::string unitOf(const std::string& declarations, const std::string& body = "return 0;")
{
    return "program p, 1.0.0\n{\n" + declarations + "\n    msg main: (args: array) -> int32 { " + body + " }\n}\n";
}

// The different codes of a document's problems, sorted and separated by spaces.
std::string codesOf(const std::string& text)
{
    Workspace workspace;
    workspace.open("p.bob", text, 1);
    std::set<std::string> codes;
    for (const auto& problem : fixtures::problemsOf(workspace, "p.bob")) {
        codes.insert(problem.code);
    }
    // The answers that walk the tree another way.
    workspace.outline("p.bob");
    workspace.classes("p.bob");
    std::string all;
    for (const std::string& code : codes) {
        all += (all.empty() ? "" : " ") + code;
    }
    return all;
}

// `first`, then `count` declarations made by `each(i)`, i from 1; the last comes first when reversed.
std::string chainOf(int count, bool reversed, const std::string& first, const std::function<std::string(int)>& each)
{
    std::string all = reversed ? "" : first + "\n";
    for (int i = 1; i <= count; ++i) {
        all += each(reversed ? count + 1 - i : i) + "\n";
    }
    return all + (reversed ? first + "\n" : "");
}

std::string numbered(const std::string& pattern, int i)
{
    std::string text;
    for (const char c : pattern) {
        text += c == '#' ? std::to_string(i) : c == '^' ? std::to_string(i - 1) : std::string(1, c);
    }
    return text;
}

TEST(ToolingDeep, NestingPast256IsOneError)
{
    onToolStack([] {
        const std::map<std::string, std::function<std::string(int)>> shapes{
            {"parentheses", [](int n) { return unitOf("", "x := " + repeated("(", n) + "1" + repeated(")", n) + "; return 0;"); }},
            {"blocks", [](int n) { return unitOf("", repeated("{ ", n) + repeated("} ", n) + "return 0;"); }},
            {"ifs", [](int n) { return unitOf("", "x := 1; " + repeated("if x = 1 { ", n) + "x := 2; " + repeated("} ", n) + "return 0;"); }},
            {"arrays", [](int n) { return unitOf("", "x := " + repeated("[", n) + "1" + repeated("]", n) + "; return 0;"); }},
            {"types", [](int n) { return unitOf("@[alias] type T := " + repeated("tuple [a: ", n) + "int32" + repeated(", b: int32]", n) + ";"); }},
        };
        for (const auto& [name, shape] : shapes) {
            // The message's body is a level itself.
            EXPECT_EQ(codesOf(shape(254)), "") << name;
            EXPECT_EQ(codesOf(shape(257)), "parse.tooDeep") << name;
            EXPECT_EQ(codesOf(shape(100000)), "parse.tooDeep") << name;
        }
        Workspace workspace;
        workspace.open("p.bob", shapes.at("parentheses")(257), 1);
        ASSERT_EQ(workspace.diagnostics("p.bob").size(), 1u);
        EXPECT_NE(workspace.diagnostics("p.bob")[0].message.find("256 levels"), std::string::npos);
    });
}

TEST(ToolingDeep, WhatFollowsADeepGroupIsStillRead)
{
    onToolStack([] {
        Workspace workspace;
        workspace.open("p.bob", unitOf("msg f { x := " + repeated("(", 1000) + "1" + repeated(")", 1000) + "; }\n class After { }"), 1);
        ASSERT_EQ(workspace.classes("p.bob").size(), 1u);
        EXPECT_EQ(workspace.classes("p.bob")[0].name, "After");
    });
}

// Each operator once checked its operands twice, so 40 of them took hours.
TEST(ToolingDeep, LongExpressions)
{
    onToolStack([] {
        for (const char* chained : {" + y", " + 1", " * 2 - y", " and 7", " shl 1"}) {
            EXPECT_EQ(codesOf(unitOf("", "y := 1; x := y" + repeated(chained, 400) + "; return 0;")), "") << chained;
            EXPECT_EQ(codesOf(unitOf("", "y := 1; x: int64 := y" + repeated(chained, 400) + "; return 0;")), "") << chained;
            EXPECT_EQ(codesOf(unitOf("", "y := 1; x := y" + repeated(chained, 5000) + "; return 0;")), "parse.tooDeep") << chained;
        }
        EXPECT_EQ(codesOf(unitOf("", "y := 1; x := " + repeated("(y + ", 200) + "y" + repeated(")", 200) + "; return 0;")), "");
        EXPECT_EQ(codesOf(unitOf("", "y := 1; " + repeated("y := y + 1; ", 5000) + "return 0;")), "");
    });
}

// A block in an operand is checked again as its types are inferred: its own operators aren't remembered from before.
TEST(Tooling, OperandsThatHoldBlocks)
{
    EXPECT_EQ(codesOf(unitOf("msg twice: (f: block { int32 -> int32 }) -> int32 { return (f run: 1) + (f run: 2); }",
                             "y := 1; z := (p twice: { [a] return a + y + 1; }) + y + (p twice: { [a] return a * 2; }) + 1; return z;")),
              "");
    EXPECT_EQ(codesOf(unitOf("", "a: real64 := 1.5; b := 2 * a + 1 - 3 * a; c: int64 := 5; d := c + 1 + 2 + c; return 0;")), "");
    EXPECT_EQ(codesOf(unitOf("", "x := \"a\" + 1 + 2; return x;")), "sema.typeMismatch");
}

TEST(ToolingDeep, LongChainsOfDeclarations)
{
    onToolStack([] {
        struct Chain {
            const char* first;
            const char* each;
            std::string longest; // the codes at 3000, last declaration first
        };
        for (const Chain& chain : {
                 Chain{"@[alias] type T0 := int32;", "@[alias] type T# := T^;", "sema.tooDeep"},
                 Chain{"type T0 := int32;", "type T# := T^;", "sema.tooDeep"},
                 Chain{"type H0 := opaque;", "type H# := opaque inherits H^;", "sema.tooDeep"},
                 Chain{"class C0 { }", "class C# inherits C^ { }", "sema.tooDeep"},
                 Chain{"@[protocol] class P0 { }", "@[protocol] class P# inherits P^ { }", "sema.tooDeep"},
                 Chain{"class C0 { }", "class C# { public { c: C^?; } }", ""},
                 Chain{"@[constant] K0 := 1;", "@[constant] K# := K^ + 1;", ""},
                 Chain{"msg m0 -> int32 { return 1; }", "msg m# -> int32 { return p m^; }", ""},
                 Chain{"@[noalloc] msg m0 -> int32 { return 1; }", "@[noalloc] msg m# -> int32 { return p m^; }", ""},
                 // One name for every message of the chain, then two in turns.
                 Chain{"class C0 { @[static] msg next -> int32 { return 1; } }", "class C# { @[static] msg next -> int32 { return C^ next; } }", ""},
                 Chain{"class C0 { @[static] msg a -> int32 { return 1; } @[static] msg b -> int32 { return 2; } }",
                       "class C# { @[static] msg a -> int32 { return C^ b; } @[static] msg b -> int32 { return C^ a; } }", ""},
             }) {
            const auto each = [&](int i) { return numbered(chain.each, i); };
            EXPECT_EQ(codesOf(unitOf(chainOf(300, false, chain.first, each))), "") << chain.each;
            EXPECT_EQ(codesOf(unitOf(chainOf(300, true, chain.first, each))), "") << chain.each;
            EXPECT_EQ(codesOf(unitOf(chainOf(3000, true, chain.first, each))), chain.longest) << chain.each;
        }
        const std::string sum = repeated(" + 1", 300);
        EXPECT_EQ(codesOf(unitOf(chainOf(20, true, "@[constant] K0 := 1;", [&](int i) { return numbered("@[constant] K# := K^", i) + sum + ";"; }))), "");
        // A loop has no end to check first, so the limit answers, whatever the messages hold.
        for (const char* body : {"return p m^;", "x := 1; if x = 1 { { { x := p m^; } } } return x;", "defer { x := p m^; }; return 0;",
                                 "b := { c := { p m^ }; c run }; return b run;", "return ((p m^) + 1) asInt32;"}) {
            const auto message = [&](int i, int next) { return "msg m" + std::to_string(i) + " -> int32 { " + numbered(body, next + 1) + " }"; };
            const std::string codes = codesOf(unitOf(chainOf(1500, true, message(0, 1500), [&](int i) { return message(i, i - 1); })));
            EXPECT_NE(codes.find("sema.tooDeep"), std::string::npos) << body << ": " << codes;
        }
    });
}

TEST(ToolingDeep, DeclarationsThatNeedThemselves)
{
    onToolStack([] {
        for (const auto& [text, code] : std::map<std::string, std::string>{
                 {"class A inherits A { @[override] msg f { } }", "sema.recursiveClass"},
                 {"class A inherits B { @[override] msg f { } } class B inherits C { } class C inherits A { msg f { } }", "sema.recursiveClass"},
                 {"@[protocol] class P inherits Q { msg f; } @[protocol] class Q inherits P { }", "sema.recursiveClass"},
                 {"@[alias] type T := tuple [a: U, b: int32]; @[alias] type U := array of: T;", "sema.recursiveType"},
                 {"@[constant] A := B + 1; @[constant] B := A + 1;", "sema.constantCycle"},
                 {"record R { r: R; }", "sema.recursiveRecord"},
                 {"record R { r: R?; }", "sema.recursiveRecord"},
                 {"record R { r: tuple [a: R, b: int32]; }", "sema.recursiveRecord"},
                 {"record R { r: tuple [a: S, b: int32]; } record S { r: R; }", "sema.recursiveRecord"},
                 {"enum E { none; e: E; }", "sema.recursiveEnum"},
                 {"enum E { r: R; } record R { e: E; } record S { e: E; }", "sema.recursiveEnum"},
                 {"record R { e: E; } enum E { none; e: E; }", "sema.recursiveEnum"},
             }) {
            EXPECT_EQ(codesOf(unitOf(text)), code) << text;
        }
    });
}

TEST(ToolingDeep, TypesThatHoldTooMuch)
{
    onToolStack([] {
        const auto codes = [](int count, bool reversed, const char* first, const char* each) {
            return codesOf(unitOf(chainOf(count, reversed, first, [&](int i) { return numbered(each, i); })));
        };
        for (const bool reversed : {false, true}) {
            EXPECT_EQ(codes(200, reversed, "record R0 { v: int32; }", "record R# { r: R^; }"), "");
            EXPECT_EQ(codes(400, reversed, "record R0 { v: int32; }", "record R# { r: R^; }"), "sema.typeTooLarge");
            EXPECT_EQ(codes(200, reversed, "enum E0 { a; }", "enum E# { none; e: E^; }"), "");
            EXPECT_EQ(codes(400, reversed, "enum E0 { a; }", "enum E# { none; e: E^; }"), "sema.typeTooLarge");
            EXPECT_EQ(codes(12, reversed, "record R0 { v: int32; }", "record R# { a: R^; b: R^; }"), "");
            EXPECT_EQ(codes(100, reversed, "record R0 { v: int32; }", "record R# { a: R^; b: R^; }"), "sema.typeTooLarge");
            EXPECT_EQ(codes(100, reversed, "@[alias] type T0 := int32;", "@[alias] type T# := tuple [a: T^, b: T^];"), "sema.typeTooLarge");
        }
        std::string body = "x0 := 1; ";
        for (int i = 1; i <= 100; ++i) {
            body += numbered("x# := [a: x^, b: x^]; ", i);
        }
        EXPECT_EQ(codesOf(unitOf("", body + "return 0;")), "sema.typeTooLarge");
    });
}

TEST(Tooling, PathsAreUtf8)
{
    const std::filesystem::path folder(fixtures::temporaryFolder("bobTooling").u8string() + u8"caf\u00E9_\u65E5\u672C");
    std::filesystem::create_directories(folder);
    const std::string utf8 = "caf\xC3\xA9_\xE6\x97\xA5\xE6\x9C\xAC";
    const auto text = [](const std::filesystem::path& path) {
        const std::u8string bytes = path.u8string();
        return std::string(bytes.begin(), bytes.end());
    };
    std::ofstream(folder / "shapes.bobi", std::ios::binary) << "@[interface: \"1\"]\n" << moduleText("shapes", {});
    std::ofstream(folder / "shapes.bob", std::ios::binary) << "# The source.\n" << moduleText("shapes", {});
    {
        Workspace workspace;
        const std::string path = text(folder / "app.bob");
        ASSERT_NE(path.find(utf8), std::string::npos);
        const std::string program = programText("shapes");
        workspace.open(path, program, 1);
        const auto problems = workspace.diagnostics(path);
        EXPECT_TRUE(problems.empty()) << problems[0].message;
        const auto places = workspace.definition(path, {4, static_cast<uint32_t>(program.substr(program.find("    msg")).find("Cshapes")) + 1});
        ASSERT_EQ(places.size(), 1u);
        EXPECT_EQ(std::filesystem::path(std::u8string(places[0].path.begin(), places[0].path.end())).filename(), "shapes.bob") << places[0].path;
        EXPECT_NE(places[0].path.find(utf8), std::string::npos) << places[0].path;

        // Not UTF-8, so no file: an answer, not an exception.
        workspace.open("C:/caf\xE9/app.bob", program, 1);
        EXPECT_EQ(workspace.diagnostics("C:/caf\xE9/app.bob")[0].code, "sema.importNotFound");
    }
    std::filesystem::remove_all(folder);
}

TEST(Tooling, KeysFoldAsciiLettersOnly)
{
    EXPECT_EQ(Workspace::keyOf("C:\\Work/A.bob"), Workspace::keyOf("c:/work/a.BOB"));
    EXPECT_NE(Workspace::keyOf("caf\xC3\xA9.bob"), Workspace::keyOf("caf\xC3\x89.bob"));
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

// Found by bobFuzz (tests/fuzz): each once crashed or read freed memory.
TEST(ToolingFuzz, CheckingAMessageThatAddsToTheModel)
{
    // The first `File` in a body makes its class; the messages after it are still checked.
    std::string classes;
    for (int i = 0; i < 40; ++i) {
        classes += "    class C" + std::to_string(i) + " { msg go -> int32 { " + (i == 0 ? "f := File; " : "") + "return \"no\"; } }\n";
    }
    Workspace workspace;
    workspace.open("p.bob", unitOf(classes), 1);
    const auto problems = workspace.diagnostics("p.bob");
    EXPECT_EQ(std::count_if(problems.begin(), problems.end(), [](const auto& problem) { return problem.code == "sema.typeMismatch"; }), 40);
}

TEST(ToolingFuzz, AUnionWithoutFields)
{
    EXPECT_NE(codesOf(unitOf("    @[union] record U { }\n", "u := U whole: 1; return 0;")), "");
}

TEST(ToolingFuzz, ImportingAModuleWithATypeOfAnUnknownOne)
{
    // An editor writes the interface of a module that still has errors.
    Workspace workspace;
    workspace.open("shapes.bob", "module shapes, 1.0.0\n{\n    interface { type Key := Missing; }\n}\n", 1);
    workspace.open("k.bob", "module k, 1.0.0\nimport shapes 1.0.0;\n{\n}\n", 1);
    EXPECT_FALSE(workspace.diagnostics("shapes.bob").empty());
    workspace.diagnostics("k.bob");
}

// Every test program open in one workspace, and what it answers about each.
std::vector<std::string> answersForAllPrograms(const std::map<std::string, std::string>& programs)
{
    Workspace workspace;
    for (const auto& [path, text] : programs) {
        workspace.open(path, text, 1);
    }
    std::vector<std::string> answers;
    for (const auto& [path, text] : programs) {
        std::string answer = path + "\n" + answersOf(workspace, path);
        for (const bob::tooling::OutlineItem& item : workspace.outline(path)) {
            answer += item.kind + " " + item.name + " " + std::to_string(item.children.size()) + "\n";
        }
        answers.push_back(std::move(answer));
    }
    return answers;
}

// docs/tooling.md: a workspace belongs to one thread at a time, and several threads can each have one.
TEST(ToolingThreads, FourWorkspacesAnswerAsOneDoes)
{
    std::map<std::string, std::string> programs;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(BOB_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() == ".bob") {
            std::ifstream in(entry.path(), std::ios::binary);
            std::ostringstream read;
            read << in.rdbuf();
            programs.emplace(entry.path().generic_string(), read.str());
        }
    }
    ASSERT_GT(programs.size(), 100u);

    std::vector<std::string> expected;
    onToolStack([&] { expected = answersForAllPrograms(programs); });
    std::vector<std::vector<std::string>> answers(4);
    std::vector<std::thread> threads;
    for (std::vector<std::string>& answer : answers) {
        threads.emplace_back([&programs, &answer] { onToolStack([&] { answer = answersForAllPrograms(programs); }); });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    for (const std::vector<std::string>& answer : answers) {
        ASSERT_EQ(answer.size(), expected.size());
        for (size_t i = 0; i < expected.size(); ++i) {
            EXPECT_EQ(answer[i], expected[i]);
        }
    }
}

TEST(Tooling, RunProgramsHaveNoErrors)
{
    int programs = 0;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(BOB_TEST_PROGRAMS_DIR) / "run")) {
        if (entry.path().extension() != ".bob") {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        const std::string path = entry.path().generic_string();
        Workspace workspace;
        workspace.open(path, text.str(), 1);
        for (const auto& problem : workspace.diagnostics(path)) {
            EXPECT_NE(problem.severity, bob::tooling::Severity::error) << path << ": " << problem.message;
        }
        ++programs;
    }
    EXPECT_GT(programs, 150);
}

TEST(Tooling, ASessionOutlivesItsDocument)
{
    std::shared_ptr<const bob::query::Session> before;
    std::shared_ptr<const bob::query::Session> importer;
    {
        Workspace workspace;
        workspace.open(pathOf("shapes"), kModule, 1);
        workspace.open(pathOf("app"), "program app, 1.0.0\nimport shapes, 1.0;\n{\n    msg main: (args: array) -> int32 { s: Shape; return s sides; }\n}\n", 1);
        before = workspace.session(pathOf("shapes"));
        importer = workspace.session(pathOf("app"));
        ASSERT_TRUE(before && importer);
        workspace.change(pathOf("shapes"), moduleText("shapes", {}), 2);
        EXPECT_NE(workspace.session(pathOf("shapes")), before);
        workspace.close(pathOf("shapes"));
        workspace.close(pathOf("app"));
    }
    EXPECT_EQ(before->file().text(), kModule);
    EXPECT_EQ(before->diagnostics().errorCount(), 0u);
    ASSERT_EQ(before->model().classes.size(), 1u);
    EXPECT_EQ(before->model().classes[0]->name, "Shape");
    EXPECT_EQ(before->unit()->name, "shapes");
    ASSERT_EQ(importer->model().modules.size(), 1u);
    EXPECT_EQ(importer->model().modules[0]->name, "shapes");
    EXPECT_EQ(importer->diagnostics().errorCount(), 0u);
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

// Every question about a generic block gets an answer, not a crash. What the answers are is in genericToolTests.cpp.
TEST(Tooling, GenericBlocksAreAnsweredWithoutACrash)
{
    // A block with an error, then one without.
    const std::string built = "program p, 1.0.0\n"
                              "{\n"
                              "    generic [T: type] {\n"
                              "        class Box { public { held: T?; } msg first -> T? { return held; } msg put: (v: T) { held := v; } }\n"
                              "    }\n"
                              "    msg main: (args: array) -> int32 { b: Box of: string; b put: \"a\"; c: Box of: int32; x := c first; return 0; }\n"
                              "}\n";
    const std::string text = "program p, 1.0.0\n"
                             "{\n"
                             "    generic [T: type, size: int32] {\n"
                             "        requires T { msg < (rhs: T) -> bool; }\n"
                             "        class Ring { private { items: array of: T; } msg first -> T? { return nil; } }\n"
                             "        extends array of: T { msg largest -> T? { return nil; } }\n"
                             "    }\n"
                             "    msg main: (args: array) -> int32 { r: Ring of: [string, 64]; r first; return 0; }\n"
                             "}\n";
    Workspace workspace;
    workspace.open("p.bob", text, 1);
    workspace.open("q.bob", built, 1);
    EXPECT_FALSE(workspace.hasSyntaxError("p.bob"));
    EXPECT_EQ(workspace.diagnostics("p.bob").size(), 1u);
    EXPECT_TRUE(fixtures::problemsOf(workspace, "q.bob").empty());
    // What goes wrong in a filled-in class is a problem where it's filled in.
    workspace.open("r.bob",
                   "program r, 1.0.0\n{\n    @[align: 64] record Wide { x: int32; }\n    generic [T: type] { class Vec { private { a: array of: T; } } }\n"
                   "    msg main: (args: array) -> int32 {\n        v: Vec of: Wide;\n        return 0;\n    }\n}\n", 1);
    const auto problems = workspace.diagnostics("r.bob");
    ASSERT_EQ(problems.size(), 2u);
    EXPECT_EQ(problems[0].range.start.line, 6u);
    EXPECT_EQ(problems[1].range.start.line, 4u);
    // A constant in a type is one of its uses.
    const std::string sized = "program s, 1.0.0\n{\n    @[constant] SIZE := 4;\n    generic [size: int32] { class Row { private { a: array of: int32 by: [0 to: size - 1]; } msg n -> int32 { return size; } } }\n"
                              "    msg main: (args: array) -> int32 { r: Row of: SIZE; q: Row of: SIZE * 2; b: array of: int32 by: [0 to: SIZE - 1]; return r n; }\n}\n";
    workspace.open("s.bob", sized, 1);
    EXPECT_TRUE(fixtures::problemsOf(workspace, "s.bob").empty());
    EXPECT_EQ(workspace.references("s.bob", {3, 17}, true).references.size(), 4u);
    for (const auto& [path, source] : {std::pair<std::string, std::string>{"p.bob", text}, {"q.bob", built}, {"s.bob", sized}}) {
        workspace.outline(path);
        workspace.classes(path);
        bob::tooling::Position at{1, 1};
        for (char c : source) {
            workspace.hover(path, at);
            workspace.definition(path, at);
            workspace.complete(path, at);
            workspace.references(path, at, true);
            at = c == '\n' ? bob::tooling::Position{at.line + 1, 1} : bob::tooling::Position{at.line, at.column + 1};
        }
    }
}

// The same for modules whose interfaces have generic blocks, open and used by one another.
TEST(Tooling, GenericBlocksOfOtherModules)
{
    Workspace workspace;
    std::map<std::string, std::string> texts;
    for (const char* name : {"modules/containers.bob", "modules/scores.bob", "modules/genericApp.bob", "modules/sorting.bob", "modules/sortApp.bob",
                             "run/genericExtensions.bob", "run/genericExtensionsNested.bob", "run/genericArguments.bob",
                             "run/genericArgumentsNested.bob", "run/genericInExpression.bob"}) {
        const std::string path = std::string(BOB_TEST_PROGRAMS_DIR) + "/" + name;
        std::ifstream in(path, std::ios::binary);
        std::stringstream read;
        read << in.rdbuf();
        texts[path] = read.str();
        ASSERT_FALSE(texts[path].empty()) << path;
        workspace.open(path, texts[path], 1);
    }
    for (const auto& [path, source] : texts) {
        for (const auto& problem : workspace.diagnostics(path)) {
            ADD_FAILURE() << path << ":" << problem.range.start.line << ": " << problem.message;
        }
        workspace.outline(path);
        workspace.classes(path);
        // Each word's start: every place would take much longer and ask the same things.
        bob::tooling::Position at{1, 1};
        char before = ' ';
        for (char c : source) {
            if (std::isalnum(static_cast<unsigned char>(c)) != 0 && std::isalnum(static_cast<unsigned char>(before)) == 0) {
                workspace.hover(path, at);
                workspace.definition(path, at);
                workspace.complete(path, at);
                workspace.references(path, at, true);
            }
            before = c;
            at = c == '\n' ? bob::tooling::Position{at.line + 1, 1} : bob::tooling::Position{at.line, at.column + 1};
        }
    }
}
