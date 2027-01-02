#include "interfaceSelection.h"
#include "parser/parser.h"

#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

using bob::sema::InterfaceIndex;
using bob::sema::InterfaceSelection;

namespace {

// Interfaces by module name, as `.bobi` files have them.
class Interfaces {
public:
    explicit Interfaces(std::map<std::string, std::string> bodies) : bodies_(std::move(bodies)) {}

    void change(const std::string& module, const std::string& from, const std::string& to)
    {
        std::string& body = bodies_.at(module);
        const size_t at = body.find(from);
        ASSERT_NE(at, std::string::npos) << from;
        body.replace(at, from.size(), to);
    }

    std::string selected(const std::string& source, std::set<std::string> whole = {}, bool backwards = false) const
    {
        struct Loaded {
            std::string text;
            bob::parser::ParsedUnit parsed;
        };
        std::vector<std::unique_ptr<Loaded>> loaded;
        std::vector<std::unique_ptr<InterfaceIndex>> indexes;
        std::vector<const InterfaceIndex*> all;
        bob::ast::NodeId next = 1;
        bob::DiagnosticEngine diagnostics;
        for (const auto& [name, body] : bodies_) {
            auto one = std::make_unique<Loaded>();
            const bool hasHeader = body.rfind("@[interface", 0) == 0;
            one->text = (hasHeader ? body.substr(0, body.find('\n') + 1) : "@[interface: \"1\"]\n") + "module " + name + ", 1.0.0\n{\n" +
                        (hasHeader ? body.substr(body.find('\n') + 1) : body) + "\n}\n";
            one->parsed = bob::parser::parseSource(one->text, diagnostics, next);
            next += static_cast<bob::ast::NodeId>(one->parsed.arena->size());
            indexes.push_back(std::make_unique<InterfaceIndex>(one->parsed.unit, one->text));
            all.insert(backwards ? all.begin() : all.end(), indexes.back().get());
            loaded.push_back(std::move(one));
        }
        EXPECT_EQ(diagnostics.errorCount(), 0u) << (diagnostics.diagnostics().empty() ? "" : diagnostics.diagnostics().front().message);
        bob::sema::SelectionNames names = bob::sema::namesIn(source);
        names.wholeClasses = std::move(whole);
        return InterfaceSelection(all, names).text();
    }

private:
    std::map<std::string, std::string> bodies_;
};

bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

}

TEST(InterfaceSelection, HasWhatTheSourceNames)
{
    const Interfaces interfaces({{"shapes", "record Point { x: int32; }\nrecord Line { a: shapes.Point; }\nenum Colour : uint8 { red := 0; }\n"
                                            "@[constant] LIMIT := 5;\n@[constant] OTHER := 6;\nmsg area: (of: int32) -> int32;\nmsg length -> int32;"}});
    const std::string selected = interfaces.selected("line: Line; n := LIMIT; shapes area: 3;   # Colour OTHER");
    EXPECT_TRUE(has(selected, "record Line"));
    EXPECT_TRUE(has(selected, "record Point")) << "a field of Line has it";
    EXPECT_TRUE(has(selected, "LIMIT"));
    EXPECT_TRUE(has(selected, "msg area:"));
    EXPECT_FALSE(has(selected, "Colour")) << "only a comment has it";
    EXPECT_FALSE(has(selected, "OTHER"));
    EXPECT_FALSE(has(selected, "length"));
    EXPECT_TRUE(has(interfaces.selected("text := \"\\(OTHER) Colour\";"), "OTHER")) << "code in a string is code";
}

TEST(InterfaceSelection, UnusedMessagesDontChangeIt)
{
    const std::string body = "class View {\n    private { width: int64; }\n    msg draw;\n    msg size -> int64;\n    msg width -> int64;\n    msg hide;\n}";
    for (const std::string& place : {"    msg draw;", "    msg size", "    msg width", "    msg hide;"}) {
        Interfaces interfaces({{"ui", body}});
        const std::string before = interfaces.selected("v: View; v size; v width;");
        EXPECT_TRUE(has(before, "msg size")) << before;
        EXPECT_TRUE(has(before, "width")) << before;
        EXPECT_FALSE(has(before, "draw")) << before;
        interfaces.change("ui", place, "    @[mutating] msg flash: (times: int32) after: (wait: int32);\n" + place);
        EXPECT_EQ(interfaces.selected("v: View; v size; v width;"), before);
        EXPECT_NE(interfaces.selected("v: View; v size; v width; flash after"), before);
    }
    Interfaces interfaces({{"ui", body}});
    const std::string before = interfaces.selected("v: View; v size; v width;");
    interfaces.change("ui", "width: int64;", "width: int64; height: int64;");
    EXPECT_NE(interfaces.selected("v: View; v size; v width;"), before);
}

TEST(InterfaceSelection, AClassThatsOnlyPassedOnIsAName)
{
    const std::string classes = "class Part { private { n: int64; } msg show; }\nclass Box {\n    private { inner: shop.Part; }\n"
                                "    msg put: (part: shop.Part?);\n    msg all: (parts: array of: shop.Part);\n    msg first -> shop.Part;\n}";
    Interfaces interfaces({{"shop", classes}});
    const std::string passed = interfaces.selected("b: Box; b put: nil;");
    EXPECT_TRUE(has(passed, "class Part;")) << passed;
    EXPECT_FALSE(has(passed, "n: int64")) << passed;
    for (const std::string& source : {"b: Box; b all: x;", "b: Box; b first;", "b: Box; p: Part;"}) {
        EXPECT_TRUE(has(interfaces.selected(source), "n: int64")) << source;
    }
    interfaces.change("shop", "n: int64;", "n: int64; m: int64;");
    EXPECT_EQ(interfaces.selected("b: Box; b put: nil;"), passed);
    // A record's size matters to who passes one.
    const Interfaces records({{"shop", "record Part { n: int64; }\nclass Box { msg put: (part: shop.Part); }"}});
    EXPECT_TRUE(has(records.selected("b: Box; b put: x;"), "n: int64"));
}

TEST(InterfaceSelection, ClassesWithSubclassesAreWhole)
{
    Interfaces interfaces({{"base", "@[open] class View { msg draw; msg size -> int64; }\nclass Plain { msg draw; msg size -> int64; }"},
                           {"more", "class Button inherits base.View { @[override] msg draw; msg press; }\nclass Other { msg press; }"}});
    const std::string selected = interfaces.selected("v: View; v size;");
    EXPECT_TRUE(has(selected, "class Button")) << "it may override what's sent: " << selected;
    EXPECT_TRUE(has(selected, "@[override] msg draw")) << selected;
    EXPECT_FALSE(has(selected, "press")) << selected;
    EXPECT_FALSE(has(selected, "class Other")) << selected;
    EXPECT_FALSE(has(interfaces.selected("p: Plain; p size;"), "msg draw"));
    EXPECT_TRUE(has(interfaces.selected("p: Plain; p size;", {"Plain"}), "msg draw"));
}

TEST(InterfaceSelection, ProtocolsBringTheirClasses)
{
    const Interfaces interfaces({{"p", "@[protocol] class Shape { msg area -> int64; }\nclass Square implements p.Shape { msg area -> int64; msg side -> int64; }\n"
                                       "record Point { x: int32; }\nextends p.Point implements p.Shape { msg area -> int64; }"}});
    const std::string selected = interfaces.selected("s: Shape;");
    EXPECT_TRUE(has(selected, "class Square")) << selected;
    EXPECT_TRUE(has(selected, "area"));
    EXPECT_FALSE(has(selected, "side")) << selected;
    EXPECT_TRUE(has(interfaces.selected("q: Point;"), "extends p.Point"));
}

TEST(InterfaceSelection, ExtensionsOfWhatIsUsed)
{
    Interfaces interfaces({{"a", "record Point { x: int32; }"}, {"b", "extends a.Point { msg twice -> int32; msg half -> int32; }\nextends int32 { msg cubed -> int32; }"}});
    EXPECT_TRUE(has(interfaces.selected("p: Point; p twice;"), "msg twice"));
    EXPECT_FALSE(has(interfaces.selected("p: Point; p twice;"), "half"));
    EXPECT_FALSE(has(interfaces.selected("x twice;"), "twice")) << "nothing here is a Point";
    EXPECT_TRUE(has(interfaces.selected("3 cubed"), "msg cubed"));
    EXPECT_FALSE(has(interfaces.selected("3 x"), "cubed"));
}

TEST(InterfaceSelection, GenericBlocksAreWholeWithTheirLine)
{
    const std::string block = "generic [T: type] {\n    class Box { public { held: T?; } msg weigh -> int64 { s: Scale; return s read; } }\n}";
    Interfaces interfaces({{"boxes", "@[interface: \"1\", lines: \"7\"]\n" + block}, {"tools", "class Scale { msg read -> int64; msg clean; }"}});
    const std::string before = interfaces.selected("b: Box of: int32;");
    EXPECT_TRUE(has(before, "return s read")) << before;
    EXPECT_TRUE(has(before, "msg read")) << "the block's code is compiled here: " << before;
    EXPECT_FALSE(has(before, "clean")) << before;
    EXPECT_FALSE(has(interfaces.selected("c := 3;"), "Box"));
    interfaces.change("boxes", "lines: \"7\"", "lines: \"8\"");
    EXPECT_NE(interfaces.selected("b: Box of: int32;"), before);
}

TEST(InterfaceSelection, ANewNameTheSourceHasIsInIt)
{
    Interfaces interfaces({{"a", "record Point { x: int32; }"}, {"b", "record Line { y: int32; }"}});
    const std::string before = interfaces.selected("p: Point;");
    interfaces.change("b", "record Line", "record Extra { z: int32; }\nrecord Line");
    EXPECT_EQ(interfaces.selected("p: Point;"), before);
    interfaces.change("b", "record Extra", "record Point");   // ambiguous now
    EXPECT_NE(interfaces.selected("p: Point;"), before);
}

TEST(InterfaceSelection, TheOrderOfTheModulesDoesntMatter)
{
    const Interfaces interfaces({{"a", "record Point { x: int32; }"}, {"b", "class Box { msg put: (p: a.Point); }"}, {"c", "extends a.Point { msg twice; }"}});
    const std::string source = "b: Box; b put: p; p twice;";
    EXPECT_EQ(interfaces.selected(source), interfaces.selected(source, {}, true));
}
