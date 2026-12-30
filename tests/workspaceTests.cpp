#include "toolingFixtures.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <vector>

// bob::tooling::Workspace: what `bobc --serve`, editors and tools ask (docs/serve.md).
namespace {

using bob::tooling::Location;
using bob::tooling::Position;
using bob::tooling::Workspace;
using namespace fixtures;

template <typename Item>
const Item* namedItem(const std::vector<Item>& items, const std::string& name)
{
    for (const Item& item : items) {
        if (item.name == name) {
            return &item;
        }
    }
    return nullptr;
}

const bob::tooling::MessageItem* messageNamed(const bob::tooling::TypeItem& type, const std::string& selector)
{
    for (const bob::tooling::MessageItem& message : type.messages) {
        if (message.selector == selector) {
            return &message;
        }
    }
    return nullptr;
}

std::string textIn(const std::string& text, const bob::tooling::Range& range)
{
    return text.substr(range.offset, range.endOffset - range.offset);
}

}

TEST(ServeWorkspace, DiagnosticsCarryCodesRangesAndFixes)
{
    Workspace workspace;
    std::string text = "program p, 1.0.0\n"
                       "{\n"
                       "    class Gauge { private { raw: int64; } msg level := (n: int64) { raw := n; } }\n"
                       "    msg main: (args: array) -> int32 { g: Gauge; g level: 3; return 0; }\n"
                       "}\n";
    workspace.open("C:/work/p.bob", text, 1);
    std::vector<bob::tooling::Problem> problems = workspace.diagnostics("c:\\work\\P.bob");
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].code, "sema.setterSyntax");
    EXPECT_EQ(problems[0].severity, bob::tooling::Severity::error);
    Position level = positionOf(text, "level:");
    EXPECT_EQ(problems[0].range.start.line, level.line);
    EXPECT_EQ(problems[0].range.start.column, level.column);
    ASSERT_EQ(problems[0].fixes.size(), 1u);
    EXPECT_EQ(problems[0].fixes[0].text, "level :=");

    workspace.change("C:/work/p.bob", "program p, 1.0.0\n{\n    msg main: (args: array) -> int32 { return 0 }\n", 2);
    problems = workspace.diagnostics("C:/work/p.bob");
    ASSERT_FALSE(problems.empty());
    EXPECT_EQ(problems[0].code.rfind("parse.", 0), 0u) << problems[0].code;
    EXPECT_EQ(workspace.version("C:/work/p.bob"), 2);
    // Half-typed code still answers.
    EXPECT_FALSE(workspace.outline("C:/work/p.bob").empty());
    EXPECT_TRUE(workspace.definition("C:/work/p.bob", Position{3, 10}).empty());

    EXPECT_TRUE(workspace.close("C:/work/p.bob").empty());
    EXPECT_FALSE(workspace.isOpen("C:/work/p.bob"));
    EXPECT_THROW(workspace.diagnostics("C:/work/p.bob"), std::out_of_range);
}

TEST(ServeWorkspace, DefinitionFindsLocalsFieldsMessagesAndTypes)
{
    Workspace workspace;
    std::string text = kShop;
    workspace.open("shop.bob", text, 1);
    ASSERT_TRUE(workspace.diagnostics("shop.bob").empty());

    auto expectAt = [&](Position from, Position to, const char* what) {
        std::vector<Location> found = workspace.definition("shop.bob", from);
        ASSERT_EQ(found.size(), 1u) << what;
        EXPECT_EQ(found[0].path, "shop.bob") << what;
        EXPECT_EQ(found[0].range.start.line, to.line) << what;
        EXPECT_EQ(found[0].range.start.column, to.column) << what;
    };
    // A send's selector: the message.
    expectAt(positionOf(text, "cost", 1), positionOf(text, "cost"), "item cost");
    // The caret just after a word still finds it.
    Position afterCost = positionOf(text, "cost", 1);
    afterCost.column += 4;
    expectAt(afterCost, positionOf(text, "cost"), "item cost|");
    // A type name: the class.
    expectAt(positionOf(text, "Item", 1), positionOf(text, "Item"), "item: Item");
    // A field read in a method.
    expectAt(positionOf(text, "price", 1), positionOf(text, "price"), "price * 2");
    // A local.
    expectAt(positionOf(text, "item", 1), positionOf(text, "item"), "item cost");
    expectAt(positionOf(text, "total", 1), positionOf(text, "total"), "return total");
    // Nothing: a keyword, white space.
    EXPECT_TRUE(workspace.definition("shop.bob", positionOf(text, "return")).empty());
    EXPECT_TRUE(workspace.definition("shop.bob", Position{2, 1}).empty());
}

// `int32` and the other scalar types' messages are declared in bob's core, which is compiled in.
TEST(ServeWorkspace, ScalarMessagesLeadToTheCore)
{
    Workspace workspace;
    const std::string text = "program p, 1.0.0\n{\n    type Meters := int32;\n"
                             "    msg main: (args: array) -> int32\n    {\n        a: Meters := Meters fromValue: 3;\n        n := 4;\n"
                             "        b := a + a;\n        m := n min: 7;\n        n incr;\n        c := char fromValue: 65;\n"
                             "        w := 5 seconds;\n        return m;\n    }\n}\n";
    workspace.open("p.bob", text, 1);
    ASSERT_TRUE(fixtures::problemsOf(workspace, "p.bob").empty());
    const std::optional<std::string> core = Workspace::builtinSource("bob:core/scalar.bob");
    ASSERT_TRUE(core);
    EXPECT_FALSE(Workspace::builtinSource("p.bob"));

    const auto declaration = [&](const std::string& send) {
        const std::vector<Location> found = workspace.definition("p.bob", positionOf(text, send));
        EXPECT_EQ(found.size(), 1u) << send;
        if (found.size() != 1) {
            return std::string();
        }
        EXPECT_EQ(found[0].path, "bob:core/scalar.bob") << send;
        const size_t begin = core->rfind('\n', found[0].range.offset) + 1;
        const std::string line = core->substr(begin, core->find('\n', begin) - begin);
        EXPECT_EQ(found[0].range.start.column, found[0].range.offset - begin + 1) << send;
        return line.substr(line.find("msg"));
    };
    EXPECT_EQ(declaration("+ a"), "msg + (other: int32) -> int32;");
    EXPECT_EQ(declaration("min: 7"), "msg min: (other: int32) -> int32 {");
    EXPECT_EQ(declaration("incr"), "msg incr;");
    EXPECT_EQ(declaration("fromValue: 65"), "msg fromValue: (value: uint32) -> char?;");
    EXPECT_EQ(declaration("seconds"), "msg seconds -> Duration;");

    std::optional<bob::tooling::Hover> hover = workspace.hover("p.bob", positionOf(text, "min: 7"));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text, "msg int32>>min: (other: int32) -> int32\nfrom core.scalar\ncoreCall");
    hover = workspace.hover("p.bob", positionOf(text, "+ a"));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text, "msg int32>>+ (other: int32) -> int32\nfrom core.scalar\nanswers Meters here\narithmetic");
    // It can't be renamed, and has no list of uses.
    EXPECT_TRUE(workspace.references("p.bob", positionOf(text, "min: 7"), true).references.empty());
}

TEST(ServeWorkspace, SortLeadsToTheCore)
{
    const std::string head = "program p, 1.0.0\n{\n";
    const std::string rest = "    msg main: (args: array) -> int32\n    {\n        a := [3, 1];\n        a sort: { [x, y] return x > y; };\n"
                             "        a sort;\n        return 0;\n    }\n}\n";
    // With a generic block, the unit's blocks are analyzed apart, and the core is read twice.
    for (const std::string& blocks : {std::string(), std::string("    generic [T: type] { extends array of: T { msg twice -> int64 { return self count * 2; } } }\n")}) {
        Workspace workspace;
        const std::string text = head + blocks + rest;
        workspace.open("p.bob", text, 1);
        ASSERT_TRUE(fixtures::problemsOf(workspace, "p.bob").empty());
        const std::optional<std::string> core = Workspace::builtinSource("bob:core/containers.bob");
        ASSERT_TRUE(core);
        for (const char* send : {"sort: {", "sort;"}) {
            const std::vector<Location> found = workspace.definition("p.bob", positionOf(text, send));
            ASSERT_EQ(found.size(), 1u) << send;
            EXPECT_EQ(found[0].path, "bob:core/containers.bob") << send;
            const std::string declared = core->substr(found[0].range.offset - 4, 10);
            EXPECT_EQ(declared, std::string(send) == "sort;" ? "msg sort {" : "msg sort: ") << send;
        }
        std::optional<bob::tooling::Hover> hover = workspace.hover("p.bob", positionOf(text, "sort: {"));
        ASSERT_TRUE(hover);
        EXPECT_EQ(hover->text.substr(0, hover->text.find("\nextension")), "msg array of: int32>>sort: (before: block { int32, int32 -> bool }) -> void\nfrom core.containers");
        // Each is offered once, sent or not, and the core's own code never.
        Position after = positionOf(text, "sort;");
        const bob::tooling::Completions offered = workspace.complete("p.bob", after);
        size_t sorts = 0;
        for (const auto& item : offered.items) {
            sorts += item.name == "sort" || item.name == "sort:" ? 1 : 0;
            EXPECT_EQ(item.name.find("core."), std::string::npos) << item.name;
        }
        EXPECT_EQ(sorts, 2u);
        EXPECT_TRUE(workspace.references("p.bob", positionOf(text, "sort;"), true).references.empty());
    }
}

TEST(ServeWorkspace, FixedArraysAndSlicesAreSortedToo)
{
    const std::string text = "program p, 1.0.0\n{\n    msg part: (s: slice of: int32)\n    {\n        s sort;\n    }\n    msg main: (args: array) -> int32\n    {\n"
                             "        a: array of: int32 by: [0 to: 3];\n        a sort: { [x, y] return x > y; };\n        return 0;\n    }\n}\n";
    Workspace workspace;
    workspace.open("p.bob", text, 1);
    ASSERT_TRUE(fixtures::problemsOf(workspace, "p.bob").empty());
    for (const char* send : {"sort;", "sort: {"}) {
        const std::vector<Location> found = workspace.definition("p.bob", positionOf(text, send));
        ASSERT_EQ(found.size(), 1u) << send;
        EXPECT_EQ(found[0].path, "bob:core/containers.bob") << send;
        std::set<std::string> offered;
        for (const auto& item : workspace.complete("p.bob", positionOf(text, send)).items) {
            EXPECT_TRUE(offered.insert(item.name).second) << item.name;
            EXPECT_EQ(item.name.find("core."), std::string::npos) << item.name;
        }
        for (const char* name : {"sort", "sort:", "swap:with:", "at:put:"}) {
            EXPECT_TRUE(offered.count(name)) << name << " after " << send;
        }
    }
}

TEST(ServeWorkspace, HoverSaysWhatANameIs)
{
    Workspace workspace;
    std::string text = kShop;
    workspace.open("shop.bob", text, 1);
    std::optional<bob::tooling::Hover> hover = workspace.hover("shop.bob", positionOf(text, "total", 1));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text, "local total: int64");

    hover = workspace.hover("shop.bob", positionOf(text, "cost", 1));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text.substr(0, hover->text.find('\n')), "msg Item>>cost -> int64");
    EXPECT_NE(hover->text.find("directMethodCall"), std::string::npos) << hover->text;
    EXPECT_EQ(hover->range.start.column, positionOf(text, "cost", 1).column);
    EXPECT_EQ(hover->range.end.column, positionOf(text, "cost", 1).column + 4);

    hover = workspace.hover("shop.bob", positionOf(text, "price", 1));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text, "field Item.price: int64");

    hover = workspace.hover("shop.bob", positionOf(text, "Item", 1));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text, "class Item");

    // A literal has no name: its type.
    hover = workspace.hover("shop.bob", positionOf(text, "2;"));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text.rfind("type ", 0), 0u) << hover->text;
}

TEST(ServeWorkspace, HoverSaysWhereCodeRuns)
{
    Workspace workspace;
    const std::string text = "program p, 1.0.0\n{\n    @[executor] ui;\n    @[runsOn: ui] class Pane { @[async] msg paint { } }\n"
                             "    msg f: (p: Pane) { async p paint; }\n    msg main -> int32 { return 0; }\n}\n";
    workspace.open("p.bob", text, 1);
    std::optional<bob::tooling::Hover> hover = workspace.hover("p.bob", positionOf(text, "Pane", 1));
    ASSERT_TRUE(hover);
    EXPECT_EQ(hover->text, "class Pane\nruns on ui");
    hover = workspace.hover("p.bob", positionOf(text, "paint", 1));
    ASSERT_TRUE(hover);
    EXPECT_NE(hover->text.find("\nruns on ui"), std::string::npos) << hover->text;
}

TEST(ServeWorkspace, OutlineFollowsTheDeclarations)
{
    Workspace workspace;
    std::string text = kShop;
    workspace.open("shop.bob", text, 1);
    std::vector<bob::tooling::OutlineItem> outline = workspace.outline("shop.bob");
    ASSERT_EQ(outline.size(), 1u);
    EXPECT_EQ(outline[0].kind, "unit");
    EXPECT_EQ(outline[0].name, "shop");
    EXPECT_EQ(outline[0].detail, "program");
    ASSERT_EQ(outline[0].children.size(), 2u);
    const bob::tooling::OutlineItem& item = outline[0].children[0];
    EXPECT_EQ(item.kind, "class");
    EXPECT_EQ(item.name, "Item");
    EXPECT_EQ(item.nameRange.start.line, 3u);
    ASSERT_EQ(item.children.size(), 2u);
    EXPECT_EQ(item.children[0].kind, "section");
    EXPECT_EQ(item.children[0].name, "public");
    ASSERT_EQ(item.children[0].children.size(), 1u);
    EXPECT_EQ(item.children[0].children[0].kind, "field");
    EXPECT_EQ(item.children[0].children[0].detail, "int64");
    EXPECT_EQ(item.children[1].kind, "message");
    EXPECT_EQ(item.children[1].name, "cost");
    EXPECT_EQ(item.children[1].detail, "int64");
    EXPECT_EQ(outline[0].children[1].name, "main:");
}

TEST(ServeWorkspace, OutlineListsEnumMembersRecordsAndProtocols)
{
    Workspace workspace;
    workspace.open("kinds.bob",
                   "program kinds, 1.0.0\n{\n    enum Color { red; green; }\n    record Where { line: int32; }\n"
                   "    @[protocol] class Bumper {\n        msg bump;\n    }\n    msg main: (args: array) -> int32 { return 0; }\n}\n",
                   1);
    std::vector<bob::tooling::OutlineItem> outline = workspace.outline("kinds.bob");
    ASSERT_EQ(outline.size(), 1u);
    ASSERT_GE(outline[0].children.size(), 4u);
    const bob::tooling::OutlineItem& color = outline[0].children[0];
    EXPECT_EQ(color.kind, "enum");
    ASSERT_EQ(color.children.size(), 2u);
    EXPECT_EQ(color.children[0].kind, "member");
    EXPECT_EQ(color.children[1].name, "green");
    EXPECT_EQ(outline[0].children[1].kind, "record");
    EXPECT_EQ(outline[0].children[2].kind, "protocol");
    EXPECT_EQ(outline[0].children[2].range.end.line, 7u);
}

TEST(ServeWorkspace, CompleteOffersTheReceiversSelectorsAfterASpaceAndNamesInScopeOtherwise)
{
    Workspace workspace;
    std::string text = "program p, 1.0.0\n"
                       "{\n"
                       "    enum Color { red; green; }\n"
                       "    class Shape {\n"
                       "        public { sides: int32 := 3; }\n"
                       "        msg area -> int64 { return 0; }\n"
                       "        msg scaleBy: (factor: int64) -> int64 { return factor; }\n"
                       "    }\n"
                       "    class Square inherits Shape {\n"
                       "        msg corners -> int32 { return sides; }\n"
                       "    }\n"
                       "    msg main: (args: array) -> int32 {\n"
                       "        sq: Square;\n"
                       "        total := sq area;\n"
                       "        c := Color red;\n"
                       "        return 0;\n"
                       "    }\n"
                       "}\n";
    workspace.open("C:/work/p.bob", text, 1);
    ASSERT_TRUE(fixtures::problemsOf(workspace, "C:/work/p.bob").empty()) << workspace.diagnostics("C:/work/p.bob")[0].message;
    const auto names = [](const bob::tooling::Completions& completions) {
        std::vector<std::string> out;
        for (const bob::tooling::Completion& item : completions.items) {
            out.push_back(item.name);
        }
        return out;
    };
    using Names = std::vector<std::string>;

    // `sq a|`: Square's and Shape's messages starting with a; the range is the `a` typed.
    Position atArea = positionOf(text, "area;");
    bob::tooling::Completions found = workspace.complete("C:/work/p.bob", Position{atArea.line, atArea.column + 1});
    EXPECT_EQ(names(found), Names({"area"}));
    EXPECT_EQ(found.range.start.column, atArea.column);
    EXPECT_EQ(found.range.end.column, atArea.column + 1);
    ASSERT_FALSE(found.items.empty());
    EXPECT_EQ(found.items[0].detail, "Shape>>area -> int64");
    EXPECT_EQ(found.receiver, "Square");
    // `sq |`: every one, inherited and generated (copy) too.
    found = workspace.complete("C:/work/p.bob", atArea);
    EXPECT_EQ(names(found), Names({"area", "copy", "corners", "scaleBy:"}));
    // `Color |`: the members.
    Position atRed = positionOf(text, "red;", 1);
    found = workspace.complete("C:/work/p.bob", atRed);
    EXPECT_EQ(names(found), Names({"green", "red"}));

    // `return |` in main: names in scope (locals declared before it, the parameter, types).
    Position atReturn = positionOf(text, "0;\n    }\n}");
    found = workspace.complete("C:/work/p.bob", atReturn);
    EXPECT_TRUE(found.receiver.empty());
    Names all = names(found);
    for (const char* name : {"args", "sq", "total", "c", "Square", "Shape", "Color"}) {
        EXPECT_NE(std::find(all.begin(), all.end(), name), all.end()) << name;
    }
    // In Square's message: the inherited field and self.
    Position atSides = positionOf(text, "sides; }");
    found = workspace.complete("C:/work/p.bob", atSides);
    all = names(found);
    EXPECT_NE(std::find(all.begin(), all.end(), "sides"), all.end());
    EXPECT_NE(std::find(all.begin(), all.end(), "self"), all.end());
    EXPECT_EQ(std::find(all.begin(), all.end(), "sq"), all.end()) << "main's local isn't in Square's message";
}

TEST(ServeWorkspace, DefinitionInAnImportedModuleGoesToItsInterface)
{
    std::filesystem::path folder = temporaryFolder("bobServeTests");
    std::filesystem::create_directories(folder);
    std::string module = "module tiles, 1.0.0\n"
                         "{\n"
                         "    interface {\n"
                         "        class Tile {\n"
                         "            public { size: int32 := 1; }\n"
                         "            msg area -> int32 { return size * size; }\n"
                         "        }\n"
                         "    }\n"
                         "}\n";
    auto moduleSession = bob::query::Session::analyzeSource(module, (folder / "tiles.bob").string(), {});
    ASSERT_EQ(moduleSession->diagnostics().errorCount(), 0u);
    std::string fingerprint;
    std::string interfaceText = bob::sema::writeInterface(moduleSession->unit(), moduleSession->model(), fingerprint);
    std::filesystem::path interfacePath = folder / "bin" / "tiles.bobi";
    std::filesystem::create_directories(interfacePath.parent_path());
    {
        std::ofstream out(interfacePath, std::ios::binary);
        out << interfaceText;
    }

    std::string app = "program app, 1.0.0\n"
                      "import tiles, 1.0;\n"
                      "{\n"
                      "    msg main: (args: array) -> int32 { t: Tile; return t area; }\n"
                      "}\n";
    Workspace workspace;
    bob::tooling::Options options;
    options.modulePaths.push_back((folder / "bin").string());
    workspace.setDefaults(options);
    std::string appPath = (folder / "app.bob").string();
    workspace.open(appPath, app, 1);
    ASSERT_TRUE(workspace.diagnostics(appPath).empty());

    std::vector<Location> found = workspace.definition(appPath, positionOf(app, "area"));
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(std::filesystem::equivalent(found[0].path, interfacePath)) << found[0].path;
    size_t areaLine = 1 + std::count(interfaceText.begin(), interfaceText.begin() + interfaceText.find("area"), '\n');
    EXPECT_EQ(found[0].range.start.line, areaLine) << interfaceText;

    std::optional<bob::tooling::Hover> hover = workspace.hover(appPath, positionOf(app, "area"));
    ASSERT_TRUE(hover);
    EXPECT_NE(hover->text.find("from tiles"), std::string::npos) << hover->text;

    found = workspace.definition(appPath, positionOf(app, "tiles"));
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(std::filesystem::equivalent(found[0].path, interfacePath)) << found[0].path;
    std::filesystem::remove_all(folder);
}

TEST(ServeWorkspace, DefinitionInAnImportedModuleGoesToItsSourceWhenTheInterfaceRecordsIt)
{
    TilesModule tiles(true);
    EXPECT_NE(tiles.interfaceText.find("source: \""), std::string::npos) << tiles.interfaceText;
    std::string app = "program app, 1.0.0\n"
                      "import tiles, 1.0;\n"
                      "{\n"
                      "    msg main: (args: array) -> int32 { t: Tile; return t area; }\n"
                      "}\n";
    Workspace workspace;
    bob::tooling::Options options;
    options.modulePaths.push_back((tiles.folder / "bin").string());
    workspace.setDefaults(options);
    std::string appPath = (tiles.folder / "app.bob").string();
    workspace.open(appPath, app, 1);
    ASSERT_TRUE(workspace.diagnostics(appPath).empty());

    std::vector<Location> found = workspace.definition(appPath, positionOf(app, "area"));
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(std::filesystem::equivalent(found[0].path, tiles.source)) << found[0].path;
    EXPECT_EQ(found[0].range.start.line, positionOf(tiles.text, "area").line);
    EXPECT_EQ(found[0].range.start.column, positionOf(tiles.text, "area").column);
    ASSERT_TRUE(found[0].interfaceRange);
    EXPECT_TRUE(std::filesystem::equivalent(found[0].interfacePath, tiles.interfacePath));
    size_t areaLine = 1 + std::count(tiles.interfaceText.begin(), tiles.interfaceText.begin() + tiles.interfaceText.find("area"), '\n');
    EXPECT_EQ(found[0].interfaceRange->start.line, areaLine);

    found = workspace.definition(appPath, positionOf(app, "Tile"));
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].range.start.line, positionOf(tiles.text, "Tile").line);

    // The source gone: the interface, as before.
    std::filesystem::remove(tiles.source);
    workspace.change(appPath, app, 2);
    found = workspace.definition(appPath, positionOf(app, "area"));
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(std::filesystem::equivalent(found[0].path, tiles.interfacePath)) << found[0].path;
    EXPECT_FALSE(found[0].interfaceRange);
}

TEST(ServeWorkspace, WithoutARecordedSourceTheModuleIsLookedForByNameBesideTheImporter)
{
    TilesModule tiles(false);
    EXPECT_EQ(tiles.interfaceText.find("source:"), std::string::npos);
    std::string app = "program app, 1.0.0\nimport tiles, 1.0;\n{\n    msg main: (args: array) -> int32 { t: Tile; return t area; }\n}\n";
    Workspace workspace;
    bob::tooling::Options options;
    options.modulePaths.push_back((tiles.folder / "bin").string());
    workspace.setDefaults(options);
    std::string appPath = (tiles.source.parent_path() / "app.bob").string();   // beside tiles.bob
    workspace.open(appPath, app, 1);
    std::vector<Location> found = workspace.definition(appPath, positionOf(app, "area"));
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(std::filesystem::equivalent(found[0].path, tiles.source)) << found[0].path;
}

TEST(ServeWorkspace, AnOpenModuleIsImportedAsItsTextIsNotAsItsLastBuiltInterface)
{
    TilesModule tiles(true);
    std::string app = "program app, 1.0.0\nimport tiles, 1.0;\n{\n    msg main: (args: array) -> int32 { t: Tile; return t area; }\n}\n";
    Workspace workspace;
    bob::tooling::Options options;
    options.modulePaths.push_back((tiles.folder / "bin").string());
    workspace.setDefaults(options);
    std::string appPath = (tiles.folder / "app.bob").string();
    workspace.open(appPath, app, 1);
    ASSERT_TRUE(workspace.diagnostics(appPath).empty());

    // An importer of a module with no interface anywhere yet: opening the module is what it was missing.
    std::string loosePath = (tiles.folder / "loose" / "app.bob").string();
    bob::tooling::Options none;
    Workspace alone;
    alone.open(loosePath, app, 1, none);
    ASSERT_FALSE(alone.diagnostics(loosePath).empty());
    ASSERT_EQ(alone.open(tiles.source.string(), tiles.text, 1, none).size(), 1u);
    EXPECT_TRUE(alone.diagnostics(loosePath).empty());

    // Open the module and rename `area` without saving or building: the importer's send no longer resolves.
    std::string renamed = tiles.text;
    renamed.replace(renamed.find("area"), 4, "surface");
    std::vector<std::string> importers = workspace.open(tiles.source.string(), renamed, 1);
    ASSERT_EQ(importers.size(), 1u);
    EXPECT_EQ(importers[0], appPath);
    std::vector<bob::tooling::Problem> problems = workspace.diagnostics(appPath);
    ASSERT_FALSE(problems.empty());
    EXPECT_NE(problems[0].message.find("area"), std::string::npos) << problems[0].message;

    // F12 on `Tile` goes to the open text.
    std::vector<Location> found = workspace.definition(appPath, positionOf(app, "Tile"));
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(std::filesystem::equivalent(found[0].path, tiles.source)) << found[0].path;

    // Renamed back: clean again. Closed: the .bobi again.
    EXPECT_EQ(workspace.change(tiles.source.string(), tiles.text, 2).size(), 1u);
    EXPECT_TRUE(workspace.diagnostics(appPath).empty());
    workspace.change(tiles.source.string(), renamed, 3);
    EXPECT_FALSE(workspace.diagnostics(appPath).empty());
    EXPECT_EQ(workspace.close(tiles.source.string()).size(), 1u);
    EXPECT_TRUE(workspace.diagnostics(appPath).empty());
}

// Every word of the run programs: definition, hover and the outline answer without crashing,
// and a definition in the file itself lands on a declaration's name.
TEST(ServeWorkspace, AnswersEveryWordOfTheRunPrograms)
{
    std::filesystem::path root = std::filesystem::path(BOB_TEST_PROGRAMS_DIR) / "run";
    size_t files = 0;
    size_t found = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
        if (entry.path().extension() != ".bob") {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        Workspace workspace;
        std::string path = entry.path().string();
        workspace.open(path, text, 1);
        workspace.diagnostics(path);
        EXPECT_FALSE(workspace.outline(path).empty()) << path;
        ++files;
        Position position{1, 1};
        for (size_t i = 0; i < text.size(); ++i) {
            unsigned char c = static_cast<unsigned char>(text[i]);
            bool starts = std::isalpha(c) && (i == 0 || !std::isalnum(static_cast<unsigned char>(text[i - 1])));
            if (starts) {
                for (const Location& location : workspace.definition(path, position)) {
                    ++found;
                    if (location.path == path) {
                        EXPECT_TRUE(std::isalpha(static_cast<unsigned char>(text[location.range.offset])) || text[location.range.offset] == '_')
                            << path << ":" << position.line << ":" << position.column << " -> " << location.range.start.line << ":"
                            << location.range.start.column;
                    }
                }
                if (std::optional<bob::tooling::Hover> hover = workspace.hover(path, position)) {
                    // No hidden names (a block context's entry is " context<id>.<name>" inside).
                    EXPECT_EQ(hover->text.find(" context"), std::string::npos) << path << ":" << position.line << ": " << hover->text;
                }
            }
            if (text[i] == '\n') {
                ++position.line;
                position.column = 1;
            }
            else if ((c & 0xC0) != 0x80) {
                ++position.column;
            }
        }
    }
    EXPECT_GT(files, 100u);
    EXPECT_GT(found, files * 10);
}

TEST(ServeWorkspace, ClassesListsEveryDeclaredTypeWithItsBaseAndProtocols)
{
    Workspace workspace;
    const std::string text = kScene;
    workspace.open("scene.bob", text, 1);
    for (const bob::tooling::Problem& problem : workspace.diagnostics("scene.bob")) {
        ADD_FAILURE() << problem.range.start.line << ": " << problem.message;
    }
    std::vector<bob::tooling::TypeItem> types = workspace.classes("scene.bob");
    std::vector<std::string> kinds;
    for (const bob::tooling::TypeItem& type : types) {
        kinds.push_back(type.kind + " " + type.name);
        EXPECT_EQ(type.module, "scene");
        EXPECT_EQ(textIn(text, type.nameRange), type.name);
        EXPECT_EQ(textIn(text, type.range).back(), '}');
    }
    EXPECT_EQ(kinds, (std::vector<std::string>{"enum Color", "record Where", "protocol Drawable", "class View", "class Shape", "class Square"}));

    const bob::tooling::TypeItem* shape = namedItem(types, "Shape");
    ASSERT_NE(shape, nullptr);
    EXPECT_FALSE(shape->base);
    ASSERT_EQ(shape->protocols.size(), 1u);
    EXPECT_EQ(shape->protocols[0].name, "Drawable");
    EXPECT_EQ(shape->protocols[0].kind, "protocol");
    ASSERT_TRUE(shape->protocols[0].range);
    EXPECT_EQ(shape->protocols[0].range->offset, text.find("Drawable", text.find("class Shape")));

    const bob::tooling::TypeItem* square = namedItem(types, "Square");
    ASSERT_NE(square, nullptr);
    ASSERT_TRUE(square->base);
    EXPECT_EQ(square->base->name, "Shape");
    EXPECT_EQ(square->base->kind, "class");
    ASSERT_TRUE(square->base->range);
    EXPECT_EQ(square->base->range->offset, text.find("Shape", text.find("class Square")));
}

TEST(ServeWorkspace, ClassesGiveFieldTypesAsTextAndStructure)
{
    Workspace workspace;
    const std::string text = kScene;
    workspace.open("scene.bob", text, 1);
    std::vector<bob::tooling::TypeItem> types = workspace.classes("scene.bob");
    const bob::tooling::TypeItem* shape = namedItem(types, "Shape");
    ASSERT_NE(shape, nullptr);
    ASSERT_EQ(shape->fields.size(), 8u);
    for (const bob::tooling::FieldItem& field : shape->fields) {
        EXPECT_TRUE(field.type.resolved) << field.name;
        EXPECT_EQ(textIn(text, field.nameRange), field.name);
        ASSERT_TRUE(field.type.range);
        EXPECT_EQ(textIn(text, *field.type.range), field.type.text);
    }

    const bob::tooling::FieldItem& origin = *namedItem(shape->fields, "origin");
    EXPECT_EQ(origin.access, "public");
    EXPECT_EQ(origin.type.kind, "record");
    EXPECT_EQ(origin.type.name, "Where");
    EXPECT_EQ(origin.type.module, "scene");
    EXPECT_TRUE(origin.type.attributes.empty());

    const bob::tooling::FieldItem& items = *namedItem(shape->fields, "items");
    EXPECT_EQ(items.type.text, "array of: Shape");
    EXPECT_EQ(items.type.container, "array");
    ASSERT_NE(items.type.value, nullptr);
    EXPECT_EQ(items.type.value->name, "Shape");
    EXPECT_EQ(items.type.value->kind, "class");

    const bob::tooling::FieldItem& weight = *namedItem(shape->fields, "weight");
    EXPECT_EQ(weight.type.kind, "type");
    EXPECT_EQ(weight.type.module, "scene");

    // An alias is what it stands for; its parts are written elsewhere, so they have no range.
    const bob::tooling::FieldItem& all = *namedItem(shape->fields, "all");
    EXPECT_EQ(all.type.text, "Shapes");
    EXPECT_EQ(all.type.container, "array");
    ASSERT_NE(all.type.value, nullptr);
    EXPECT_EQ(all.type.value->name, "Shape");
    EXPECT_FALSE(all.type.value->range);

    const bob::tooling::FieldItem& parent = *namedItem(shape->fields, "parent");
    EXPECT_EQ(parent.access, "private");
    EXPECT_TRUE(parent.type.optional);
    EXPECT_EQ(parent.type.name, "Shape");
    EXPECT_EQ(parent.type.attributes, std::vector<std::string>{"weak"});
    const bob::tooling::FieldItem& view = *namedItem(shape->fields, "view");
    EXPECT_FALSE(view.type.optional);
    EXPECT_EQ(view.type.attributes, std::vector<std::string>{"unowned"});
    const bob::tooling::FieldItem& label = *namedItem(shape->fields, "label");
    EXPECT_TRUE(label.type.optional);
    EXPECT_EQ(label.type.kind, "builtin");
    EXPECT_EQ(label.type.name, "string");
    EXPECT_EQ(label.type.module, "");

    const bob::tooling::TypeItem* where = namedItem(types, "Where");
    ASSERT_NE(where, nullptr);
    ASSERT_EQ(where->fields.size(), 3u);
    EXPECT_EQ(where->fields[2].type.kind, "enum");
}

TEST(ServeWorkspace, ClassesMarkAbstractMessages)
{
    Workspace workspace;
    workspace.open("a.bob", "program p, 1.0.0\n{\n"
                            "    class Shape { msg area -> int32; msg name -> int32 { return 1; } msg grow: (n: int32) { pre { check that: n > 0; } } msg init { } }\n"
                            "    class Circle inherits Shape { msg area -> int32 { return 1; } @[override] msg name -> int32 { return 2; } msg grow: (n: int32) { } }\n"
                            "}\n", 1);
    const std::vector<bob::tooling::TypeItem> types = workspace.classes("a.bob");
    const bob::tooling::TypeItem& shape = *namedItem(types, "Shape");
    const bob::tooling::TypeItem& circle = *namedItem(types, "Circle");
    EXPECT_TRUE(messageNamed(shape, "area")->isAbstract);
    EXPECT_TRUE(messageNamed(shape, "grow:")->isAbstract);
    EXPECT_FALSE(messageNamed(shape, "name")->isAbstract);
    EXPECT_FALSE(messageNamed(shape, "init")->isAbstract);
    EXPECT_TRUE(messageNamed(circle, "area")->implements);
    EXPECT_FALSE(messageNamed(circle, "area")->overrides);
    EXPECT_FALSE(messageNamed(circle, "area")->isAbstract);
    EXPECT_TRUE(messageNamed(circle, "name")->overrides);
    EXPECT_FALSE(messageNamed(circle, "name")->implements);
}

TEST(ServeWorkspace, ClassesMarkWhatIsOpen)
{
    Workspace workspace;
    workspace.open("a.bob", "module a, 1.0.0\n{\n    interface {\n"
                            "        @[open] class View { msg area -> int32; @[open] msg draw { } msg show { } @[open, static] msg kind { } }\n"
                            "        class Shut inherits View { @[override] msg draw { } msg area -> int32 { return 1; } }\n    }\n}\n", 1);
    const std::vector<bob::tooling::TypeItem> types = workspace.classes("a.bob");
    const bob::tooling::TypeItem& view = *namedItem(types, "View");
    const bob::tooling::TypeItem& shut = *namedItem(types, "Shut");
    EXPECT_TRUE(view.isOpen);
    EXPECT_FALSE(shut.isOpen);
    EXPECT_TRUE(messageNamed(view, "area")->isOpen) << "abstract";
    EXPECT_TRUE(messageNamed(view, "draw")->isOpen);
    EXPECT_FALSE(messageNamed(view, "show")->isOpen);
    EXPECT_TRUE(messageNamed(view, "kind")->isOpen);
    EXPECT_FALSE(messageNamed(shut, "draw")->isOpen);
}

TEST(ServeWorkspace, ClassesGiveMessagesWithSideAccessAndWhatTheyReplace)
{
    Workspace workspace;
    const std::string text = kScene;
    workspace.open("scene.bob", text, 1);
    std::vector<bob::tooling::TypeItem> types = workspace.classes("scene.bob");
    const bob::tooling::TypeItem& drawable = *namedItem(types, "Drawable");
    const bob::tooling::TypeItem& shape = *namedItem(types, "Shape");
    const bob::tooling::TypeItem& square = *namedItem(types, "Square");
    const bob::tooling::TypeItem& where = *namedItem(types, "Where");

    ASSERT_EQ(drawable.messages.size(), 2u);
    EXPECT_TRUE(drawable.messages[0].isAbstract);
    EXPECT_FALSE(drawable.messages[1].isAbstract);

    const bob::tooling::MessageItem* sides = messageNamed(shape, "sidesOf:plus:");
    ASSERT_NE(sides, nullptr);
    EXPECT_TRUE(sides->classSide);
    EXPECT_EQ(sides->access, "public");
    ASSERT_EQ(sides->parameters.size(), 2u);
    EXPECT_EQ(sides->parameters[0].keyword, "sidesOf:");
    EXPECT_EQ(sides->parameters[0].name, "kind");
    EXPECT_EQ(sides->parameters[0].type.kind, "enum");
    EXPECT_EQ(sides->parameters[1].keyword, "plus:");
    EXPECT_EQ(sides->parameters[1].type.name, "int32");
    ASSERT_TRUE(sides->returnType);
    EXPECT_EQ(sides->returnType->text, "int32");

    const bob::tooling::MessageItem* secret = messageNamed(shape, "secret");
    ASSERT_NE(secret, nullptr);
    EXPECT_EQ(secret->access, "private");
    EXPECT_FALSE(secret->classSide);
    const bob::tooling::MessageItem* draw = messageNamed(shape, "draw:");
    ASSERT_NE(draw, nullptr);
    EXPECT_TRUE(draw->implements);
    EXPECT_FALSE(draw->overrides) << "Drawable has no default to replace";
    const bob::tooling::MessageItem* setter = messageNamed(shape, "name:=");
    ASSERT_NE(setter, nullptr);
    ASSERT_EQ(setter->parameters.size(), 1u);
    EXPECT_EQ(setter->parameters[0].keyword, "");
    EXPECT_FALSE(setter->returnType);
    ASSERT_NE(messageNamed(shape, "init"), nullptr);
    EXPECT_FALSE(messageNamed(shape, "area")->overrides);

    EXPECT_TRUE(messageNamed(square, "area")->overrides);
    EXPECT_FALSE(messageNamed(square, "area")->implements);
    EXPECT_TRUE(messageNamed(square, "redraw")->overrides);
    EXPECT_TRUE(messageNamed(square, "redraw")->implements);
    EXPECT_FALSE(sides->overrides);
    workspace.open("pets.bob", "program pets, 1.0.0\n{\n    class Animal { @[static] msg kind -> int32 { return 1; } }\n"
                               "    class Dog inherits Animal { @[static, override] msg kind -> int32 { return 2; } @[static] msg own { } }\n}\n", 1);
    const std::vector<bob::tooling::TypeItem> pets = workspace.classes("pets.bob");
    EXPECT_TRUE(messageNamed(*namedItem(pets, "Dog"), "kind")->overrides);
    EXPECT_FALSE(messageNamed(*namedItem(pets, "Dog"), "own")->overrides);
    const bob::tooling::MessageItem* corners = messageNamed(square, "corners");
    ASSERT_NE(corners, nullptr);
    EXPECT_TRUE(corners->isExtension);
    EXPECT_FALSE(messageNamed(square, "area")->isExtension);
    ASSERT_EQ(where.messages.size(), 1u);
    EXPECT_TRUE(where.messages[0].isExtension);
    workspace.open("box.bob", "program box, 1.0.0\n{\n    class Box { public { a: int32; } readable { b: int32; } private { c: int32; } }\n}\n", 1);
    const std::vector<bob::tooling::TypeItem> boxes = workspace.classes("box.bob");
    const bob::tooling::TypeItem& box = *namedItem(boxes, "Box");
    ASSERT_EQ(box.fields.size(), 3u);
    EXPECT_EQ(box.fields[0].access + " " + box.fields[1].access + " " + box.fields[2].access, "public readable private");
}

TEST(ServeWorkspace, ClassesKeepTheShapeOfATypeThatDoesNotResolve)
{
    Workspace workspace;
    std::string text = "program p, 1.0.0\n"
                       "{\n"
                       "    class Item inherits Gone implements Lost {\n"
                       "        public { a: array of: Missing; b: hashtable keys: string values: Item; c: hashtable keys: Missing values: Item; d: Missing?; }\n"
                       "        msg find: (key: Missing) -> Missing { return key; }\n"
                       "    }\n"
                       "    msg main: (args: array) -> int32 { return 0; }\n"
                       "}\n";
    workspace.open("p.bob", text, 1);
    EXPECT_FALSE(workspace.diagnostics("p.bob").empty());
    std::vector<bob::tooling::TypeItem> types = workspace.classes("p.bob");
    ASSERT_EQ(types.size(), 1u);
    const bob::tooling::TypeItem& item = types[0];
    ASSERT_TRUE(item.base);
    EXPECT_FALSE(item.base->resolved);
    EXPECT_EQ(item.base->text, "Gone");
    ASSERT_EQ(item.protocols.size(), 1u);
    EXPECT_FALSE(item.protocols[0].resolved);
    ASSERT_EQ(item.fields.size(), 4u);
    EXPECT_FALSE(item.fields[0].type.resolved);
    EXPECT_EQ(item.fields[0].type.container, "array");
    ASSERT_NE(item.fields[0].type.value, nullptr);
    EXPECT_EQ(item.fields[0].type.value->text, "Missing");
    EXPECT_FALSE(item.fields[0].type.value->resolved);
    EXPECT_TRUE(item.fields[1].type.resolved);
    EXPECT_FALSE(item.fields[2].type.key->resolved);
    EXPECT_TRUE(item.fields[2].type.value->resolved);
    EXPECT_EQ(item.fields[2].type.value->kind, "class");
    EXPECT_TRUE(item.fields[3].type.optional);
    EXPECT_FALSE(item.fields[3].type.resolved);
    ASSERT_EQ(item.messages.size(), 1u);
    EXPECT_FALSE(item.messages[0].parameters[0].type.resolved);
    EXPECT_FALSE(item.messages[0].returnType->resolved);

    // A syntax error stops the analysis: the declarations are still listed, with nothing resolved.
    workspace.change("p.bob", "program p, 1.0.0\n{\n    class Item { public { next: Item?; } }\n    msg main: (args: array) -> int32 { return (0; }\n}\n", 2);
    types = workspace.classes("p.bob");
    ASSERT_EQ(types.size(), 1u);
    ASSERT_EQ(types[0].fields.size(), 1u);
    EXPECT_EQ(types[0].fields[0].type.name, "Item");
    EXPECT_TRUE(types[0].fields[0].type.optional);
    EXPECT_FALSE(types[0].fields[0].type.resolved);
}

TEST(ServeWorkspace, ClassesNameTheModuleOfAnImportedType)
{
    Workspace workspace;
    std::string module = "module tiles, 1.0.0\n"
                         "{\n"
                         "    interface {\n"
                         "        namespace board { @[protocol] class Placed { msg place; } class Tile { } }\n"
                         "    }\n"
                         "}\n";
    std::string app = "program app, 1.0.0\n"
                      "import tiles, 1.0;\n"
                      "{\n"
                      "    class Row implements tiles.board.Placed { public { tiles: array of: tiles.board.Tile; } msg place { } }\n"
                      "    msg main: (args: array) -> int32 { return 0; }\n"
                      "}\n";
    workspace.open("C:/bobServeNowhere/tiles.bob", module, 1);
    workspace.open("C:/bobServeNowhere/app.bob", app, 1);
    for (const bob::tooling::Problem& problem : workspace.diagnostics("C:/bobServeNowhere/app.bob")) {
        ADD_FAILURE() << problem.range.start.line << ": " << problem.message;
    }
    std::vector<bob::tooling::TypeItem> types = workspace.classes("C:/bobServeNowhere/app.bob");
    ASSERT_EQ(types.size(), 1u) << "only what the file declares";
    ASSERT_EQ(types[0].protocols.size(), 1u);
    EXPECT_EQ(types[0].protocols[0].name, "Placed");
    EXPECT_EQ(types[0].protocols[0].module, "tiles");
    EXPECT_EQ(types[0].protocols[0].space, "board");
    ASSERT_EQ(types[0].fields.size(), 1u);
    ASSERT_NE(types[0].fields[0].type.value, nullptr);
    EXPECT_EQ(types[0].fields[0].type.value->module, "tiles");
    EXPECT_EQ(types[0].fields[0].type.value->text, "tiles.board.Tile");

    types = workspace.classes("C:/bobServeNowhere/tiles.bob");
    ASSERT_EQ(types.size(), 2u);
    EXPECT_EQ(types[1].module, "tiles");
    EXPECT_EQ(types[1].space, "board");
}

TEST(ServeWorkspace, AClassOfAClassHoldsItsName)
{
    Workspace workspace;
    workspace.open("pens.bob", "program pens, 1.0.0\n{\n    class A { }\n    @[alias] type Sort := Class of: A;\n"
                               "    class Pen { public { sort: Class of: A; any: Class; many: array of: [Class of: A]; named: Sort; lost: Class of: Gone; } }\n"
                               "    msg main: (args: array) -> int32 { return 0; }\n}\n", 1);
    const std::vector<bob::tooling::TypeItem> types = workspace.classes("pens.bob");
    const bob::tooling::TypeItem* pen = namedItem(types, "Pen");
    ASSERT_NE(pen, nullptr);
    const auto holds = [&](const char* name) {
        const bob::tooling::TypeUse& type = namedItem(pen->fields, name)->type;
        return type.container + type.kind + "/" + (type.value != nullptr ? type.value->text : std::string());
    };
    EXPECT_EQ(holds("sort"), "class/A");
    EXPECT_EQ(holds("any"), "builtin/");
    EXPECT_EQ(holds("many"), "array/Class of: A");
    EXPECT_EQ(holds("named"), "class/A");
    EXPECT_EQ(holds("lost"), "class/Gone");
    EXPECT_FALSE(namedItem(pen->fields, "lost")->type.resolved);
}

TEST(ServeWorkspace, ClassesResolveEveryTypeOfTheRunPrograms)
{
    size_t uses = 0;
    std::function<void(const std::string&, const bob::tooling::TypeUse&)> check = [&](const std::string& where, const bob::tooling::TypeUse& type) {
        ++uses;
        EXPECT_TRUE(type.resolved) << where << ": " << type.text;
        EXPECT_FALSE(type.text.empty()) << where;
        EXPECT_NE(type.container.empty(), type.kind.empty()) << where << ": " << type.text;
        for (const auto& part : {type.key, type.value}) {
            if (part != nullptr) {
                check(where, *part);
            }
        }
    };
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(BOB_TEST_PROGRAMS_DIR) / "run")) {
        if (entry.path().extension() != ".bob") {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        Workspace workspace;
        const std::string path = entry.path().string();
        workspace.open(path, text, 1);
        const std::vector<bob::tooling::Problem> problems = workspace.diagnostics(path);
        const bool failed = std::any_of(problems.begin(), problems.end(), [](const bob::tooling::Problem& p) { return p.severity == bob::tooling::Severity::error; });
        const std::vector<bob::tooling::TypeItem> types = workspace.classes(path);
        if (failed) {
            continue;
        }
        for (const bob::tooling::TypeItem& type : types) {
            const std::string where = entry.path().filename().string() + " " + type.name;
            if (type.base) {
                check(where, *type.base);
            }
            for (const bob::tooling::TypeUse& protocol : type.protocols) {
                check(where, protocol);
            }
            for (const bob::tooling::FieldItem& field : type.fields) {
                check(where + "." + field.name, field.type);
            }
            for (const bob::tooling::MessageItem& message : type.messages) {
                for (const bob::tooling::ParameterItem& parameter : message.parameters) {
                    check(where + ">>" + message.selector, parameter.type);
                }
                if (message.returnType) {
                    check(where + ">>" + message.selector, *message.returnType);
                }
            }
        }
    }
    EXPECT_GT(uses, 500u);
}
