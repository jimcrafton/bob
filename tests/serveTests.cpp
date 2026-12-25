#include "server.h"

#include "bob/tooling/workspace.h"
#include "query.h"

#include "driver/driver.h"
#include "driver/driverOptions.h"

#include <llvm/Support/raw_ostream.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

// `bobc --serve` (src/serve, docs/serve.md).
namespace {

using bob::tooling::Location;
using bob::tooling::Position;
using bob::tooling::Workspace;
namespace json = bob::serve::json;

const char* kShop = "program shop, 1.0.0\n"
                    "{\n"
                    "    class Item {\n"
                    "        public { price: int64 := 0; }\n"
                    "        msg cost -> int64 { return price * 2; }\n"
                    "    }\n"
                    "    msg main: (args: array) -> int32 { item: Item; total := item cost; return total asInt32; }\n"
                    "}\n";

// Where the `nth` (0-based) `word` in `text` starts, 1-based.
Position positionOf(const std::string& text, const std::string& word, int nth = 0)
{
    size_t at = text.find(word);
    for (int i = 0; i < nth && at != std::string::npos; ++i) {
        at = text.find(word, at + 1);
    }
    EXPECT_NE(at, std::string::npos) << word;
    Position position{1, 1};
    for (size_t i = 0; i < at; ++i) {
        if (text[i] == '\n') {
            ++position.line;
            position.column = 1;
        }
        else {
            ++position.column;
        }
    }
    return position;
}

json::Value parsed(const std::string& line)
{
    std::string error;
    std::optional<json::Value> value = json::parse(line, error);
    EXPECT_TRUE(value.has_value()) << error << ": " << line;
    return value.value_or(json::Value());
}

std::vector<json::Value> runServer(const std::string& input, Workspace& workspace)
{
    std::istringstream in(input);
    std::ostringstream out;
    bob::serve::Server server(workspace);
    EXPECT_EQ(server.run(in, out), 0);
    std::vector<json::Value> lines;
    std::istringstream written(out.str());
    std::string line;
    while (std::getline(written, line)) {
        lines.push_back(parsed(line));
    }
    return lines;
}

std::string request(int id, const std::string& method, json::Value params)
{
    json::Value message = json::Value::object();
    if (id != 0) {
        message.set("id", id);
    }
    message.set("method", method);
    message.set("params", std::move(params));
    return json::write(message) + "\n";
}

json::Value document(const std::string& path, const std::string& text, int version)
{
    json::Value params = json::Value::object();
    params.set("path", path);
    params.set("text", text);
    params.set("version", version);
    return params;
}

json::Value at(const std::string& path, Position position)
{
    json::Value params = json::Value::object();
    params.set("path", path);
    params.set("line", position.line);
    params.set("column", position.column);
    return params;
}

}

TEST(ServeJson, ParsesAndWrites)
{
    std::string error;
    std::optional<json::Value> value = json::parse(R"({"a": [1, 2.5, -3e2, true, null], "s": "q\"\\\n\u00e9\ud83d\ude00"})", error);
    ASSERT_TRUE(value) << error;
    const json::Value* a = value->find("a");
    ASSERT_TRUE(a != nullptr && a->isArray());
    EXPECT_EQ(a->items().size(), 5u);
    EXPECT_EQ(a->items()[2].asNumber(), -300);
    EXPECT_EQ(value->find("s")->asString(), "q\"\\\n\xC3\xA9\xF0\x9F\x98\x80");
    EXPECT_EQ(json::write(*value), "{\"a\":[1,2.5,-300,true,null],\"s\":\"q\\\"\\\\\\n\xC3\xA9\xF0\x9F\x98\x80\"}");

    for (const char* bad : {"{", "[1,]", "{\"a\" 1}", "tru", "\"\\ud800\"", "1 2", "\"a\nb\""}) {
        EXPECT_FALSE(json::parse(bad, error)) << bad;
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

    EXPECT_TRUE(workspace.close("C:/work/p.bob"));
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
    ASSERT_TRUE(workspace.diagnostics("C:/work/p.bob").empty()) << workspace.diagnostics("C:/work/p.bob")[0].message;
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
    std::filesystem::path folder = std::filesystem::temp_directory_path() / "bobServeTests";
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

namespace {

// tiles.bob on disk and its interface in bin/, written as bobc writes it (with the source it came from).
struct TilesModule {
    std::filesystem::path folder = std::filesystem::temp_directory_path() / "bobServeOrigin";
    std::filesystem::path source = folder / "src" / "tiles.bob";
    std::filesystem::path interfacePath = folder / "bin" / "tiles.bobi";
    std::string text = "module tiles, 1.0.0\n"
                       "{\n"
                       "    interface {\n"
                       "        class Tile {\n"
                       "            public { size: int32 := 1; }\n"
                       "            msg area -> int32 { return size * size; }\n"
                       "        }\n"
                       "    }\n"
                       "}\n";
    std::string interfaceText;

    explicit TilesModule(bool recordSource)
    {
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(source.parent_path());
        std::filesystem::create_directories(interfacePath.parent_path());
        std::ofstream(source, std::ios::binary) << text;
        auto session = bob::query::Session::analyzeSource(text, source.string(), {});
        std::string fingerprint;
        interfaceText = bob::sema::writeInterface(session->unit(), session->model(), fingerprint, recordSource ? source.string() : "");
        std::ofstream(interfacePath, std::ios::binary) << interfaceText;
    }
    ~TilesModule() { std::filesystem::remove_all(folder); }
};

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
    alone.open(tiles.source.string(), tiles.text, 1, none);
    ASSERT_EQ(alone.importersOf(tiles.source.string()).size(), 1u);
    EXPECT_TRUE(alone.diagnostics(loosePath).empty());

    // Open the module and rename `area` without saving or building: the importer's send no longer resolves.
    std::string renamed = tiles.text;
    renamed.replace(renamed.find("area"), 4, "surface");
    workspace.open(tiles.source.string(), renamed, 1);
    std::vector<std::string> importers = workspace.importersOf(tiles.source.string());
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
    workspace.change(tiles.source.string(), tiles.text, 2);
    EXPECT_EQ(workspace.importersOf(tiles.source.string()).size(), 1u);
    EXPECT_TRUE(workspace.diagnostics(appPath).empty());
    workspace.change(tiles.source.string(), renamed, 3);
    workspace.importersOf(tiles.source.string());
    EXPECT_FALSE(workspace.diagnostics(appPath).empty());
    EXPECT_EQ(workspace.importersOf(tiles.source.string()).size(), 1u);
    workspace.close(tiles.source.string());
    EXPECT_TRUE(workspace.diagnostics(appPath).empty());
}

TEST(ServeServer, ChangingAnOpenModulePushesItsImportersDiagnostics)
{
    TilesModule tiles(true);
    std::string app = "program app, 1.0.0\nimport tiles, 1.0;\n{\n    msg main: (args: array) -> int32 { t: Tile; return t area; }\n}\n";
    std::string renamed = tiles.text;
    renamed.replace(renamed.find("area"), 4, "surface");
    std::string appPath = (tiles.folder / "app.bob").string();
    Workspace workspace;
    bob::tooling::Options options;
    options.modulePaths.push_back((tiles.folder / "bin").string());
    workspace.setDefaults(options);
    std::string input = request(0, "open", document(appPath, app, 1)) + request(0, "open", document(tiles.source.string(), tiles.text, 1)) +
                        request(0, "change", document(tiles.source.string(), renamed, 2)) + request(1, "shutdown", json::Value::object()) +
                        request(0, "exit", json::Value::object());
    std::vector<json::Value> lines = runServer(input, workspace);
    // app; tiles' open is coalesced into its change; tiles then app; shutdown's answer.
    ASSERT_EQ(lines.size(), 4u);
    EXPECT_TRUE(lines[0].find("params")->find("diagnostics")->items().empty()) << json::write(lines[0]);
    const json::Value* last = lines[2].find("params");
    ASSERT_NE(last, nullptr);
    EXPECT_EQ(last->find("path")->asString(), appPath);
    EXPECT_FALSE(last->find("diagnostics")->items().empty()) << json::write(lines[2]);
}

TEST(ServeServer, AnswersRequestsAndPushesDiagnostics)
{
    Workspace workspace;
    std::string text = kShop;
    std::string input = request(1, "initialize", json::Value::object()) + request(0, "open", document("shop.bob", text, 3)) +
                        request(2, "definition", at("shop.bob", positionOf(text, "cost", 1))) +
                        request(3, "hover", at("shop.bob", positionOf(text, "total", 1))) + request(4, "outline", at("shop.bob", Position{1, 1})) +
                        request(5, "definition", at("other.bob", Position{1, 1})) + request(6, "frobnicate", json::Value::object()) +
                        "this isn't json\n" + request(7, "definition", json::Value::object()) + request(8, "shutdown", json::Value::object()) +
                        request(0, "exit", json::Value::object()) + request(9, "shutdown", json::Value::object());
    std::vector<json::Value> lines = runServer(input, workspace);
    ASSERT_EQ(lines.size(), 10u);

    EXPECT_EQ(lines[0].find("id")->asNumber(), 1);
    EXPECT_EQ(lines[0].find("result")->find("name")->asString(), "bobc");

    EXPECT_EQ(lines[1].find("method")->asString(), "diagnostics");
    EXPECT_EQ(lines[1].find("params")->find("version")->asNumber(), 3);
    EXPECT_TRUE(lines[1].find("params")->find("diagnostics")->items().empty());

    const json::Value& locations = *lines[2].find("result")->find("locations");
    ASSERT_EQ(locations.items().size(), 1u);
    EXPECT_EQ(locations.items()[0].find("range")->find("line")->asNumber(), 5);

    EXPECT_EQ(lines[3].find("result")->find("text")->asString(), "local total: int64");
    EXPECT_EQ(lines[4].find("result")->find("items")->items().size(), 1u);
    EXPECT_EQ(lines[4].find("result")->find("version")->asNumber(), 3) << "the text the outline describes";
    EXPECT_EQ(lines[5].find("error")->find("code")->asString(), "serve.unknownDocument");
    EXPECT_EQ(lines[6].find("error")->find("code")->asString(), "serve.unknownMethod");
    EXPECT_EQ(lines[7].find("method")->asString(), "error");
    EXPECT_EQ(lines[7].find("params")->find("code")->asString(), "serve.parse");
    EXPECT_EQ(lines[8].find("error")->find("code")->asString(), "serve.request");
    EXPECT_EQ(lines[9].find("id")->asNumber(), 8) << "nothing after exit is read";
    EXPECT_TRUE(lines[9].find("result")->isNull());
}

TEST(ServeServer, QueuedChangesAnalyzeOnlyTheLatestText)
{
    Workspace workspace;
    std::string good = kShop;
    std::string bad = "program shop, 1.0.0\n{\n    msg main: (args: array) -> int32 { return \"x\"; }\n}\n";
    // All queued before the server reads them: only the last change's diagnostics are pushed.
    std::string input = request(0, "open", document("shop.bob", good, 1)) + request(0, "change", document("shop.bob", bad, 2)) +
                        request(0, "change", document("shop.bob", good, 3)) + request(0, "change", document("shop.bob", bad, 4));
    bob::serve::Server server(workspace);
    std::vector<json::Value> pushed;
    std::vector<std::string> lines;
    std::istringstream in(input);
    for (std::string line; std::getline(in, line);) {
        lines.push_back(line);
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        for (json::Value& out : server.handle(parsed(lines[i]), i + 1 < lines.size())) {
            pushed.push_back(std::move(out));
        }
    }
    ASSERT_EQ(pushed.size(), 1u);
    EXPECT_EQ(pushed[0].find("params")->find("version")->asNumber(), 4);
    EXPECT_FALSE(pushed[0].find("params")->find("diagnostics")->items().empty());

    // Through run(), the same input gives one push per document at most when it is all queued; at least the last is there.
    Workspace fresh;
    std::vector<json::Value> all = runServer(input, fresh);
    ASSERT_FALSE(all.empty());
    EXPECT_EQ(all.back().find("params")->find("version")->asNumber(), 4);
}

TEST(ServeServer, OptionsComeFromInitializeAndOpen)
{
    json::Value options = json::Value::object();
    json::Value& paths = options.set("modulePaths", json::Value::array());
    paths.push("a");
    paths.push("b");
    options.set("profile", "uefi");
    options.set("contracts", "off");
    bob::tooling::Options result = bob::serve::optionsFrom(options, bob::tooling::Options{});
    EXPECT_EQ(result.modulePaths, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(result.profile, "uefi");
    EXPECT_TRUE(result.contractsOff);
    EXPECT_EQ(result.reflectMax, "invoke");

    Workspace workspace;
    json::Value params = document("p.bob", kShop, 1);
    json::Value bad = json::Value::object();
    bad.set("profile", "mainframe");
    params.set("options", bad);
    std::vector<json::Value> lines = runServer(request(1, "open", params), workspace);
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines[0].find("error")->find("code")->asString(), "serve.request");
    EXPECT_FALSE(workspace.isOpen("p.bob"));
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

TEST(ServeServer, DriverWritesDiagnosticsAsJsonLines)
{
    std::filesystem::path folder = std::filesystem::temp_directory_path() / "bobDiagnosticsJson";
    std::filesystem::create_directories(folder);
    std::filesystem::path path = folder / "p.bob";
    std::string text = "program p, 1.0.0\n"
                       "{\n"
                       "    class Gauge { private { raw: int64; } msg level := (n: int64) { raw := n; } }\n"
                       "    msg main: (args: array) -> int32 { g: Gauge; g level: 3; return missing; }\n"
                       "}\n";
    std::ofstream(path, std::ios::binary) << text;

    bob::driver::DriverOptions options;
    std::vector<std::string> args{"--diagnostics=json", "--syntax-only", path.string()};
    ASSERT_FALSE(bob::driver::parseDriverArguments(args, options));
    EXPECT_TRUE(options.diagnosticsJson);
    options.syntaxOnly = false;
    options.dumpLlvm = true;   // analyze, write nothing
    std::string output;
    std::string errors;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(errors);
    bob::driver::Driver driver(out, err);
    EXPECT_NE(driver.run(options), 0);
    err.flush();

    std::vector<json::Value> lines;
    std::istringstream written(errors);
    std::string line;
    while (std::getline(written, line)) {
        if (line.rfind("{", 0) == 0) {
            lines.push_back(parsed(line));
        }
        else {
            EXPECT_EQ(line, "2 errors");
        }
    }
    ASSERT_EQ(lines.size(), 2u) << errors;
    EXPECT_EQ(lines[0].find("path")->asString(), path.string());
    EXPECT_EQ(lines[0].find("severity")->asString(), "error");
    EXPECT_EQ(lines[0].find("code")->asString(), "sema.setterSyntax");
    const json::Value* range = lines[0].find("range");
    ASSERT_NE(range, nullptr);
    EXPECT_EQ(range->find("line")->asNumber(), positionOf(text, "level:").line);
    EXPECT_EQ(range->find("column")->asNumber(), positionOf(text, "level:").column);
    const json::Value* fixes = lines[0].find("fixes");
    ASSERT_NE(fixes, nullptr);
    ASSERT_EQ(fixes->items().size(), 1u);
    EXPECT_EQ(fixes->items()[0].find("text")->asString(), "level :=");
    EXPECT_EQ(fixes->items()[0].find("range")->find("line")->asNumber(), 4);
    EXPECT_NE(lines[1].find("message")->asString().find("missing"), std::string::npos);
    EXPECT_TRUE(lines[1].find("fixes")->items().empty());
    std::filesystem::remove_all(folder);
}

TEST(ServeServer, DriverTakesServeWithoutAnInput)
{
    bob::driver::DriverOptions options;
    std::vector<std::string> args{"--serve", "--module-path=out", "--profile=uefi"};
    EXPECT_FALSE(bob::driver::parseDriverArguments(args, options));
    EXPECT_TRUE(options.serve);
    EXPECT_EQ(options.entrySymbol, "efi_main");

    bob::driver::DriverOptions withInput;
    std::vector<std::string> both{"--serve", "a.bob"};
    std::optional<std::string> error = bob::driver::parseDriverArguments(both, withInput);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("--serve takes no input"), std::string::npos);
}

namespace {

const char* kScene = R"(program scene, 1.0.0
{
    enum Color { red; green; }
    record Where { x: int32; y: int32; tint: Color; }
    @[alias] type Shapes := array of: Shape;
    type Weight := int64;
    @[protocol] class Drawable {
        msg draw: (at: Where) -> bool;
        msg redraw { }
    }
    class View {
        public { title: string := ""; }
    }
    class Shape implements Drawable {
        public {
            origin: Where;
            items: array of: Shape;
            byName: hashtable keys: string values: [array of: Shape?];
            all: Shapes;
            weight: Weight := Weight fromValue: 1;
            @[unowned] view: View;
        }
        private {
            @[weak] parent: Shape?;
            label: string?;
            msg secret -> int32 { return 1; }
        }
        @[static] msg sidesOf: (kind: Color) plus: (extra: int32) -> int32 { return extra; }
        msg init { }
        msg draw: (at: Where) -> bool { return true; }
        msg area -> int64 { return 0; }
        msg name := (n: string) { }
    }
    class Square inherits Shape {
        msg area -> int64 { return 4; }
        msg redraw { }
    }
    extends Square {
        msg corners -> int32 { return 4; }
    }
    extends Where {
        msg sum -> int32 { return x + y; }
    }
    msg main: (args: array) -> int32 { return 0; }
}
)";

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
    const bob::tooling::MessageItem* corners = messageNamed(square, "corners");
    ASSERT_NE(corners, nullptr);
    EXPECT_TRUE(corners->isExtension);
    EXPECT_FALSE(messageNamed(square, "area")->isExtension);
    ASSERT_EQ(where.messages.size(), 1u);
    EXPECT_TRUE(where.messages[0].isExtension);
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

TEST(ServeServer, ClassesAnswersAsJson)
{
    Workspace workspace;
    std::vector<json::Value> lines = runServer(request(0, "open", document("scene.bob", kScene, 3)) + request(1, "classes", at("scene.bob", {1, 1})) +
                                                   request(2, "classes", at("other.bob", {1, 1})),
                                               workspace);
    ASSERT_EQ(lines.size(), 3u);
    const json::Value* result = lines[1].find("result");
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->find("version")->asNumber(), 3);
    const std::vector<json::Value>& types = result->find("types")->items();
    ASSERT_EQ(types.size(), 6u);
    EXPECT_TRUE(types[4].find("base")->isNull());
    EXPECT_EQ(types[5].find("base")->find("name")->asString(), "Shape");
    const json::Value& byName = types[4].find("fields")->items()[2];
    EXPECT_EQ(byName.find("access")->asString(), "public");
    const json::Value* type = byName.find("type");
    EXPECT_EQ(type->find("text")->asString(), "hashtable keys: string values: [array of: Shape?]");
    EXPECT_EQ(type->find("container")->asString(), "hashtable");
    EXPECT_EQ(type->find("name"), nullptr);
    EXPECT_EQ(type->find("key")->find("name")->asString(), "string");
    EXPECT_EQ(type->find("value")->find("container")->asString(), "array");
    EXPECT_TRUE(type->find("value")->find("value")->find("optional")->asBool());
    EXPECT_EQ(types[4].find("fields")->items()[6].find("type")->find("attributes")->items()[0].asString(), "weak");
    const json::Value& sides = types[4].find("messages")->items()[1];
    EXPECT_EQ(sides.find("selector")->asString(), "sidesOf:plus:");
    EXPECT_EQ(sides.find("side")->asString(), "class");
    EXPECT_EQ(sides.find("parameters")->items().size(), 2u);
    EXPECT_EQ(lines[2].find("error")->find("code")->asString(), "serve.unknownDocument");
}
