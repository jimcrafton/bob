#include "bob/tooling/workspace.h"
#include "referenceFixtures.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

// What tools say about generic blocks, inside them and where they're used (docs/tooling.md, "Generic blocks").
namespace {

using bob::tooling::Workspace;
using namespace fixtures;

const char* const kBoxes = R"bob(module boxes, 1.0.0
{
    interface {
        generic [T: type] {
            requires T { msg rank -> int32; }
            class Pile {
                private { items: array of: T; }
                msg push: (value: T) { items add: value; }
                msg top -> T? {
                    best: T? := nil;
                    for each in items { if each rank > 3 { best := each; } }
                    return best;
                }
                msg other -> Pile { p: Pile; return p; }
            }
        }
        generic [K: type, size: int32] {
            class Slots { public { key: K; } msg room -> int32 { return size; } }
        }
        generic [T: type, R: type] {
            extends array of: T {
                msg map: (change: block { T -> R }) -> array of: R { r: array of: R; for e in self { r add: (change run: e); } return r; }
            }
        }
        generic [T: type] {
            extends array of: T { msg second -> T? { if self count < 2 { return nil; } return self at: 1; } }
        }
    }
}
)bob";

const char* const kUser = R"bob(program user, 1.0.0
import boxes;
{
    record Job { cost: int32; }
    extends Job { msg rank -> int32 { return cost; } }
    msg main: (args: array) -> int32 {
        pile: Pile of: Job;
        pile push: (Job cost: 5);
        best := pile top;
        slots: Slots of: [K: string, size: 4] := (Named key: "a");
        jobs := [Job cost: 1, Job cost: 2];
        costs := jobs map: { [job] return job.cost; };
        names := costs map: { [cost] return cost printString; };
        two := jobs second;
        return slots room + names count asInt32;
    }
    @[alias] type Named := Slots of: [string, 4];
}
)bob";

struct Two {
    std::map<std::string, std::string> texts{{"boxes", kBoxes}, {"user", kUser}};
    Workspace workspace;

    Two()
    {
        for (const auto& [name, text] : texts) {
            workspace.open(at(name), text, 1);
        }
    }

    // Just behind `before`, whose place in the text is the first.
    bob::tooling::Position behind(const std::string& name, const std::string& before)
    {
        const std::string& text = texts[name];
        const size_t offset = text.find(before);
        EXPECT_NE(offset, std::string::npos) << before;
        return positionOf(text.substr(0, offset + before.size()) + "\x01", "\x01");
    }

    std::string hover(const std::string& name, const std::string& before)
    {
        const auto found = workspace.hover(at(name), behind(name, before));
        return found ? found->text : "";
    }

    // `boxes:8`, the line of the definition.
    std::string definition(const std::string& name, const std::string& before)
    {
        const auto found = workspace.definition(at(name), behind(name, before));
        if (found.empty()) {
            return "";
        }
        const std::string& path = found.front().path;
        const size_t slash = path.find_last_of("/\\");
        return path.substr(slash + 1, path.find_last_of('.') - slash - 1) + ":" + std::to_string(found.front().range.start.line);
    }

    // Each use as `file:line`, in order; the same from every one of them.
    std::vector<std::string> references(const std::string& name, const std::string& before)
    {
        std::vector<std::string> lines;
        const auto found = workspace.references(at(name), behind(name, before), true);
        EXPECT_TRUE(found.notAnalyzed.empty() && found.notSearched.empty());
        for (const auto& use : found.references) {
            const std::string& path = use.location.path;
            const size_t slash = path.find_last_of("/\\");
            lines.push_back(path.substr(slash + 1, path.find_last_of('.') - slash - 1) + ":" + std::to_string(use.location.range.start.line));
            EXPECT_EQ(workspace.references(path, use.location.range.start, true).references.size(), found.references.size()) << lines.back();
        }
        std::sort(lines.begin(), lines.end());
        return lines;
    }

    // The texts with the new name, or why not.
    std::string rename(const std::string& name, const std::string& before, const std::string& newName)
    {
        const auto result = workspace.rename(at(name), behind(name, before), newName);
        if (result.refusal) {
            return result.refusal->code + " " + result.refusal->message;
        }
        size_t edits = 0;
        for (const auto& file : result.files) {
            std::string text;
            for (auto& [each, old] : texts) {
                text = at(each) == file.path ? old : text;
            }
            for (auto edit = file.edits.rbegin(); edit != file.edits.rend(); ++edit) {
                text.replace(edit->range.offset, edit->range.endOffset - edit->range.offset, edit->newText);
                ++edits;
            }
            workspace.change(file.path, text, 2);
        }
        for (const auto& [each, text] : texts) {
            for (const auto& problem : fixtures::problemsOf(workspace, at(each))) {
                ADD_FAILURE() << each << ":" << problem.range.start.line << " " << problem.message;
            }
        }
        return std::to_string(edits) + " edits";
    }

    std::map<std::string, std::string> complete(const std::string& name, const std::string& before)
    {
        std::map<std::string, std::string> items;
        for (const auto& item : workspace.complete(at(name), behind(name, before)).items) {
            items[item.name] = item.kind + " " + item.detail;
        }
        return items;
    }
};

using Lines = std::vector<std::string>;

TEST(GenericTools, TheFixtureIsCorrect)
{
    Two two;
    for (const auto& [name, text] : two.texts) {
        for (const auto& problem : fixtures::problemsOf(two.workspace, at(name))) {
            ADD_FAILURE() << name << ":" << problem.range.start.line << " " << problem.code << " " << problem.message;
        }
    }
}

TEST(GenericTools, HoverInsideABlock)
{
    Two two;
    EXPECT_EQ(two.hover("boxes", "class Pi"), "generic class Pile [T: type]");
    EXPECT_EQ(two.hover("boxes", "generic ["), "blank T: type\nrequires msg rank -> int32;");
    EXPECT_EQ(two.hover("boxes", "push: (value: "), "blank T: type\nrequires msg rank -> int32;");
    EXPECT_EQ(two.hover("boxes", "{ items ad"), "-> void\ncontainerAdd");
    EXPECT_EQ(two.hover("boxes", "msg push: (value: T) { it"), "field Pile of: T.items: array of: T");
    EXPECT_EQ(two.hover("boxes", "{ if each ra"), "msg rank -> int32;\nrequired of T");
    EXPECT_EQ(two.hover("boxes", "each rank > 3 { best := ea"), "local each: T");
    EXPECT_EQ(two.hover("boxes", "msg other -> Pi"), "generic class Pile [T: type]");
    EXPECT_EQ(two.hover("boxes", "return si"), "blank size: int32");
    EXPECT_EQ(two.hover("boxes", "(change run: e); } return "), "local r: array of: R");
}

TEST(GenericTools, ExecutorsInABlock)
{
    Two two;
    two.texts = {{"panes", "module panes, 1.0.0\n{\n    interface {\n        @[executor] ui;\n        generic [T: type] {\n"
                           "            @[runsOn: ui] class Pane { public { v: T; } @[async] msg paint { } }\n        }\n    }\n}\n"},
                 {"wall", "program wall\nimport panes;\n{\n    msg f: (p: Pane of: int64) { async p paint; }\n"
                          "    @[runsOn: panes.ui] msg g { }\n    msg main -> int32 { return 0; }\n}\n"}};
    for (const auto& [name, text] : two.texts) {
        two.workspace.open(at(name), text, 1);
    }
    EXPECT_EQ(two.hover("panes", "class Pa"), "generic class Pane [T: type]\nruns on ui");
    EXPECT_EQ(two.hover("wall", "(p: Pa"), "generic class Pane [T: type]\nruns on ui\nfrom panes");
    EXPECT_EQ(two.definition("panes", "@[runsOn: u"), "panes:4");
    EXPECT_EQ(two.references("panes", "[executor] u"), (Lines{"panes:4", "panes:6", "wall:5"}));
    EXPECT_EQ(two.rename("panes", "[executor] u", "screen"), "3 edits");
}

TEST(GenericTools, RecordsAndEnums)
{
    Two two;
    two.texts = {{"spans", "module spans, 1.0.0\n{\n    interface {\n        generic [T: type] {\n            record Span { from: T; to: T; }\n"
                           "            enum Found { at: T; nothing; }\n            class Log { msg last: (s: Span) -> Found of: T { return Found at: s.to; } }\n"
                           "            extends Span of: T { msg turned -> Span of: T { return Span from: to to: from; } }\n        }\n    }\n}\n"},
                 {"app", "program app\nimport spans;\n{\n    @[alias] type Ints := Span of: int32;\n    @[alias] type Got := Found of: int32;\n"
                         "    msg main -> int32 {\n        s := Ints from: 1 to: 2;\n        t := s turned;\n        g := Got at: t.to;\n        return 0;\n    }\n}\n"}};
    for (const auto& [name, text] : two.texts) {
        two.workspace.open(at(name), text, 1);
    }
    for (const auto& [name, text] : two.texts) {
        for (const auto& problem : fixtures::problemsOf(two.workspace, at(name))) {
            ADD_FAILURE() << name << ":" << problem.range.start.line << " " << problem.message;
        }
    }
    EXPECT_EQ(two.hover("spans", "record Sp"), "generic record Span [T: type]");
    EXPECT_EQ(two.hover("spans", "enum Fo"), "generic enum Found [T: type]");
    EXPECT_EQ(two.hover("spans", "last: (s: Sp"), "generic record Span [T: type]");
    EXPECT_EQ(two.hover("app", "Ints := Sp"), "generic record Span [T: type]\nfrom spans");
    EXPECT_EQ(two.definition("app", "Got := Fo"), "spans:6");
    EXPECT_EQ(two.definition("app", "s tur"), "spans:8");
    EXPECT_EQ(two.definition("app", "at: t.t"), "spans:5");
    EXPECT_EQ(two.references("spans", "record Sp"), (Lines{"app:4", "spans:5", "spans:7", "spans:8", "spans:8", "spans:8"}));
    EXPECT_EQ(two.references("spans", "enum Fo"), (Lines{"app:5", "spans:6", "spans:7", "spans:7"}));
    EXPECT_EQ(two.references("spans", "to: T; }\n            enum Found { a"), (Lines{"app:9", "spans:6", "spans:7"}));
    const auto names = two.complete("app", "t := ");
    EXPECT_EQ(names.at("Span"), "record generic [T: type]");
    EXPECT_EQ(names.at("Found"), "enum generic [T: type]");
    EXPECT_EQ(names.count("Span of: int32") + names.count("Found of: int32"), 0u);
    EXPECT_EQ(two.complete("app", "t := s ").at("turned"), "message Span of: int32>>turned -> Span of: int32");
    const auto types = two.workspace.classes(at("spans"));
    ASSERT_EQ(types.size(), 3u);
    EXPECT_EQ(types[0].kind + " " + types[0].name + " " + types[0].blanks.at(0), "record Span T: type");
    EXPECT_EQ(types[0].fields.at(1).name + " " + types[0].fields.at(1).type.name, "to T");
    EXPECT_EQ(types[1].kind + " " + types[1].name + " " + types[1].blanks.at(0), "enum Found T: type");
    EXPECT_EQ(types[2].messages.at(0).returnType->name, "Found");
    const auto outline = two.workspace.outline(at("spans"));
    EXPECT_EQ(outline.at(0).children.at(0).children.at(0).children.at(1).kind, "enum");
    EXPECT_EQ(two.rename("app", "Ints := Sp", "Range"), "6 edits");
}

TEST(GenericTools, ABlankThatIsAClass)
{
    const char* const text = "program own, 1.0.0\n{\n    class View { public { width: int32; } msg draw { } }\n    class Label inherits View { msg text -> int32 { return 1; } }\n"
                             "    generic [M: type] {\n        requires M: View { msg text -> int32; }\n"
                             "        class Rows { msg of: (m: M) -> int32 { m draw; return m text + m width; } }\n    }\n"
                             "    msg main: (args: array) -> int32 {\n        r: Rows of: Label;\n        l: Label;\n        return r of: l;\n    }\n}\n";
    const auto two = [&] {
        auto made = std::make_unique<Two>();
        made->texts["own"] = text;
        made->workspace.open(at("own"), text, 1);
        return made;
    };
    EXPECT_EQ(two()->hover("own", "requires M: Vi").substr(0, 10), "class View");
    EXPECT_EQ(two()->hover("own", "generic ["), "blank M: type\nrequires a View\nrequires msg text -> int32;");
    EXPECT_EQ(two()->hover("own", "return m te"), "msg text -> int32;\nrequired of M");
    EXPECT_EQ(two()->definition("own", "return m te"), "own:6");
    EXPECT_EQ(two()->definition("own", "{ m dr"), "own:3");
    EXPECT_EQ(two()->references("own", "class Vi"), (Lines{"own:3", "own:4", "own:6"}));
    EXPECT_EQ(two()->references("own", "msg dr"), (Lines{"own:3", "own:7"}));
    EXPECT_EQ(two()->references("own", "msg te"), (Lines{"own:4", "own:6", "own:7"}));
    EXPECT_EQ(two()->references("own", "requires "), (Lines{"own:5", "own:6", "own:7"}));
    EXPECT_EQ(two()->rename("own", "class Vi", "Pane"), "3 edits");
    EXPECT_EQ(two()->rename("own", "msg te", "words"), "3 edits");
    EXPECT_EQ(two()->rename("own", "requires ", "Item"), "3 edits");
    EXPECT_EQ(two()->rename("own", "public { wi", "size"), "2 edits");
    const auto members = two()->complete("own", "{ m ");
    EXPECT_EQ(members.count("draw") + members.count("text"), 2u);
    EXPECT_EQ(two()->complete("own", "return r of: ").count("M"), 0u);
    const auto types = two()->workspace.classes(at("own"));
    EXPECT_TRUE(std::none_of(types.begin(), types.end(), [](const auto& type) { return type.name == "M"; }));
}

// A record's field that meets a requirement has one name with it.
TEST(GenericTools, FieldsThatMeetARequirement)
{
    const char* const text = "program own, 1.0.0\n{\n    record Run { start: int32; }\n"
                             "    generic [T: type] {\n        requires T { msg start -> int32; }\n"
                             "        class Sum { msg of: (v: T) -> int32 { return v start; } }\n    }\n"
                             "    msg main: (args: array) -> int32 {\n        s: Sum of: Run;\n        r := Run start: 1;\n        return (s of: r) - r.start;\n    }\n}\n";
    const auto two = [&] {
        auto made = std::make_unique<Two>();
        made->texts["own"] = text;
        made->workspace.open(at("own"), text, 1);
        return made;
    };
    for (const char* before : {"record Run { st", "msg st", "return v st", "Run st", "r.st"}) {
        EXPECT_EQ(two()->references("own", before), (Lines{"own:10", "own:11", "own:3", "own:5", "own:6"})) << before;
        EXPECT_EQ(two()->rename("own", before, "first"), "5 edits") << before;
    }
    EXPECT_EQ(two()->definition("own", "return v st"), "own:5");
}

// P32-01: `(Span of: int32)` in an expression.
TEST(GenericTools, TypesInExpressions)
{
    Two two;
    two.texts = {{"spans", "module spans, 1.0.0\n{\n    interface {\n        generic [T: type] {\n            record Span { from: T; to: T; }\n"
                           "            class Box { public { v: T; } }\n        }\n        generic [T: type] {\n"
                           "            class Maker { public { seed: T; } msg boxed -> Box of: T { return (Box of: T) v: seed; } }\n        }\n    }\n}\n"},
                 {"app", "program app\nimport spans;\n{\n    record Job { cost: int32; }\n    msg main -> int32 {\n        s := (Span of: Job) from: (Job cost: 1) to: (Job cost: 2);\n"
                         "        o := (Box of: Job?) v: nil;\n        b := ((spans.Maker of: int32) seed: 3) boxed;\n        return b v;\n    }\n}\n"}};
    for (const auto& [name, text] : two.texts) {
        two.workspace.open(at(name), text, 1);
    }
    for (const auto& [name, text] : two.texts) {
        for (const auto& problem : fixtures::problemsOf(two.workspace, at(name))) {
            ADD_FAILURE() << name << ":" << problem.range.start.line << " " << problem.message;
        }
    }
    EXPECT_EQ(two.hover("app", "s := (Sp"), "generic record Span [T: type]\nfrom spans");
    EXPECT_EQ(two.definition("app", "s := (Sp"), "spans:5");
    EXPECT_EQ(two.definition("app", "(Span of: J"), "app:4");
    EXPECT_EQ(two.definition("app", "(Box of: J"), "app:4");
    EXPECT_EQ(two.references("spans", "record Sp"), (Lines{"app:6", "spans:5"}));
    EXPECT_EQ(two.references("spans", "class Bo"), (Lines{"app:7", "spans:6", "spans:9", "spans:9"}));
    EXPECT_EQ(two.references("app", "record Jo"), (Lines{"app:4", "app:6", "app:6", "app:6", "app:7"}));
    EXPECT_EQ(two.references("spans", "class Mak"), (Lines{"app:8", "spans:9"}));
    EXPECT_EQ(two.complete("app", "s := (Span of: ").count("Job"), 1u);
    EXPECT_EQ(two.rename("spans", "class Bo", "Crate"), "4 edits");
}

TEST(GenericTools, HoverAndDefinitionWhereItsUsed)
{
    Two two;
    EXPECT_EQ(two.hover("user", "pile: Pi"), "generic class Pile [T: type]\nfrom boxes");
    EXPECT_EQ(two.definition("user", "pile: Pi"), "boxes:6");
    EXPECT_EQ(two.hover("user", "pile pu").substr(0, 56), "msg Pile of: Job>>push: (value: Job) -> void\nfrom boxes\n");
    EXPECT_EQ(two.definition("user", "pile pu"), "boxes:8");
    EXPECT_EQ(two.definition("user", "jobs ma"), "boxes:22");
    // Two blocks extend `array of: T`.
    EXPECT_EQ(two.definition("user", "jobs sec"), "boxes:26");
    EXPECT_EQ(two.definition("boxes", "{ if each ra"), "boxes:5");
    EXPECT_EQ(two.definition("boxes", "push: (value: "), "boxes:4");
    EXPECT_EQ(two.definition("boxes", "each rank > 3 { be"), "boxes:10");
    EXPECT_EQ(two.definition("user", "{ [job] return job.co"), "user:4");
}

TEST(GenericTools, References)
{
    Two two;
    EXPECT_EQ(two.references("boxes", "class Pi"), (Lines{"boxes:14", "boxes:14", "boxes:6", "user:7"}));
    EXPECT_EQ(two.references("boxes", "msg pu"), (Lines{"boxes:8", "user:8"}));
    EXPECT_EQ(two.references("boxes", "{ it"), (Lines{"boxes:11", "boxes:7", "boxes:8"}));
    // The requirement, and what each type that fills in the blank has for it.
    EXPECT_EQ(two.references("user", "extends Job { msg ra"), (Lines{"boxes:11", "boxes:5", "user:5"}));
    EXPECT_EQ(two.references("user", "Slots of: ["), (Lines{"boxes:17", "boxes:18", "user:10"}));
    EXPECT_EQ(two.references("boxes", "K: type, si"), (Lines{"boxes:17", "boxes:18", "user:10"}));
    EXPECT_EQ(two.references("user", "jobs ma"), (Lines{"boxes:22", "user:12", "user:13"}));
    EXPECT_EQ(two.references("boxes", "for ea"), (Lines{"boxes:11", "boxes:11", "boxes:11"}));
}

TEST(GenericTools, Rename)
{
    EXPECT_EQ(Two().rename("user", "pile: Pi", "Heap"), "4 edits");
    EXPECT_EQ(Two().rename("boxes", "msg pu", "put:"), "2 edits");
    EXPECT_EQ(Two().rename("boxes", "requires T { msg ra", "level"), "3 edits");
    EXPECT_EQ(Two().rename("user", "jobs ma", "collect:"), "3 edits");
    EXPECT_EQ(Two().rename("boxes", "generic [", "Item"), "6 edits");
    EXPECT_EQ(Two().rename("boxes", "K: type, si", "room2"), "3 edits");
    EXPECT_EQ(Two().rename("boxes", "for ea", "it"), "3 edits");
    // Names that are taken, and one that bob has for some type.
    EXPECT_EQ(Two().rename("boxes", "msg pu", "top").substr(0, 18), "rename.invalidName");
    // GN9: a blank's name is a blank's alone.
    EXPECT_EQ(Two().rename("boxes", "generic [", "int32").substr(0, 18), "rename.invalidName");
    EXPECT_EQ(Two().rename("boxes", "generic [", "Pile").substr(0, 21), "rename.changesMeaning");
    EXPECT_EQ(Two().rename("boxes", "K: type, si", "room").substr(0, 16), "rename.collision");
    EXPECT_EQ(Two().rename("boxes", "K: type, si", "key").substr(0, 16), "rename.collision");
    EXPECT_EQ(Two().rename("boxes", "for ea", "T").substr(0, 16), "rename.collision");
    EXPECT_EQ(Two().rename("boxes", "msg to", "T").substr(0, 16), "rename.collision");
    EXPECT_EQ(Two().rename("boxes", "msg to", "other").substr(0, 16), "rename.collision");
    EXPECT_EQ(Two().rename("boxes", "msg sec", "count").substr(0, 16), "rename.collision");
    Two two;
    two.workspace.open(at("own"), "program own, 1.0.0\n{\n    generic [T: type] { requires T { msg printString -> string; } class Show { msg of: (t: T) -> string { return t printString; } } }\n"
                                  "    msg main: (args: array) -> int32 { s: Show of: int32; s of: 1; return 0; }\n}\n", 1);
    const auto refused = two.workspace.prepareRename(at("own"), {3, 45});
    ASSERT_TRUE(refused.refusal);
    EXPECT_EQ(refused.refusal->code, "rename.builtIn") << refused.refusal->message;
}

TEST(GenericTools, Completion)
{
    Two two;
    // On a value of a blank: what the block requires, and nothing else.
    const auto blank = two.complete("boxes", "{ if each ");
    EXPECT_EQ(blank, (std::map<std::string, std::string>{{"rank", "message T>>rank -> int32"}}));
    const auto own = two.complete("boxes", "msg push: (value: T) { items ");
    EXPECT_EQ(own.count("add:"), 1u);
    EXPECT_EQ(own.at("second"), "message array of: T>>second -> T?");
    auto names = two.complete("boxes", "best: T? := nil;\n                    ");
    EXPECT_EQ(names.at("best"), "local T?");
    EXPECT_EQ(names.at("items"), "field array of: T");
    EXPECT_EQ(names.at("T"), "type ");
    EXPECT_EQ(names.at("Pile"), "class generic [T: type]");
    // Of an array, also what generic blocks have for it, sent already or not.
    const auto costs = two.complete("user", "names := costs ");
    EXPECT_EQ(costs.at("map:"), "message array of: int32>>map: -> array of: R");
    EXPECT_EQ(costs.at("second"), "message array of: int32>>second -> T?");
    names = two.complete("user", "two := ");
    EXPECT_EQ(names.at("Slots"), "class generic [K: type, size: int32]");
    EXPECT_EQ(names.count("Pile of: Job"), 0u);
    EXPECT_EQ(names.count("each"), 0u);
    EXPECT_EQ(two.complete("user", "best := pile ").at("top"), "message Pile of: Job>>top -> Job?");
}

TEST(GenericTools, CompletionWhileTyping)
{
    Two two;
    const auto type = [&](const std::string& name, const std::string& after, const std::string& typed) {
        std::string& text = two.texts[name];
        text.insert(text.find(after) + after.size(), typed);
        two.workspace.change(at(name), text, 2);
        EXPECT_TRUE(two.workspace.hasSyntaxError(at(name)));
        return two.complete(name, after + typed);
    };
    const std::map<std::string, std::string> complete = two.texts;
    EXPECT_EQ(type("boxes", "msg push: (value: T) { items add: value;", " x := (value ra"), (std::map<std::string, std::string>{{"rank", "message T>>rank -> int32"}}));
    two.texts = complete;
    two.workspace.change(at("boxes"), two.texts["boxes"], 3);
    EXPECT_EQ(type("user", "two := jobs second;", " x := (costs ma").at("map:"), "message array of: int32>>map: -> array of: R");
}

TEST(GenericTools, OutlineAndClasses)
{
    Two two;
    const auto outline = two.workspace.outline(at("boxes"));
    const auto& items = outline.at(0).children.at(0).children;
    ASSERT_EQ(items.size(), 4u);
    EXPECT_EQ(items[0].kind + items[0].name, "generic[T: type]");
    EXPECT_EQ(items[0].children.at(0).kind + " " + items[0].children.at(0).name, "requires T");
    EXPECT_EQ(items[0].children.at(1).kind + " " + items[0].children.at(1).name, "class Pile");
    EXPECT_EQ(items[2].children.at(0).name, "array of: T");
    const auto types = two.workspace.classes(at("boxes"));
    ASSERT_EQ(types.size(), 2u);
    EXPECT_EQ(types[0].name, "Pile");
    EXPECT_EQ(types[0].blanks, (std::vector<std::string>{"T: type"}));
    ASSERT_EQ(types[0].fields.size(), 1u);
    EXPECT_EQ(types[0].fields[0].type.container, "array");
    EXPECT_EQ(types[0].fields[0].type.value->name + " " + types[0].fields[0].type.value->kind, "T blank");
    EXPECT_EQ(types[0].messages.at(2).returnType->name, "Pile");
    EXPECT_EQ(types[1].blanks, (std::vector<std::string>{"K: type", "size: int32"}));
}

// A block with an error has no meaning to give; its declarations are still found.
TEST(GenericTools, ABrokenBlock)
{
    Two two;
    std::string text = two.texts["boxes"];
    text.replace(text.find("return best;"), 12, "return nope;");
    two.workspace.change(at("boxes"), text, 2);
    ASSERT_EQ(two.workspace.diagnostics(at("boxes")).size(), 1u);
    EXPECT_EQ(two.hover("boxes", "class Pi"), "generic class Pile [T: type]");
    EXPECT_EQ(two.hover("boxes", "msg push: (value: T) { it"), "field Pile of: T.items: array of: T");
    two.workspace.classes(at("boxes"));
    two.workspace.outline(at("boxes"));
}

}
