#include "server.h"
#include "workspace.h"

#include "driver/driver.h"
#include "driver/driverOptions.h"

#include <llvm/Support/raw_ostream.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// `bobc --serve` (src/serve, docs/serve.md).
namespace {

using bob::serve::Location;
using bob::serve::Position;
using bob::serve::Workspace;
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
    std::vector<bob::serve::Problem> problems = workspace.diagnostics("c:\\work\\P.bob");
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].code, "sema.setterSyntax");
    EXPECT_EQ(problems[0].severity, bob::Severity::error);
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
    std::optional<bob::serve::Hover> hover = workspace.hover("shop.bob", positionOf(text, "total", 1));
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
    std::vector<bob::serve::OutlineItem> outline = workspace.outline("shop.bob");
    ASSERT_EQ(outline.size(), 1u);
    EXPECT_EQ(outline[0].kind, "unit");
    EXPECT_EQ(outline[0].name, "shop");
    EXPECT_EQ(outline[0].detail, "program");
    ASSERT_EQ(outline[0].children.size(), 2u);
    const bob::serve::OutlineItem& item = outline[0].children[0];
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
    std::vector<bob::serve::OutlineItem> outline = workspace.outline("kinds.bob");
    ASSERT_EQ(outline.size(), 1u);
    ASSERT_GE(outline[0].children.size(), 4u);
    const bob::serve::OutlineItem& color = outline[0].children[0];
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
    const auto names = [](const bob::serve::Completions& completions) {
        std::vector<std::string> out;
        for (const bob::serve::Completion& item : completions.items) {
            out.push_back(item.name);
        }
        return out;
    };
    using Names = std::vector<std::string>;

    // `sq a|`: Square's and Shape's messages starting with a; the range is the `a` typed.
    Position atArea = positionOf(text, "area;");
    bob::serve::Completions found = workspace.complete("C:/work/p.bob", Position{atArea.line, atArea.column + 1});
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
    bob::serve::Options options;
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

    std::optional<bob::serve::Hover> hover = workspace.hover(appPath, positionOf(app, "area"));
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
    bob::serve::Options options;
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
    bob::serve::Options options;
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
    bob::serve::Options options;
    options.modulePaths.push_back((tiles.folder / "bin").string());
    workspace.setDefaults(options);
    std::string appPath = (tiles.folder / "app.bob").string();
    workspace.open(appPath, app, 1);
    ASSERT_TRUE(workspace.diagnostics(appPath).empty());

    // An importer of a module with no interface anywhere yet: opening the module is what it was missing.
    std::string loosePath = (tiles.folder / "loose" / "app.bob").string();
    bob::serve::Options none;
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
    std::vector<bob::serve::Problem> problems = workspace.diagnostics(appPath);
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
    bob::serve::Options options;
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
    bob::serve::Options result = bob::serve::optionsFrom(options, bob::serve::Options{});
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
                if (std::optional<bob::serve::Hover> hover = workspace.hover(path, position)) {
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
