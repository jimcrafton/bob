#include "bob/tooling/workspace.h"
#include "referenceFixtures.h"
#include "toolingFixtures.h"
#include "workspaceImpl.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

// Workspace::prepareRename and rename (docs/tooling.md, "Rename").
namespace {

using namespace fixtures;
using bob::tooling::FileEdits;
using bob::tooling::Position;
using bob::tooling::PrepareRename;
using bob::tooling::Rename;
using bob::tooling::Severity;
using bob::tooling::TextEdit;
using bob::tooling::UseIndex;
using bob::tooling::WorkspaceInternals;

using Texts = std::map<std::string, std::string>;

std::string stemOf(const std::string& path)
{
    return std::filesystem::path(path).stem().string();
}

Position positionIn(const std::string& text, size_t offset)
{
    return positionOf(text.substr(0, offset) + "\x01", "\x01");
}

std::string applied(const std::string& text, const std::vector<TextEdit>& edits)
{
    std::string result = text;
    for (auto edit = edits.rbegin(); edit != edits.rend(); ++edit) {
        result.replace(edit->range.offset, edit->range.endOffset - edit->range.offset, edit->newText);
    }
    return result;
}

// Where `offset` is after the edits; what stood at an insertion is behind it.
size_t shifted(size_t offset, const std::vector<TextEdit>& edits)
{
    size_t result = offset;
    for (const TextEdit& edit : edits) {
        if (edit.range.endOffset <= offset) {
            result += edit.newText.size() - (edit.range.endOffset - edit.range.offset);
        }
    }
    return result;
}

std::multiset<std::string> problemsIn(Workspace& workspace)
{
    std::multiset<std::string> result;
    for (const std::string& path : workspace.openPaths()) {
        for (const auto& problem : workspace.diagnostics(path)) {
            result.insert(stemOf(path) + " " + problem.code);
        }
    }
    return result;
}

using Place = std::tuple<std::string, size_t, int, size_t>;   // document, offset, kind, parts

// Renames, opens the edited texts afresh, and compares what `references` says there with what it said here.
// Returns the texts after.
Texts prove(const Texts& texts, const std::string& name, size_t offset, const std::string& newName)
{
    SCOPED_TRACE(name + ": " + texts.at(name).substr(offset, 12) + " -> " + newName);
    Workspace workspace;
    for (const auto& [document, text] : texts) {
        workspace.open(at(document), text, 7);
    }
    const Position position = positionIn(texts.at(name), offset);
    const References before = workspace.references(at(name), position, true);
    const Rename rename = workspace.rename(at(name), position, newName);
    if (rename.refusal) {
        ADD_FAILURE() << rename.refusal->code << ": " << rename.refusal->message;
        return texts;
    }
    EXPECT_FALSE(rename.files.empty());
    Texts after = texts;
    std::map<std::string, std::vector<TextEdit>> edits;
    for (const FileEdits& file : rename.files) {
        const std::string document = stemOf(file.path);
        EXPECT_EQ(file.version, 7);
        EXPECT_FALSE(file.edits.empty());
        for (size_t i = 1; i < file.edits.size(); ++i) {
            EXPECT_LE(file.edits[i - 1].range.endOffset, file.edits[i].range.offset);
        }
        edits[document] = file.edits;
        after[document] = applied(texts.at(document), file.edits);
    }
    Workspace fresh;
    for (const auto& [document, text] : after) {
        fresh.open(at(document), text, 1);
    }
    EXPECT_EQ(problemsIn(fresh), problemsIn(workspace));

    // A parameter that got a name of its own is where that name is, not at the label.
    std::multiset<Place> expected;
    size_t asked = shifted(offset, edits[name]);
    for (const Reference& reference : before.references) {
        const std::string document = stemOf(reference.location.path);
        size_t place = shifted(reference.location.range.offset, edits[document]);
        for (const TextEdit& edit : edits[document]) {
            const std::string inserted = newName + ": ";
            const size_t open = texts.at(document).find('(', reference.location.range.endOffset);
            if (edit.range.offset == edit.range.endOffset && edit.newText == inserted && reference.parts.size() == 1 && edit.range.offset == open + 1 &&
                reference.location.range.endOffset + 2 == open) {
                place = shifted(open + 1, edits[document]) - inserted.size();
                if (document == name && reference.location.range.offset == offset) {
                    asked = place;
                }
            }
        }
        expected.insert({document, place, static_cast<int>(reference.kind), reference.parts.size()});
    }
    std::multiset<Place> found;
    for (const Reference& reference : fresh.references(at(name), positionIn(after.at(name), asked), true).references) {
        const std::string document = stemOf(reference.location.path);
        found.insert({document, reference.location.range.offset, static_cast<int>(reference.kind), reference.parts.size()});
    }
    EXPECT_EQ(found, expected);
    return after;
}

Texts three()
{
    return Three().texts;
}

Texts proveWord(const std::string& name, const std::string& word, const std::string& newName, int nth = 0)
{
    const Texts texts = three();
    size_t offset = texts.at(name).find(word);
    for (int i = 0; i < nth; ++i) {
        offset = texts.at(name).find(word, offset + 1);
    }
    const Texts after = prove(texts, name, offset, newName);
    // Names in comments and strings are nobody's.
    EXPECT_NE(after.at("app").find("# total draw: count LIMIT Shape"), std::string::npos);
    EXPECT_NE(after.at("app").find("\"draw: count LIMIT Shape \\("), std::string::npos);
    return after;
}

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

TEST(Rename, Locals)
{
    EXPECT_TRUE(has(proveWord("app", "total :=", "sum").at("app"), "items do: { [other] if other count > LIMIT { sum := 0; } };\n        return sum;"));
    EXPECT_TRUE(has(proveWord("app", "each]", "one").at("app"), "[one] total := total + one count;"));
    EXPECT_TRUE(has(proveWord("app", "n in", "number").at("app"), "for number in row { shape draw: number; }"));
    // The same name in two blocks: two variables.
    EXPECT_TRUE(has(proveWord("app", "each]", "other").at("app"), "[other] total := total + other count; };\n        items do: { [other]"));
}

TEST(Rename, Parameters)
{
    EXPECT_TRUE(has(proveWord("app", "items:", "list").at("app"), "total: (list: Shapes)"));
    // Named by its label, it gets a name of its own and the message keeps its.
    const Texts after = proveWord("shapes", "from) /", "start");
    EXPECT_TRUE(has(after.at("shapes"), "msg from: (start: int32) to: (last: int32) step: (by: int32) -> int32 { return (last - start) / by; }"));
    EXPECT_TRUE(has(after.at("app"), "shape from: 1 to: 9 step: 2"));
}

TEST(Rename, AFieldAndItsAccessors)
{
    for (const auto& [name, word] : std::vector<std::pair<std::string, std::string>>{
             {"shapes", "count ->"}, {"shapes", "count := (n"}, {"shapes", "count: int32"}, {"marks", "count ->"}, {"app", "count := 4"}, {"app", "count + LIMIT"}}) {
        const Texts after = proveWord(name, word, "size");
        EXPECT_TRUE(has(after.at("shapes"), "msg size -> int32;\n            msg size := (n: int32);"));
        EXPECT_TRUE(has(after.at("shapes"), "public { size: int32 := 0;"));
        EXPECT_TRUE(has(after.at("shapes"), "size := size + 1;"));
        EXPECT_TRUE(has(after.at("marks"), "msg size := (n: int32) { hits := n; }"));
        EXPECT_TRUE(has(after.at("app"), "Shape size: 3 tint:"));
        EXPECT_TRUE(has(after.at("app"), "shape size := shape size + LIMIT;"));
    }
    proveWord("shapes", "tint", "shade");
    proveWord("shapes", "port", "number");
    proveWord("marks", "hits", "strikes");
    proveWord("app", "corner", "place");
    proveWord("app", "x;", "across");
}

TEST(Rename, AMessageAndItsFamily)
{
    for (const auto& [name, word] : std::vector<std::pair<std::string, std::string>>{
             {"shapes", "draw:"}, {"shapes", "draw: depth) * 2"}, {"marks", "draw:"}, {"app", "draw: LIMIT)"}, {"app", "draw: 1"}}) {
        const Texts after = proveWord(name, word, "paint:");
        EXPECT_FALSE(has(after.at("shapes"), "draw:"));
        EXPECT_FALSE(has(after.at("marks"), "draw:"));
        EXPECT_TRUE(has(after.at("app"), "\\(counted paint: LIMIT)"));
    }
    proveWord("shapes", "label", "caption");
    proveWord("app", "total:", "sum:");
    proveWord("marks", "area", "surface");
    proveWord("marks", "area", "squared", 1);
    EXPECT_TRUE(has(proveWord("shapes", "unit ->", "single").at("app"), "Shape single count"));
}

TEST(Rename, OverridesInOtherModules)
{
    Texts texts;
    texts["shapes"] = "module shapes, 1.0.0\n{\n    interface {\n        @[open] class View { @[open] msg draw: (n: int32) -> int32 { return n; } }\n    }\n}\n";
    texts["app"] = "program app, 1.0.0\nimport shapes, 1.0;\n{\n"
                   "    class Dial inherits View { @[override] msg draw: (n: int32) -> int32 { return super draw: n; } }\n"
                   "    msg main: (args: array) -> int32 { d: Dial; return d draw: 1; }\n}\n";
    for (const char* document : {"shapes", "app"}) {
        const Texts after = prove(texts, document, texts.at(document).find("draw:"), "paint:");
        EXPECT_FALSE(has(after.at("shapes"), "draw:"));
        EXPECT_FALSE(has(after.at("app"), "draw:"));
    }
}

TEST(Rename, KeywordMessages)
{
    Texts after = proveWord("shapes", "from: (int32)", "start:end:every:");
    EXPECT_TRUE(has(after.at("shapes"), "msg start: (from: int32) end: (last: int32) every: (by: int32) -> int32 { return (last - from) / by; }"));
    EXPECT_TRUE(has(after.at("app"), "shape start: 1 end: 9 every: 2"));
    // From its last part, and only one of them changed.
    after = proveWord("app", "step: 2", "from:upTo:step:");
    EXPECT_TRUE(has(after.at("shapes"), "msg from: (int32) upTo: (last: int32) step: (by: int32)"));
}

TEST(Rename, Types)
{
    const Texts after = proveWord("shapes", "Shape implements", "Figure");
    EXPECT_TRUE(has(after.at("shapes"), "type Shapes := array of: Figure;"));
    EXPECT_TRUE(has(after.at("shapes"), "next: Figure?;"));
    EXPECT_TRUE(has(after.at("marks"), "extends Figure {"));
    EXPECT_TRUE(has(after.at("app"), "list: array of: Figure := [shape, Tile count: 2];"));
    const Texts socket = proveWord("app", "Socket }", "Plug");
    EXPECT_TRUE(has(socket.at("app"), "use shapes.net { Plug };"));
    EXPECT_TRUE(has(socket.at("app"), "other: shapes.net.Plug := s;"));
    EXPECT_TRUE(has(socket.at("shapes"), "class Plug {"));
    proveWord("shapes", "Shapes", "Figures");
    proveWord("shapes", "Counted", "Countable");
    proveWord("app", "Color", "Hue");
    proveWord("app", "Point", "Spot");
    proveWord("app", "Token", "Symbol");
    proveWord("shapes", "Weekend", "Rest");
}

TEST(Rename, ATypeInACast)
{
    const std::string text = "program casts, 1.0.0\n{\n    record Part { n: int32; }\n    record Whole { first: Part; }\n    class Holder { }\n"
                             "    msg main: (args: array) -> int32 {\n        w := Whole first: (Part n: 3);\n        h: Holder;\n"
                             "        p: pointer to: Part := unsafe (w address asPointer: Part);\n"
                             "        return if h class = Holder class { (unsafe (p contents)).n } else { Part meta size asInt32 };\n    }\n}\n";
    Workspace workspace;
    workspace.open(at("casts"), text, 1);
    for (const auto& problem : workspace.diagnostics(at("casts"))) {
        ADD_FAILURE() << problem.range.start.line << " " << problem.message;
    }
    const Texts after = prove({{"casts", text}}, "casts", text.find("Part"), "Piece");
    EXPECT_FALSE(has(after.at("casts"), "Part"));
}

TEST(Rename, EnumMembersAndConstants)
{
    EXPECT_TRUE(has(proveWord("app", "green", "lime").at("shapes"), "type Weekend := Color lime to: Color blue;"));
    EXPECT_TRUE(has(proveWord("shapes", "number", "amount").at("app"), "Token amount: 5;\n        if (t is: Token open) or (t amount ifNil: 0) = 5"));
    EXPECT_TRUE(has(proveWord("app", "LIMIT {", "MAXIMUM").at("shapes"), "@[constant] MAXIMUM := 10;"));
    proveWord("app", "ORIGIN", "ZERO");
}

TEST(Rename, ThreadLocals)
{
    const Texts texts{{"app", "program app, 1.0.0\n{\n    @[threadLocal] hits := 1;\n    namespace deep { @[threadLocal] level: int32; }\n"
                              "    msg main: (args: array) -> int32 { hits := hits + deep.level; return hits; }\n}\n"}};
    EXPECT_TRUE(has(prove(texts, "app", texts.at("app").find("hits"), "count").at("app"), "count := count + deep.level; return count;"));
    EXPECT_TRUE(has(prove(texts, "app", texts.at("app").find("deep.level") + 5, "depth").at("app"), "namespace deep { @[threadLocal] depth: int32; }"));
}

TEST(Rename, Executors)
{
    const Texts texts{{"app", "program app, 1.0.0\n{\n    @[executor] ui;\n    namespace deep { @[executor] files; }\n"
                              "    @[runsOn: ui, async] msg a { }\n    @[runsOn: deep.files, async] msg b { }\n"
                              "    msg main -> int32 { ui run: { async self a; }; deep.files stop; return 0; }\n}\n"}};
    const std::string screen = prove(texts, "app", texts.at("app").find("ui;"), "screen").at("app");
    EXPECT_TRUE(has(screen, "@[executor] screen;"));
    EXPECT_TRUE(has(screen, "@[runsOn: screen, async]"));
    EXPECT_TRUE(has(screen, "screen run: {"));
    const std::string disk = prove(texts, "app", texts.at("app").find("deep.files stop") + 5, "disk").at("app");
    EXPECT_TRUE(has(disk, "namespace deep { @[executor] disk; }"));
    EXPECT_TRUE(has(disk, "@[runsOn: deep.disk, async]"));
}

TEST(Rename, ToTheSameNameChangesNothing)
{
    Three open;
    const Rename rename = open.workspace.rename(at("shapes"), positionOf(kShapes, "draw:"), "draw:");
    EXPECT_FALSE(rename.refusal);
    EXPECT_TRUE(rename.files.empty());
}

TEST(Rename, PrepareGivesTheNameAndItsPiece)
{
    Three open;
    const auto ask = [&](const std::string& name, const std::string& word, int nth = 0) {
        const PrepareRename answer = open.workspace.prepareRename(at(name), positionOf(open.texts.at(name), word, nth));
        if (answer.refusal || !answer.target) {
            return answer.refusal ? answer.refusal->code : std::string("nothing");
        }
        const Range& range = answer.target->range;
        return open.texts.at(name).substr(range.offset, range.endOffset - range.offset) + " " + answer.target->placeholder;
    };
    EXPECT_EQ(ask("app", "to: 9"), "to: from:to:step:");
    EXPECT_EQ(ask("shapes", "count := (n"), "count count");
    EXPECT_EQ(ask("app", "Socket }"), "Socket Socket");
    EXPECT_EQ(ask("app", "each count"), "each each");
    EXPECT_EQ(ask("app", "LIMIT Shape"), "rename.inText");
    EXPECT_EQ(ask("app", "LIMIT Shape \\("), "rename.inText");
    EXPECT_EQ(ask("app", "return total"), "rename.keyword");
    EXPECT_EQ(ask("app", "ifNil:"), "rename.builtIn");
    EXPECT_EQ(ask("app", "int32"), "rename.builtIn");
    EXPECT_EQ(ask("app", "shapes, 1.0"), "rename.builtIn");
    EXPECT_EQ(ask("app", "    record"), "rename.nothing");
    EXPECT_EQ(ask("app", "main:"), "rename.special");
    EXPECT_EQ(ask("shapes", "do:"), "rename.implicitUse");
    EXPECT_FALSE(open.workspace.prepareRename(at("app"), {900, 1}).target);
    EXPECT_THROW(open.workspace.prepareRename(at("other"), {1, 1}), std::out_of_range);
    EXPECT_THROW(open.workspace.rename(at("other"), {1, 1}, "x"), std::out_of_range);
}

// `code document:line text` of a refusal, its text being what the location covers.
std::string refusal(const Texts& texts, const std::string& name, const std::string& word, const std::string& newName, int nth = 0)
{
    Workspace workspace;
    for (const auto& [document, text] : texts) {
        workspace.open(at(document), text, 1);
    }
    const Rename rename = workspace.rename(at(name), positionOf(texts.at(name), word, nth), newName);
    if (!rename.refusal) {
        return "renamed";
    }
    EXPECT_TRUE(rename.files.empty());
    EXPECT_FALSE(rename.refusal->message.empty());
    std::string result = rename.refusal->code;
    if (rename.refusal->location) {
        const Range& range = rename.refusal->location->range;
        const std::string document = stemOf(rename.refusal->location->path);
        result += " " + document + ":" + std::to_string(range.start.line) + " " + texts.at(document).substr(range.offset, range.endOffset - range.offset);
    }
    return result;
}

TEST(Rename, RefusesWhatIsNoName)
{
    const Texts texts = three();
    for (const char* bad : {"", " ", "a b", "2x", "x-y", "return", "self", "nil", "count:", "_", "\"x\"", "x ", " x", "#x", "é"}) {
        EXPECT_EQ(refusal(texts, "app", "each]", bad), "rename.invalidName") << bad;
    }
    for (const char* bad : {"", "paint", "paint:x", ":", "if:", "2:", "paint :", "paint: "}) {
        EXPECT_EQ(refusal(texts, "shapes", "draw:", bad), "rename.invalidName") << bad;
    }
    EXPECT_EQ(refusal(texts, "shapes", "Shape implements", "figure"), "rename.invalidName");
    EXPECT_EQ(refusal(texts, "shapes", "draw:", "paint:on:"), "rename.keywordCount");
    EXPECT_EQ(refusal(texts, "shapes", "from: (", "from:to:"), "rename.keywordCount");
    EXPECT_EQ(refusal(texts, "shapes", "label", "init"), "rename.special");
    EXPECT_EQ(refusal(texts, "shapes", "label", "copy"), "rename.special");
}

TEST(Rename, ClassSideFamilies)
{
    const Texts texts{{"pets", "program pets, 1.0.0\n{\n"
                               "    class Animal { @[static] msg kind -> int32 { return 1; } @[static] msg size -> int32 { return self kind; } }\n"
                               "    class Dog inherits Animal { @[static, override] msg kind -> int32 { return super kind; } @[static] msg own -> int32 { return 2; } }\n"
                               "    msg main: (args: array) -> int32 { return Dog kind + Dog own; }\n}\n"}};
    const std::string& text = texts.at("pets");
    const Texts after = prove(texts, "pets", text.find("kind"), "sort");
    EXPECT_FALSE(has(after.at("pets"), "kind"));
    const Texts values{{"pets", "program pets, 1.0.0\n{\n"
                                "    class Animal { public { size: int32; } @[static] msg kind -> int32 { return 1; } }\n"
                                "    msg main: (args: array) -> int32 { c: Class of: Animal := Animal; a := c size: 3; return c kind + a size; }\n}\n"}};
    const std::string& valueText = values.at("pets");
    EXPECT_FALSE(has(prove(values, "pets", valueText.find("Animal"), "Pet").at("pets"), "Animal"));
    EXPECT_FALSE(has(prove(values, "pets", valueText.find("kind"), "sort").at("pets"), "kind"));
    EXPECT_FALSE(has(prove(values, "pets", valueText.find("size"), "weight").at("pets"), "size"));
    // It would turn into an override of Animal's.
    EXPECT_EQ(refusal(texts, "pets", "own", "size"), "rename.collision pets:3 size");
    EXPECT_EQ(refusal(texts, "pets", "size", "own"), "rename.collision pets:4 own");
}

TEST(Rename, RefusesCollisions)
{
    const Texts texts = three();
    EXPECT_EQ(refusal(texts, "app", "items:", "total"), "rename.collision app:9 total");
    EXPECT_EQ(refusal(texts, "app", "total :=", "items"), "rename.collision app:7 items");
    EXPECT_EQ(refusal(texts, "app", "total :=", "each"), "rename.collision app:10 each");   // it would be hidden in the block
    EXPECT_EQ(refusal(texts, "app", "each]", "total"), "rename.collision app:9 total");
    EXPECT_EQ(refusal(texts, "app", "corner", "corner2"), "renamed");
    // Up, down and across the family's hierarchy.
    EXPECT_EQ(refusal(texts, "shapes", "twice", "label"), "rename.collision shapes:13 label");
    EXPECT_EQ(refusal(texts, "shapes", "label", "twice"), "rename.collision shapes:19 twice");
    EXPECT_EQ(refusal(texts, "shapes", "label", "count"), "rename.collision shapes:10 count");
    EXPECT_EQ(refusal(texts, "shapes", "count ->", "tint"), "rename.collision shapes:16 tint");
    EXPECT_EQ(refusal(texts, "shapes", "tint", "count"), "rename.collision shapes:16 count");
    EXPECT_EQ(refusal(texts, "app", "x;", "y"), "rename.collision shapes:4 y");
    EXPECT_EQ(refusal(texts, "shapes", "red", "blue"), "rename.collision shapes:5 blue");
    EXPECT_EQ(refusal(texts, "shapes", "LIMIT", "ORIGIN"), "rename.collision shapes:8 ORIGIN");
    EXPECT_EQ(refusal(texts, "shapes", "Square", "Row"), "rename.collision shapes:29 Row");
    EXPECT_EQ(refusal(texts, "shapes", "Square", "Mark"), "rename.collision marks:5 Mark");
    EXPECT_EQ(refusal(texts, "shapes", "Point", "Box"), "rename.collision app:6 Box");
    EXPECT_EQ(refusal(texts, "app", "pick:", "total:"), "rename.collision app:7 total:");
}

TEST(Rename, RefusesWhatWouldChangeAMeaning)
{
    const std::string text = "program meaning, 1.0.0\n{\n    class Tally {\n        public { count: int32 := 0; }\n"
                             "        msg add: (n: int32) -> int32 {\n            next := count + n;\n            count := next;\n            return next;\n        }\n    }\n"
                             "    msg main: (args: array) -> int32 { return Tally new add: 1; }\n}\n";
    const Texts texts{{"meaning", text}};
    // The field would be hidden where the message reads it.
    EXPECT_EQ(refusal(texts, "meaning", "next", "count"), "rename.collision meaning:4 count");
    EXPECT_EQ(refusal(texts, "meaning", "n: int32) ->", "count"), "rename.collision meaning:4 count");
    // It would take part in what bob does with the name.
    EXPECT_EQ(refusal(texts, "meaning", "count", "next"), "rename.collision meaning:6 next");
}

TEST(Rename, RefusesWithASyntaxError)
{
    Texts texts = three();
    texts["marks"] += "(";
    EXPECT_EQ(refusal(texts, "shapes", "draw:", "paint:").substr(0, 24), "rename.syntaxError marks");
    EXPECT_EQ(refusal(texts, "marks", "draw:", "paint:").substr(0, 24), "rename.syntaxError marks");
    EXPECT_EQ(refusal(texts, "app", "pick:", "choose:"), "renamed");   // nothing in marks can use it
}

TEST(Rename, RefusesWhatAnImportCycleHides)
{
    const Texts texts{{"one", "module one, 1.0.0\nimport two, 1.0.0;\n{\n    interface { class A { } }\n}\n"},
                      {"two", "module two, 1.0.0\nimport one, 1.0.0;\n{\n    interface { class B inherits one.A { } }\n}\n"}};
    EXPECT_EQ(refusal(texts, "one", "A {", "Z"), "rename.notAnalyzed two:2 one");
}

TEST(Rename, RefusesWhatBobNames)
{
    const std::string text = "program special, 1.0.0\n{\n    class Thing {\n        private { n: int32 := 0; }\n        msg init { n := 1; }\n        msg destroy { n := 0; }\n    }\n"
                             "    @[extern: \"C\"] unsafe msg abs: (n: int32) -> int32;\n    @[extern: \"C\", symbol: \"labs\"] unsafe msg longAbs: (n: int32) -> int32;\n"
                             "    msg main: (args: array) -> int32 { t: Thing; return unsafe (self abs: 1) - unsafe (self longAbs: 1); }\n}\n";
    const Texts texts{{"special", text}};
    Workspace workspace;
    workspace.open(at("special"), text, 1);
    for (const auto& problem : workspace.diagnostics(at("special"))) {
        EXPECT_NE(problem.severity, Severity::error) << problem.message;
    }
    EXPECT_EQ(refusal(texts, "special", "init", "start"), "rename.special special:5 init");
    EXPECT_EQ(refusal(texts, "special", "destroy", "stop"), "rename.special special:6 destroy");
    EXPECT_EQ(refusal(texts, "special", "main:", "run:"), "rename.special special:10 main:");
    EXPECT_EQ(refusal(texts, "special", "abs: 1", "size:"), "rename.special special:8 abs:");
    EXPECT_EQ(refusal(texts, "special", "longAbs:", "size:"), "renamed");
    EXPECT_EQ(refusal(three(), "shapes", "do:", "each:"), "rename.implicitUse app:28 row");
}

TEST(Rename, RefusesWhatIsNotOpenAsSource)
{
    const TilesModule tiles(false);
    const std::string app = "program app, 1.0.0\nimport tiles, 1.0;\n{\n    class Own { public { side: int32 := 1; } }\n"
                            "    msg main: (args: array) -> int32 { t: Tile; own: Own; return t area + own side; }\n}\n";
    Workspace workspace;
    bob::tooling::Options folders;
    folders.modulePaths.push_back(tiles.interfacePath.parent_path().string());
    workspace.setDefaults(folders);
    workspace.open(at("app"), app, 1);
    ASSERT_TRUE(workspace.diagnostics(at("app")).empty());
    const PrepareRename answer = workspace.prepareRename(at("app"), positionOf(app, "area"));
    ASSERT_TRUE(answer.refusal);
    EXPECT_EQ(answer.refusal->code, "rename.notSource");
    ASSERT_TRUE(answer.refusal->location);
    EXPECT_EQ(std::filesystem::path(answer.refusal->location->path).filename(), "tiles.bobi");
    EXPECT_TRUE(workspace.rename(at("app"), positionOf(app, "area"), "surface").refusal);
    EXPECT_FALSE(workspace.rename(at("app"), positionOf(app, "side"), "edge").refusal);

    workspace.open(tiles.source.string(), tiles.text, 1);
    const Rename rename = workspace.rename(at("app"), positionOf(app, "area"), "surface");
    EXPECT_FALSE(rename.refusal) << rename.refusal->message;
    EXPECT_EQ(rename.files.size(), 2u);
}

// A checked build is some fifteen times slower: it takes every eighth program.
#ifdef _DEBUG
constexpr bool kAll = false;
#else
constexpr bool kAll = true;
#endif

bool skipped(int file)
{
    return !kAll && file % 8 != 0;
}

// To a name another symbol of the program has: refused, or every use still means what it did.
TEST(Rename, ToNamesThatAreTaken)
{
    int renamed = 0;
    int refused = 0;
    int file = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(BOB_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() != ".bob" || skipped(++file)) {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::stringstream read;
        read << in.rdbuf();
        const Texts texts{{"taken", read.str()}};
        const std::string& text = texts.at("taken");
        Workspace workspace;
        workspace.open(at("taken"), text, 7);
        if (workspace.hasSyntaxError(at("taken"))) {
            continue;
        }
        const UseIndex index = *WorkspaceInternals::of(workspace).document(at("taken")).uses;
        std::vector<std::pair<uint32_t, std::string>> names;
        std::set<uint32_t> done;
        for (const UseIndex::Use& use : index.uses) {
            if (!use.implied && done.insert(use.symbol).second) {
                const PrepareRename prepared = workspace.prepareRename(at("taken"), positionIn(text, use.parts.front().begin));
                if (prepared.target) {
                    names.emplace_back(use.parts.front().begin, prepared.target->placeholder);
                }
            }
        }
        for (size_t i = 0; i < names.size(); i += 3) {
            for (const size_t step : {size_t{1}, size_t{2}, size_t{11}}) {
                const std::string& newName = names[(i + step) % names.size()].second;
                const auto keywords = [](const std::string& name) { return std::count(name.begin(), name.end(), ':'); };
                if (keywords(newName) != keywords(names[i].second) || newName == names[i].second) {
                    continue;
                }
                if (workspace.rename(at("taken"), positionIn(text, names[i].first), newName).refusal) {
                    ++refused;
                    continue;
                }
                ++renamed;
                prove(texts, "taken", names[i].first, newName);
            }
        }
    }
    EXPECT_GT(renamed, kAll ? 100 : 10);
    EXPECT_GT(refused, kAll ? 100 : 10);
}

// Every symbol of every program under tests/programs, to a name nothing has: nothing but a reason of its own stops it,
// and what the texts then say is the same.
TEST(Rename, EverySymbolOfTheTestPrograms)
{
    std::map<std::string, int> refused;
    std::map<std::string, std::string> why;
    int renamed = 0;
    int file = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(BOB_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() != ".bob" || skipped(++file)) {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::stringstream read;
        read << in.rdbuf();
        const std::string text = read.str();
        const std::string path = entry.path().string();
        Workspace workspace;
        workspace.open(path, text, 1);
        bool broken = false;
        for (const auto& problem : workspace.diagnostics(path)) {
            broken = broken || problem.severity == Severity::error;
        }
        if (broken) {
            continue;
        }
        const UseIndex index = *WorkspaceInternals::of(workspace).document(path).uses;
        std::set<uint32_t> done;
        for (const UseIndex::Use& use : index.uses) {
            if (use.implied || !done.insert(use.symbol).second) {
                continue;
            }
            const Position position = positionIn(text, use.parts.front().begin);
            const PrepareRename prepared = workspace.prepareRename(path, position);
            if (prepared.refusal) {
                ++refused[prepared.refusal->code];
                why[prepared.refusal->code] = path + ": " + prepared.refusal->message;
                continue;
            }
            std::string newName;
            for (const char c : prepared.target->placeholder) {
                newName += c == ':' ? "Zq:" : std::string(1, c);
            }
            newName += newName.back() == ':' ? "" : "Zq";
            const Rename rename = workspace.rename(path, position, newName);
            // Reflection and `interruptEntry:` name messages and fields in strings, which nothing touches.
            if (rename.refusal && rename.refusal->code == "rename.changesMeaning" && rename.refusal->location &&
                text[rename.refusal->location->range.offset] == '"') {
                ++refused["in a string"];
                continue;
            }
            if (rename.refusal) {
                const auto line = rename.refusal->location ? rename.refusal->location->range.start.line : 0;
                ADD_FAILURE() << path << ":" << position.line << " " << prepared.target->placeholder << ": " << rename.refusal->code << " " << rename.refusal->message
                              << " (line " << line << ")";
                continue;
            }
            ++renamed;
        }
    }
    EXPECT_GT(renamed, kAll ? 4000 : 300);
    if (kAll) {
        EXPECT_EQ(refused["in a string"], 28);
        EXPECT_EQ(refused["rename.implicitUse"], 12);
        // `requires K { msg hash -> uint64; }`, filled in with types that have it from bob.
        EXPECT_EQ(refused["rename.builtIn"], 3) << why["rename.builtIn"];
    }
    refused.erase("rename.builtIn");
    refused.erase("in a string");
    refused.erase("rename.implicitUse");
    refused.erase("rename.special");
    EXPECT_TRUE(refused.empty()) << (refused.empty() ? "" : refused.begin()->first + " " + why[refused.begin()->first]);
}

}
