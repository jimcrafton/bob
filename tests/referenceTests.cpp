#include "bob/tooling/workspace.h"
#include "lexer/lexer.h"
#include "referenceFixtures.h"
#include "toolingFixtures.h"
#include "workspaceImpl.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// Workspace::references and the index behind it (src/tooling/uses.cpp).
namespace {

using bob::tooling::Position;
using bob::tooling::Range;
using bob::tooling::Reference;
using bob::tooling::ReferenceKind;
using bob::tooling::References;
using bob::tooling::UseIndex;
using bob::tooling::Workspace;
using namespace fixtures;
using bob::tooling::WorkspaceInternals;

// The name a symbol is written with, in as many pieces as a use of it has.
std::vector<std::string> piecesOf(const std::string& symbol)
{
    const size_t mark = symbol.find_last_of("#>.");
    std::string name = mark == std::string::npos ? symbol : symbol.substr(mark + 1);
    if (name.size() > 2 && name.compare(name.size() - 2, 2, ":=") == 0) {
        name.resize(name.size() - 2);
    }
    std::vector<std::string> pieces;
    size_t begin = 0;
    for (size_t colon = name.find(':'); colon != std::string::npos; colon = name.find(':', begin)) {
        pieces.push_back(name.substr(begin, colon + 1 - begin));
        begin = colon + 1;
    }
    if (begin < name.size()) {
        pieces.push_back(name.substr(begin));
    }
    return pieces;
}

using Lines = std::vector<std::string>;

TEST(References, TheFixtureIsCorrect)
{
    Three three;
    for (const auto& [name, text] : three.texts) {
        for (const auto& problem : fixtures::problemsOf(three.workspace, at(name))) {
            ADD_FAILURE() << name << ":" << problem.range.start.line << " " << problem.code << " " << problem.message;
        }
    }
}

TEST(References, AFieldItsAccessorsAndWhatRequiresThem)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "count ->"),
              (Lines{
                  "app:10 send count",
                  "app:11 send count",
                  "app:18 send count",
                  "app:19 send count",
                  "app:19 send count",
                  "app:21 send count",
                  "app:24 send count",
                  "app:32 send count",
                  "app:32 send count",
                  "marks:7 implements count",
                  "marks:8 implements count",
                  "marks:11 read count",
                  "shapes:10 declaration count",
                  "shapes:11 declaration count",
                  "shapes:16 implements count",
                  "shapes:17 send count",
                  "shapes:18 write count",
                  "shapes:18 read count"}));
    three.expectSameFromEach("shapes", "count ->");
}

TEST(References, AMessageIsItsFamily)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "draw:"),
              (Lines{
                  "app:23 send draw:",
                  "app:26 send draw:",
                  "app:28 send draw:",
                  "marks:9 implements draw:",
                  "shapes:12 declaration draw:",
                  "shapes:18 implements draw:",
                  "shapes:19 send draw:",
                  "shapes:19 send draw:",
                  "shapes:23 override draw:",
                  "shapes:23 send draw:",
                  "shapes:27 override draw:"}));
    three.expectSameFromEach("shapes", "draw:");
    EXPECT_EQ(three.references("shapes", "label"),
              (Lines{
                  "shapes:13 declaration label",
                  "shapes:24 override label"}));
    three.expectSameFromEach("shapes", "label");
}

TEST(References, ClassSideAndKeywordMessages)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "unit"),
              (Lines{
                  "app:32 send unit",
                  "shapes:17 declaration unit"}));
    three.expectSameFromEach("shapes", "unit");
    EXPECT_EQ(three.references("shapes", "from: ("),
              (Lines{
                  "app:30 send from:to:step:",
                  "shapes:20 declaration from:to:step:"}));
    three.expectSameFromEach("shapes", "from: (");
    EXPECT_EQ(three.references("app", "total:"),
              (Lines{
                  "app:7 declaration total:",
                  "app:32 send total:"}));
    three.expectSameFromEach("app", "total:");
}

TEST(References, ForOverAnObjectSendsDo)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "do:"),
              (Lines{
                  "app:28 send row (implied)",
                  "shapes:31 declaration do:"}));
    three.expectSameFromEach("shapes", "do:");
}

TEST(References, Types)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "Shape implements"),
              (Lines{
                  "app:18 typeUse Shape",
                  "app:24 typeUse Shape",
                  "app:32 typeUse Shape",
                  "marks:11 typeUse Shape",
                  "shapes:15 declaration Shape",
                  "shapes:16 typeUse Shape",
                  "shapes:17 typeUse Shape",
                  "shapes:17 typeUse Shape",
                  "shapes:22 typeUse Shape",
                  "shapes:35 typeUse Shape"}));
    three.expectSameFromEach("shapes", "Shape implements");
    EXPECT_EQ(three.references("shapes", "Shapes"),
              (Lines{
                  "app:7 typeUse Shapes",
                  "shapes:35 declaration Shapes"}));
    three.expectSameFromEach("shapes", "Shapes");
    EXPECT_EQ(three.references("shapes", "Socket"),
              (Lines{
                  "app:4 import Socket",
                  "app:29 typeUse Socket",
                  "app:31 typeUse Socket",
                  "shapes:37 declaration Socket"}));
    three.expectSameFromEach("shapes", "Socket");
    EXPECT_EQ(three.references("app", "Color"),
              (Lines{
                  "app:14 typeUse Color",
                  "app:15 typeUse Color",
                  "app:15 typeUse Color",
                  "app:18 typeUse Color",
                  "app:32 typeUse Color",
                  "shapes:5 declaration Color",
                  "shapes:16 typeUse Color",
                  "shapes:16 typeUse Color",
                  "shapes:36 typeUse Color",
                  "shapes:36 typeUse Color"}));
    three.expectSameFromEach("app", "Color");
    EXPECT_EQ(three.references("shapes", "Counted"),
              (Lines{
                  "app:20 typeUse Counted",
                  "marks:5 typeUse Counted",
                  "shapes:9 declaration Counted",
                  "shapes:15 typeUse Counted"}));
    three.expectSameFromEach("shapes", "Counted");
    EXPECT_EQ(three.references("app", "Point"),
              (Lines{
                  "app:6 typeUse Point",
                  "shapes:4 declaration Point",
                  "shapes:8 typeUse Point"}));
    three.expectSameFromEach("app", "Point");
}

TEST(References, EnumMembersAndConstants)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "green"),
              (Lines{
                  "app:15 read green",
                  "app:18 read green",
                  "shapes:5 declaration green",
                  "shapes:36 read green"}));
    three.expectSameFromEach("shapes", "green");
    EXPECT_EQ(three.references("shapes", "number"),
              (Lines{
                  "app:25 read number",
                  "app:26 read number",
                  "shapes:6 declaration number"}));
    three.expectSameFromEach("shapes", "number");
    EXPECT_EQ(three.references("shapes", "open"),
              (Lines{
                  "app:26 read open",
                  "shapes:6 declaration open"}));
    three.expectSameFromEach("shapes", "open");
    EXPECT_EQ(three.references("shapes", "LIMIT"),
              (Lines{
                  "app:11 read LIMIT",
                  "app:19 read LIMIT",
                  "app:23 read LIMIT",
                  "shapes:7 declaration LIMIT",
                  "shapes:17 read LIMIT"}));
    three.expectSameFromEach("shapes", "LIMIT");
    EXPECT_EQ(three.references("shapes", "ORIGIN"),
              (Lines{
                  "app:30 read ORIGIN",
                  "shapes:8 declaration ORIGIN"}));
    three.expectSameFromEach("shapes", "ORIGIN");
}

TEST(References, ThreadLocals)
{
    const std::string text = R"bob(program locals, 1.0.0
{
    @[threadLocal] hits: int32;
    @[threadLocal] names := ["a"];
    namespace deep { @[threadLocal] level: int32; }
    msg main: (args: array) -> int32 {
        hits := hits + 1;
        names add: "b";
        deep.level := names count asInt32;
        return hits + deep.level;
    }
}
)bob";
    Three three({});
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    for (const auto& problem : three.workspace.diagnostics(at("locals"))) {
        ADD_FAILURE() << problem.range.start.line << " " << problem.code << " " << problem.message;
    }
    EXPECT_EQ(three.references("locals", "hits"), (Lines{"locals:3 declaration hits", "locals:7 write hits", "locals:7 read hits", "locals:10 read hits"}));
    EXPECT_EQ(three.references("locals", "names"), (Lines{"locals:4 declaration names", "locals:8 write names", "locals:9 read names"}));
    EXPECT_EQ(three.references("locals", "level"), (Lines{"locals:5 declaration level", "locals:9 write level", "locals:10 read level"}));
    three.expectSameFromEach("locals", "level");
    const auto hover = three.workspace.hover(at("locals"), positionOf(text, "hits", 1));
    ASSERT_TRUE(hover);
    EXPECT_NE(hover->text.find("@[threadLocal] hits: int32"), std::string::npos) << hover->text;
}

TEST(References, Executors)
{
    const std::string text = R"bob(program locals, 1.0.0
{
    @[executor] ui;
    namespace deep { @[executor] files; }
    @[runsOn: ui, async] msg note: (n: int64) { }
    @[runsOn: deep.files, async] msg save: (n: int64) { }
    msg main: (args: array) -> int32 {
        ui run: { async self note: 1; };
        deep.files run: { async self save: 1; } wakeWith: { ui stop; };
        return 0;
    }
}
)bob";
    Three three({});
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    for (const auto& problem : three.workspace.diagnostics(at("locals"))) {
        ADD_FAILURE() << problem.range.start.line << " " << problem.code << " " << problem.message;
    }
    EXPECT_EQ(three.references("locals", "ui"),
              (Lines{"locals:3 declaration ui", "locals:5 read ui", "locals:8 read ui", "locals:9 read ui"}));
    three.expectSameFromEach("locals", "ui");
    EXPECT_EQ(three.references("locals", "files"), (Lines{"locals:4 declaration files", "locals:6 read files", "locals:9 read files"}));
    three.expectSameFromEach("locals", "files");
    for (int nth : {0, 1, 2}) {
        const auto hover = three.workspace.hover(at("locals"), positionOf(text, "ui", nth));
        ASSERT_TRUE(hover) << nth;
        EXPECT_NE(hover->text.find("executor ui"), std::string::npos) << nth << hover->text;
    }
}

TEST(References, FieldsOfRecordsAndPrivateOnes)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "x: int32"),
              (Lines{
                  "app:30 read x",
                  "shapes:4 declaration x",
                  "shapes:8 send x"}));
    three.expectSameFromEach("shapes", "x: int32");
    EXPECT_EQ(three.references("shapes", "port"),
              (Lines{
                  "app:30 send port",
                  "shapes:37 declaration port"}));
    three.expectSameFromEach("shapes", "port");
    EXPECT_EQ(three.references("marks", "hits"),
              (Lines{
                  "marks:6 declaration hits",
                  "marks:7 read hits",
                  "marks:8 write hits",
                  "marks:9 read hits"}));
    three.expectSameFromEach("marks", "hits");
    EXPECT_EQ(three.references("app", "corner"),
              (Lines{
                  "app:6 declaration corner"}));
    three.expectSameFromEach("app", "corner");
}

TEST(References, ExtensionsOfTwoTypesAreTwoMessages)
{
    Three three;
    EXPECT_EQ(three.references("marks", "area"),
              (Lines{
                  "app:30 send area",
                  "marks:11 declaration area"}));
    three.expectSameFromEach("marks", "area");
    EXPECT_EQ(three.references("marks", "area", 1),
              (Lines{
                  "app:30 send area",
                  "marks:12 declaration area"}));
    three.expectSameFromEach("marks", "area", 1);
}

TEST(References, Locals)
{
    Three three;
    EXPECT_EQ(three.references("app", "total :="),
              (Lines{
                  "app:9 declaration total",
                  "app:10 write total",
                  "app:10 read total",
                  "app:11 write total",
                  "app:12 read total"}));
    three.expectSameFromEach("app", "total :=");
    EXPECT_EQ(three.references("app", "items"),
              (Lines{
                  "app:7 declaration items",
                  "app:10 read items",
                  "app:11 read items"}));
    three.expectSameFromEach("app", "items");
    EXPECT_EQ(three.references("app", "each"),
              (Lines{
                  "app:10 declaration each",
                  "app:10 read each"}));
    three.expectSameFromEach("app", "each");
    EXPECT_EQ(three.references("app", "n in"),
              (Lines{
                  "app:28 declaration n",
                  "app:28 read n"}));
    three.expectSameFromEach("app", "n in");
    EXPECT_EQ(three.references("shapes", "depth"),
              (Lines{
                  "shapes:12 declaration depth"}));
    three.expectSameFromEach("shapes", "depth");
}

TEST(References, WithoutTheDeclaration)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "label", 0, false), (Lines{"shapes:24 override label"}));
    EXPECT_EQ(three.references("app", "corner", 0, false), Lines{});
}

TEST(References, NothingWhereNoDeclarationIsNamed)
{
    Three three;
    const std::string app = three.texts.at("app");
    for (const char* word : {"# total", "draw: count LIMIT", "LIMIT Shape\n", "return total;", "array)", "int32 {", "asInt32", "ifNil:"}) {
        if (app.find(word) == std::string::npos) {
            continue;
        }
        const References found = three.workspace.references(at("app"), fixtures::positionOf(app, word), true);
        EXPECT_TRUE(found.references.empty()) << word;
        EXPECT_TRUE(found.notSearched.empty() && found.notAnalyzed.empty()) << word;
    }
    EXPECT_TRUE(three.workspace.references(at("app"), {1000, 1}, true).references.empty());
    EXPECT_TRUE(three.workspace.references(at("app"), {0, 0}, true).references.empty());
    EXPECT_THROW(three.workspace.references(at("other"), {1, 1}, true), std::out_of_range);
}

TEST(References, OrderOfOpeningDoesNotMatter)
{
    Three first;
    Three second({"app", "marks", "shapes"});
    EXPECT_EQ(first.references("shapes", "count ->"), second.references("shapes", "count ->"));
    // Asked of the program first, before anything else is analyzed.
    Three third({"marks", "app", "shapes"});
    EXPECT_EQ(third.references("app", "count :="), first.references("shapes", "count ->"));
}

TEST(References, FollowAChange)
{
    Three three;
    EXPECT_EQ(three.references("shapes", "unit").size(), 2u);
    std::string& app = three.texts["app"];
    app.replace(app.find("Shape unit count"), 16, "0");
    three.workspace.change(at("app"), app, 2);
    EXPECT_EQ(three.references("shapes", "unit"), (Lines{"shapes:17 declaration unit"}));
    three.workspace.close(at("marks"));
    EXPECT_EQ(three.references("shapes", "Counted"), (Lines{"app:20 typeUse Counted", "shapes:9 declaration Counted", "shapes:15 typeUse Counted"}));
}

TEST(References, DocumentsThatDoNotParseAreNamed)
{
    Three three;
    three.workspace.change(at("marks"), std::string(kMarks) + "(", 2);
    References found = three.workspace.references(at("shapes"), fixtures::positionOf(kShapes, "draw:"), true);
    EXPECT_EQ(found.notAnalyzed, (std::vector<std::string>{at("marks")}));
    EXPECT_FALSE(found.references.empty());
    // It can't use what only the program has, nor what no other unit sees.
    EXPECT_TRUE(three.workspace.references(at("app"), fixtures::positionOf(kApp, "total:"), true).notAnalyzed.empty());
    EXPECT_TRUE(three.workspace.references(at("shapes"), fixtures::positionOf(kShapes, "depth"), true).notAnalyzed.empty());

    found = three.workspace.references(at("marks"), {5, 15}, true);
    EXPECT_EQ(found.notAnalyzed, (std::vector<std::string>{at("marks")}));
    EXPECT_TRUE(found.references.empty());
}

TEST(References, TwoProgramsWithOneTextAreTwo)
{
    Workspace workspace;
    workspace.open(at("one"), fixtures::kShop, 1);
    workspace.open(at("two"), fixtures::kShop, 1);
    const References found = workspace.references(at("two"), fixtures::positionOf(fixtures::kShop, "price"), true);
    ASSERT_EQ(found.references.size(), 2u);
    EXPECT_EQ(found.references[0].location.path, at("two"));
    EXPECT_EQ(found.references[1].location.path, at("two"));
}

TEST(References, OfTwoModulesWithOneNameTheImportedOne)
{
    Three three;
    three.workspace.open(at("a_shapes"), kShapes, 1);   // sorts first, so `shapes.bob` is what the others import
    three.texts["a_shapes"] = kShapes;
    EXPECT_EQ(three.references("shapes", "unit"), (Lines{"app:32 send unit", "shapes:17 declaration unit"}));
    EXPECT_EQ(three.references("a_shapes", "unit"), (Lines{"a_shapes:17 declaration unit"}));
}

TEST(References, ModulesNotOpenAsSourceAreNamed)
{
    const fixtures::TilesModule tiles(false);
    // `paving` is built on tiles, and only its interface is there too.
    bob::sema::AnalyzeOptions options;
    options.modulePaths.push_back(tiles.interfacePath.parent_path().string());
    const auto paving = bob::query::Session::analyzeSource("module paving, 1.0.0\nimport tiles, 1.0;\n{\n    interface { class Path { public { stone: Tile; } } }\n}\n",
                                                           (tiles.folder / "src" / "paving.bob").string(), options);
    std::string fingerprint;
    std::ofstream(tiles.interfacePath.parent_path() / "paving.bobi", std::ios::binary)
        << bob::sema::writeInterface(paving->unit(), paving->model(), fingerprint);

    const std::string app = "program app, 1.0.0\nimport paving, 1.0;\nimport tiles, 1.0;\n{\n    class Own { public { side: int32 := 1; } }\n"
                            "    msg main: (args: array) -> int32 { t: Tile; own: Own; return t area + own side; }\n}\n";
    Workspace workspace;
    bob::tooling::Options folders;
    folders.modulePaths.push_back(tiles.interfacePath.parent_path().string());
    workspace.setDefaults(folders);
    workspace.open(at("app"), app, 1);
    ASSERT_TRUE(workspace.diagnostics(at("app")).empty()) << workspace.diagnostics(at("app")).front().message;
    References found = workspace.references(at("app"), fixtures::positionOf(app, "area"), true);
    EXPECT_EQ(found.references.size(), 1u);
    EXPECT_EQ(found.notSearched, (std::vector<std::string>{"paving", "tiles"}));
    EXPECT_TRUE(workspace.references(at("app"), fixtures::positionOf(app, "side"), true).notSearched.empty());
    EXPECT_TRUE(workspace.references(at("app"), fixtures::positionOf(app, "own"), true).notSearched.empty());

    workspace.open(tiles.source.string(), tiles.text, 1);
    found = workspace.references(at("app"), fixtures::positionOf(app, "area"), true);
    EXPECT_EQ(found.references.size(), 2u);
    EXPECT_EQ(found.notSearched, (std::vector<std::string>{"paving"}));
}

// The names a name can be hidden in: every way to declare a local, and what reads one.
TEST(References, EveryKindOfLocal)
{
    const std::string text = R"bob(program locals, 1.0.0
{
    enum Bad { low; high; }
    msg risky: (n: int32) -> int32 {
        if n = 0 { fail Bad low; }
        return n;
    }
    msg wordy: (n: int32) -> int32 {
        if n = 1 { fail "text"; }
        return n;
    }
    msg guarded: (n: int32) -> int32 {
        return (self risky: n) + (self wordy: n);
        error { [problem]
            case problem of {
                Bad: { if problem = Bad low { return -1; } return -2; }
                string: { return problem bytes count asInt32; }
            }
        }
    }
    msg pairs -> int32 {
        [left, right] := [1, 2];
        [left, extra] := [3, 4];
        if left > 0 { inner := left; left := inner; }
        if right > 0 { inner := right; right := inner; }
        counter := { count := count + 1; return count; } context: [count: extra];
        found := (self risky: 5) ifFailed { [oops] if oops = Bad low { return 0; } return 1; };
        for i in 0 to: 3 { left := left + i; }
        return left + right + (counter run) + found;
    }
    msg main: (args: array) -> int32 { return (self guarded: 1) + self pairs; }
}
)bob";
    Three three({});
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    for (const auto& problem : three.workspace.diagnostics(at("locals"))) {
        ADD_FAILURE() << problem.range.start.line << " " << problem.code << " " << problem.message;
    }
    EXPECT_EQ(three.references("locals", "problem"),
              (Lines{"locals:14 declaration problem", "locals:15 read problem", "locals:16 read problem", "locals:17 read problem"}));
    EXPECT_EQ(three.references("locals", "left"),
              (Lines{"locals:22 declaration left", "locals:23 write left", "locals:24 read left", "locals:24 read left", "locals:24 write left",
                     "locals:28 write left", "locals:28 read left", "locals:29 read left"}));
    EXPECT_EQ(three.references("locals", "inner"), (Lines{"locals:24 declaration inner", "locals:24 read inner"}));
    EXPECT_EQ(three.references("locals", "inner", 2), (Lines{"locals:25 declaration inner", "locals:25 read inner"}));
    EXPECT_EQ(three.references("locals", "count: extra"),
              (Lines{"locals:26 write count", "locals:26 read count", "locals:26 read count", "locals:26 declaration count"}));
    EXPECT_EQ(three.references("locals", "oops"), (Lines{"locals:27 declaration oops", "locals:27 read oops"}));
    EXPECT_EQ(three.references("locals", "i in"), (Lines{"locals:28 declaration i", "locals:28 read i"}));
    EXPECT_EQ(three.references("locals", "Bad"),
              (Lines{"locals:3 declaration Bad", "locals:5 typeUse Bad", "locals:16 typeUse Bad", "locals:16 typeUse Bad", "locals:27 typeUse Bad"}));
}

// A send that changes its receiver writes it, whoever declared the message.
TEST(References, SendsThatChangeTheirReceiver)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    record Spot { x: int32; }\n"
                             "    extends int32 { @[mutating] msg up { self := self + 1; } msg same -> int32 { return self; } }\n"
                             "    extends Spot { @[mutating] msg right { x up; self right2; } @[mutating] msg right2 { x := x + 1; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        spot: Spot;\n"
                             "        spot right;\n"
                             "        spot.x up;\n"
                             "        many := [1];\n"
                             "        many add: 2;\n"
                             "        return spot.x same;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "spot"),
              (Lines{"locals:7 declaration spot", "locals:8 write spot", "locals:9 read spot", "locals:12 read spot"}));
    EXPECT_EQ(three.references("locals", "x:"),
              (Lines{"locals:3 declaration x", "locals:5 write x", "locals:5 write x", "locals:5 read x", "locals:9 write x", "locals:12 read x"}));
    EXPECT_EQ(three.references("locals", "many"), (Lines{"locals:10 declaration many", "locals:11 write many"}));
    EXPECT_EQ(three.references("locals", "right2"), (Lines{"locals:5 send right2", "locals:5 declaration right2"}));
}

TEST(References, IncrIsAWrite)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    class Tally { private { @[atomic] hits: int64; } msg note { hits incr; hits add: 2; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        many := 1;\n"
                             "        many incr;\n"
                             "        many decr: many;\n"
                             "        return many;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "many"),
              (Lines{"locals:5 declaration many", "locals:6 write many", "locals:7 write many", "locals:7 read many", "locals:8 read many"}));
    EXPECT_EQ(three.references("locals", "hits"), (Lines{"locals:3 declaration hits", "locals:3 write hits", "locals:3 write hits"}));
}

TEST(References, OverriddenAccessorsAreOneFamily)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    class Animal { public { legs: int32; } }\n"
                             "    class Dog inherits Animal { @[override] msg legs -> int32 { return super legs; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        a: Animal;\n"
                             "        a legs incr;\n"
                             "        return a legs;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "legs"),
              (Lines{"locals:3 declaration legs", "locals:4 override legs", "locals:4 send legs", "locals:7 send legs", "locals:8 send legs"}));
}

TEST(References, ClassSideOverridesAreOneFamily)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    class Animal { @[static] msg kind -> int32 { return 1; } @[static] msg twice -> int32 { return self kind; } }\n"
                             "    class Dog inherits Animal { @[static, override] msg kind -> int32 { return super kind; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        return Dog twice + Dog kind;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "kind"), (Lines{"locals:3 declaration kind", "locals:3 send kind", "locals:4 override kind", "locals:4 send kind",
                                                         "locals:6 send kind"}));
    EXPECT_EQ(three.references("locals", "twice"), (Lines{"locals:3 declaration twice", "locals:6 send twice"}));
}

TEST(References, OverridesInOtherModules)
{
    Three three({});
    three.texts["shapes"] = "module shapes, 1.0.0\n{\n    interface {\n"
                            "        @[open] class View {\n"
                            "            public { size: int32; }\n"
                            "            @[open] msg draw: (n: int32) -> int32 { return n; }\n"
                            "            @[open, static] msg kind -> int32 { return 1; }\n"
                            "        }\n    }\n}\n";
    three.texts["app"] = "program app, 1.0.0\nimport shapes, 1.0;\n{\n"
                         "    class Dial inherits View {\n"
                         "        @[override] msg draw: (n: int32) -> int32 { return (super draw: n) + size; }\n"
                         "        @[static, override] msg kind -> int32 { return super kind; }\n"
                         "    }\n"
                         "    msg main: (args: array) -> int32 { v: View := Dial size: 2; return (v draw: 1) + Dial kind; }\n}\n";
    three.workspace.open(at("shapes"), three.texts["shapes"], 1);
    three.workspace.open(at("app"), three.texts["app"], 1);
    EXPECT_TRUE(three.workspace.diagnostics(at("app")).empty());
    const Lines draws{"app:5 override draw:", "app:5 send draw:", "app:8 send draw:", "shapes:6 declaration draw:"};
    const Lines kinds{"app:6 override kind", "app:6 send kind", "app:8 send kind", "shapes:7 declaration kind"};
    for (const char* document : {"app", "shapes"}) {
        EXPECT_EQ(three.references(document, "draw:"), draws) << document;
        EXPECT_EQ(three.references(document, "kind"), kinds) << document;
        EXPECT_EQ(three.references(document, "size").size(), 3u) << document;
    }
}

TEST(References, ThroughClassValues)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    class Animal { public { size: int32; } @[static] msg kind -> int32 { return 1; } }\n"
                             "    class Dog inherits Animal { @[static, override] msg kind -> int32 { return 2; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        c: Class of: Animal := Dog;\n"
                             "        a := c size: 3;\n"
                             "        return c kind + a size;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "kind"), (Lines{"locals:3 declaration kind", "locals:4 override kind", "locals:8 send kind"}));
    EXPECT_EQ(three.references("locals", "Dog"), (Lines{"locals:4 declaration Dog", "locals:6 typeUse Dog"}));
    EXPECT_EQ(three.references("locals", "Animal"), (Lines{"locals:3 declaration Animal", "locals:4 typeUse Animal", "locals:6 typeUse Animal"}));
    EXPECT_EQ(three.references("locals", "size:").size(), 3u);
}

TEST(References, AbstractMessages)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    class Shape { msg area -> int32; }\n"
                             "    class Circle inherits Shape { msg area -> int32 { return 3; } }\n"
                             "    class Square inherits Shape { public { area: int32; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        s: Shape := Square area: 2;\n"
                             "        return s area;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    const Lines found = three.references("locals", "area");
    for (const char* line : {"locals:3 declaration area", "locals:4 implements area", "locals:8 send area"}) {
        EXPECT_NE(std::find(found.begin(), found.end(), line), found.end()) << line;
    }
    EXPECT_EQ(found.size(), 5u) << "Square's field and the constructor message that gives it too";
}

TEST(References, ThroughSupports)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    @[protocol] class Barker { msg bark; }\n"
                             "    class Animal { public { size: int32; } }\n"
                             "    class Dog inherits Animal implements Barker { msg bark { } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        a: Animal := Dog size: 3;\n"
                             "        if a supports: Barker { a bark; }\n"
                             "        return a size;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "Barker"), (Lines{"locals:3 declaration Barker", "locals:5 typeUse Barker", "locals:8 typeUse Barker"}));
    EXPECT_EQ(three.references("locals", "bark"), (Lines{"locals:3 declaration bark", "locals:5 implements bark", "locals:8 send bark"}));
}

TEST(References, ThroughClassCases)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    class Animal { public { size: int32; } }\n"
                             "    class Dog inherits Animal { msg bark -> int32 { return 1; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        a: Animal := Dog size: 3;\n"
                             "        case a of {\n"
                             "            Dog: { [d] return d bark + a bark; }\n"
                             "        } else { return a size; }\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "Dog"), (Lines{"locals:4 declaration Dog", "locals:6 typeUse Dog", "locals:8 typeUse Dog"}));
    EXPECT_EQ(three.references("locals", "bark"), (Lines{"locals:4 declaration bark", "locals:8 send bark", "locals:8 send bark"}));
}

TEST(References, ChangesThroughAccessors)
{
    Three three({});
    const std::string text = "program locals, 1.0.0\n{\n"
                             "    record Spot { x: int32; }\n"
                             "    extends int32 { @[mutating] msg up { self := self + 1; } }\n"
                             "    extends Spot { msg wide -> int32 { return x; } msg wide := (n: int32) { x := n; } }\n"
                             "    class Box { private { n: int32; } msg size -> int32 { return n; } msg size := (v: int32) { n := v; } }\n"
                             "    msg main: (args: array) -> int32 {\n"
                             "        spot: Spot;\n"
                             "        spot wide up;\n"
                             "        spot wide := 4;\n"
                             "        box: Box;\n"
                             "        box size up;\n"
                             "        return box size + spot.x;\n"
                             "    }\n}\n";
    three.texts["locals"] = text;
    three.workspace.open(at("locals"), text, 1);
    EXPECT_TRUE(fixtures::problemsOf(three.workspace, at("locals")).empty());
    EXPECT_EQ(three.references("locals", "spot"),
              (Lines{"locals:8 declaration spot", "locals:9 write spot", "locals:10 write spot", "locals:13 read spot"}));
    // `box size up` needs the getter and the setter to have one name, so they're renamed together.
    const Lines size{"locals:6 declaration size", "locals:6 declaration size", "locals:12 send size", "locals:13 send size"};
    EXPECT_EQ(three.references("locals", "size ->"), size);
    EXPECT_EQ(three.references("locals", "size :="), size);
    const bob::tooling::Rename renamed = three.workspace.rename(at("locals"), fixtures::positionOf(text, "size ->"), "extent");
    ASSERT_FALSE(renamed.refusal.has_value()) << renamed.refusal->message;
    ASSERT_EQ(renamed.files.size(), 1u);
    EXPECT_EQ(renamed.files[0].edits.size(), 4u);
}

// Nothing runs compile-time code here, so importers get a constant's type without its value.
TEST(References, ConstantsOfAnOpenModuleKeepTheirTypes)
{
    const std::string module = "module sizes, 1.0.0\n{\n    interface {\n        record Pair { a: int32; b: int32; }\n        @[constant] SMALL := -5;\n"
                               "        @[constant] TURNED := 5 negated;\n        @[constant] WIDE: int64 := 3;\n        @[constant] HALF := 2.5;\n"
                               "        @[constant] NAME := \"sizes\";\n        @[constant] ALL := [1, 2, 3];\n        @[constant] BOTH := Pair a: 1 b: SMALL;\n    }\n}\n";
    const std::string app = "program app, 1.0.0\nimport sizes, 1.0;\n{\n    msg main: (args: array) -> int32 {\n        tiny: int8 := SMALL + TURNED;\n"
                            "        wide: int64 := WIDE;\n        half: real32 := HALF;\n        name: string := NAME;\n        all: array of: int32 := ALL;\n"
                            "        return BOTH.a + tiny + all count asInt32 + name bytes count asInt32 + wide asInt32 + half asInt32;\n    }\n}\n";
    Three three({});
    three.texts = {{"sizes", module}, {"app", app}};
    three.workspace.open(at("sizes"), module, 1);
    three.workspace.open(at("app"), app, 1);
    for (const auto& [name, text] : three.texts) {
        for (const auto& problem : fixtures::problemsOf(three.workspace, at(name))) {
            ADD_FAILURE() << name << ":" << problem.range.start.line << " " << problem.code << " " << problem.message;
        }
    }
    EXPECT_EQ(three.references("app", "WIDE"), (Lines{"app:6 read WIDE", "sizes:7 declaration WIDE"}));
    EXPECT_EQ(three.references("app", "SMALL"), (Lines{"app:5 read SMALL", "sizes:5 declaration SMALL", "sizes:11 read SMALL"}));
}

// Every use in every program that analyzes is written with its symbol's name, and no name of a declaration is left
// over that isn't one of bob's own messages, a tuple's label or in an attribute.
TEST(References, EveryNameInTheTestProgramsIsFound)
{
    const std::set<std::string> builtin{"add", "address", "at", "bits", "block", "by", "bytes", "check", "class", "count", "destroy", "do", "fields", "graphemes",
                                        "hash", "name", "named", "none", "of", "parameters", "protocol", "put", "run", "size", "start", "text", "to", "tuple", "with", "x", "y", "rip"};
    Workspace workspace;
    std::map<std::string, std::string> texts;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(BOB_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() == ".bob") {
            std::ifstream in(entry.path(), std::ios::binary);
            std::stringstream read;
            read << in.rdbuf();
            texts[entry.path().string()] = read.str();
            workspace.open(entry.path().string(), read.str(), 1);
        }
    }
    size_t programs = 0;
    size_t uses = 0;
    for (const auto& [path, text] : texts) {
        bool broken = false;
        for (const auto& problem : workspace.diagnostics(path)) {
            broken = broken || problem.severity == bob::tooling::Severity::error;
        }
        if (broken) {
            continue;
        }
        ++programs;
        const UseIndex& index = *WorkspaceInternals::of(workspace).document(path).uses;
        std::set<uint32_t> covered;
        std::set<std::string> names;
        for (const UseIndex::Use& use : index.uses) {
            if (use.implied) {
                continue;
            }
            const std::string& symbol = index.symbols[use.symbol].name;
            std::vector<std::string> written;
            for (const auto& part : use.parts) {
                written.push_back(text.substr(part.begin, part.end - part.begin));
                covered.insert(part.begin);
            }
            if (symbol[0] == '@') {
                EXPECT_EQ(text.compare(std::stoul(symbol.substr(1)), written[0].size(), written[0]), 0) << path << ": " << written[0];
            }
            else {
                EXPECT_EQ(written, piecesOf(symbol)) << path << ": " << symbol;
            }
            for (const std::string& piece : written) {
                names.insert(piece.back() == ':' ? piece.substr(0, piece.size() - 1) : piece);
            }
            if (++uses % 10 == 0) {
                const References found = workspace.references(path, fixtures::positionOf(text.substr(0, use.parts[0].begin) + "\x01", "\x01"), true);
                // `msg at: (int32)`: the label is the parameter's name too, and asked there it's the message's.
                const UseIndex::Use* asked = index.at(use.parts[0].begin);
                if (asked != nullptr && asked != &use && symbol[0] == '@' && index.symbols[asked->symbol].name.find(">>") != std::string::npos) {
                    continue;
                }
                EXPECT_TRUE(std::any_of(found.references.begin(), found.references.end(), [&](const Reference& reference) {
                    return reference.location.range.offset == use.parts[0].begin && reference.location.path == path;
                })) << path << ": " << symbol;
            }
        }
        bob::DiagnosticEngine ignored;
        for (const bob::lexer::Token& token : bob::lexer::tokenize(text, ignored).tokens) {
            if (token.kind != bob::lexer::TokenKind::identifier && token.kind != bob::lexer::TokenKind::keywordSelector) {
                continue;
            }
            const std::string word(token.text.substr(0, token.text.find(':')));
            if (word != "_" && names.count(word) > 0 && builtin.count(word) == 0) {
                EXPECT_EQ(covered.count(token.range.begin), 1u) << path << ": " << word << " at " << token.range.begin;
            }
        }
    }
    EXPECT_GT(programs, 130u);
}

}
