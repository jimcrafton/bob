#include "analyzer.h"
#include "builtinMessages.h"
#include "core.h"
#include "lint/lint.h"
#include <algorithm>
#include "parser/parser.h"

#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>

namespace {

struct Analyzed {
    std::string source;
    bob::DiagnosticEngine diagnostics;
    bob::parser::ParsedUnit parsed;
    bob::sema::SemanticModel model;

    bool hasCode(const std::string& code) const
    {
        for (const auto& diagnostic : diagnostics.diagnostics()) {
            if (diagnostic.code == code) {
                return true;
            }
        }
        return false;
    }

    std::string text() const
    {
        bob::SourceFile file("test.bob", source);
        return diagnostics.format(file);
    }
};

// Wraps `body` in a program with a `main` and analyzes it.
std::unique_ptr<Analyzed> analyzeMain(const std::string& body, const std::string& extraMessages = "", const std::string& items = "",
                                      const bob::sema::AnalyzeOptions& options = {}, const std::string& header = "")
{
    auto result = std::make_unique<Analyzed>();
    result->source = header + "program p, 1.0.0\n{\n" + items + "\n" + extraMessages +
                     "\nmsg main: (args: array) -> int32 {\n" + body + "\n}\n}\n";
    result->parsed = bob::parser::parseSource(result->source, result->diagnostics);
    EXPECT_EQ(result->diagnostics.errorCount(), 0u) << result->text();
    bob::sema::analyze(result->parsed.unit, result->model, result->diagnostics, options);
    return result;
}

const bob::sema::LocalInfo* localNamed(const Analyzed& analyzed, const std::string& name)
{
    for (const auto& local : analyzed.model.locals) {
        if (local->name == name) {
            return local.get();
        }
    }
    return nullptr;
}

}

// src/core/scalar.bob writes each integer type out in full, so nothing else keeps them alike.
TEST(Core, TypesOfAKindDeclareTheSameMessages)
{
    using namespace bob::sema;
    auto a = analyzeMain("return 0;");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    ASSERT_NE(a->model.core, nullptr);
    const TypeTable& types = a->model.types;
    // The type itself is "Self" here.
    const auto declared = [&](const Type* type) {
        std::set<std::string> out;
        for (const auto& [selector, message] : a->model.core->types[type].methods) {
            const auto name = [&](const Type* each) { return each == type ? std::string("Self") : each->name; };
            std::string line = selector;
            for (const LocalInfo* parameter : message->params) {
                line += " (" + parameter->name + ": " + name(parameter->type) + ")";
            }
            line += " -> " + (selector == "hash" ? message->returnType->name : name(message->returnType)) + " ";
            out.insert(line + (message->intrinsic != nullptr ? message->intrinsic->name : "body"));
        }
        return out;
    };
    std::set<std::string> expected = declared(types.int32());
    EXPECT_EQ(expected.size(), 45u);
    EXPECT_EQ(expected.count("hash -> uint64 int.hash"), 1u);
    EXPECT_EQ(expected.count("+ (other: Self) -> Self int.add"), 1u);
    EXPECT_EQ(expected.count("<= (other: Self) -> bool int.le"), 1u);
    EXPECT_EQ(expected.count("min: (other: Self) -> Self body"), 1u);
    // Each type converts to every number, itself included, so those lines differ in where "Self" is.
    const auto same = [&](const Type* type, std::set<std::string> wanted) {
        std::set<std::string> found = declared(type);
        for (std::set<std::string>* lines : {&found, &wanted}) {
            size_t conversions = 0;
            for (auto line = lines->begin(); line != lines->end();) {
                const bool converts = line->find(" number.convert") != std::string::npos;
                conversions += converts ? 1 : 0;
                line = converts ? lines->erase(line) : std::next(line);
            }
            EXPECT_EQ(conversions, 10u) << type->name;
        }
        EXPECT_EQ(found, wanted) << type->name;
    };
    for (uint32_t bits : {8u, 16u, 32u, 64u}) {
        same(types.integer(bits, true), expected);
    }
    ASSERT_EQ(expected.erase("negated -> Self int.negate"), 1u);
    for (uint32_t bits : {8u, 16u, 32u, 64u}) {
        same(types.integer(bits, false), expected);
    }
    same(types.builtin("real32"), declared(types.builtin("real64")));
    for (const auto& [type, core] : a->model.core->types) {
        for (const auto& [selector, message] : core.methods) {
            if (message->intrinsic != nullptr && std::string(message->intrinsic->name) == "number.convert") {
                std::string named = "as" + message->returnType->name;
                named[2] = static_cast<char>(std::toupper(static_cast<unsigned char>(named[2])));
                named[3] = named[2] == 'U' ? 'I' : named[3];
                EXPECT_EQ(selector, named) << type->name;
            }
        }
    }
}

// One place declares each message: the compiler's own table (builtinMessages.h) has only what the core can't.
TEST(Core, TheBuiltinTableDoesNotRepeatIt)
{
    using namespace bob::sema;
    auto a = analyzeMain("return 0;");
    ASSERT_NE(a->model.core, nullptr);
    EXPECT_EQ(a->model.core->types.size(), 12u);
    for (const auto& [type, core] : a->model.core->types) {
        for (const bool classSide : {false, true}) {
            for (const BuiltinMessage* message : builtinMessagesOf(type, classSide)) {
                EXPECT_EQ(a->model.coreMessage(type, message->selector, classSide), nullptr) << type->name << ' ' << message->selector;
            }
        }
    }
}

// What the model says a type understands, and what each message answers, is what the analyzer does with a send.
TEST(Core, EveryMessageCanBeSent)
{
    using namespace bob::sema;
    const std::string types = "type Meters := int32; type Ratio := real64; type Letter := char; type Flag := bool; type Percent := 0 to: 100;";
    const std::vector<std::string> names{"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "real32", "real64", "bool", "char",
                                         "Meters", "Ratio", "Letter", "Flag", "Percent", "Duration"};
    std::string messages;
    for (const std::string& name : names) {
        messages += "msg of" + name + ": (v: " + name + ") { } ";
    }
    auto declared = analyzeMain("return 0;", "", types + messages);
    ASSERT_EQ(declared->diagnostics.errorCount(), 0u) << declared->text();
    for (const MessageInfo* holder : declared->model.program.messages) {
        if (holder->params.empty() || holder->params[0]->name != "v") {
            continue;
        }
        const Type* type = holder->params[0]->type;
        const std::string name = typeName(type);
        std::string body;
        size_t count = 0;
        for (const MessageInfo* message : declared->model.coreMessagesOf(type, false)) {
            const std::string x = "x" + std::to_string(count++);
            const Type* result = coreResult(type, message);
            // A distinct type's own `value` is its base's bits.
            if (message->selector == "value" && canonical(type)->distinctOf != nullptr) {
                continue;
            }
            std::string argument = message->params.empty() ? "" : message->selector.substr(0, 3) == "sh" ? " 1" : " b";
            const bool steps = message->isMutating;
            body += steps ? x + ": " + name + " := a; " + x + " " + message->selector + argument + "; "
                          : x + " := a " + message->selector + argument + "; y" + x + ": " + typeName(result) + " := " + x + "; ";
        }
        auto sent = analyzeMain("return 0;", "", types + " msg go: (a: " + name + ") with: (b: " + name + ") { " + body + "}");
        EXPECT_EQ(sent->diagnostics.errorCount(), 0u) << name << '\n' << sent->text();
        EXPECT_EQ(count == 0, name == "Flag") << name;
    }
}

// src/core/containers.bob has the sort twice, for `<` and for a block, and nothing else keeps the two alike.
TEST(Core, BothSortsAreAlike)
{
    std::string code;
    std::istringstream lines{std::string(bob::sema::containersSource())};
    for (std::string line; std::getline(lines, line);) {
        code += line.find('#') != std::string::npos ? "" : line + "\n";
    }
    const std::string block = "        generic [T: type] {\n";
    const size_t first = code.find(block + "            requires T", code.find("    implementation {"));
    ASSERT_NE(first, std::string::npos);
    const size_t second = code.find(block, first + 1);
    ASSERT_NE(second, std::string::npos);
    // The first one, as it would be with a block.
    std::string expected = code.substr(first, second - first);
    const std::string element = R"((\(self at: [^()]*\)|\bpivot\b|\bvalue\b))";
    expected = std::regex_replace(expected, std::regex(R"( *requires T [^\n]*\n)"), "");
    expected = std::regex_replace(expected, std::regex(element + " < " + element), "before run: [$1, $2]");
    expected = std::regex_replace(expected, std::regex(R"((msg \w+: [^\n]*?\))( -> [^\n{]*)? \{\n)"), "$1 by: (before: block { T, T -> bool })$2 {\n");
    expected = std::regex_replace(expected, std::regex(R"((self (\w+From|medianOf|pushHeap|popHeap): [^\n]*?)(\]?;)\n)"), "$1 by: before$3\n");
    // Neither parentheses nor spaces matter, nor the braces that close the module.
    const auto plain = [](std::string text) {
        std::erase_if(text, [](char c) { return c == '(' || c == ')' || c == ' ' || c == '\n'; });
        return text.substr(0, text.find_last_not_of('}') + 1);
    };
    EXPECT_EQ(plain(expected), plain(code.substr(second)));
}

TEST(Core, ArraysCanBeSorted)
{
    const std::string items = "class Job { public { rank: int32 := 0; } } record Run { start: int32; }\n"
                              "generic [T: type] { requires T { msg < (other: T) -> bool; } extends array of: T { msg lowest -> T { r := self; r sort; return r at: 0; } } }\n";
    auto good = analyzeMain("a := [3, 1]; a sort; a sort: { [x, y] return x > y; }; jobs: array of: Job; jobs sort: { [x, y] return x rank < y rank; };\n"
                            "runs: array of: Run; runs sort: { [x, y] return x.start < y.start; }; return a lowest;", "", items);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();

    struct Case {
        const char* items;
        const char* body;
        const char* code;
        const char* expected;   // the only error
    };
    const Case cases[] = {
        {"", "jobs: array of: Job; jobs sort;", "sema.genericRequirement", "'sort' needs '<', and 'Job' doesn't have it; 'sort:' takes a block that says which of two goes first"},
        {"", "a := [3, 1]; a sort: { [x, y] return x; };", "sema.typeMismatch", "can't return a value of type 'int32' as 'bool'"},
        {"msg go: (a: array of: int64) { a sort; }", "", "sema.notAssignable", "'sort' changes what it's sent to, but 'a' is a parameter"},
        {"msg go: (a: array of: Job by: [0 to: 3]) { jobs := a; jobs sort; }", "", "sema.genericRequirement", "'sort' needs '<', and 'Job' doesn't have it; 'sort:' takes a block"},
        {"", "runs: slice of: Run; runs sort;", "sema.genericRequirement", "'sort' needs '<', and 'Run' doesn't have it; 'sort:' takes a block"},
        {"msg go: (a: array of: int64 by: [0 to: 3]) { a sort; }", "", "sema.notAssignable", "'sort' changes what it's sent to, but 'a' is a parameter"},
        {"class D { msg f: (s: slice of: int32) { pre { s sort; } } }", "", "sema.contractChanges", "'sort'"},
        {"class D { msg f: (s: slice of: int32) { pre { s swap: 0 with: 1; } } }", "", "sema.contractChanges", "'swap:with:'"},
        {"class Q { @[noalloc] msg quick: (s: array of: string by: [0 to: 3]) { t := s; t sort; } }", "", "sema.noalloc.allocates", "may allocate"},
        // Only the core sees these, or a slice of strings.
        {"", "a := [3, 1]; b := a elements;", "sema.unknownMessage", "doesn't understand 'elements'"},
        {"", "a: array of: int32 by: [0 to: 3]; b := a elements;", "sema.unknownMessage", "doesn't understand 'elements'"},
        {"", "a := [3, 1]; b := a detached;", "sema.unknownMessage", "doesn't understand 'detached'"},
        {"", "s: slice of: string;", "sema.invalidPointee", "not a 'string'"},
        {"generic [T: type] { extends slice of: T { msg twice { } } }", "", "sema.cannotExtend", ""},
        // The core's own code is out of sight, and what's wrong is said at the send.
        {"", "a := [3, 1]; a insertionSortFrom: 0 to: 2;", "sema.unknownMessage", "'array of: int32' doesn't understand 'insertionSortFrom:to:'"},
        {"class Q { private { items: array of: int64; } @[noalloc] msg quick { items sort; } }", "", "sema.noalloc.allocates",
         "'Q quick' is @[noalloc] but may allocate: quick → sort changes a container, which may copy it"},
        {"generic [T: type] { extends array of: T { msg sort { } } }", "", "sema.extensionClash", "'array of: T' already understands 'sort'"},
        {"generic [T: type] { extends array of: T { msg sort: (n: int32) { } } }", "", "sema.extensionClash", "'array of: T' already understands 'sort:'"},
    };
    for (const Case& each : cases) {
        auto bad = analyzeMain(std::string(each.body) + " return 0;", "", items + each.items);
        EXPECT_EQ(bad->diagnostics.errorCount(), 1u) << each.expected << '\n' << bad->text();
        EXPECT_NE(bad->text().find(each.code), std::string::npos) << bad->text();
        EXPECT_NE(bad->text().find(each.expected), std::string::npos) << bad->text();
        EXPECT_EQ(bad->text().find("core."), std::string::npos) << bad->text();
    }
    // In place, so nothing is allocated; and a slice is written through, so it needn't be a variable.
    auto quiet = analyzeMain("few: array of: int32 by: [0 to: 3]; few sort; return 0;", "",
                             items + "enum Day { monday; tuesday; } class Q { private { days: array of: int64 by: Day; }\n"
                                     "@[noalloc] msg quick: (s: slice of: int64) { days sort; s sort; s swap: 0 with: 1; s sort: { [x, y] return x > y; }; }\n"
                                     "msg runs: (s: slice of: Run) { s sort: { [x, y] return x.start < y.start; }; } }\n");
    EXPECT_EQ(quiet->diagnostics.errorCount(), 0u) << quiet->text();
    // A program may have messages called as the core's own are, on arrays too, and `sort` on anything else.
    auto own = analyzeMain("a := [3, 1]; a sort; return (a sortFrom: 1 to: 2 ideal: 3) asInt32;", "",
                           "generic [T: type] { extends array of: T { msg sortFrom: (a: int64) to: (b: int64) ideal: (c: int64) -> int64 { return a + b + c; } } extends dictionary of: T { msg sort { } } }");
    EXPECT_EQ(own->diagnostics.errorCount(), 0u) << own->text();
}

// What the core gives a body stays as harmless as the intrinsic it was: the checks of effects don't look inside.
TEST(Core, BodiesOnlySendIntrinsics)
{
    using namespace bob::sema;
    auto all = analyzeMain("a: int8 := 1; a min: a; a max: a; b: uint64 := 1; b min: b; c: real32 := 1.0; c max: c; done := true; done isFalse; return 0;");
    size_t bodies = 0;
    for (const auto& [id, send] : all->model.sends) {
        if ((id >> 24) == 0xFF) {
            EXPECT_NE(send.core, nullptr);
            EXPECT_NE(send.kind, SendKind::coreCall);
            ++bodies;
        }
    }
    EXPECT_EQ(bodies, 5u) << all->text();
    auto quiet = analyzeMain("return 0;", "",
                             "class C { @[noalloc] msg clamp: (n: int32) -> int32 { pre { check that: (n min: 3) <= 3; } return (n max: 0) min: 9; } }\n"
                             "@[constant] small := (4 min: 2);\n");
    EXPECT_EQ(quiet->diagnostics.errorCount(), 0u) << quiet->text();
}

// The compiler's own conditions around the core: which type a message answers, and who makes a Duration.
TEST(Core, DistinctTypesAndSubranges)
{
    const char* types = "type Meters := int32; type Percent := 0 to: 100;";
    auto fine = analyzeMain("a: Meters := Meters fromValue: 5; b: Meters := a min: a; c: Meters := a abs; d: int32 := a asInt32; e: Percent := 4;"
                            " f: int64 := e max: 7; g: int64 := e asInt64; h: Duration := 5 seconds; return d;", "", types);
    EXPECT_EQ(fine->diagnostics.errorCount(), 0u) << fine->text();
    for (const char* statement : {"a: Meters := Meters fromValue: 5; a seconds;", "e: Percent := 4; e seconds;", "d := 5 seconds; d seconds;"}) {
        auto refused = analyzeMain(std::string(statement) + " return 0;", "", types);
        EXPECT_TRUE(refused->hasCode("sema.unknownMessage")) << statement << "\n" << refused->text();
    }
}

TEST(Core, OperatorsComeFromTheCore)
{
    using namespace bob::sema;
    auto a = analyzeMain("a: Meters := Meters fromValue: 5; q: Percent := 40; b := a + a; c := q + q; d := a < a; e := c shl 1; return 0;", "",
                         "type Meters := int32; type Percent := 0 to: 100;");
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    std::set<std::string> seen;
    for (const auto& [node, send] : a->model.sends) {
        if (send.core != nullptr) {
            EXPECT_EQ(send.target, nullptr);
            seen.insert(send.core->selector + " " + send.core->params[0]->type->name + " -> " + send.resultType->name);
        }
    }
    // A distinct type uses its base's declaration and answers its own type.
    EXPECT_EQ(seen.count("+ int32 -> Meters"), 1u);
    EXPECT_EQ(seen.count("< int32 -> bool"), 1u);
    EXPECT_EQ(seen.size(), 4u);
}

TEST(Core, IsClosed)
{
    auto intrinsic = analyzeMain("return 0;", "", "extends int32 { @[intrinsic: \"int.add\"] msg plus: (n: int32) -> int32; }\n");
    EXPECT_TRUE(intrinsic->hasCode("sema.coreOnly")) << intrinsic->text();
    auto replaced = analyzeMain("return 0;", "", "extends int32 { msg + (n: int32) -> int32 { return n; } }\n");
    EXPECT_TRUE(replaced->hasCode("sema.cannotExtend")) << replaced->text();
    // `msg and (…)` parses, for the core, but a class can't declare it: `a and b` never reaches an object.
    for (const char* word : {"and", "or", "xor", "shl", "shr"}) {
        auto a = analyzeMain("return 0;", "", std::string("class C { msg ") + word + " (o: int32) -> int32 { return o; } }\n");
        EXPECT_TRUE(a->hasCode("sema.reservedSelector")) << word << "\n" << a->text();
    }
}

// Two protocols supplying a default for one selector (proposals-classes.md 1.6): unrelated
// ones clash and the class must choose; a refining protocol's default wins over its base's.
TEST(Semantic, ProtocolDefaultsClashUnlessOneRefinesTheOther)
{
    const char* unrelated = "@[protocol] class A { msg m -> int32 { return 1; } }\n"
                            "@[protocol] class B { msg m -> int32 { return 2; } }\n";
    auto clash = analyzeMain("return 0;", "", std::string(unrelated) + "class C implements A, B { }\n");
    EXPECT_TRUE(clash->hasCode("sema.conflictingDefaults")) << clash->text();
    EXPECT_NE(clash->text().find("'C' gets a default 'm' from both"), std::string::npos) << clash->text();

    auto chosen = analyzeMain("return 0;", "", std::string(unrelated) + "class C implements A, B { @[override] msg m -> int32 { return 3; } }\n");
    EXPECT_EQ(chosen->diagnostics.errorCount(), 0u) << chosen->text();

    auto differentTypes = analyzeMain("return 0;", "",
                                      "@[protocol] class A { msg m -> int32 { return 1; } }\n"
                                      "@[protocol] class B { msg m -> string { return \"two\"; } }\n"
                                      "class C implements A, B { }\n");
    EXPECT_TRUE(differentTypes->hasCode("sema.conflictingDefaults")) << differentTypes->text();

    const char* refined = "@[protocol] class A { msg m -> int32 { return 1; } }\n"
                          "@[protocol] class B inherits A { @[override] msg m -> int32 { return 2; } }\n";
    for (const char* list : {"A, B", "B, A", "B"}) {
        auto specific = analyzeMain("c: C; return c m;", "", std::string(refined) + "class C implements " + list + " { }\n");
        EXPECT_EQ(specific->diagnostics.errorCount(), 0u) << list << "\n" << specific->text();
        const bob::sema::ClassInfo* c = nullptr;
        for (const auto& info : specific->model.classes) {
            if (info->name == "C") {
                c = info.get();
            }
        }
        ASSERT_NE(c, nullptr);
        const bob::sema::MessageInfo* m = c->lookup("m");
        ASSERT_NE(m, nullptr);
        EXPECT_EQ(m->owner->name, "B") << list;
    }
}

TEST(Semantic, UnknownAttributesAreErrors)
{
    auto a = analyzeMain("unsafe { x := 1; } return 0;", "@[inline] msg f -> int32 { return 1; }\n",
                         "@[final] class C { public { @[atomic] n: int64 := 0; } }\n");
    EXPECT_TRUE(a->hasCode("sema.unknownAttribute")) << a->text();
    EXPECT_NE(a->text().find("'@[final]' isn't an attribute bob knows"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'@[inline]' isn't an attribute bob knows"), std::string::npos) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << a->text();
}

TEST(Semantic, CleanProgramRecordsTypes)
{
    auto a = analyzeMain("x := 4;\ny: int64 := 5;\nz := y + x;\nr := 2.5;\nok := x < 3;\nreturn 0;");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(localNamed(*a, "x")->type->name, "int32");
    EXPECT_EQ(localNamed(*a, "y")->type->name, "int64");
    EXPECT_EQ(localNamed(*a, "z")->type->name, "int64");
    EXPECT_EQ(localNamed(*a, "r")->type->name, "real64");
    EXPECT_EQ(localNamed(*a, "ok")->type->name, "bool");
    EXPECT_EQ(a->model.implicitDeclarations.size(), 4u);
}

TEST(Semantic, LiteralTakesTypeFromOtherOperand)
{
    auto a = analyzeMain("big: int64 := 1;\nv := 3000000000 + big;\nreturn 0;");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(localNamed(*a, "v")->type->name, "int64");
}

TEST(Semantic, AndOrXorAreLogicalOrBitwiseByOperands)
{
    auto a = analyzeMain("x := 6;\nm := x and 3;\nk := 5 xor x;\nb := true xor false;\nc := x > 1 and x < 9;\nbad := x and 3 = 0;\nreturn 0;");
    EXPECT_EQ(localNamed(*a, "m")->type->name, "int32");
    EXPECT_EQ(localNamed(*a, "k")->type->name, "int32");
    EXPECT_EQ(localNamed(*a, "b")->type->name, "bool");
    EXPECT_EQ(localNamed(*a, "c")->type->name, "bool");
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text(); // `x and (3 = 0)`: parenthesise the mask
    EXPECT_EQ(a->diagnostics.errorCount(), 1u) << a->text();
}

TEST(Semantic, ImplicitDeclarationCantReadItself)
{
    auto a = analyzeMain("count := count + 1;\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.undeclared")) << a->text();
}

TEST(Semantic, InterpolationTakesPrintableValues)
{
    auto clean = analyzeMain("n := 3;\ns := \"n = \\(n), \\(n > 2) \\('c') \\(\"x\")\";\nreturn 0;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    auto optional = analyzeMain("a := [1, 2];\ns := \"\\(a)\";\nt := \"\\(a at: 0)\";\nreturn 0;");
    EXPECT_TRUE(optional->hasCode("sema.notInterpolatable")) << optional->text();
    auto undeclared = analyzeMain("s := \"\\(missing)\";\nreturn 0;");
    EXPECT_TRUE(undeclared->hasCode("sema.undeclared")) << undeclared->text();
    EXPECT_FALSE(undeclared->hasCode("sema.notInterpolatable")) << undeclared->text();
}

TEST(Semantic, SqrtTakesReals)
{
    auto clean = analyzeMain("x := 2.0 sqrt;\ny: real32 := 4.0;\nz := y sqrt;\nreturn 0;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    auto integer = analyzeMain("n := 4;\nr := n sqrt;\nreturn 0;");
    EXPECT_TRUE(integer->hasCode("sema.typeMismatch")) << integer->text();
    EXPECT_NE(integer->text().find("asReal64"), std::string::npos) << integer->text();
}

TEST(Semantic, VectorRules)
{
    auto clean = analyzeMain("a := real64x2 x: 1.0 y: 2.0;\nb := a * 2.0 + 0.5 * a - a sqrt;\nf := real32x4 all: 1.5;\n"
                             "g := f * 0.5;\nh := (real64x4 low: a high: b) high;\ns: real64 := (a max: b) sum + (a at: 1) + b y;\n"
                             "w := f asReal64x4;\nreturn 0;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    auto mixed = analyzeMain("a := real64x2 all: 1.0;\nb := real64x4 all: 1.0;\nc := a + b;\nreturn 0;");
    EXPECT_TRUE(mixed->hasCode("sema.typeMismatch")) << mixed->text();
    auto narrower = analyzeMain("f := real32x4 all: 1.0;\nx := 2.0;\ng := f * x;\nreturn 0;");
    EXPECT_TRUE(narrower->hasCode("sema.typeMismatch")) << narrower->text();
    auto lane = analyzeMain("a := real64x2 all: 1.0;\nx := a at: 2;\nreturn 0;");
    EXPECT_TRUE(lane->hasCode("sema.literalOutOfRange")) << lane->text();
    auto noZ = analyzeMain("a := real64x2 all: 1.0;\nx := a z;\nreturn 0;");
    EXPECT_TRUE(noZ->hasCode("sema.unknownMessage")) << noZ->text();
    auto constructor = analyzeMain("a := real64x2 x: 1.0 y: 2.0 z: 3.0 w: 4.0;\nreturn 0;");
    EXPECT_TRUE(constructor->hasCode("sema.unknownMessage")) << constructor->text();
    auto compared = analyzeMain("a := real64x2 all: 1.0;\nb := a < a;\nreturn 0;");
    EXPECT_TRUE(compared->hasCode("sema.unknownMessage")) << compared->text();
    auto modulo = analyzeMain("a := real64x2 all: 1.0;\nb := a % a;\nreturn 0;");
    EXPECT_FALSE(modulo->text().empty());
}

TEST(Semantic, NarrowingNeedsExplicitConversion)
{
    auto a = analyzeMain("y := 5;\nx: int8 := y;\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text();
    EXPECT_NE(a->text().find("asInt8"), std::string::npos) << a->text();
}

TEST(Semantic, LiteralOutOfRange)
{
    auto a = analyzeMain("x: int8 := 300;\nu: uint8 := -1;\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.literalOutOfRange")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << a->text();
}

TEST(Semantic, UntypedConstantsAdaptAndCheckTheirValue)
{
    auto a = analyzeMain("b: uint8 := BIG;\nn: uint32 := NEG;\nw: uint32 := TYPED;\nok: uint32 := SMALL;\nreturn 0;", "",
                         "@[constant] BIG := 300;\n@[constant] NEG := -1;\n@[constant] TYPED: int32 := 15;\n@[constant] SMALL := 15;");
    EXPECT_NE(a->text().find("the constant BIG (300) doesn't fit in 'uint8'"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("the constant NEG (-1) doesn't fit in 'uint32'"), std::string::npos) << a->text();
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 3u) << a->text();
}

TEST(Semantic, CFunctionFromItsAddress)
{
    auto a = analyzeMain("bad := Op fromValue: 4096;\n"
                         "f := unsafe (Op fromValue: 4096);\n"
                         "g: Op := f;\n"
                         "return 0;",
                         "", "type Op := cFunction { int32 -> int32 };");
    std::string text = a->text();
    EXPECT_TRUE(a->hasCode("sema.unsafeRequired")) << text;
    EXPECT_NE(text.find("from a number can call any address"), std::string::npos) << text;
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << text;
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << text;
}

TEST(Semantic, OpaqueHandlesAreTheirOwnNeverNullTypes)
{
    auto a = analyzeMain("w := unsafe (Window fromValue: 1);\n"
                         "forged := Window fromValue: 2;\n"
                         "w ifNotNil: { [h]\n"
                         "    d: Device := h;\n"
                         "    n := h + 1;\n"
                         "    k: Window := 0;\n"
                         "};\n"
                         "bare: Window;\n"
                         "return 0;",
                         "", "type Window := opaque;\ntype Device := opaque;\nrecord Slot { owner: Window; }");
    std::string text = a->text();
    EXPECT_TRUE(a->hasCode("sema.unsafeRequired")) << text;
    EXPECT_NE(text.find("making 'Window' from a number can forge a handle"), std::string::npos) << text;
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << text;
    EXPECT_NE(text.find("a record's handle field must be optional: '[Window]?'"), std::string::npos) << text;
    EXPECT_NE(text.find("'bare' is a handle, which is never null"), std::string::npos) << text;
    EXPECT_GE(a->diagnostics.errorCount(), 6u) << text;
}

// P12-19: a handle may name the handle it also stands for (HBRUSH is an HGDIOBJ), gets
// messages through extends, and a C function pointer is called directly in unsafe code.
TEST(Semantic, HandleBasesAndCFunctionCalls)
{
    const char* items = "type HGDIOBJ := opaque;\ntype HBRUSH := opaque inherits HGDIOBJ;\n"
                        "extends HGDIOBJ { msg bits -> uint64 { return self value; } }\n"
                        "@[alias] type Measure := cFunction { [pointer to: uint16]? -> int32 };\n"
                        "@[alias] type Strict := cFunction { pointer to: uint16 -> int32 };\n";
    auto good = analyzeMain("b := unsafe (HBRUSH fromValue: 8);\n"
                            "b ifNotNil: { [h] o: HGDIOBJ := h; n := h bits; };\n"
                            "general: HGDIOBJ? := b;\n"
                            "m: Measure? := nil;\n"
                            "s: string? := nil;\n"
                            "unsafe { m run: \"text\"; m run: s; m run: nil; }\n"
                            "return 0;",
                            "", items);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();

    auto bad = analyzeMain("g := unsafe (HGDIOBJ fromValue: 8);\n"
                           "g ifNotNil: { [h] b: HBRUSH := h; };\n"
                           "m: Measure? := nil;\n"
                           "m run: \"text\";\n"
                           "t: Strict? := nil;\n"
                           "s: string? := nil;\n"
                           "unsafe (t value: s);\n"
                           "return 0;",
                           "", std::string(items) + "record Rec { a: int32; }\ntype Odd := opaque inherits Rec;\ntype Count := [pointer to: int32]? inherits HGDIOBJ;\n");
    std::string text = bad->text();
    EXPECT_NE(text.find("can't initialize a value of type 'HGDIOBJ' as 'HBRUSH'"), std::string::npos) << text;
    EXPECT_NE(text.find("a handle can only inherit another handle, and 'Rec' isn't one"), std::string::npos) << text;
    EXPECT_NE(text.find("only a handle ('opaque') names a base type in a 'type' declaration"), std::string::npos) << text;
    EXPECT_NE(text.find("this parameter is never null, so pass a 'string', not a 'string?'"), std::string::npos) << text;
    EXPECT_TRUE(bad->hasCode("sema.unsafeRequired")) << text;
}

TEST(Semantic, StringsCrossToCOnlyIntoImports)
{
    auto a = analyzeMain("units: [pointer to: uint16]? := nil;\n"
                         "units ifNotNil: { [q] s := string fromUtf16: q; };\n"
                         "return 0;",
                         "@[extern: \"C\", strings: utf16] msg takes: (s: string?) -> int32;\n"
                         "@[extern: \"C\", strings: utf32] msg odd: (s: string) -> int32;\n"
                         "@[strings: utf8] msg plain: (s: string) -> int32 { return 0; }\n"
                         "@[extern: \"C\"] msg gives: (s: string) -> int32 { return 0; }\n"
                         "@[extern: \"C\"] msg answers -> string;");
    std::string text = a->text();
    EXPECT_NE(text.find("'@[strings: …]' takes the encoding C expects: 'utf8' or 'utf16'"), std::string::npos) << text;
    EXPECT_NE(text.find("'@[strings: …]' says how strings reach a C function, so it goes with '@[extern: \"C\"]'"), std::string::npos) << text;
    EXPECT_NE(text.find("only a C function bob calls takes strings"), std::string::npos) << text;
    EXPECT_NE(text.find("a C function returns a C type, not 'string'"), std::string::npos) << text;
    EXPECT_NE(text.find("'string fromUtf16:' reads memory through a pointer"), std::string::npos) << text;
    EXPECT_EQ(a->diagnostics.errorCount(), 5u) << text;
}

TEST(Semantic, Utf16IntoTakesABufferOfUnits)
{
    auto a = analyzeMain("bytes: array of: uint8 by: [0 to: 7];\n"
                         "\"a\" utf16Into: bytes;\n"
                         "grows: array of: uint16;\n"
                         "\"a\" utf16Into: grows;\n"
                         "units: array of: uint16 by: [0 to: 7];\n"
                         "n: int64 := \"a\" utf16Into: units;\n"
                         "return 0;");
    std::string text = a->text();
    EXPECT_NE(text.find("'utf16Into:' writes into a fixed array of uint16"), std::string::npos) << text;
    EXPECT_NE(text.find("not a 'array of: uint16'"), std::string::npos) << text;
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << text;
}

TEST(Semantic, MismatchedSignedness)
{
    auto a = analyzeMain("a: int64 := 1;\nb: uint64 := 2;\nc := a + b;\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text();
}

TEST(Semantic, ConditionMustBeBool)
{
    auto a = analyzeMain("if 1 {\n}\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.conditionNotBool")) << a->text();
}

TEST(Semantic, BreakOutsideLoop)
{
    auto a = analyzeMain("break;\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.jumpOutsideLoop")) << a->text();
}

TEST(Semantic, MissingReturn)
{
    auto a = analyzeMain("x := 1;\nif x > 0 {\n return 1;\n}");
    EXPECT_TRUE(a->hasCode("sema.missingReturn")) << a->text();
    auto ok = analyzeMain("loop {\n}\n");
    EXPECT_FALSE(ok->hasCode("sema.missingReturn")) << ok->text();
}

TEST(Semantic, ParametersAndLoopVariablesAreReadOnly)
{
    auto a = analyzeMain("for i in 1 to: 3 {\n i := 2;\n}\nreturn 0;", "msg f: (n: int32) { n := 1; }");
    EXPECT_TRUE(a->hasCode("sema.assignToReadOnly")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << a->text();
}

TEST(Semantic, RedeclarationInSameScope)
{
    auto a = analyzeMain("x: int32;\nx: int64;\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.redeclared")) << a->text();
}

TEST(Semantic, ShadowingInInnerScopeIsAllowedExplicitly)
{
    auto a = analyzeMain("x := 1;\nif x > 0 {\n x: int64 := 2;\n}\nreturn x;");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
}

TEST(Semantic, StaticMessageCallsAreResolved)
{
    auto a = analyzeMain("return self twice: 21;", "msg twice: (n: int32) -> int32 { return n * 2; }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    bool found = false;
    for (const auto& [id, send] : a->model.sends) {
        if (send.kind == bob::sema::SendKind::staticCall && send.target != nullptr && send.target->selector == "twice:") {
            found = true;
        }
    }
    EXPECT_TRUE(found);
}

TEST(Semantic, UnknownMessageAndField)
{
    auto a = analyzeMain("pt := Point x: 1 y: 2;\nz := pt.z;\nq := self nope;\nreturn 0;", "", "record Point { x: int32; y: int32; }");
    EXPECT_TRUE(a->hasCode("sema.unknownField")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.unknownMessage")) << a->text();
}

TEST(Semantic, RecordConstructorNeedsEveryFieldInOrder)
{
    auto a = analyzeMain("p := Point y: 1 x: 2;\nreturn 0;", "", "record Point { x: int32; y: int32; }");
    EXPECT_TRUE(a->hasCode("sema.unknownMessage")) << a->text();
    EXPECT_NE(a->text().find("Point x:y:"), std::string::npos) << a->text();
}

TEST(Semantic, RecursiveRecordIsRejected)
{
    auto a = analyzeMain("return 0;", "", "record A { b: B; }\nrecord B { a: A; }");
    EXPECT_TRUE(a->hasCode("sema.recursiveRecord")) << a->text();
}

TEST(Semantic, CaseNeedsElseAndDistinctLabels)
{
    auto a = analyzeMain("x := 3;\ncase x of {\n 1: { }\n (0 to: 2): { }\n}\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.caseNotExhaustive")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.overlappingCaseLabels")) << a->text();
}

TEST(Semantic, MainIsRequiredAndUnitMessagesAreTheUnits)
{
    auto result = std::make_unique<Analyzed>();
    result->source = "program p, 1.0.0 {msg helper { } }";
    result->parsed = bob::parser::parseSource(result->source, result->diagnostics);
    bob::sema::analyze(result->parsed.unit, result->model, result->diagnostics);
    EXPECT_TRUE(result->hasCode("sema.noMain")) << result->text();
    EXPECT_EQ(result->diagnostics.errorCount(), 1u) << result->text();
    ASSERT_EQ(result->model.program.messages.size(), 1u);
    EXPECT_EQ(result->model.program.messages[0]->selector, "helper");
}

// D6: a unit's messages sit at unit level, anywhere among its declarations, but not in a namespace.
TEST(Semantic, UnitLevelMessages)
{
    auto a = analyzeMain("return self twice: 21;", "msg twice: (n: int32) -> int32 { return n * 2; }",
                         "class C { msg go -> int32 { return p twice: 1; } }\nmsg later -> int32 { return 1; }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();

    auto spaced = analyzeMain("return 0;", "", "namespace inner { msg hidden { } }");
    EXPECT_TRUE(spaced->hasCode("sema.invalidNamespace")) << spaced->text();
}

TEST(Semantic, UnsupportedFeaturesNameTheirPhase)
{
    auto a = analyzeMain("p: pointer;\nreturn 0;", "", "class Widget { }");
    EXPECT_TRUE(a->hasCode("sema.unsupported")) << a->text();
    std::string text = a->text();
    EXPECT_NE(text.find("the type 'pointer' isn't supported yet (planned for phase 9)"), std::string::npos) << text;
}

// Design §11.5a: inner names shadow outer ones, other namespaces need qualifying, the
// same name may live in two namespaces, and a namespace alone isn't a value.
TEST(Semantic, NamespacesScopeTheirNames)
{
    auto ok = analyzeMain("a := outer.Item n: 1;\nb := outer.inner.Item n: 2 more: 3;\nc := outer.inner.LIMIT;\nreturn a.n + b.more + c;", "",
                          "namespace outer {\n    record Item { n: int32; }\n    @[constant] LIMIT := 5;\n"
                          "    namespace inner {\n        record Item { n: int32; more: int32; }\n        @[constant] LIMIT := 7;\n"
                          "        record Uses { here: Item; up: outer.Item; }\n    }\n}");
    EXPECT_EQ(ok->diagnostics.errorCount(), 0u) << ok->text();

    auto bad = analyzeMain("x := Item n: 1;\ny := outer;\nreturn 0;", "",
                           "namespace outer {\n    record Item { n: int32; }\n    record Item { n: int64; }\n}");
    EXPECT_TRUE(bad->hasCode("sema.redeclared")) << bad->text();
    EXPECT_NE(bad->text().find("undeclared identifier 'Item'"), std::string::npos) << bad->text();
    EXPECT_NE(bad->text().find("'outer' is a namespace, not a value"), std::string::npos) << bad->text();
}

TEST(Semantic, BareBlockParameterIsInferredFromTheBody)
{
    auto a = analyzeMain("return self apply: { [n] return n * 2; } to: 21;", "msg apply: (f: block) to: (x: int32) -> int32 { return f run: x; }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    const bob::sema::LocalInfo* f = localNamed(*a, "f");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(f->type->name, "block { int32 -> int32 }");
    const bob::sema::LocalInfo* n = localNamed(*a, "n");
    ASSERT_NE(n, nullptr);
    EXPECT_EQ(n->type->name, "int32");
}

TEST(Semantic, UnusedBareBlockParameterNeedsAnAnnotation)
{
    auto a = analyzeMain("return 0;", "msg run: (f: block) { }");
    EXPECT_TRUE(a->hasCode("sema.cannotInferBlock")) << a->text();
}

TEST(Semantic, BlockParameterTypeNeedsContextOrAnnotation)
{
    auto a = analyzeMain("sq := { [i] i * i };\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.cannotInferBlock")) << a->text();
}

TEST(Semantic, ReturnInABlockLeavesTheBlock)
{
    auto a = analyzeMain("b := { return 1; };\n"
                         "c := { [n: int32] for i in 0 to: n { if i * i > n { return i; } } return n; };\n"
                         "d: block { int32 -> int32 } := { [n] if n > 0 { return 1; } else { return 2; } };\n"
                         "x := 1;\nif x > 0 { return 2; }\nreturn b run + (c run: 10) + (d run: 3);");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    const bob::sema::LocalInfo* b = localNamed(*a, "b");
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(b->type->name, "block { -> int32 }");
    const bob::sema::LocalInfo* c = localNamed(*a, "c");
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(c->type->name, "block { int32 -> int32 }");
}

TEST(Semantic, BlockReturnsMustMatchTheBlock)
{
    auto a = analyzeMain("e: block { int32 } := { [n] return n; };\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.unexpectedReturnValue")) << a->text();
    EXPECT_NE(a->text().find("leaves the block, not 'main:'"), std::string::npos) << a->text();
    auto b = analyzeMain("f := { [n: int32] if n > 0 { return 1; } };\nreturn 0;");
    EXPECT_TRUE(b->hasCode("sema.missingBlockValue")) << b->text();
    auto c = analyzeMain("g := { [n: int32] if n > 0 { return 1; } return; };\nreturn 0;");
    EXPECT_TRUE(c->hasCode("sema.missingReturnValue")) << c->text();
    auto d = analyzeMain("h := { [n: int32] if n > 0 { return 'x'; } return 2; };\nreturn 0;");
    EXPECT_TRUE(d->hasCode("sema.typeMismatch")) << d->text();
    auto e = analyzeMain("k: block { int32 -> int32 } := { [n] if n > 0 { return 1; } };\nreturn 0;");
    EXPECT_TRUE(e->hasCode("sema.missingBlockValue")) << e->text();
}

TEST(Semantic, BreakDoesNotCrossABlockFunction)
{
    auto a = analyzeMain("loop {\n b := { break; };\n break;\n}\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.jumpLeavesBlock")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 1u) << a->text();
}

TEST(Semantic, BlockTypesInFieldsAndResults)
{
    auto a = analyzeMain("e: block { } := { };\nreturn 0;",
                         "msg make -> block { int32 -> int32 } { return { [x] return x; }; }\n"
                         "msg bare -> block { return { return 1; }; }\n"
                         "msg old: (f: block takes: int32) { }",
                         "record Holder { f: block { -> int32 }; }\n"
                         "class Button { public { onPress: block { -> int32 }; onHover: block?; } }\n"
                         "class Hidden { private { run: block { -> int32 }; } }\n"
                         "class Bare { public { f: block; } }");
    EXPECT_TRUE(a->hasCode("sema.referenceInRecord")) << a->text();
    EXPECT_NE(a->text().find("a bare 'block' can't be the type of a field"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("a bare 'block' can't be a message's return type"), std::string::npos) << a->text();
    EXPECT_TRUE(a->hasCode("sema.invalidOptional")) << a->text(); // a bare `block?` can't be inferred
    EXPECT_NE(a->text().find("private field 'run' needs an initializer"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("block types are written in braces"), std::string::npos) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 6u) << a->text();
    EXPECT_EQ(localNamed(*a, "e")->type->name, "block { }");
}

namespace {

// The block function that captures `name`.
const bob::sema::BlockInfo* blockCapturing(const Analyzed& analyzed, const std::string& name)
{
    for (const auto& info : analyzed.model.blockInfos) {
        for (const bob::sema::LocalInfo* captured : info->captures) {
            if (!info->inlined && captured->name == name) {
                return info.get();
            }
        }
    }
    return nullptr;
}

bool isStackBlock(const Analyzed& analyzed, const std::string& captured)
{
    return analyzed.model.stackBlocks.count(blockCapturing(analyzed, captured)) != 0;
}

bool isBoxed(const Analyzed& analyzed, const std::string& name)
{
    return analyzed.model.boxedLocals.count(localNamed(analyzed, name)) != 0;
}

}

TEST(Semantic, NamedBlockTypesNameTheShape)
{
    auto a = analyzeMain("f: Transform := { [x: int32] return x * 2; };\ng: block { int32 -> int32 } := f;\nh: Handler := nil;\nreturn f run: 1;", "",
                         "type Transform := block { int32 -> int32 };\n"
                         "type Handler := block { -> int32 }?;\n"
                         "type Bare := block;");
    EXPECT_NE(a->text().find("a bare 'block' can't be a named type"), std::string::npos) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 1u) << a->text(); // Transform and its shape are the same type
    EXPECT_TRUE(bob::sema::sameBlockShape(localNamed(*a, "f")->type, localNamed(*a, "g")->type));
    EXPECT_EQ(localNamed(*a, "f")->type->name, "block { int32 -> int32 }");
    EXPECT_TRUE(a->model.namedType("Transform")->isAlias);
}

TEST(Semantic, EscapingBlocksBecomeHeapClosures)
{
    auto a = analyzeMain("k := 1;\nf := { return k + 1; };\nf run;\n"
                         "j := 2;\ng := self keep: { return j; };\n"
                         "q := 3;\nh: block { -> int32 }?;\nloop { h := { return q; }; break; }\n"
                         "return 0;",
                         "msg make -> block { -> int32 } { n := 0; return { n := n + 1; return n; }; }\n"
                         "msg keep: (f: block { -> int32 }) -> block { -> int32 } { return f; }\n"
                         "msg adder: (p: int32) -> block { int32 -> int32 } { return { [x: int32] return x + p; }; }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_TRUE(isStackBlock(*a, "k"));
    EXPECT_FALSE(isBoxed(*a, "k"));
    EXPECT_FALSE(isStackBlock(*a, "n")); // returned
    EXPECT_TRUE(isBoxed(*a, "n"));
    EXPECT_FALSE(isStackBlock(*a, "j")); // passed to a message that keeps it
    EXPECT_TRUE(isBoxed(*a, "j"));
    EXPECT_FALSE(isStackBlock(*a, "q")); // assigned to a variable that outlives the loop
    EXPECT_FALSE(isStackBlock(*a, "p"));
    EXPECT_FALSE(isBoxed(*a, "p"));      // read-only: copied into the closure
    EXPECT_NE(a->model.blockEscapes.at(blockCapturing(*a, "n")).find("returned"), std::string::npos);
}

TEST(Semantic, WeakAndUnownedReferences)
{
    auto a = analyzeMain("n: Leaf;\n@[weak] me := n;\n@[weak] bad: Leaf := n;\n@[unowned] o: Leaf;\n@[weak] count := 3;\nme := n;\n"
                         "x := 1;\n@[weak] x := 2;\nreturn 0;",
                         "",
                         "class Leaf { public { size: int32; } }\n"
                         "class Node { public { @[weak] parent: Node?; @[unowned] owner: Node; @[weak] strongType: Node; } }");
    EXPECT_EQ(localNamed(*a, "me")->ownership, bob::sema::Ownership::weak);
    EXPECT_EQ(localNamed(*a, "me")->type->name, "Leaf?"); // inferred weak references become optional
    EXPECT_NE(a->text().find("its type must be optional: 'Leaf?'"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("its type must be optional: 'Node?'"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'o' is @[unowned] and needs a value"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("only references to objects can be @[weak]"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("@[weak] goes on the declaration of 'x'"), std::string::npos) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 5u) << a->text();
    const bob::sema::ClassInfo* node = a->model.classNamed("Node");
    EXPECT_EQ(node->field("parent")->ownership, bob::sema::Ownership::weak);
    EXPECT_TRUE(node->field("owner")->required); // an unowned field must be passed
}

TEST(Semantic, CapturedObjectsLeaveTheStack)
{
    auto a = analyzeMain("local: Box;\nf := { return local size; };\nf run;\nreturn 0;",
                         "msg make -> block { -> int32 } { kept: Box; return { return kept size; }; }",
                         "class Box { public { size: int32 := 4; } }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    bool localOnStack = false;
    bool keptOnStack = false;
    for (const auto& [id, object] : a->model.stackObjects) {
        localOnStack = localOnStack || object.local->name == "local";
        keptOnStack = keptOnStack || object.local->name == "kept";
    }
    EXPECT_TRUE(localOnStack);
    EXPECT_FALSE(keptOnStack);
}

TEST(Semantic, BlockArityMismatch)
{
    auto a = analyzeMain("return self apply: { [a, b] a } to: 1;", "msg apply: (f: block { int32 -> int32 }) to: (x: int32) -> int32 { return f run: x; }");
    EXPECT_TRUE(a->hasCode("sema.blockArity")) << a->text();
}

TEST(Semantic, InlinedMessagesNeedBlockLiterals)
{
    auto a = analyzeMain("b := { return 1; };\nx := 1;\nx timesRepeat: b;\n1 to: 3 do: { };\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.inlinedNeedsBlock")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << a->text();
}

TEST(Semantic, CapturesAreRecorded)
{
    auto a = analyzeMain("total := 0;\nlimit := 3;\nf := { [x: int32] total := total + x + limit; };\nf run: 1;\nreturn total;");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    const bob::sema::BlockInfo* block = nullptr;
    for (const auto& info : a->model.blockInfos) {
        if (!info->inlined) {
            block = info.get();
        }
    }
    ASSERT_NE(block, nullptr);
    ASSERT_EQ(block->captures.size(), 2u);
    EXPECT_EQ(block->captures[0]->name, "total");
    EXPECT_EQ(block->captures[1]->name, "limit");
}

namespace {

bob::sema::SendKind kindOfSend(const Analyzed& a, const std::string& selector, const std::string& receiverClass)
{
    for (const auto& [id, send] : a.model.sends) {
        if (send.target != nullptr && send.target->selector == selector && send.classInfo != nullptr &&
            send.classInfo->name == receiverClass) {
            return send.kind;
        }
    }
    return bob::sema::SendKind::interval;
}

}

TEST(Semantic, DispatchTierFollowsTheClosedHierarchy)
{
    auto a = analyzeMain("x: A;\ny: B;\nc: C;\nz: P := c;\nx f;\nx g;\ny f;\nz h;\nreturn 0;", "",
                         "@[protocol] class P { msg h -> int32; }\n"
                         "class A { msg f -> int32 { return 1; } msg g -> int32 { return 2; } }\n"
                         "class B inherits A { @[override] msg f -> int32 { return 3; } }\n"
                         "class C implements P { msg h -> int32 { return 4; } }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(kindOfSend(*a, "f", "A"), bob::sema::SendKind::vtableCall);
    EXPECT_EQ(kindOfSend(*a, "g", "A"), bob::sema::SendKind::directMethodCall);
    EXPECT_EQ(kindOfSend(*a, "f", "B"), bob::sema::SendKind::directMethodCall);
    EXPECT_EQ(kindOfSend(*a, "h", "P"), bob::sema::SendKind::dynamicSend);
}

TEST(Semantic, ProtocolConformanceIsChecked)
{
    auto a = analyzeMain("return 0;", "",
                         "@[protocol] class P { msg h -> int32; msg k -> int32 { return 1; } }\n"
                         "class Missing implements P { }\n"
                         "class Wrong implements P { msg h -> int64 { return 1; } }\n"
                         "@[protocol] class WithField { public { x: int32; } }");
    EXPECT_TRUE(a->hasCode("sema.missingRequiredMessage")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.overrideMismatch")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.protocolField")) << a->text();
}

TEST(Semantic, OverridesMustKeepTheSignature)
{
    auto a = analyzeMain("return 0;", "", "class A { msg f: (x: int32) -> int32 { return x; } }\nclass B inherits A { msg f: (x: int64) -> int32 { return 1; } }");
    EXPECT_TRUE(a->hasCode("sema.overrideMismatch")) << a->text();
}

TEST(Semantic, FieldsArePrivateToTheClass)
{
    auto a = analyzeMain("c: C;\nv := c.secret;\nw := c secret;\nu := c open;\nc open := 3;\nreturn 0;", "",
                         "class C { private { secret: int32; } public { open: int32; } }");
    EXPECT_TRUE(a->hasCode("sema.privateField")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << a->text();
}

// Phase 15: setters are messages with the selector `name:=`.
TEST(Semantic, Setters)
{
    const char* classes = "@[protocol] class Framed { msg frame -> int64; msg frame := (f: int64); }\n"
                          "class Box implements Framed { public { frame: int64; } private { hidden: int64; } }\n"
                          "class Gauge { private { raw: int64; } msg level := (n: int64) { raw := n; } }\n";
    auto good = analyzeMain("b: Box;\nb frame := 2;\ng: Gauge;\ng level := b frame;\nf: Framed := b;\nf frame := 3;\nreturn 0;", "", classes);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    // The public field satisfies both requirements through generated accessor messages.
    const bob::sema::ClassInfo* box = good->model.classNamed("Box");
    ASSERT_NE(box->lookup("frame:="), nullptr);
    EXPECT_EQ(box->lookup("frame:=")->accessorField, box->field("frame"));
    EXPECT_EQ(box->lookup("frame")->accessorField, box->field("frame"));
    EXPECT_EQ(good->model.classNamed("Gauge")->lookup("level:=")->accessorField, nullptr);

    // The old keyword form is an error with a fix-it, and is checked as the setter.
    auto old = analyzeMain("b: Box;\nb frame: 2;\ng: Gauge;\ng level: 3;\nreturn 0;", "", classes);
    EXPECT_EQ(old->diagnostics.errorCount(), 2u) << old->text();
    for (const bob::Diagnostic& diagnostic : old->diagnostics.diagnostics()) {
        EXPECT_EQ(diagnostic.code, "sema.setterSyntax");
        ASSERT_EQ(diagnostic.fixIts.size(), 1u);
        EXPECT_EQ(diagnostic.fixIts[0].range.begin, diagnostic.range.begin);
    }
    EXPECT_EQ(old->diagnostics.diagnostics()[0].fixIts[0].replacement, "frame :=");
    EXPECT_EQ(old->diagnostics.diagnostics()[1].fixIts[0].replacement, "level :=");

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"b: Box;\nb hidden := 1;\nreturn 0;", "", "sema.privateField", "'hidden' is a private field"},
        {"b: Box;\nb missing := 1;\nreturn 0;", "", "sema.unknownMessage", "no setter 'missing :=' and no public field 'missing'"},
        {"b: Box;\nb frame := \"s\";\nreturn 0;", "", "sema.typeMismatch", "'string' as 'int64'"},
        {"g: Gauge;\nn := g level;\nreturn 0;", "", "sema.unknownMessage", "doesn't understand 'level'"},
        {"return 0;", "class Bad { msg n := (v: int64) -> int64 { return v; } }", "sema.invalidSetter", "a setter answers nothing"},
        {"return 0;", "class Bad { @[static] msg n := (v: int64) { } }", "sema.invalidSetter", "an instance message"},
        {"return 0;", "class Bad { @[deferred] msg n := (v: int64) { } }", "sema.invalidSetter", "can't be @[deferred]"},
        {"return 0;", "extends int64 { @[static] msg twice := (v: int64) { } }", "sema.invalidSetter", "an instance message"},
        {"return 0;", "extends int64 { msg twice := (v: int64) -> int64 { return v; } }", "sema.invalidSetter", "a setter answers nothing"},
        {"return 0;", "record R { n: int64; } extends R { msg n := (v: int64) { } }", "sema.extensionClash", "already understands"},
        {"return 0;", "class Wrong implements Framed { public { frame: int32; } }", "sema.missingRequiredMessage", "'frame:='"},
        {"return 0;", "class Shy implements Framed { private { frame: int64; } }", "sema.missingRequiredMessage", "'frame'"},
        {"p: pointer to: int32 := unsafe (8 asPointer);\nunsafe { p contents: 1; }\nreturn 0;", "", "sema.setterSyntax",
         "write the setter as 'contents := …'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", std::string(classes) + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, Destroy)
{
    const char* classes = "class R { public { n: int64 := 0; } msg destroy { n := 0; } }\n"
                          "class S inherits R { msg destroy { n := 1; } }\n"
                          "class Plain { public { n: int64 := 0; } }\n";
    auto good = analyzeMain("r: R;\ns: S;\npl: Plain;\nq := pl copy;\nreturn 0;", "", classes);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();

    struct Case {
        const char* body;
        const char* code;
        const char* classes;
    };
    const Case cases[] = {
        {"return 0;", "sema.invalidDestroy", "class K { msg destroy -> int64 { return 1; } }\n"},
        {"return 0;", "sema.invalidDestroy", "class K { @[static] msg destroy { } }\n"},
        {"return 0;", "sema.invalidDestroy", "@[protocol] class P { msg destroy { } }\n"},
        {"return 0;", "sema.redeclared", "class K { msg destroy { } msg destroy { } }\n"},
        {"return 0;", "sema.cannotExtend", "record P { x: int64; }\nextends P { msg destroy { } }\n"},
        {"k: K;\nk destroy;\nreturn 0;", "sema.destroyNotSendable", "class K { msg destroy { } }\n"},
        {"k: K;\nc := k copy;\nreturn 0;", "sema.noCopy", "class K { msg destroy { } }\n"},
        {"k: L;\nc := k copy;\nreturn 0;", "sema.noCopy", "class K { msg destroy { } }\nclass L inherits K { }\n"},
        {"return 0;", "sema.destroyKeepsSelf", "class K { public { other: K?; } msg destroy { other := self; } }\n"},
        {"return 0;", "sema.entryCantFail", "class K { msg destroy { fail 1; } }\n"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.classes);
        EXPECT_TRUE(a->hasCode(c.code)) << c.classes << c.body << "\n" << a->text();
    }
}

TEST(Semantic, Defer)
{
    const char* extra = "msg risky: (n: int64) -> int64 { if n > 1 { fail \"big\"; } return n; }\n"
                        "msg guarded: (n: int64) -> int64 {\n"
                        "    defer ifFailed { [e] check that: e bytes count > 0; }\n"
                        "    v := self risky: n;\n"
                        "    return v;\n"
                        "    error { [e] fail e; }\n"
                        "}\n";
    auto good = analyzeMain("defer { n := 1; }\nn := 0;\nv := self guarded: 2 ifFailed { [e] 0 };\nreturn 0;", extra);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();

    struct Case {
        const char* body;
        const char* code;
    };
    const Case cases[] = {
        {"defer { return 1; }\nreturn 0;", "sema.deferLeaves"},
        {"for i in 1 to: 3 { defer { break; } }\nreturn 0;", "sema.deferLeaves"},
        {"defer { v := self risky: 1; }\nreturn 0;", "sema.unhandledFailure"},
        {"defer ifFailed { [e] x := e; }\nreturn 0;", "sema.deferNeverFails"},
        {"b := { defer ifFailed { x := 1; }; };\nreturn 0;", "sema.deferNeverFails"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, extra);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
    }
    auto failing = analyzeMain("return 0;", "msg f { defer { fail 1; } }\n");
    EXPECT_TRUE(failing->hasCode("sema.deferLeaves")) << failing->text();
    auto contract = analyzeMain("return 0;", "msg f: (n: int64) { pre { defer { }; check that: n > 0; } }\n");
    EXPECT_TRUE(contract->hasCode("sema.contractChanges")) << contract->text();
}

TEST(Semantic, Tuples)
{
    const char* extra = "msg pair -> tuple [count: int32, name: string] { return [count: 1, name: \"a\"]; }\n"
                        "msg pos -> tuple [int32, int32] { return [3, 4]; }\n";
    auto good = analyzeMain("pr := self pair;\n[count: c, name: _] := pr;\nu: tuple [int32, string] := pr;\n[x, y] := self pos;\n"
                            "[x, y] := [y, x];\nq: tuple [count: int32, name: string] := [2, \"b\"];\n"
                            "check that: pr = q and pr.count = c and x + y = 7;\nreturn 0;",
                            extra);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    const bob::sema::LocalInfo* p = localNamed(*good, "pr");
    ASSERT_NE(p, nullptr);
    EXPECT_TRUE(bob::sema::isTuple(p->type));
    EXPECT_EQ(bob::sema::typeName(p->type), "tuple [count: int32, name: string]");
    EXPECT_EQ(bob::sema::typeName(localNamed(*good, "u")->type), "tuple [int32, string]");
    // The same elements make the same type, wherever they're written.
    EXPECT_EQ(bob::sema::canonical(p->type), bob::sema::canonical(localNamed(*good, "q")->type));

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
        const char* messages = "";
    };
    const Case cases[] = {
        {"t := [1, \"a\"];\nreturn 0;", "sema.mixedElementTypes", "For a tuple, declare its type"},
        {"t: tuple [int32, string] := [1, \"a\", 2];\nreturn 0;", "sema.wrongElementCount", ""},
        {"[a, b, c] := self pos;\nreturn 0;", "sema.wrongElementCount", "'_'"},
        {"[name: n, count: c] := self pair;\nreturn 0;", "sema.typeMismatch", "count, name"},
        {"t: tuple [name: string, count: int32] := self pair;\nreturn 0;", "sema.typeMismatch", ""},
        {"u: tuple [int32, string] := self pair;\nt: tuple [count: int32, name: string] := u;\nreturn 0;", "sema.typeMismatch", ""},
        {"n := (self pos).count;\nreturn 0;", "sema.unknownField", "take it apart"},
        {"n := (self pair).size;\nreturn 0;", "sema.unknownField", "'size'"},
        {"[a, b] := 3;\nreturn 0;", "sema.notATuple", ""},
        {"[x, x] := self pos;\nreturn 0;", "sema.redeclared", ""},
        {"ps: array of: tuple [int32, int32] := [];\nfor [k, k] in ps { }\nreturn 0;", "sema.redeclared", ""},
        {"t: tuple [a: int32, int32] := self pos;\nreturn 0;", "sema.invalidTuple", ""},
        {"t: tuple [a: int32, a: int32];\nreturn 0;", "sema.invalidTuple", ""},
        {"check that: (self pos) < (self pos);\nreturn 0;", "sema.unknownMessage", "no ordering"},
        {"return 0;", "sema.severalResults", "'return [a, b];' with '-> tuple [A, B]'", "msg two -> int32 { return 1, 2; }\n"},
        {"two := { [n: int32] return n, 2; };\nreturn 0;", "sema.severalResults", "'return [a, b];' with '-> tuple [A, B]'"},
        {"return 0;", "sema.notCType", "declare a record", "@[extern: \"C\"] msg cTuple: (t: tuple [int32, int32]) -> int32;\n"},
    };
    // A tuple of plain values is built in place: no allocation, so @[noalloc] code may use one.
    auto plain = analyzeMain("return 0;", "",
                             "class K {\n"
                             "    @[noalloc] msg flip: (a: int32) -> tuple [int32, int32] { [x, y] := [a, a + 1]; return [y, x]; }\n"
                             "    @[noalloc] msg sum: (t: tuple [low: int32, high: int32]) -> int32 { return t.low + t.high; }\n"
                             "}\n");
    EXPECT_EQ(plain->diagnostics.errorCount(), 0u) << plain->text();
    auto holds = analyzeMain("return 0;", "", "class K { @[noalloc] msg tag: (n: int32) -> tuple [string, int32] { return [n printString, n]; } }\n");
    EXPECT_TRUE(holds->hasCode("sema.noalloc.allocates")) << holds->text();
    EXPECT_NE(holds->text().find("tag: returns a reference"), std::string::npos) << holds->text();

    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, std::string(extra) + c.messages);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

TEST(Semantic, ReferencesAreNeverNilUnlessOptional)
{
    auto a = analyzeMain("x: C;\ny: C := nil;\nz: C? := nil;\nz f;\nreturn 0;", "", "class C { msg f { } }\n@[protocol] class Q { }\nclass D { private { q: Q; } }");
    EXPECT_TRUE(a->hasCode("sema.uninitializedReference")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.optionalReceiver")) << a->text();
}

TEST(Semantic, OptionalLocalsNarrowAfterANilCheck)
{
    const std::string items = "class C { public { next: C?; } msg f -> int32 { return 1; } }";
    const char* accepted[] = {
        "z: C? := nil;\nif z <> nil { z f; }\nif z = nil { return 1; }\nz f;\nreturn 0;",
        "head: C;\ncursor: C? := head;\nn := 0;\nwhile cursor <> nil { n := n + cursor f; cursor := cursor next; }\nreturn n;",
        "z: C? := nil;\nif (z <> nil) and (z f > 0) { }\nif (z = nil) or (z f > 0) { }\nif (z = nil) isFalse { z f; }\nreturn 0;",
        "z: C? := nil;\nif z = nil { } else { z f; }\nreturn 0;",
        "z: C? := nil;\nif z = nil { head: C; z := head; }\nz f;\nreturn 0;",
        "z: C? := nil;\nif z = nil { return 0; }\nw := z;\nw f;\nw := nil;\nreturn 0;",
        "z: C? := nil;\nif z <> nil { if z <> nil { z f; } z ifNotNil: { [v] v f; }; }\nreturn 0;",
        "n: int32? := 5;\nif n <> nil { m := n + 1; }\nreturn 0;",
        "z: C? := nil;\nwhile z = nil { head: C; z := head; }\nz f;\nreturn 0;",
        "z: C? := nil;\nfor i in 1 to: 3 { if z = nil { continue; } z f; }\nreturn 0;",
    };
    for (const char* body : accepted) {
        auto a = analyzeMain(body, "", items);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
    }
    auto parameter = analyzeMain("return 0;", "msg run: (p: C?) -> int32 { if p = nil { return 0; } b := { return p f; }; return b run; }", items);
    EXPECT_EQ(parameter->diagnostics.errorCount(), 0u) << parameter->text();
}

TEST(Semantic, NarrowingStopsWhereTheValueCouldChange)
{
    const std::string items = "class C { public { next: C?; } msg f -> int32 { return 1; } }";
    const char* rejected[] = {
        // the if may not have run
        "z: C? := nil;\nif z <> nil { }\nz f;\nreturn 0;",
        // assigned an optional
        "z: C? := nil;\nif z <> nil { z := nil; z f; }\nreturn 0;",
        // a loop runs its body again after the assignment
        "z: C? := nil;\nif z <> nil { for i in 1 to: 3 { z f; z := nil; } }\nreturn 0;",
        "z: C? := nil;\nif z <> nil { 3 timesRepeat: { z f; z := nil; }; }\nreturn 0;",
        // a block that runs as its own function and assigns it, before or after the check
        "z: C? := nil;\nif z <> nil { b := { z := nil; }; b value; z f; }\nreturn 0;",
        "z: C? := nil;\nb := { z := nil; };\nif z <> nil { b value; z f; }\nreturn 0;",
        // a block may run after the local changes
        "z: C? := nil;\nif z <> nil { b := { z f }; }\nreturn 0;",
        // what one branch learns doesn't reach its sibling
        "z: C? := nil;\nflag := true;\nif flag { if z = nil { return 1; } } else { z f; }\nreturn 0;",
        // weak references can become nil at any time
        "head: C;\n@[weak] w := head;\nif w <> nil { w f; }\nreturn 0;",
    };
    for (const char* body : rejected) {
        auto a = analyzeMain(body, "", items);
        EXPECT_TRUE(a->hasCode("sema.optionalReceiver")) << body << "\n" << a->text();
    }
    // A local whose address is taken is never narrowed: unsafe code could store nil through it.
    auto addressed = analyzeMain("n: int32? := 5;\nunsafe { where := n address; }\nif n <> nil { m := n + 1; }\nreturn 0;");
    EXPECT_EQ(addressed->diagnostics.errorCount(), 2u) << addressed->text();
    EXPECT_TRUE(addressed->hasCode("sema.optionalReceiver")) << addressed->text();
    // Fields aren't narrowed: a send could change them.
    auto field = analyzeMain("return 0;", "", "class C { public { next: C?; } msg f -> int32 { if next <> nil { return next f; } return 0; } }");
    EXPECT_TRUE(field->hasCode("sema.optionalReceiver")) << field->text();
}

// A `defer` body runs when its scope ends, not where it's written.
TEST(Semantic, NarrowingInDefer)
{
    const std::string items = "class Link { public { value: int32; } msg use { } }\n"
                              "class Animal { public { name: string; } }\n"
                              "class Dog inherits Animal { public { age: int32; } msg use { } }\nclass Cat inherits Animal { }";
    const std::string risky = "msg risky { fail 1; }\n";
    const auto analyzed = [&](const std::string& message) { return analyzeMain("return 0;", risky + message, items); };
    const char* accepted[] = {
        "msg f: (a: Link?) { if a = nil { return; } defer { a use; } a use; }",
        "msg f: (a: Link?) { b := a; if b = nil { return; } b use; defer { b use; } b use; }",
        "msg f: (a: Link?) { b := a; b := Link value: 1; defer { b use; } }",
        "msg f: (a: Link?) { b := a; if b = nil { return; } { defer { b use; } }\nb := nil; }",
        "msg f: (a: Link?) { b := a; if b <> nil { defer { b use; } } else { b := Link value: 1; } }",
        "msg f: (a: Link?) { b := a; defer { if b <> nil { b use; b := nil; } } }",
        "msg f: (a: Animal) { case a of { Dog: { defer { a use; } a use; } } else { } }",
        "msg f: (a: Animal) { case a of { Dog: { [d] defer { d use; a use; } a use; } } else { } }",
        "msg f: (a: Animal) { 3 timesRepeat: { if a supports: Dog { defer { a use; } a use; } }; }",
        "msg f: (a: Animal) { if a supports: Dog { defer ifFailed { [e] a use; } self risky; } error { } }",
        "msg f: (a: Animal) { case a of { Dog: { defer ifFailed { a use; } self risky; } } else { } error { } }",
        "msg f: (a: Animal) { if a supports: Dog { defer { defer { a use; } 2 timesRepeat: { a use; }; } } }",
    };
    for (const char* message : accepted) {
        auto a = analyzed(message);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << message << "\n" << a->text();
    }
    const std::pair<const char*, const char*> rejected[] = {
        // assigned before the scope ends
        {"msg f: (a: Link?) { b := a; if b = nil { return; } defer { b use; } b := nil; }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; if b = nil { return; } defer { b use; } if 1 = 2 { b := nil; return; } }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; if b = nil { return; } defer { b use; } g := { b := nil; }; g run; }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; if b = nil { return; } defer { b use; } defer { b := nil; } }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; if b = nil { return; } defer { 2 timesRepeat: { b use; }; } b := nil; }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; if b = nil { return; } defer ifFailed { b use; } b := nil; self risky; error { } }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; if b = nil { return; } defer ifFailed { [e] b use; } b := nil; self risky; error { } }", "sema.optionalReceiver"},
        {"msg f: (a: Animal) { b := a; if b supports: Dog { defer { b use; } b := Cat name: \"c\"; } }", "sema.unknownMessage"},
        {"msg f: (a: Animal) { b := a; case b of { Dog: { defer { b use; } b := Cat name: \"c\"; } } else { } }", "sema.unknownMessage"},
        // what the body does or proves hasn't happened yet
        {"msg f: (a: Link?) { b := a; defer { b := Link value: 1; } b use; }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; defer { if b = nil { b := Link value: 1; } } b use; }", "sema.optionalReceiver"},
        // the body assigns it, after a check further on
        {"msg f: (a: Link?) { b := a; if b = nil { return; } { defer { b := nil; } }\nb use; }", "sema.optionalReceiver"},
        {"msg f: (a: Link?) { b := a; { defer { b := nil; } if b = nil { return; } }\nb use; }", "sema.optionalReceiver"},
    };
    for (const auto& [message, code] : rejected) {
        auto a = analyzed(message);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << message << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(code)) << message << "\n" << a->text();
    }
}

TEST(Semantic, SupportsNarrows)
{
    const std::string items = "@[protocol] class Barker { msg bark -> int32; @[fails: int32] msg risky -> int32; }\n"
                              "class Animal { public { name: string; } }\n"
                              "class Dog inherits Animal implements Barker { msg bark -> int32 { return 1; } msg risky -> int32 { fail 3; }\n"
                              "    @[noalloc] msg quiet -> int32 { return 1; } }\n"
                              "class Cat inherits Animal { }\nclass Rock { }";
    const auto analyzed = [&](const std::string& messages) { return analyzeMain("return 0;", messages, items); };
    const char* accepted[] = {
        "msg f: (a: Animal) -> int32 { if a supports: Barker { return a bark + a name graphemes count asInt32; } return 0; }",
        "msg f: (a: Animal) -> int32 { return if a supports: Dog { a quiet } else { 0 }; }",
        "msg f: (a: Animal) -> bool { return (a supports: Barker) and (a bark = 1); }",
        "msg f: (a: Animal) -> int32 { if (a supports: Dog) isFalse or (a bark = 2) { return 0; } return a bark; }",
        "msg f: (a: Animal?) -> int32 { if a <> nil and (a supports: Dog) { return a bark; } return 0; }",
        "msg f: (a: Animal) -> int32 { if a supports: Dog { b := a; return b bark; } return 0; }",
        "msg f: (a: Animal) -> Dog? { if a supports: Dog { return a; } return nil; }",
        "msg f: (a: Animal) -> block { -> int32 } { if a supports: Dog { return { return a bark; }; } return { return 0; }; }",
        "@[noalloc] msg f: (a: Animal) -> int32 { if a supports: Dog { return a quiet; } return 0; }",
    };
    for (const char* message : accepted) {
        auto a = analyzed(message);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << message << "\n" << a->text();
    }
    const std::pair<const char*, const char*> rejected[] = {
        {"msg f: (a: Animal) { if a supports: Barker { } else { a bark; } }", "sema.unknownMessage"},
        {"msg f: (a: Animal) { if a supports: Barker { } a bark; }", "sema.unknownMessage"},
        {"msg f: (a: Animal) { b := a; if b supports: Dog { b := Cat name: \"c\"; b bark; } }", "sema.unknownMessage"},
        {"msg f: (a: Animal) { b := a; if b supports: Dog { g := { b := a; }; g run; b bark; } }", "sema.unknownMessage"},
        {"msg f: (a: Animal) { b := a; if b supports: Dog { for i in 1 to: 2 { b bark; b := a; } } }", "sema.unknownMessage"},
        {"msg f: (a: Animal) -> int32 { if a supports: Barker { return a risky; } return 0; }", "sema.unhandledFailure"},
        {"msg f: (a: Animal) { if a supports: Rock { } }", "sema.neverSupports"},
        {"msg f: (c: Cat) { if c supports: Barker { } }", "sema.neverSupports"},
        {"msg f: (a: Animal) { if a supports: Dog { if a supports: Cat { } } }", "sema.neverSupports"},
        {"msg f: (d: Dog) { if d supports: Barker { } }", "sema.alwaysSupports"},
        {"msg f: (a: Animal) { if a supports: Animal { } }", "sema.alwaysSupports"},
        {"msg f: (a: Animal) { if a supports: Dog { if a supports: Barker { } } }", "sema.alwaysSupports"},
        {"msg f: (a: Animal?) { if a supports: Dog { } }", "sema.optionalReceiver"},
        {"msg f: (a: Animal) { if a supports: int32 { } }", "sema.supportsType"},
        {"msg f: (a: Animal) { if a class supports: Dog { } }", "sema.unknownMessage"},
        {"msg f: (a: Animal) { if a supports: Dog and a bark = 1 { } }", "sema.supportsNeedsParentheses"},
    };
    for (const auto& [message, code] : rejected) {
        auto a = analyzed(message);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << message << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(code)) << message << "\n" << a->text();
    }
    auto loose = analyzed("msg f: (a: Animal?) { if a <> nil and a supports: Dog { } }");
    EXPECT_TRUE(loose->hasCode("sema.supportsNeedsParentheses")) << loose->text();
    // A field could change between the test and its use.
    auto field = analyzeMain("return 0;", "", items + "\nclass Holder { public { a: Animal; } msg g -> int32 { if a supports: Dog { return a bark; } return 0; } }");
    EXPECT_TRUE(field->hasCode("sema.unknownMessage")) << field->text();
    for (const char* declared : {"class Z { msg supports: (n: int32) { } }", "@[protocol] class Z { msg supports: (n: int32); }"}) {
        auto a = analyzeMain("return 0;", "", declared);
        EXPECT_TRUE(a->hasCode("sema.reservedSelector")) << a->text();
    }
}

TEST(Semantic, ThreadCurrent)
{
    auto good = analyzeMain("a := Thread current;\nb: ThreadId? := a;\ns: set of: ThreadId;\ns add: a;\nt := { return Thread current = a; } start;\nreturn 0;");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"Thread new;\nreturn 0;", "", "sema.unknownMessage", "'Thread' doesn't understand 'new'; it understands current"},
        {"Thread name: \"a\";\nreturn 0;", "", "sema.unknownMessage", "'Thread' doesn't understand 'name:'; it understands current"},
        {"a: Thread;\nreturn 0;", "", "sema.notAValue", "'Thread current' answers a 'ThreadId'"},
        {"a: Clock;\nreturn 0;", "", "sema.notAValue", "'Clock' only takes messages"},
        {"return 0;", "msg f: (c: Console) { }", "sema.notAValue", "'Console' only takes messages"},
        {"return 0;", "class C { private { c: Cpu; } }", "sema.notAValue", "'Cpu' only takes messages"},
        {"return 0;", "class C { public { i: Interrupts; } }", "sema.notAValue", "'Interrupts' only takes messages"},
        {"a := Thread current;\nif a = 1u64 { }\nreturn 0;", "", "sema.typeMismatch", "ThreadId"},
        {"return 0;", "@[constant] T := Thread current;", "sema.invalidThread", "on no thread of the program"},
        {"return 0;", "class Thread { }", "sema.redeclared", "'Thread' is already declared"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.body << c.items << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, ThreadOptions)
{
    auto good = analyzeMain("none: ThreadOptions;\n"
                            "all := ThreadOptions name: \"a\" stackSize: 65536 priority: ThreadPriority high processors: [0, 1] apartment: ComApartment mta;\n"
                            "all priority := nil;\n"
                            "t := { return 1; } startOnNewThread: none;\n"
                            "u := Tasks run: { [g] return (g start: { return 2; } onNewThread: all) wait; };\n"
                            "return t wait + u;");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    EXPECT_EQ(localNamed(*good, "t")->type, good->model.types.taskOf(good->model.types.int32()));
    EXPECT_EQ(good->model.startedBlocks.size(), 2u);

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"t := { return 1; } startOnNewThread: 3;\nreturn 0;", "", "sema.typeMismatch", "as 'ThreadOptions'"},
        {"o: ThreadOptions;\nb := { return 1; };\nt := b startOnNewThread: o;\nreturn 0;", "", "sema.startNeedsBlock",
         "'startOnNewThread:' needs a block literal without parameters"},
        {"o: ThreadOptions;\nc: C;\nt := { return c n; } startOnNewThread: o;\nreturn 0;", "class C { public { n: int32; } }", "sema.notShareable",
         "it's an object"},
        {"o: ThreadOptions;\nTasks run: { [g] b := { g start: { 1 } onNewThread: o; }; b run; };\nreturn 0;", "", "sema.groupOutsideRun",
         "'start:onNewThread:' must be sent to the group directly"},
        {"o := ThreadOptions affinity: 1;\nreturn 0;", "", "sema.unknownMessage", "'affinity:'"},
        {"o := ThreadOptions priority: ThreadPriority urgent;\nreturn 0;", "", "sema.unknownMember", "urgent"},
        {"return 0;", "@[compiletime] msg f -> int32 { return ({ return 1; } startOnNewThread: (ThreadOptions name: \"a\")) wait; }", "sema.invalidThread",
         "can't choose how a thread runs"},
        // A unit's own type of the name isn't the built-in one, and doesn't get in its way.
        {"o: ThreadOptions;\nt := { return 1; } startOnNewThread: o;\nreturn 0;", "class ThreadOptions { }", "sema.typeMismatch", "as 'ThreadOptions'"},
        {"f := File open: \"a\" mode: FileMode a ifFailed { return 1; };\nreturn 0;", "enum FileMode { a; }", "sema.typeMismatch", "as 'FileMode'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, NativeHandles)
{
    auto good = analyzeMain("t := { return 1; } startOnNewThread;\n"
                            "kept: NativeThread := t duplicateNativeHandle;\n"
                            "me := Thread current duplicateNativeHandle;\n"
                            "h := unsafe (t nativeHandle + kept nativeHandle + Thread current nativeHandle);\n"
                            "u := { return unsafe (me nativeHandle); } start;\n"
                            "return t wait;");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"t := { return 1; } startOnNewThread;\nh := t nativeHandle;\nreturn 0;", "", "sema.unsafeRequired", "closed with the task"},
        {"h := Thread current nativeHandle;\nreturn 0;", "", "sema.unsafeRequired", "closed when the thread ends"},
        {"n: NativeThread;\nh := n nativeHandle;\nreturn 0;", "", "sema.unsafeRequired", "closed with the 'NativeThread'"},
        {"home := Thread current;\nn := home duplicateNativeHandle;\nreturn 0;", "", "sema.invalidThread",
         "written 'Thread current duplicateNativeHandle'"},
        {"n := Thread current duplicateNativeHandle;\nm := n copy;\nreturn 0;", "", "sema.unknownMessage",
         "'NativeThread' doesn't understand 'copy'; it understands nativeHandle"},
        {"return 0;", "@[noalloc] msg f { n := Thread current duplicateNativeHandle; }", "sema.noalloc.allocates", "makes a NativeThread"},
        {"return 0;", "@[compiletime] msg f -> uint64 { t := { return 1; } startOnNewThread; return unsafe (t nativeHandle); }", "sema.invalidThread",
         "on no thread of the program"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, PrivateMeansTheDeclaringClass)
{
    const std::string pets = "class Animal { public { name: string; tags: array of: string; } private { id: int32; msg key -> int32 { return id; } }\n"
                             "    msg same: (o: Animal) -> bool { return id = o.id and self key = o key and name = o.name; } }\n"
                             "class Cat inherits Animal { private { @[override] msg key -> int32 { return 9; } } }\n"
                             "class Lion inherits Cat { }\n"
                             "@[shareable] class Log { private { n: int32; msg up { n := n + 1; } } msg go { self up; } }\n";
    const char* allowed[] = {
        "extends Animal { msg f: (o: Animal) -> int32 { return o.id + o key + o id; } }",
        "extends Animal { msg f: (o: Lion) -> int32 { return o.id + o key; } }",
        "extends Animal { msg f: (o: Animal?) -> int32 { return if o <> nil { o key } else { 0 }; } }",
        "extends Animal { msg f: (o: Animal) -> int32 { g := { return o key + self key; }; return g run; } }",
        "extends Animal { @[static] msg f: (o: Animal) -> int32 { return o key + o.id; } }",
        "extends Cat { msg f: (o: Lion) -> int32 { return o key; } }",
        "class Dog inherits Animal { msg f -> int32 { return id + self.id + self key + super key; } }",
        "class Dog inherits Animal { private { age: int32; } msg f: (o: Dog) -> int32 { return o.age; } }",
        "class Dog inherits Animal { msg f: (o: Animal) { o name := \"a\"; o tags add: o name; } }",
    };
    for (const char* item : allowed) {
        auto a = analyzeMain("return 0;", "", pets + item);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << item << "\n" << a->text();
    }
    struct Case {
        const char* item;
        const char* code;
        const char* expected;
    };
    const Case refused[] = {
        {"class Dog inherits Animal { msg f: (o: Animal) -> int32 { return o.id; } }", "sema.privateField", "'Dog' has it only on 'self'"},
        {"class Dog inherits Animal { msg f: (o: Dog) -> int32 { return o.id; } }", "sema.privateField", "'Dog' has it only on 'self'"},
        {"class Dog inherits Animal { msg f: (o: Animal) -> int32 { return o id; } }", "sema.privateField", "a private field of 'Animal'"},
        {"class Dog inherits Animal { msg f: (o: Animal) { o id := 3; } }", "sema.privateField", "a private field of 'Animal'"},
        {"class Dog inherits Animal { msg f: (o: Dog) -> string { return o.name; } }", "sema.privateField", "use the accessor instead: 'o name'"},
        {"class Dog inherits Animal { msg f: (o: Dog) { o.name := \"a\"; } }", "sema.privateField", "use the accessor instead: 'o name'"},
        {"class Dog inherits Animal { msg f: (o: Dog) -> int32 { return o key; } }", "sema.privateMessage", "'Dog' has it only on 'self'"},
        {"extends Cat { msg f: (o: Animal) -> int32 { return o key; } }", "sema.privateMessage", "'Cat' has it only on 'self'"},
        {"msg f: (o: Animal) -> int32 { return o key; }", "sema.privateMessage", "only the messages of 'Animal' can send it"},
        {"extends Log { msg f: (o: Log) { o up; } }", "sema.privateMessage", "'Log' is @[shareable]"},
    };
    for (const Case& c : refused) {
        auto a = analyzeMain("return 0;", "", pets + c.item);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.item << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.item << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.item << "\n" << a->text();
    }
}

TEST(Semantic, ReadableFields)
{
    const std::string pets = "@[protocol] class Aged { msg age -> int32; }\n@[protocol] class Aging { msg age -> int32; msg age := (n: int32); }\n"
                             "record Spot { x: int32; }\n"
                             "class Animal implements Aged { readable { age: int32 := 1; tags: array of: string; spot: Spot; @[atomic] meals: int32; }\n"
                             "    public { name: string; }\n"
                             "    msg grow: (o: Animal) { age := 2; age incr; self age := 3; spot.x := 4; tags add: \"a\"; meals add: 1; meals incr;\n"
                             "        o.age := 2; o age := 3; o age incr; o tags add: \"b\"; o meals add: 1; } }\n";
    const char* allowed[] = {
        "msg f: (a: Animal) -> int32 { return a age + (a spot).x + a meals; }",
        "msg f { a := Animal age: 3 name: \"x\"; a grow: a; }",
        "class Dog inherits Animal { msg f { age := 3; self age := 4; super age := 5; tags add: \"d\"; self tags add: \"e\"; meals incr; } }",
        "class Dog inherits Animal { @[override] msg age -> int32 { return 7; } }",
        // Its setter isn't Animal's to override: this is a message of Dog.
        "class Dog inherits Animal { msg age := (n: int32) { age := n; } } msg f: (d: Dog) { d age := 3; d age incr; }",
        "class Form { readable { check: block { int32 -> bool }; } } msg f { b := Form check: { [n] return n > 0; }; }",
        "class Odd { readable { readable: int32; } msg readable: (readable: int32) { } }",
    };
    for (const char* item : allowed) {
        auto a = analyzeMain("return 0;", "", pets + item);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << item << "\n" << a->text();
    }
    struct Case {
        const char* item;
        const char* code;
        const char* expected;
    };
    const Case refused[] = {
        {"msg f: (a: Animal) { a age := 3; }", "sema.readOnlyField", "only the code of 'Animal' can change it"},
        {"msg f: (a: Animal) { a age incr; }", "sema.notAssignable", "'readable { }' section of 'Animal'"},
        {"msg f: (a: Animal) { a tags add: \"x\"; }", "sema.notAssignable", "'readable { }' section of 'Animal'"},
        {"msg f: (a: Animal) { a tags at: 0 put: \"x\"; }", "sema.notAssignable", "'readable { }' section of 'Animal'"},
        {"msg f: (a: Animal) { a meals add: 1; }", "sema.readOnlyField", "'meals'"},
        {"msg f: (a: Animal) { a meals incr; }", "sema.readOnlyField", "'meals'"},
        {"msg f: (a: Animal) { a.age := 3; }", "sema.privateField", "use the accessor instead: 'a age'"},
        {"class Dog inherits Animal { msg f: (o: Dog) { o age := 3; } }", "sema.readOnlyField", "'Dog' has it only on 'self'"},
        {"class Dog inherits Animal { msg f: (o: Dog) { o tags add: \"x\"; } }", "sema.notAssignable", "'Dog' has it only on 'self'"},
        {"class Dog inherits Animal { msg age -> int32 { return 7; } }", "sema.missingOverride", ""},
        {"class Dog inherits Animal { @[override] msg age := (n: int32) { } }", "sema.nothingToOverride", ""},
        {"class Dog implements Aging { readable { age: int32; } }", "sema.missingRequiredMessage", "'age:='"},
        {"class Lock { readable { @[mutex] n: int32; } }", "sema.invalidAttribute", "also lets the block change it"},
        {"@[shareable] class Log { readable { n: Animal; } }", "sema.notShareable", ""},
    };
    for (const Case& c : refused) {
        auto a = analyzeMain("return 0;", "", pets + c.item);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.item << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.item << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.item << "\n" << a->text();
    }
    auto set = analyzeMain("return 0;", "", "@[reflect: invoke] class Rect { readable { w: int32; } } msg f: (r: Rect) { Rect class set: \"w\" of: r to: 3; }");
    EXPECT_TRUE(set->hasCode("sema.readOnlyField")) << set->text();
}

TEST(Semantic, ArraysAndTuplesOfObjectsNeedAFirstValue)
{
    const std::string shared = "@[protocol] class Named { msg n -> int32; }\n"
                               "class Car implements Named { public { size: int32; } msg n -> int32 { return 4; } }\n"
                               "class Shape { msg area -> int32; } class Dot inherits Shape { msg area -> int32 { return 0; } }\n"
                               "enum Late { car: Car; none; } record Spot { x: int32; }\n"
                               "@[shareable] class Safe { private { k: int32; } }\n";
    const char* allowed[] = {
        "msg f { a: array of: string by: [0 to: 3]; b: array of: int32 by: [0 to: 3]; c: array of: Spot by: [0 to: 3]; d: array of: [array of: Car] by: [0 to: 3]; }",
        "msg f { t: tuple [string, array of: Car, int32, Spot]; u: tuple [Car?, tuple [Named?, int32]]; }",
        "msg f { a: array of: Car? by: [0 to: 3]; b: array of: Class? by: [0 to: 3]; c: array of: tuple [Car, int32]; d: tuple [Car, int32]?; }",
        "msg f { c: Car; a: array of: Car by: [0 to: 1] := [c, c]; t: tuple [Car, int32] := [c, 1]; }",
        "class H { public { a: array of: Car by: [0 to: 1]; } } msg f: (g: array of: Car by: [0 to: 1]) { h := H a: g; }",
        "class H { private { t: tuple [Car, int32] := [Car size: 1, 2]; o: tuple [Car?, int32]; } } msg f { h: H; }",
        "@[threadLocal] t: tuple [string, Safe?];",
        "msg f { t: [Task of: int32]?; s: Semaphore?; w: TaskPool?; q := TaskPool threads: 1; u: Task := q start: { }; u wait; a: array of: Task; }",
        "class H { public { s: Semaphore; } private { p: TaskPool? ; q: TaskPool := TaskPool threads: 1; } } msg f: (g: Semaphore) { h := H s: g; }",
    };
    for (const char* item : allowed) {
        auto a = analyzeMain("return 0;", "", shared + item);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << item << "\n" << a->text();
    }
    struct Case {
        const char* item;
        const char* code;
        const char* expected;
    };
    const Case refused[] = {
        {"msg f { a: array of: Car by: [0 to: 3]; }", "sema.missingInitializer", "declare it 'array of: Car? by: [0 to: 3]'"},
        {"msg f { a: array of: Named by: [0 to: 3]; }", "sema.missingInitializer", "declare it 'array of: Named? by: [0 to: 3]'"},
        {"msg f { a: array of: Shape by: [0 to: 3]; }", "sema.missingInitializer", "declare it 'array of: Shape? by: [0 to: 3]'"},
        {"msg f { a: array of: Class by: [0 to: 3]; }", "sema.missingInitializer", "declare it 'array of: Class? by: [0 to: 3]'"},
        {"msg f { t: tuple [Car, int32]; }", "sema.missingInitializer", "declare it 'tuple [Car?, int32]'"},
        {"msg f { t: tuple [car: Named, k: int32]; }", "sema.missingInitializer", "declare it 'tuple [car: Named?, k: int32]'"},
        {"msg f { t: tuple [Late, int32]; }", "sema.missingInitializer", "declare it 'tuple [Late?, int32]'"},
        {"msg f { t: tuple [block { int32 -> int32 }, int32]; }", "sema.missingInitializer", "declare it 'tuple [block { int32 -> int32 }?, int32]'"},
        {"msg f { t: tuple [Task of: int32, int32]; }", "sema.missingInitializer", "declare it 'tuple [[Task of: int32]?, int32]'"},
        {"msg f { a: array of: [array of: Car by: [0 to: 1]] by: [0 to: 3]; }", "sema.missingInitializer", "nothing makes the 'Car'"},
        {"msg f { a: array of: tuple [int32, Car] by: [0 to: 3]; }", "sema.missingInitializer", "declare it 'array of: tuple [int32, Car?] by: [0 to: 3]'"},
        {"msg f { t: tuple [int32, tuple [Car, int32], Named]; }", "sema.missingInitializer", "declare it 'tuple [int32, tuple [Car?, int32], Named?]'"},
        {"@[alias] type Cars := array of: Car by: [0 to: 3]; msg f { a: Cars; }", "sema.missingInitializer", "Car? by: [0 to: 3]'"},
        {"@[threadLocal] a: array of: Safe by: [0 to: 3];", "sema.missingInitializer", "declare it 'array of: Safe? by: [0 to: 3]'"},
        {"@[threadLocal] t: tuple [Safe, int32];", "sema.missingInitializer", "declare it 'tuple [Safe?, int32]'"},
        {"@[compiletime] msg z -> int32 { a: array of: Car by: [0 to: 3]; return (a at: 0) size; } @[constant] K := self z;", "sema.missingInitializer", "'a' needs a value"},
        {"class H { public { a: array of: Car by: [0 to: 3]; } } msg f { h: H; }", "sema.uninitializedReference", "a: …"},
        {"class H { public { a: tuple [Car, int32]; n: int32; } } msg f { h := H n: 1; }", "sema.missingConstructorArgument", "a:"},
        {"class H { public { a: tuple [Car, int32]; } } class I { private { h: H; } }", "sema.uninitializedReference", "'H' can't be built"},
        {"class H { private { a: array of: Car by: [0 to: 3]; } }", "sema.missingInitializer", "declare it 'array of: Car? by: [0 to: 3]'"},
        {"class H { private { t: tuple [Named, int32]; } }", "sema.missingInitializer", "declare it 'tuple [Named?, int32]'"},
        {"msg f { t: Task of: int32; }", "sema.missingInitializer", "declare it '[Task of: int32]?'"},
        {"msg f { t: Task; }", "sema.missingInitializer", "declare it 'Task?'"},
        {"msg f { s: Semaphore; }", "sema.missingInitializer", "declare it 'Semaphore?'"},
        {"msg f { w: TaskPool; }", "sema.missingInitializer", "declare it 'TaskPool?'"},
        {"@[threadLocal] s: Semaphore;", "sema.missingInitializer", "declare it 'Semaphore?'"},
        {"class H { public { t: Task of: int32; } } msg f { h: H; }", "sema.uninitializedReference", "t: …"},
        {"class H { public { s: Semaphore; n: int32; } } msg f { h := H n: 1; }", "sema.missingConstructorArgument", "s:"},
        {"class H { private { p: TaskPool; } }", "sema.missingInitializer", "declare it 'TaskPool?'"},
        {"enum E { pair: tuple [Car, int32]; none; } msg f { e: E; }", "sema.missingInitializer", "put a payload-less member first"},
    };
    for (const Case& c : refused) {
        auto a = analyzeMain("return 0;", "", shared + c.item);
        EXPECT_TRUE(a->hasCode(c.code)) << c.item << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.item << "\n" << a->text();
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.item << "\n" << a->text();
    }
}

// `@[open]` (P28-01): what the module itself may no longer assume.
TEST(Semantic, OpenClasses)
{
    auto analyzeModule = [](const std::string& interface, const std::string& implementation = "") {
        auto result = std::make_unique<Analyzed>();
        result->source = "module m, 1.0.0\n{\ninterface {\n" + interface + "\n}\nimplementation {\n" + implementation + "\n}\n}\n";
        result->parsed = bob::parser::parseSource(result->source, result->diagnostics);
        EXPECT_EQ(result->diagnostics.errorCount(), 0u) << result->text();
        bob::sema::analyze(result->parsed.unit, result->model, result->diagnostics, {});
        return result;
    };
    const std::string shared = "class Item { public { n: int32; } }\n"
                               "@[open] class View { public { x: int32; } @[open] msg draw: (i: Item) { } msg show: (i: Item) { self draw: i; }\n"
                               "  @[open, static] msg kind -> int32 { return 1; } @[static] msg plain -> int32 { return self kind; } }\n"
                               "class Button inherits View { } @[open] class Label inherits View { @[override] msg draw: (i: Item) { } }\n"
                               "class Closed { msg draw: (i: Item) { } }\n";

    auto a = analyzeModule(shared + "msg f: (v: View) b: (b: Button) c: (c: Closed) k: (k: Class of: View) -> int32 {\n"
                                    "  i1: Item; v draw: i1; i2: Item; b draw: i2; i3: Item; c draw: i3; i4: Item; v show: i4; w: View; w draw: i1; z := v copy; return k kind; }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    auto sendTo = [&](const std::string& selector, const std::string& className) {
        for (const auto& [id, send] : a->model.sends) {
            if (send.target != nullptr && send.target->selector == selector && send.classInfo != nullptr && send.classInfo->name == className) {
                return send.kind;
            }
        }
        return bob::sema::SendKind::constant;
    };
    EXPECT_EQ(sendTo("draw:", "View"), bob::sema::SendKind::vtableCall);
    EXPECT_EQ(sendTo("draw:", "Button"), bob::sema::SendKind::directMethodCall);
    EXPECT_EQ(sendTo("draw:", "Closed"), bob::sema::SendKind::directMethodCall);
    EXPECT_EQ(sendTo("show:", "View"), bob::sema::SendKind::directMethodCall);
    EXPECT_EQ(sendTo("copy", "View"), bob::sema::SendKind::vtableCall);
    EXPECT_EQ(sendTo("kind", "View"), bob::sema::SendKind::classVtableCall);
    auto onStack = [&](const std::string& name) {
        return std::any_of(a->model.stackObjects.begin(), a->model.stackObjects.end(), [&](const auto& each) { return each.second.local->name == name; });
    };
    EXPECT_FALSE(onStack("i1"));
    EXPECT_TRUE(onStack("i2"));
    EXPECT_TRUE(onStack("i3"));
    EXPECT_FALSE(onStack("i4"));
    EXPECT_FALSE(onStack("w"));
    for (const auto& message : a->model.messages) {
        if (message->owner != nullptr && message->selector == "draw:") {
            EXPECT_EQ(message->isOpen, message->owner->name == "View" || message->owner->name == "Label") << message->owner->name;
        }
    }

    const char* allowed[] = {
        "@[open] class A { msg go; } class B inherits A { msg go { } }",
        "class A { msg go; } @[open] class B inherits A { } msg f: (b: B) { b go; }",
        "@[open] class A { @[open, fails: int32] msg go { fail 3; } } class B inherits A { @[override] msg go { fail 4; } }",
        "@[open] class A { msg go { fail 3; } } msg f: (a: A) { a go ifFailed { }; }",
        "@[open] class A { @[open, noalloc] msg go { } } @[noalloc] msg f: (a: A) { a go; }",
        "@[open] class A { private { @[open] msg step { } } msg go { self step; } }",
        "@[open] class A { } msg f: (a: A) -> int32 { case a of { A: { return 1; } } }",
        "@[open] class A { } class B inherits A { } msg f: (a: A) -> int32 { case a of { B: { return 1; } } else { return 2; } }",
        "@[open] class A { public { n: int32; } @[static] msg make: (n: int32) -> Self { return self n: n; } } msg f: (k: Class of: A) -> A { return k make: 3; }",
    };
    for (const char* item : allowed) {
        auto each = analyzeModule(item);
        EXPECT_EQ(each->diagnostics.errorCount(), 0u) << item << "\n" << each->text();
    }
    struct Case {
        const char* item;
        const char* code;
        const char* expected;
    };
    const Case refused[] = {
        {"@[open] class A { @[open] msg go { fail 3; } }", "sema.declaredFailure", "is @[open] and declared without '@[fails: T]', so it can't fail; declare '@[fails: int32]' on it"},
        {"@[open] class A { @[open, fails: int32] msg go { fail \"x\"; } }", "sema.declaredFailure", "fails with a 'int32', not a 'string'"},
        {"@[open] class A { @[open] msg go { } } class B inherits A { @[override] msg go { fail 3; } }", "sema.declaredFailure", "is @[open] and declared without '@[fails: T]'"},
        {"@[open] class A { msg go; } class B inherits A { msg go { fail 3; } }", "sema.declaredFailure", "is @[open] and declared without '@[fails: T]'"},
        {"@[open] class A { @[open] msg go { } } @[noalloc] msg f: (a: A) { a go; }", "sema.noalloc.unknownTarget", "is @[open] and isn't declared @[noalloc]"},
        {"@[open] class A { } class B inherits A { } msg f: (a: A) -> int32 { case a of { B: { return 1; } } return 0; }", "sema.caseNotExhaustive", "any other class that is a 'A'"},
        {"@[open] class A { public { n: int32; } } msg f: (k: Class of: A) -> A { return k n: 3; }", "sema.missingConstructorArgument", "another module's class with more fields"},
        {"class A { @[open] msg go { } }", "sema.invalidOpen", "mark the class '@[open]' too"},
        {"@[open, protocol] class A { msg go; }", "sema.invalidOpen", "any module can implement"},
        {"@[protocol] class A { @[open] msg go; }", "sema.invalidOpen", "any module can implement"},
        {"@[open] class A { @[open] msg init { } }", "sema.invalidOpen", "own 'init' runs"},
        {"@[open] class A { @[open] msg destroy { } }", "sema.invalidOpen", "own 'destroy' runs"},
        {"@[open] class A { @[open] msg copy -> A { return self; } }", "sema.invalidOpen", "'copy' can't be @[open]"},
        {"@[open] class A { @[open, extern: \"C\"] msg go { } }", "sema.invalidOpen", "a C function"},
        {"@[open] class A { @[open, compiletime, static] msg go { } }", "sema.invalidOpen", "a @[compiletime] message"},
        {"@[open: 3] class A { }", "sema.invalidAttribute", "takes no value"},
    };
    for (const Case& c : refused) {
        auto each = analyzeModule(c.item);
        EXPECT_TRUE(each->hasCode(c.code)) << c.item << "\n" << each->text();
        EXPECT_NE(each->text().find(c.expected), std::string::npos) << c.item << "\n" << each->text();
        EXPECT_EQ(each->diagnostics.errorCount(), 1u) << c.item << "\n" << each->text();
    }
    auto hidden = analyzeModule("", "@[open] class A { @[open] msg go { } }");
    EXPECT_TRUE(hidden->hasCode("sema.invalidOpen")) << hidden->text();
    EXPECT_EQ(hidden->diagnostics.errorCount(), 1u) << hidden->text();
    auto program = analyzeMain("return 0;", "", "@[open] class A { @[open] msg go { } }");
    EXPECT_TRUE(program->hasCode("sema.invalidOpen")) << program->text();
}

TEST(Semantic, AbstractMessages)
{
    const std::string shapes = "class Shape { public { name: string; } msg area -> real64; msg twice -> real64 { return self area * 2.0; }\n"
                               "    @[static] msg titled: (n: string) -> Self { return self name: n; }\n"
                               "    @[static] msg other: (n: string) -> Self { return self titled: n; }\n"
                               "    @[static] msg family -> string { return \"f\"; } @[static] msg kind -> Class { return self; } }\n"
                               "class Circle inherits Shape { msg area -> real64 { return 3.0; } }\n"
                               "class Square inherits Shape { public { area: real64; } }\n";
    const char* allowed[] = {
        "msg f: (s: Shape) -> real64 { return s area + s twice; }",
        "msg f { c: Circle; s: Shape := c; o: Shape?; n := Shape family; }",
        "msg f { k: Class of: Shape := Circle; s := k titled: \"a\"; t := k name: \"b\"; c := k kind; }",
        "msg f { k: Class := Shape; b := Shape = k; }",
        "msg f { s := Circle titled: \"a\"; t := Square area: 2.0; }",
        "class Half inherits Shape { } class Full inherits Half { msg area -> real64 { return 1.0; } } msg f { x: Full; }",
        "class Half inherits Circle { @[override] msg area -> real64; } class Full inherits Half { msg area -> real64 { return 1.0; } } msg f { x: Full; }",
        "class Half inherits Shape { readable { area: real64; } } msg f { x: Half; }",
        "msg f: (s: Shape) { case s of { Circle: { return; } Square: { return; } } }",
        "class Half inherits Shape { } msg f: (s: Shape) { case s of { Circle: { return; } Square: { return; } } }",
        "class A { msg x: (n: int32) -> int32 { pre { check that: n > 0; } } } class B inherits A { msg x: (n: int32) -> int32 { return n; } } msg f { b: B; }",
        "class A { private { msg x; } msg y { self x; } } class B inherits A { private { msg x { } } } msg f { b: B; b y; }",
        "@[protocol] class P { msg d -> int32 { return 1; } } class A implements P { @[override] msg d -> int32; } class B inherits A { msg d -> int32 { return 2; } }",
        "class A { msg v -> int32; msg v := (n: int32); } class B inherits A { public { v: int32; } } msg f { a: A := B v: 1; a v := 5; a v incr; }",
        "class A { msg abstract; } class Holder { public { s: Shape; } } msg f { c: Circle; h := Holder s: c; }",
    };
    for (const char* item : allowed) {
        auto a = analyzeMain("return 0;", "", shapes + item);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << item << "\n" << a->text();
    }
    struct Case {
        const char* item;
        const char* code;
        const char* expected;
    };
    const Case refused[] = {
        {"msg f { s: Shape; }", "sema.abstractClass", "'Shape' is abstract: 'area' has no body, so 's' can't be built"},
        {"msg f { s := Shape name: \"a\"; }", "sema.abstractClass", "construct one of its subclasses"},
        {"msg f { s := Shape titled: \"a\"; }", "sema.abstractClass", "'titled:' constructs one"},
        {"msg f { s := Shape other: \"a\"; }", "sema.abstractClass", "'other:' constructs one"},
        {"msg f { k := Shape kind; }", "sema.abstractClass", "uses the class as a value"},
        {"msg f { k: Class of: Shape := Shape; }", "sema.typeMismatch", "only holds classes that can be constructed"},
        {"msg f { k: Class of: Shape := Shape class; }", "sema.typeMismatch", "only holds classes that can be constructed"},
        {"class Half inherits Shape { } msg f { h: Half; }", "sema.abstractClass", "'Half' is abstract: 'area' of 'Shape' has no body"},
        {"class Half inherits Circle { @[override] msg area -> real64; } msg f { h: Half; }", "sema.abstractClass", "'Half' is abstract: 'area' has no body"},
        {"class Half inherits Circle { msg area -> real64; }", "sema.missingOverride", ""},
        {"class Half inherits Shape { @[override] msg area -> real64 { return 1.0; } }", "sema.nothingToOverride", "'Shape' only declares it"},
        {"class Half inherits Shape { msg area -> int32 { return 1; } }", "sema.overrideMismatch", ""},
        {"class Half inherits Shape { public { area: int32; } }", "sema.overrideMismatch", "has another type"},
        {"class A { private { msg x -> int32; } } class B inherits A { public { x: int32; } }", "sema.overrideMismatch", "is private"},
        {"class Half inherits Shape { msg area -> real64 { return super area; } }", "sema.unknownMessage", "only declares 'area'"},
        {"class Holder { private { s: Shape; } }", "sema.uninitializedReference", "'Shape' is abstract"},
        {"msg f { h: Holder; } class Holder { public { s: Shape; } }", "sema.uninitializedReference", ""},
        {"class A { @[static] msg x -> int32; }", "sema.missingBody", "a class-side message"},
        {"class A { @[compiletime] msg x -> int32; }", "sema.missingBody", "a @[compiletime] message"},
        {"class A { @[abstract] msg x { } }", "sema.invalidAttribute", "without a body"},
        {"@[protocol] class P { msg x -> int32; } class A inherits Shape implements P { }", "sema.missingRequiredMessage", "'x'"},
        {"@[protocol] class P { msg d -> int32 { return 1; } } class A implements P { msg d -> int32; }", "sema.missingOverride", ""},
        {"msg f: (s: Shape) { case s of { Circle: { return; } } }", "sema.caseNotExhaustive", "(missing: Square)"},
        {"msg f: (s: Shape) { case s of { Circle: { return; } Square: { return; } Shape: { return; } } }", "sema.overlappingCaseLabels", ""},
        {"class Half inherits Shape { } msg f: (s: Shape) { if s supports: Half { } }", "sema.neverSupports", "no class below it can be constructed"},
        {"class A { @[noalloc] msg x; } class B inherits A { msg x { c: Circle; } }", "sema.noalloc.allocates", ""},
        {"class E { } class A { msg x; } class B inherits A { msg x { e: E; fail e; } } msg f: (a: A) { a x; }", "sema.unhandledFailure", "'E'"},
    };
    for (const Case& c : refused) {
        auto a = analyzeMain("return 0;", "", shapes + c.item);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.item << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.item << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.item << "\n" << a->text();
    }
}

TEST(Semantic, ContractsChangeOnlyLocals)
{
    const std::string shared = "record Spot { v: int32; }\n"
                               "class Bag { public { items: array of: int32; n: int32; } msg k := (v: int32) { n := v; } }\n"
                               "@[threadLocal] scratch: array of: int32;\n";
    const char* refused[] = {
        "class D { private { xs: array of: int32; } msg f { pre { xs add: 3; } } }",
        "class D { private { xs: array of: int32; } msg f { post { xs at: 0 put: 3; } } }",
        "class D { private { xs: array of: int32; } msg f { pre { check that: xs removeLast = 3; } } }",
        "class D { private { xs: dictionary of: int32; } msg f { pre { xs removeKey: \"a\"; } } }",
        "class D { private { xs: array of: int32 by: [0 to: 3]; } msg f { pre { xs at: 0 put: 3; } } }",
        "class D { private { b: array of: uint16 by: [0 to: 9]; } msg f { pre { \"a\" utf16Into: b; } } }",
        "class D { private { xs: array of: int32; } msg f { pre { g := { xs add: 3; }; g run; } } }",
        "class D { private { s: Spot; } msg f { pre { s.v := 3; } } }",
        "class D { msg f { pre { scratch add: 3; } } }",
        "class D { msg f: (b: Bag) { pre { b items add: 3; } } }",
        "class D { msg f: (b: Bag) { pre { b n := 3; } } }",
        "class D { msg f: (b: Bag) { pre { b k := 3; } } }",
        "class D inherits Bag { msg f { pre { super n := 3; } } }",
        "class D { private { @[atomic] n: int64; } msg f { pre { n add: 3; } } }",
        "class D { private { @[mutex] n: int64; } msg f { pre { n use: { [v] v := 3; }; } } }",
        "class D { private { @[mutex] n: array of: int64; } msg f { pre { n use: { [v] v add: 3; }; } } }",
        "class D { unsafe msg f: (p: pointer to: int32) { pre { p contents := 3; } } }",
        "class D { unsafe msg f: (p: pointer to: Spot) { pre { p.v := 3; } } }",
        "class D { unsafe msg f: (p: slice of: int32) { pre { p at: 0 put: 3; } } }",
    };
    for (const char* item : refused) {
        auto a = analyzeMain("return 0;", "", shared + item);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << item << "\n" << a->text();
        EXPECT_TRUE(a->hasCode("sema.contractChanges")) << item << "\n" << a->text();
    }
    const char* allowed[] = {
        "class D { private { xs: array of: int32; } msg f { pre { ys := xs; ys add: 3; check that: ys count = 1; } } }",
        "class D { msg f { pre { s: Spot; s.v := 3; s.v incr; check that: s.v = 4; } } }",
        "class D { msg f { pre { b: array of: int32 by: [0 to: 3]; b at: 0 put: 3; check that: (b at: 0) = 3; } } }",
        "class D { private { @[mutex] n: int64; } msg f { pre { n use: { [v] check that: v > 0; }; } } }",
        "class D { private { xs: array of: int32; } msg f { pre { check that: xs isEmpty; error { xs removeLast; fail 3; } } } }",
        "class D { private { xs: array of: int32; } msg f { xs add: 3; } }",
    };
    for (const char* item : allowed) {
        auto a = analyzeMain("return 0;", "", shared + item);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << item << "\n" << a->text();
    }
}

TEST(Semantic, ThreadLocals)
{
    auto good = analyzeMain("count := count + 1;\ncache add: count;\ndeep.level := cache at: 0;\ndeep.spot.x := 3;\n"
                            "t := { count := 5; return count + deep.level; } start;\nlast := Box value: 1;\nreturn t wait;",
                            "",
                            "@[threadLocal] count := 1;\n@[threadLocal] cache: array of: int32;\n@[threadLocal] last: Box?;\n"
                            "@[shareable] class Box { public { value: int32; } }\nrecord Spot { x: int32; }\n"
                            "namespace deep { @[threadLocal] level: int32; @[threadLocal] spot: Spot; }\n"
                            "@[constant] ONE := self next;\nmsg next -> int32 { count := count + 1; return count; }\n"
                            "@[threadLocal] lazy: int32 := self later;\nmsg later -> int32 { return if count = 0 { lazy } else { 1 }; }");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"return 0;", "@[threadLocal] a := b;\n@[threadLocal] b := a;", "sema.threadLocalCycle", "'a' is used while its own first value"},
        {"return 0;", "@[threadLocal] a: int32 := b;\n@[threadLocal] b: int32 := a;", "sema.threadLocalCycle", "'a' is used while its own first value"},
        {"return 0;", "@[threadLocal] a := self f;\nmsg f -> int32 { return a; }", "sema.threadLocalCycle", "write it: '@[threadLocal] a: T"},
        {"return 0;", "@[threadLocal] a := [];", "sema.cannotInferElement", "'a'"},
        {"return 0;", "@[threadLocal] a := self f ifFailed { fail 4; };\nmsg f -> int32 { fail 3; }", "sema.entryCantFail", "working it out can't fail"},
        {"return 0;", "@[threadLocal] a: int32;\n@[threadLocal] a: int32;", "sema.redeclared", "'a' is already declared"},
        {"return 0;", "@[weak, threadLocal] a: int32;", "sema.invalidAttribute", "'@[weak]' doesn't go on a @[threadLocal] variable"},
        {"return 0;", "@[threadLocal: 3] a: int32;", "sema.invalidAttribute", "takes no value"},
        {"@[threadLocal] a := 3;\nreturn a;", "", "sema.invalidThreadLocal", "goes on a declaration at unit level"},
        {"return 0;", "@[threadLocal] a: int32;\n@[constant] K := a;", "sema.invalidThreadLocal", "compile-time code can't use it"},
        {"return 0;", "@[threadLocal] a: int32;\n@[noalloc] msg f { a := 3; }", "sema.noalloc.allocates", "f uses @[threadLocal] 'a', which each thread makes"},
        {"return 0;", "@[threadLocal] a: int32;\n@[noalloc] msg f -> int32 { return a; }", "sema.noalloc.allocates", "f uses @[threadLocal] 'a'"},
        {"p := unsafe (a address);\nreturn 0;", "@[threadLocal] a: int32;", "sema.invalidAddress", "a @[threadLocal] variable has no address"},
        {"p := unsafe (s.r.v address);\nreturn 0;", "record R { v: int32; }\nnamespace s { @[threadLocal] r: R; }", "sema.invalidAddress",
         "a @[threadLocal] variable has no address"},
        {"[a, b] := [1, 2];\nreturn 0;", "@[threadLocal] a: int32;", "sema.notAssignable", "'a' is @[threadLocal]"},
        {"b: a;\nreturn 0;", "@[threadLocal] a: int32;", "sema.unknownType", "'a' is a variable, not a type"},
        {"a := \"x\";\nreturn 0;", "@[threadLocal] a: int32;", "sema.typeMismatch", "as 'int32'"},
        {"return 0;", "@[threadLocal] a: int32;\nmsg f: (x: int32) { pre { a := 3; check that: x = 0; } }", "sema.contractChanges", "must not change anything"},
        {"return 0;", "class Box { public { value: int32; } }\n@[threadLocal] a: Box?;", "sema.notShareable", "holds only what tasks can share, and a 'Box?' isn't"},
        {"return 0;", "@[threadLocal] a := { return 1; };", "sema.notShareable", "a block can reach variables"},
        {"if a <> nil { return a value; }\nreturn 0;", "@[shareable] class Box { public { value: int32; } }\n@[threadLocal] a: Box?;", "sema.optionalReceiver", "may be nil"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, ExecutorClasses)
{
    const std::string shared = "@[executor] ui;\n@[executor] files;\n@[protocol] class Named { msg name -> string; }\n"
                               "class Widget { public { width: int64; } msg area -> int64 { return width; } @[static] msg kind -> int64 { return 1; } }\n"
                               "@[runsOn: ui] class Window inherits Widget implements Named {\n"
                               "    public { title: string; peer: Window?; }\n    msg name -> string { return title; }\n    msg show { }\n"
                               "    @[async] msg rename: (t: string) { title := t; }\n    @[static] msg make -> Window { return Window title: \"a\"; }\n}\n"
                               "class App { public { win: Window; n: int64; } }\nmsg see: (n: Named) { }\nmsg wide: (n: Widget) { }\n";
    const auto analyzed = [&](const std::string& inWindow, const std::string& inMain, const std::string& items) {
        return analyzeMain(inMain + "\nreturn 0;", "", shared + "msg with: (w: Window) { " + inWindow + " }\n" + items);
    };
    struct Case {
        const char* with;
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        // `w` is a Window that code of any thread holds.
        {"w show;", "", "", "sema.wrongExecutor", "make 'show' @[async] and send it with 'async'"},
        {"x := w title;", "", "", "sema.wrongExecutor", "use its field 'title'"},
        {"w title := \"b\";", "", "", "sema.wrongExecutor", "use its field 'title'"},
        {"x := w width;", "", "", "sema.wrongExecutor", "use its field 'width'"},
        {"x := w area;", "", "", "sema.wrongExecutor", "send it 'area' plainly"},
        {"x := w copy;", "", "", "sema.wrongExecutor", "send it 'copy' plainly"},
        {"{ w show; } start;", "", "", "sema.wrongExecutor", "send it 'show'"},
        {"self see: w;", "", "", "sema.wrongExecutor", "use it as a 'Named'"},
        {"self wide: w;", "", "", "sema.wrongExecutor", "use it as a 'Widget'"},
        {"n: Named := w;", "", "", "sema.wrongExecutor", "use it as a 'Named'"},
        {"n: Named? := w;", "", "", "sema.wrongExecutor", "use it as a 'Named'"},
        {"xs: array of: Widget; xs add: w;", "", "", "sema.wrongExecutor", "use it as a 'Widget'"},
        {"b: Widget; xs := [w, b];", "", "", "sema.wrongExecutor", "use it as a 'Widget'"},
        {"b: Widget; x := if b width = 1 { w } else { b };", "", "", "sema.wrongExecutor", "use it as a 'Widget'"},
        {"b: Widget; f := { if b width = 1 { return w; } return b; };", "", "", "sema.wrongExecutor", "use it as a 'Widget'"},
        // Making one, a field's own included.
        {"", "x: Window;", "", "sema.wrongExecutor", "can't make one"},
        {"", "x := Window title: \"a\";", "", "sema.wrongExecutor", "can't make one"},
        {"", "x := Window make;", "", "sema.wrongExecutor", "send it 'make' plainly"},
        {"", "x := Window kind;", "", "sema.wrongExecutor", "send it 'kind' plainly"},
        {"", "c := Window; x := c make;", "", "sema.wrongExecutor", "send it 'make' plainly"},
        {"", "a: App;", "", "sema.wrongExecutor", "can't make one"},
        {"", "", "@[threadLocal] first: Window;", "sema.wrongExecutor", "can't make one"},
        {"", "a := App n: 1;", "", "sema.wrongExecutor", "can't make one"},
        {"", "ui run: { x: Window; { x show; } start; };", "", "sema.wrongExecutor", "send it 'show' plainly"},
        {"", "files run: { x: Window; };", "", "sema.wrongExecutor", "can't make one"},
        {"", "ui run: { x: Window; (async x rename: \"a\") wait; };", "", "sema.waitOnOwnQueue", "could never start"},
        {"", "", "@[runsOn: ui] class V { msg f { { self g; } start; } msg g { } }", "sema.wrongExecutor", "send it 'g' plainly"},
        {"", "", "@[runsOn: ui] class V { public { n: int64; } msg f { { x := n; } start; } }", "sema.wrongExecutor", "use its field 'n'"},
        {"", "", "extends Window { msg big { self show; } }\nmsg h: (w: Window) { w big; }", "sema.wrongExecutor", "send it 'big' plainly"},
        {"", "", "@[runsOn: ui] class L { msg do: (b: block { int64 -> bool }) { b run: 1; } }\nmsg h: (l: L) { for x in l { } }", "sema.wrongExecutor",
         "send it 'do:' plainly"},
        // Declarations.
        {"", "", "@[runsOn: files] class V inherits Window { }", "sema.invalidRunsOn", "'V' runs on 'ui', as 'Window' does, so not on 'files'"},
        {"", "", "@[runsOn: ui, shareable] class V { }", "sema.invalidRunsOn", "it's @[shareable] too"},
        {"", "", "@[runsOn: ui, protocol] class V { msg f; }", "sema.invalidRunsOn", "a protocol has no objects of its own"},
        {"", "", "@[runsOn: nope] class V { }", "sema.unknownExecutor", "'nope'"},
        {"", "", "@[runsOn] class V { }", "sema.invalidAttribute", "takes the name of an executor"},
        {"", "", "@[runsOn: ui] class V { @[runsOn: files] msg f { } }", "sema.invalidRunsOn", "'V' runs on 'ui'"},
        {"", "", "@[runsOn: ui] class V { @[async] msg f: (b: Widget) { } }", "sema.notShareable", "can't be a 'Widget'"},
        {"", "ui assume: 3;", "", "sema.inlinedNeedsBlock", "'ui assume: { … }'"},
    };
    for (const Case& c : cases) {
        auto a = analyzed(c.with, c.body, c.items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.with << c.body << c.items << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.with << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.with << c.body << c.items << "\n" << a->text();
    }
    const Case allowed[] = {
        {"async w rename: \"b\";", "", ""},
        {"{ x := w; async x rename: \"c\"; } start;", "", ""},
        {"xs := [w]; check that: xs count = 1 and w = w;", "", ""},
        {"a := App win: w;", "", ""},
        {"ui assume: { w show; self see: w; x := w copy; };", "", ""},
        {"", "ui run: { x: Window; x show; self see: x; self wide: x; a: App; f := { x show; }; f run; ui assume: { x show; }; };", ""},
        {"", "", "class V inherits Window { msg f { title := \"x\"; self show; } }"},
        {"", "", "@[runsOn: ui] class V inherits Window { @[runsOn: ui] msg f { } msg init { self f; } msg destroy { self f; } }"},
        {"", "", "@[runsOn: ui] class V inherits Widget { @[override] msg area -> int64 { return 2; } }"},
        {"", "", "@[runsOn: ui] class V { @[async] msg f: (w: Window) -> Window { return w; } }"},
    };
    for (const Case& c : allowed) {
        auto a = analyzed(c.with, c.body, c.items);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << c.with << c.body << c.items << "\n" << a->text();
    }
}

// A generic class's code is checked in its block, used or not, and again with the types that fill it in.
TEST(Semantic, ExecutorsInGenericBlocks)
{
    const std::string shared = "@[executor] ui;\n@[runsOn: ui] class Label { public { title: string; } msg show { } msg rank -> int64 { return 1; } }\n"
                               "generic [T: type] { requires T { msg rank -> int64; }\n"
                               "    class Best { public { v: T; } msg go -> int64 { return v rank; } }\n"
                               "    @[runsOn: ui] class Top { public { v: T; } msg go -> int64 { return v rank; } }\n"
                               "    extends array of: T { msg total -> int64 { sum: int64 := 0; for each in self { sum := sum + each rank; } return sum; } } }\n"
                               "generic [T: type] { @[runsOn: ui] class Pane { public { items: array of: T; } msg push: (v: T) { items add: v; } @[async] msg size -> int64 { return items count; } }\n"
                               "    class Holder { public { v: T; } } }\n";
    struct Case {
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        // Nobody uses these.
        {"generic [T: type] { class G { public { v: T; } msg f: (l: Label) { l show; } } }", "sema.wrongExecutor", "send it 'show' plainly"},
        {"generic [T: type] { extends array of: T { msg f: (l: Label) { l show; } } }", "sema.wrongExecutor", "send it 'show' plainly"},
        {"generic [T: type] { @[runsOn: ui] class G { public { v: T; } msg f: (l: Label) { { l show; } start; } } }", "sema.wrongExecutor", "send it 'show' plainly"},
        {"generic [T: type] { @[runsOn: nope] class G { public { v: T; } } }", "sema.unknownExecutor", "'nope'"},
        {"generic [T: type] { @[runsOn: ui, shareable] class G { public { v: int64; } } }", "sema.invalidRunsOn", "it's @[shareable] too"},
        // Only the types that fill it in make it wrong.
        {"msg f: (b: Best of: Label) { }", "sema.wrongExecutor", "'Best of: Label' can't be made: 'Label' is @[runsOn: ui]"},
        {"msg f: (l: array of: Label) -> int64 { return l total; }", "sema.wrongExecutor", "'array of: Label' can't have 'total'"},
        {"msg f { pane: Pane of: int64; }", "sema.wrongExecutor", "'Pane of: int64' is @[runsOn: ui]"},
        {"msg f: (p: Pane of: int64) { p push: 1; }", "sema.wrongExecutor", "send it 'push:' plainly"},
        {"msg f { h: Holder of: Label; }", "sema.wrongExecutor", "'Label' is @[runsOn: ui]"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;", "", shared + c.items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.items << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.items << "\n" << a->text();
    }
    for (const char* items : {"msg f: (t: Top of: Label) { ui run: { t go; }; }", "msg f: (p: Pane of: Label) -> int64 { return (async p size) wait; }",
                              "msg f: (l: Label) { h: Holder of: Label := (Held v: l); { x := h v; } run; }\n@[alias] type Held := Holder of: Label;",
                              "msg f { ui run: { pane: Pane of: Label; pane push: (Label title: \"a\"); }; }"}) {
        auto a = analyzeMain("return 0;", "", shared + items);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << items << "\n" << a->text();
    }
}

TEST(Semantic, Executors)
{
    const std::string shared = "@[executor] ui;\n@[executor] files;\n"
                               "@[runsOn: ui, async] msg note: (n: int64) -> int64 { return n; }\n"
                               "@[runsOn: ui] msg total -> int64 { return 3; }\n";
    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        // Only code known to run on `ui` sends `total`.
        {"x := self total;", "", "sema.wrongExecutor", "inside 'ui run: { … }'"},
        {"ui run: { { x := self total; } start; };", "", "sema.wrongExecutor", "'total' is @[runsOn: ui]"},
        {"ui run: { } wakeWith: { x := self total; };", "", "sema.wrongExecutor", "'total' is @[runsOn: ui]"},
        {"", "@[runsOn: files] msg f -> int64 { return self total; }", "sema.wrongExecutor", "'total' is @[runsOn: ui]"},
        {"", "@[constant] K := self total;", "sema.wrongExecutor", "'total' is @[runsOn: ui]"},
        {"", "@[threadLocal] a := self total;", "sema.wrongExecutor", "'total' is @[runsOn: ui]"},
        {"", "extends int64 { @[runsOn: ui] msg twice -> int64 { return self * 2; } }\nmsg f: (n: int64) -> int64 { return n twice; }", "sema.wrongExecutor", "'twice'"},
        {"ui runUntilStopped;", "", "sema.wrongExecutor", "does the work of 'ui'"},
        {"x := ui runPending;", "", "sema.wrongExecutor", "does the work of 'ui'"},
        {"ui run: { ui run: { }; };", "", "sema.wrongExecutor", "runs on 'ui' already"},
        {"ui run: { x := (async self note: 1) wait; };", "", "sema.waitOnOwnQueue", "could never start"},
        // What an executor is, and isn't.
        {"ui go;", "", "sema.unknownMessage", "runUntilStopped"},
        {"ui run: 3;", "", "sema.inlinedNeedsBlock", "'ui run: { … }'"},
        {"f := { }; ui run: f;", "", "sema.inlinedNeedsBlock", "'ui run: { … }'"},
        {"ui run: { } wakeWith: 3;", "", "sema.startNeedsBlock", "'wakeWith:'"},
        {"ui run: { } wakeWith: { return 3; };", "", "sema.typeMismatch", "answers nothing"},
        {"n := 1; ui run: { } wakeWith: { n := 2; };", "", "sema.startedBlockAssigns", "'n'"},
        {"x := ui;", "", "sema.cannotInfer", "'executor'"},
        {"x: ui;", "", "sema.unknownType", "'ui' is an executor, not a type"},
        // Declarations.
        {"", "@[executor] files;", "sema.redeclared", "'files' is already declared"},
        {"", "@[executor: 3] x;", "sema.invalidAttribute", "takes no value"},
        {"", "@[executor, weak] x;", "sema.invalidAttribute", "'@[weak]' doesn't go on an executor"},
        {"", "@[executor] 3 + 4;", "sema.invalidExecutor", "by its name alone"},
        {"", "@[runsOn: nope] msg f { }", "sema.unknownExecutor", "'nope' isn't an executor declared here"},
        {"", "class Box { }\n@[runsOn: Box] msg f { }", "sema.unknownExecutor", "'Box' isn't an executor;"},
        {"", "@[runsOn] msg f { }", "sema.invalidAttribute", "takes the name of an executor"},
        {"", "@[runsOn: 3] msg f { }", "sema.invalidAttribute", "takes the name of an executor"},
        {"", "class Box { @[runsOn: ui] msg f { } }", "sema.invalidRunsOn", "mark the whole class"},
        {"", "@[extern: \"C\", runsOn: ui] msg f: (n: int32) { }", "sema.invalidRunsOn", "C calls it"},
        {"", "@[compiletime, runsOn: ui] msg f { }", "sema.invalidRunsOn", "inside the compiler"},
        {"", "class A { @[static, runsOn: ui] msg f { } }\nclass B inherits A { @[static, override] msg f { } }", "sema.overrideMismatch",
         "is '@[runsOn: ui]', so it must be too"},
        {"", "class A { @[static] msg f { } }\nclass B inherits A { @[static, override, runsOn: ui] msg f { } }", "sema.overrideMismatch",
         "runs on any thread"},
        {"", "@[noalloc] msg f { ui stop; }", "sema.noalloc.unknownTarget", "sends 'stop' to the executor 'ui'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(std::string(c.body) + "\nreturn 0;", "", shared + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
    const char* allowed[] = {
        "ui stop;",
        "ui run: { x := self total; };",
        "ui run: { g := { return self total; }; x := g run; };",
        "ui run: { for i in 1 to: 3 { if i = 2 { x := self total; } } };",
        "ui run: { files run: { x := self total; async self note: 1; }; };",
        "ui run: { files run: { x := self total; } wakeWith: { ui stop; }; };",
        "x := ui run: { return self total; };",
        "t := async self note: 4; x := t wait;",
    };
    for (const char* body : allowed) {
        auto a = analyzeMain(std::string(body) + "\nreturn 0;", "", shared);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
    }
}

TEST(Semantic, EqualityCannotBeDeclared)
{
    const char* rejected[] = {
        "class A { msg = (o: A) -> bool { return true; } }",
        "class A { msg <> (o: A) -> bool { return true; } }",
        "class A { @[static] msg = (o: A) -> bool { return true; } }",
        "class A { } extends A { msg = (o: A) -> bool { return true; } }",
        "@[protocol] class P { msg = (o: P) -> bool; }",
        "msg = (o: int32) -> bool { return true; }",
    };
    for (const char* items : rejected) {
        auto a = analyzeMain("return 0;", "", items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << items << "\n" << a->text();
        EXPECT_TRUE(a->hasCode("sema.reservedSelector")) << items << "\n" << a->text();
        EXPECT_NE(a->text().find("sameAs:"), std::string::npos) << items << "\n" << a->text();
    }
    auto a = analyzeMain("return 0;", "", "class A { msg < (o: A) -> bool { return true; } msg sameAs: (o: A) -> bool { return self = o; } }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
}

TEST(Semantic, CaseOverClasses)
{
    const std::string items = "@[protocol] class Barker { msg bark -> int32; }\n@[protocol] class Loud inherits Barker { }\n"
                              "class Animal { public { name: string; } }\n"
                              "class Dog inherits Animal implements Barker { msg bark -> int32 { return 1; } }\nclass Husky inherits Dog implements Loud { }\n"
                              "class Cat inherits Animal { msg purr { } }\nclass Rock { }";
    const auto analyzed = [&](const std::string& messages) { return analyzeMain("return 0;", messages, items); };
    const char* accepted[] = {
        "msg f: (a: Animal) -> int32 { case a of { Dog: { return a bark; } Cat: { a purr; return 0; } Animal: { return 2; } } }",
        "msg f: (a: Animal) -> int32 { return case a of { Husky: { 1 } Barker: { [b] b bark + b name graphemes count asInt32 } } else { 0 }; }",
        "msg f: (b: Barker) -> string { case b of { Dog: { [d] return d name; } Barker: { return \"\\(b bark)\"; } } }",
        "msg f: (a: Animal) -> int32 { if a supports: Barker { case a of { Husky: { return 1; } Dog: { return a bark; } } } return 0; }",
        "msg f: (a: Animal) -> int32 { case a of { Dog: { [d] return a bark + d bark; } } else { return 0; } }",
        "msg f: (d: Husky) -> int32 { case d of { Husky: { return 1; } } }",
        "msg f: (a: Animal) -> Dog? { return case a of { Dog: { [d] d } } else { nil }; }",
        "msg f: (a: Animal) { case a of { Dog, Cat: { [x] y := x name; } Animal: { } } }",
        "@[noalloc] msg f: (a: Animal) -> int32 { case a of { Dog: { [d] return d bark; } } else { return 0; } }",
    };
    for (const char* message : accepted) {
        auto a = analyzed(message);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << message << "\n" << a->text();
    }
    struct Case {
        const char* message;
        const char* code;
        const char* expected;
    };
    const Case rejected[] = {
        {"msg f: (a: Animal) { case a of { Dog: { } } }", "sema.caseNotExhaustive", "(missing: Animal, Cat)"},
        {"msg f: (a: Animal) { case a of { Dog: { } Cat: { } } }", "sema.caseNotExhaustive", "(missing: Animal)"},
        {"msg f: (b: Barker) { case b of { Dog: { } } }", "sema.caseNotExhaustive", "any other class that is a 'Barker'"},
        {"msg f: (a: Animal) { case a of { Animal: { } Dog: { } } }", "sema.overlappingCaseLabels", "'Animal' takes every 'Dog' first"},
        {"msg f: (a: Animal) { case a of { Dog: { } Barker: { } } else { } }", "sema.overlappingCaseLabels", "earlier ones take every 'Barker'"},
        {"msg f: (a: Animal) { case a of { Rock: { } } else { } }", "sema.neverSupports", "no 'Animal' is a 'Rock'"},
        {"msg f: (a: Animal) { if a supports: Barker { case a of { Cat: { } } else { } } }", "sema.neverSupports", "that's also a 'Barker'"},
        {"msg f: (a: Animal) { if a supports: Barker { if a supports: Cat { } } }", "sema.neverSupports", "that's also a 'Barker'"},
        {"msg f: (a: Animal) { case a of { 5: { } } else { } }", "sema.caseLabelNotType", "names a class or a protocol"},
        {"msg f: (a: Animal?) { case a of { Dog: { a bark; } Animal: { } } }", "sema.invalidCaseSubject", "may be nil"},
        {"msg f: (a: Animal) { case a of { Dog: { } } else { a bark; } }", "sema.unknownMessage", "'Animal'"},
        {"msg f: (a: Animal) { x := a; case x of { Cat: { x := Animal name: \"n\"; x purr; } } else { } }", "sema.unknownMessage", "'Animal'"},
        {"msg f: (a: Animal) { case a of { Dog: { [x, y] } } else { } }", "sema.invalidCaseBinding", "at most one"},
        {"msg f: (a: Animal) { case a of { Cat: { [c: Dog] } } else { } }", "sema.typeMismatch", "it's a 'Cat' here"},
        {"msg f: (a: Animal) { case a class of { Dog: { } } else { } }", "sema.invalidCaseSubject", "Class of: Animal"},
    };
    for (const Case& c : rejected) {
        auto a = analyzed(c.message);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.message << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.message << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.message << "\n" << a->text();
    }
}

TEST(Semantic, ClassRulesMisc)
{
    auto a = analyzeMain("p: P;\nreturn 0;", "",
                         "@[protocol] class P { }\nclass C inherits P { }\nrecord R { c: P; }");
    EXPECT_TRUE(a->hasCode("sema.newProtocol")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.invalidBase")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.referenceInRecord")) << a->text();
}

TEST(Semantic, MiscTypeRules)
{
    auto a = analyzeMain("u: uint8 := 3;\nn := u negated;\nr := 2.5 % 1.0;\nk := 1 to: 3;\nt := p;\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.unsignedNegate")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.intervalOutsideFor")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.cannotInfer")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.unsupported")) << a->text();
}

TEST(Semantic, EnumsAreDistinctAndCasesExhaustive)
{
    auto a = analyzeMain("c := Color red;\nn: int32 := c;\nd := Color purple;\ncase c of { Color red: { } }\nreturn 0;", "",
                         "enum Color { red; green; }\nenum Bad : uint8 { a := 255; b; }\nenum Twice { x := 1; y := 1; }");
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.unknownMember")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.caseNotExhaustive")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.literalOutOfRange")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.duplicateEnumValue")) << a->text();
    EXPECT_NE(a->text().find("missing: green"), std::string::npos) << a->text();
}

TEST(Semantic, SetsOfEnumsHoldZeroTo63)
{
    const std::string items = "enum Fits { a; z := 63; }\nenum Wide { a; b := 64; c := 200; }\nenum Signed : int8 { low := -1; high := 2; }\n"
                              "enum Huge : uint64 { a; top := 18446744073709551615; }\n";
    const std::string wide = "a set of an enum holds values 0 to 63, and 'Wide b' is 64; use 'hashtable keys: Wide values: bool' instead";
    struct Case {
        const char* body;
        const char* items;
        std::string expected;
    };
    const Case cases[] = {
        {"s: set of: Fits := [Fits a, Fits z];\nt: set;\nt := [Fits z];\nh: hashtable keys: Wide values: bool;\nh at: Wide b put: true;", "", ""},
        {"s: set of: Wide := [Wide b];\nn := s count;", "", wide},
        {"s: set;\ns add: Wide b;", "", wide},
        {"s: set;\ns := [Wide b];", "", wide},
        {"s: set := [Wide a];", "", wide},
        {"s := (set of: Wide) fromValue: 1;", "", wide},
        {"", "record Holder { seen: set of: Wide; }", wide},
        {"s: set of: Signed;", "", "'Signed low' is -1; use 'hashtable keys: Signed values: bool' instead"},
        {"s: set of: Huge;", "", "'Huge top' is 18446744073709551615;"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(std::string(c.body) + "\nreturn 0;", "", items + c.items);
        if (c.expected.empty()) {
            EXPECT_EQ(a->diagnostics.errorCount(), 0u) << c.body << a->text();
            continue;
        }
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.body << c.items << a->text();
        EXPECT_TRUE(a->hasCode("sema.enumSetRange")) << c.body << c.items << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << a->text();
    }
}

TEST(Semantic, SubrangesCheckConstantsAndDistinctTypesDontMix)
{
    auto a = analyzeMain("p: Percent := 150;\nq: Percent := 50;\nwide := q + 1;\nphys := PhysAddr fromValue: 1u64;\nv: VirtAddr := phys;\nreturn 0;", "",
                         "type Percent := 0 to: 100;\ntype PhysAddr := uint64;\ntype VirtAddr := uint64;");
    EXPECT_TRUE(a->hasCode("sema.literalOutOfRange")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text();
    EXPECT_EQ(localNamed(*a, "wide")->type->name, "uint8");
    EXPECT_EQ(localNamed(*a, "q")->type->name, "Percent");
}

// The hint has to be code that compiles.
TEST(Semantic, MixedNumbersSayHowToConvert)
{
    const std::string types = "type PhysAddr := uint64;\ntype VirtAddr := uint64;\ntype Meters := real64;\ntype Short := uint16;\ntype Page := PhysAddr;";
    const std::string values = "u: uint64 := 5; i: int32 := 3; r: real64 := 1.5; b: uint8 := 1; q: PhysAddr := 7; v: VirtAddr := 7; m: Meters := 2.5; s: Short := 1;\n"
                               "page: Page := 1; d: Duration := 5 seconds;\n";
    struct Case {
        const char* wrong;
        const char* hint;
        const char* right;
    };
    const Case cases[] = {
        {"q := u;", "'PhysAddr fromValue: n'", "q := PhysAddr fromValue: u;"},
        {"q := i;", "'PhysAddr fromValue: n asUInt64'", "q := PhysAddr fromValue: i asUInt64;"},
        {"s := b;", "'Short fromValue: n'", "s := Short fromValue: b;"},
        {"v := q;", "'VirtAddr fromValue: n value'", "v := VirtAddr fromValue: q value;"},
        {"q := m;", "'PhysAddr fromValue: n asUInt64'", "q := PhysAddr fromValue: m asUInt64;"},
        {"page := q;", "'Page fromValue: n'", "page := Page fromValue: q;"},
        {"page := u;", "'Page fromValue: (PhysAddr fromValue: n)'", "page := Page fromValue: (PhysAddr fromValue: u);"},
        {"m := r;", "'Meters fromValue: n'", "m := Meters fromValue: r;"},
        {"d := i;", "'Duration fromValue: n'", "d := Duration fromValue: i;"},
        {"q := 1.5;", "'PhysAddr fromValue: n asUInt64'", "q := PhysAddr fromValue: 1.5 asUInt64;"},
        {"u := q;", "'value'", "u := q value;"},
        {"r := m;", "'value'", "r := m value;"},
        {"i := q;", "'asInt32'", "i := q asInt32;"},
        {"q := q + u;", "'PhysAddr fromValue: n'", "q := q + (PhysAddr fromValue: u);"},
        {"u := u + q;", "'value'", "u := u + q value;"},
        {"i := u;", "'asInt32'", "i := u asInt32;"},
        {"b := i;", "'asUInt8'", "b := i asUInt8;"},
        {"i := 1.5;", "'asInt32'", "i := 1.5 asInt32;"},
    };
    for (const Case& c : cases) {
        auto wrong = analyzeMain((values + c.wrong + "\nreturn 0;").c_str(), "", types);
        EXPECT_TRUE(wrong->hasCode("sema.typeMismatch")) << c.wrong << wrong->text();
        EXPECT_NE(wrong->text().find(c.hint), std::string::npos) << c.wrong << wrong->text();
        auto right = analyzeMain((values + c.right + "\nreturn 0;").c_str(), "", types);
        EXPECT_EQ(right->diagnostics.errorCount(), 0u) << c.right << right->text();
    }
}

TEST(Semantic, ContainerElementTypesAreInferred)
{
    auto a = analyzeMain("a := [1, 2];\nb: array;\nb add: \"x\";\nm := [7, 1.5];\nd: dictionary;\nd at: \"k\" put: 2.5;\n"
                         "unused: array;\nreturn 0;");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "a")->type), "array of: int32");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "b")->type), "array of: string");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "m")->type), "array of: real64");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "d")->type), "dictionary of: real64");
    EXPECT_TRUE(a->hasCode("sema.cannotInferElement")) << a->text();
}

TEST(Semantic, SwapWith)
{
    const char* types = "type Place := 0 to: 2;\nclass K { private { xs: array of: int64; }\n"
                        "    @[noalloc] msg fixed -> int64 { ys: array of: int64 by: Place; ys swap: 0 with: 2; return ys at: 0; } }\n";
    auto fine = analyzeMain("a := [1, 2];\ni: uint8 := 1;\na swap: 0 with: i;\nreturn 0;", "", types);
    EXPECT_EQ(fine->diagnostics.errorCount(), 0u) << fine->text();
    for (const auto& [body, code] : {std::pair("a := [1]; a swap: \"x\" with: 0;", "sema.typeMismatch"),
                                     std::pair("a := [1]; a swap: 0 with: 1.5;", "sema.typeMismatch"),
                                     std::pair("[1, 2] swap: 0 with: 1;", "sema.notAssignable"),
                                     std::pair("a: array; a swap: 0 with: 1;", "sema.cannotInferElement"),
                                     std::pair("a: array of: int64 by: Place; a swap: 0 with: 3;", "sema.literalOutOfRange"),
                                     std::pair("a: dictionary of: int64; a swap: \"x\" with: \"y\";", "sema.unknownMessage")}) {
        auto refused = analyzeMain(std::string(body) + " return 0;", "", types);
        EXPECT_TRUE(refused->hasCode(code)) << body << "\n" << refused->text();
    }
    auto copies = analyzeMain("return 0;", "", "class K { private { xs: array of: int64; } @[noalloc] msg f { xs swap: 0 with: 1; } }\n");
    EXPECT_TRUE(copies->hasCode("sema.noalloc.allocates")) << copies->text();
    auto clash = analyzeMain("return 0;", "", "generic [T: type] { extends array of: T { @[mutating] msg swap: (a: int64) with: (b: int64) { } } }\n");
    EXPECT_TRUE(clash->hasCode("sema.extensionClash")) << clash->text();
}

TEST(Semantic, StringsHaveViewsNotLengths)
{
    auto a = analyzeMain("s := \"hi\";\nn := s count;\nb := s bytes count;\nk := s + 1;\nfor x in s { }\nreturn 0;");
    EXPECT_TRUE(a->hasCode("sema.unknownMessage")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.typeMismatch")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.notIterable")) << a->text();
    EXPECT_EQ(localNamed(*a, "b")->type->name, "int64");
}

TEST(Semantic, MixedElementsNeedACommonType)
{
    auto a = analyzeMain("m := [1, \"a\", 2];\nok := [1, 2.5];\nsq: Square;\nci: Circle;\nshapes := [sq, ci];\nreturn 0;", "",
                         "@[protocol] class Shape { msg area -> int32; }\n"
                         "class Square implements Shape { msg area -> int32 { return 4; } }\n"
                         "class Circle implements Shape { msg area -> int32 { return 3; } }");
    EXPECT_NE(a->text().find("these elements have no common type ('int32', 'string')"), std::string::npos) << a->text();
    EXPECT_TRUE(a->hasCode("sema.mixedElementTypes")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 1u) << a->text();
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "ok")->type), "array of: real64");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "shapes")->type), "array of: Shape"); // a shared protocol
}

TEST(Semantic, MutatingSendsNeedAVariable)
{
    auto a = analyzeMain("[1, 2] add: 3;\nreturn 0;", "msg make -> array of: int32 { return [1]; }");
    EXPECT_TRUE(a->hasCode("sema.notAssignable")) << a->text();
}

TEST(Semantic, PayloadEnumsAreBuiltFromTheirMembers)
{
    const std::string items = "record IoArgs { sector: uint64; count: uint32; }\n"
                              "enum Token { number: int64; open; ch: char; }\n"
                              "enum Request : uint16 { read: IoArgs; flush; }\n";
    auto clean = analyzeMain("t := Token number: 42;\nu := Token open;\nv: Token;\nr := Request read: (IoArgs sector: 7 count: 1);\n"
                             "n := Token count;\nlist: array of: Token := [t, u, v];\nreturn 0;",
                             "msg pass: (t: Token) -> Token { return t; }", items);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    const bob::sema::LocalInfo* t = localNamed(*clean, "t");
    ASSERT_NE(t, nullptr);
    EXPECT_TRUE(bob::sema::isPayloadEnum(t->type));
    EXPECT_FALSE(bob::sema::isEnum(t->type));
    EXPECT_EQ(t->type->bits, 8u);
    EXPECT_EQ(localNamed(*clean, "r")->type->bits, 16u);

    auto check = [&](const std::string& body, const char* code, const std::string& moreItems = "") {
        auto a = analyzeMain(body + "\nreturn 0;", "", items + moreItems);
        EXPECT_TRUE(a->hasCode(code)) << body << "\n" << a->text();
    };
    check("a := Token number;", "sema.missingPayload");
    check("a := Token open: 3;", "sema.unexpectedPayload");
    check("a := Token number: \"x\";", "sema.typeMismatch");
    check("a := Token words: 1;", "sema.unknownMember");
    check("a := Token first;", "sema.notOrdinal");
    check("a := Token fromValue: 1;", "sema.notOrdinal");
    check("a := (Token number: 1) succ;", "sema.notOrdinal");
    check("a := (Token number: 1) value;", "sema.notOrdinal");
    check("for x in Token { }", "sema.notOrdinal");
    check("", "sema.payloadEnumValue", "enum Bad { a: int32; b := 3; }\n");
    check("", "sema.recursiveEnum", "enum Expr { number: int64; neg: Expr; }\n");
    check("", "sema.recursiveEnum", "record Wrap { e: Loop; }\nenum Loop { done; more: Wrap; }\n");
    check("", "sema.literalOutOfRange", "enum Few : uint8 { " + [] {
        std::string members;
        for (int i = 0; i < 256; ++i) {
            members += "m" + std::to_string(i) + "; ";
        }
        return members;
    }() + "last: int32; }\n");
}

TEST(Semantic, PayloadEnumsAreMatchedAndQueried)
{
    const std::string items = "enum Token { open; number: int64; count2: int64; small: int32; close; }\n";
    auto clean = analyzeMain("t := Token number: 42;\n"
                             "case t of {\n"
                             "    Token number, Token count2: { [n] k := n; }\n"
                             "    Token small: { [s:int32] j := s; }\n"
                             "    Token open, Token close: { }\n"
                             "}\n"
                             "is := t is: Token open;\nq := t number;\nreturn 0;",
                             "", items);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(localNamed(*clean, "k")->type->name, "int64");
    EXPECT_EQ(localNamed(*clean, "j")->type->name, "int32");
    EXPECT_EQ(localNamed(*clean, "is")->type->kind, bob::sema::TypeKind::boolType);
    const bob::sema::Type* q = localNamed(*clean, "q")->type;
    ASSERT_TRUE(bob::sema::isOptional(q));
    EXPECT_EQ(bob::sema::canonical(q)->inner->name, "int64");
    EXPECT_EQ(clean->model.exhaustiveCases.size(), 1u);

    auto check = [&](const std::string& body, const char* code, const std::string& moreItems = "") {
        auto a = analyzeMain("t := Token number: 1;\n" + body + "\nreturn 0;", "", items + moreItems);
        EXPECT_TRUE(a->hasCode(code)) << body << "\n" << a->text();
    };
    check("case t of { Token number, Token small: { [n] } } else { }", "sema.invalidCaseBinding");
    check("case t of { Token open, Token number: { [n] } } else { }", "sema.invalidCaseBinding");
    check("case t of { Token number: { [n, m] } } else { }", "sema.invalidCaseBinding");
    check("case t of { Token number: { [n] n := 2; } } else { }", "sema.assignToReadOnly");
    check("case t of { Token small: { [s:int64] } } else { }", "sema.typeMismatch");
    check("case t of { Token number: { } }", "sema.caseNotExhaustive");
    check("case t of { Token number: { } Token number: { } } else { }", "sema.overlappingCaseLabels");
    check("case t of { (Token open to: Token close): { } } else { }", "sema.notOrdinal");
    check("case t of { Token frob: { } } else { }", "sema.unknownMember");
    check("case t of { 3: { } } else { }", "sema.caseLabelNotConstant");
    check("b := t is: 3;", "sema.typeMismatch");
    check("b := t is: (Token number: 4);", "sema.typeMismatch");
    check("b := t open;", "sema.unknownMessage");
    check("x := 1;\ncase x of { 1: { [n] } } else { }", "sema.invalidCaseBinding");
    check("", "sema.memberNameClash", "enum Clash { none; name: int32; }\n");
    check("", "sema.memberNameClash", "enum Clash2 { none; printString: int32; }\n");

    auto plain = analyzeMain("return 0;", "", "enum Fine { name; value; }\n");
    EXPECT_FALSE(plain->hasCode("sema.memberNameClash")) << plain->text();
}

TEST(Semantic, PayloadEnumsHoldManagedValues)
{
    const std::string items = "class Socket { public { port: int32; } }\n"
                              "enum Conn { idle; connected: Socket; named: string; queued: array of: int32; run: block { int32 -> int32 }; }\n"
                              "enum Plain { none; at: int64; }\n"
                              "enum Late { connected: Socket; idle; }\n"
                              "enum RawFirst { at: pointer to: int32; none; }\n";
    auto clean = analyzeMain("a := Conn connected: (Socket port: 80);\nb := Conn named: \"x\";\nc: Conn;\nlist: array of: Conn := [a, b, c];\n"
                             "m: Conn?;\nl := Late connected: (Socket port: 1);\npl := Plain at: 1;\nreturn 0;",
                             "", items + "class Holder { public { state: Conn; late: Late; } }\n");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_TRUE(bob::sema::needsCleanup(localNamed(*clean, "a")->type));
    EXPECT_FALSE(bob::sema::needsCleanup(localNamed(*clean, "pl")->type));
    const bob::sema::ClassInfo* holder = nullptr;
    for (const auto& info : clean->model.classes) {
        if (info->name == "Holder") {
            holder = info.get();
        }
    }
    ASSERT_NE(holder, nullptr);
    EXPECT_FALSE(holder->fields[0].required);
    EXPECT_TRUE(holder->fields[1].required);

    auto check = [&](const std::string& body, const char* code, const std::string& moreItems = "") {
        auto a = analyzeMain(body + "\nreturn 0;", "", items + moreItems);
        EXPECT_TRUE(a->hasCode(code)) << body << "\n" << a->text();
    };
    check("", "sema.referenceInRecord", "record R { c: Conn; }\n");
    check("", "sema.invalidElementType", "record R { r: RawFirst; }\n");
    check("l: Late;", "sema.missingInitializer");
    check("a: array of: Late by: [0 to: 2];", "sema.invalidElementType");
    check("", "sema.missingInitializer", "class H { private { l: Late; } }\n");
    check("c := Conn idle;\nt := { c } start;", "sema.notShareable");
    check("", "sema.invalidElementType", "enum Bare { none; items: array; }\n");
    check("", "sema.notCType", "class K { @[extern: \"C\"] msg f: (c: Conn) -> int32; }\n");
    check("h: hashtable keys: Conn values: int32;", "sema.invalidKeyType");

    auto fine = analyzeMain("pl := Plain at: 3;\nt := { return pl; } start;\nreturn 0;", "", items + "record R { pl: Plain; }\n");
    EXPECT_EQ(fine->diagnostics.errorCount(), 0u) << fine->text();
}

TEST(Semantic, PayloadEnumsCompareAndPrint)
{
    const std::string items = "class Socket { public { port: int32; } }\n"
                              "enum Token { open; number: int64; word: string; maybe: int32?; peer: Socket; }\n"
                              "enum Shown { none; number: int64; word: string; letter: char; inner: Shown2; }\n"
                              "enum Shown2 { none; at: real64; }\n"
                              "record Span { start: int32; }\n"
                              "enum Spanned { none; span: Span; }\n"
                              "enum Blocky { none; run: block { -> int32 }; }\n";
    auto clean = analyzeMain("t := Token number: 42;\neq := t = (Token number: 42);\nne := t <> Token open;\n"
                             "s := (Shown word: \"x\") printString;\ni := \"got \\(Shown none)\";\nn := t name;\nm := (Spanned none) name;\nreturn 0;",
                             "", items);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(localNamed(*clean, "eq")->type->kind, bob::sema::TypeKind::boolType);
    EXPECT_EQ(localNamed(*clean, "ne")->type->kind, bob::sema::TypeKind::boolType);
    EXPECT_EQ(localNamed(*clean, "s")->type->name, "string");
    EXPECT_EQ(localNamed(*clean, "n")->type->name, "string");
    EXPECT_EQ(localNamed(*clean, "m")->type->name, "string");

    auto check = [&](const std::string& body, const char* code, const char* names = nullptr) {
        auto a = analyzeMain(body + "\nreturn 0;", "", items);
        EXPECT_TRUE(a->hasCode(code)) << body << "\n" << a->text();
        if (names != nullptr) {
            EXPECT_NE(a->text().find(names), std::string::npos) << a->text();
        }
    };
    check("b := (Token open) < (Token open);", "sema.unknownMessage");
    check("b := (Token open) = 3;", "sema.typeMismatch");
    check("b := (Spanned none) = (Spanned none);", "sema.notComparable", "'span'");
    check("b := (Blocky none) = (Blocky none);", "sema.notComparable", "'run'");
    check("s := (Token open) printString;", "sema.notPrintable", "'maybe'");
    check("s := (Spanned none) printString;", "sema.notPrintable", "'span'");
    check("s := \"\\(Token open)\";", "sema.notInterpolatable", "'maybe'");
    check("h: hashtable keys: Spanned values: int32;", "sema.invalidKeyType", "'span'");
    check("e: set of: Blocky;", "sema.invalidKeyType");
    check("a := [Spanned none];\nb := a includes: (Spanned none);", "sema.unknownMessage");

    auto keys = analyzeMain("h: hashtable keys: Token values: int32;\ne: set of: Shown;\nl := [Token open];\nb := l includes: (Token open);\nreturn 0;", "",
                            items);
    EXPECT_EQ(keys->diagnostics.errorCount(), 0u) << keys->text();

    auto constants = analyzeMain("return 0;", "", items + "@[constant] SHOWN := Shown word: \"x\";\n@[constant] SPANNED := Spanned span: (Span start: 1);\n");
    EXPECT_EQ(constants->diagnostics.errorCount(), 0u) << constants->text();
    auto object = analyzeMain("return 0;", "", items + "@[constant] PEER := Token open;\n");
    EXPECT_TRUE(object->hasCode("sema.notEmbeddable")) << object->text();
    EXPECT_NE(object->text().find("'peer'"), std::string::npos) << object->text();
}

TEST(Semantic, FixedArrayElementsChangeInPlace)
{
    const char* record = "record P { x: int32; }";
    auto ok = analyzeMain("a: array of: P by: [0 to: 3];\n(a at: 1).x := 5;\nm: array of: [array of: int32 by: [0 to: 2]] by: [0 to: 1];\n"
                          "(m at: 1) at: 2 put: 3;\nb: array of: int32 by: [0 to: 2];\nb := m at: 0;\nreturn (a at: 1).x;",
                          "", record);
    EXPECT_EQ(ok->diagnostics.errorCount(), 0u) << ok->text();
    // Two inline subranges with the same bounds are one type, so the two array types are too.
    EXPECT_EQ(localNamed(*ok, "b")->type, bob::sema::canonical(localNamed(*ok, "m")->type)->inner);

    auto readOnly = analyzeMain("return 0;", "msg set: (a: array of: P by: [0 to: 3]) { (a at: 1).x := 5; }", record);
    EXPECT_TRUE(readOnly->hasCode("sema.assignToReadOnly")) << readOnly->text();

    auto temporary = analyzeMain("(self make at: 1).x := 5;\nreturn 0;",
                                 "msg make -> array of: P by: [0 to: 3] { a: array of: P by: [0 to: 3]; return a; }", record);
    EXPECT_TRUE(temporary->hasCode("sema.notAssignable")) << temporary->text();
}

TEST(Semantic, ObjectsAreBuiltFromPublicFields)
{
    auto a = analyzeMain("a := Account owner: alice;\n"
                         "x := Account new;\n"
                         "y := Account balance: 1 owner: alice;\n"
                         "z := Account secret: 3;\n"
                         "h := Holder;\n"
                         "missing: Holder;\n"
                         "k := Holder shape: s;\n"
                         "c := a copy;\n"
                         "a init;\n"
                         "return 0;",
                         "",
                         "@[protocol] class Shape { msg area -> int32; }\n"
                         "class Square implements Shape { msg area -> int32 { return 1; } }\n"
                         "class Person { }\n"
                         "class Account { public { owner: Person; balance: int64; } private { secret: int32; } msg init { } }\n"
                         "class Holder { public { shape: Shape; } }\n"
                         "class Bad { msg init: (x: int32) { } }");
    EXPECT_TRUE(a->hasCode("sema.undeclared")) << a->text();   // alice, s
    EXPECT_TRUE(a->hasCode("sema.unknownMessage")) << a->text(); // new, secret:, init
    EXPECT_TRUE(a->hasCode("sema.constructorOrder")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.uninitializedReference")) << a->text(); // missing: Holder
    EXPECT_TRUE(a->hasCode("sema.invalidInit")) << a->text();
    std::string text = a->text();
    EXPECT_NE(text.find("there's no 'new'"), std::string::npos) << text;
    EXPECT_NE(text.find("Holder shape: …"), std::string::npos) << text;
    const bob::sema::LocalInfo* copy = localNamed(*a, "c");
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(copy->type->name, "Account");
}

TEST(Semantic, RequiredFieldsMustBePassed)
{
    auto a = analyzeMain("sq: Square;\nok := Holder shape: sq;\nbad := Holder count: 1;\nreturn 0;", "",
                         "@[protocol] class Shape { msg area -> int32; }\n"
                         "class Square implements Shape { msg area -> int32 { return 1; } }\n"
                         "class Holder { public { shape: Shape; count: int32; } }\n"
                         "class Hidden { private { shape: Shape; } }");
    EXPECT_TRUE(a->hasCode("sema.missingConstructorArgument")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.uninitializedReference")) << a->text(); // Hidden's private required field
    EXPECT_EQ(a->diagnostics.errorCount(), 2u) << a->text();
}

namespace {

bool onStack(const Analyzed& analyzed, const std::string& local)
{
    for (const auto& [id, object] : analyzed.model.stackObjects) {
        if (object.local->name == local) {
            return true;
        }
    }
    return false;
}

const char* escapeClasses =
    "@[protocol] class Sink { msg take: (n: Node); }\n"
    "class Node { public { value: int32; next: Node?; } msg value2 -> int32 { return value * 2; } }\n"
    "class Keeper implements Sink { private { kept: Node?; } msg take: (n: Node) { kept := n; } }\n"
    "class Looker implements Sink { msg take: (n: Node) { n value; } }\n"
    "class Registry { private { all: array of: Node; } msg add: (n: Node) { all add: n; } }\n"
    "class SelfKeeper { private { me: SelfKeeper?; } msg init { me := self; } }\n";

}

TEST(Semantic, ObjectsThatDontEscapeGoOnTheStack)
{
    auto a = analyzeMain("local: Node;\nlocal value := 3;\nn := local value2;\n"
                         "copied: Node;\nalias := copied;\nalias value;\n"
                         "kept := Node value: 1;\nholder: Node;\nholder next := kept;\n"
                         "stored: Node;\nregistry: Registry;\nregistry add: stored;\n"
                         "back: Node;\n"
                         "viaProtocol: Node;\nsink: Keeper;\ns: Sink := sink;\ns take: viaProtocol;\n"
                         "selfish: SelfKeeper;\n"
                         "outer: Node?;\nfor i in 1 to: 3 {\n  inner: Node;\n  outer := inner;\n}\n"
                         "loopLocal := 0;\nfor j in 1 to: 3 {\n  tmp := Node value: j;\n  loopLocal := loopLocal + tmp value;\n}\n"
                         "return self give: back;",
                         "msg give: (n: Node) -> int32 { return n value; }", escapeClasses);
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_TRUE(onStack(*a, "local"));
    EXPECT_TRUE(onStack(*a, "copied"));    // its alias doesn't escape either
    EXPECT_FALSE(onStack(*a, "kept"));     // stored into holder's field
    EXPECT_TRUE(onStack(*a, "holder"));
    EXPECT_FALSE(onStack(*a, "stored"));   // Registry add: keeps it in a container
    EXPECT_TRUE(onStack(*a, "back"));      // `give:` only reads it
    EXPECT_FALSE(onStack(*a, "viaProtocol")); // some implementation of `take:` keeps it
    EXPECT_FALSE(onStack(*a, "selfish"));  // its init keeps self
    EXPECT_FALSE(onStack(*a, "inner"));    // assigned to a variable that outlives the loop
    EXPECT_TRUE(onStack(*a, "tmp"));
}

TEST(Semantic, StackPlacementCanBeRequiredOrRefused)
{
    auto a = analyzeMain("@[stack] ok: Node;\n@[stack] bad: Node;\nholder: Node;\nholder next := bad;\n"
                         "@[heap] big: Node;\n@[stack] n := 5;\n@[stack] @[heap] both: Node;\nreturn 0;",
                         "", escapeClasses);
    EXPECT_TRUE(a->hasCode("sema.invalidAttribute")) << a->text();
    std::string text = a->text();
    EXPECT_NE(text.find("applies to a declaration that creates an object"), std::string::npos) << text;
    EXPECT_NE(text.find("either @[stack] or @[heap]"), std::string::npos) << text;

    auto b = analyzeMain("@[stack] ok: Node;\n@[stack] bad: Node;\nholder: Node;\nholder next := bad;\n@[heap] big: Node;\nreturn 0;", "",
                         escapeClasses);
    EXPECT_TRUE(b->hasCode("sema.stackEscape")) << b->text();
    EXPECT_NE(b->text().find("'bad' is @[stack], but the object escapes: stored into a field"), std::string::npos) << b->text();
    EXPECT_TRUE(onStack(*b, "ok"));
    EXPECT_FALSE(onStack(*b, "big"));
}

TEST(Semantic, LocalsHoldingOnlyStackObjectsAreKnown)
{
    auto a = analyzeMain("pt := Node value: 1;\nq := pt;\nmaybe: Node? := nil;\nmaybe := q;\n"
                         "maybe ifNotNil: { [m] seen := m value; };\nheld: Node;\nother: Node? := held;\nholder: Node;\nholder next := held;\n"
                         "mixed := Node value: 2;\nmixed := self make;\nreturn 0;",
                         "msg make -> Node { n := Node value: 3; return n; }", escapeClasses);
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    auto stackOnly = [&](const std::string& name) {
        const bob::sema::LocalInfo* local = localNamed(*a, name);
        return local != nullptr && a->model.stackOnlyLocals.count(local) != 0;
    };
    EXPECT_TRUE(stackOnly("pt"));
    EXPECT_TRUE(stackOnly("q"));
    EXPECT_TRUE(stackOnly("maybe"));
    EXPECT_TRUE(stackOnly("m"));
    EXPECT_FALSE(stackOnly("held"));  // escapes into holder's field, so it's on the heap
    EXPECT_FALSE(stackOnly("other"));
    EXPECT_FALSE(stackOnly("mixed")); // also holds a message result
    EXPECT_FALSE(stackOnly("n"));     // returned
}

TEST(Semantic, CompileTimeCodeRules)
{
    auto a = analyzeMain("x := self table;\ncompiler note: \"hi\";\nLIMIT := 3;\nn := 5;\nk := @[compiletime] (n + 1);\nreturn 0;",
                         "@[compiletime] msg table -> int32 { return 1; }",
                         "@[constant] LIMIT := 10;\n@[constant] OBJECT := Box value: 1;\nclass Box { public { value: int32; } }\n"
                         "@[constant] typed: uint8 := 300;\n@[constant] untyped: int32;\nGLOBAL := 1;");
    EXPECT_TRUE(a->hasCode("sema.compileTimeOnly")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.compilerOutsideCompileTime")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.assignToConstant")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.undeclared")) << a->text(); // n isn't visible in compile-time code
    EXPECT_TRUE(a->hasCode("sema.notEmbeddable")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.literalOutOfRange")) << a->text(); // 300 isn't a uint8
    EXPECT_TRUE(a->hasCode("sema.invalidConstant")) << a->text();   // a constant needs a value
    EXPECT_TRUE(a->hasCode("sema.unitLevelVariable")) << a->text(); // no @[constant]
}

TEST(Semantic, MetaIsCompileTimeInformation)
{
    auto a = analyzeMain("pt: Point;\ns := pt meta size;\nt := pt meta typeName;\nn := pt meta name;\nc := Color meta count;\nm := Color meta members;\n"
                         "e := [1, 2] meta elementType typeName;\nreturn 0;",
                         "", "record Point { x: int32; y: int8; }\nenum Color { red; green; }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    auto constantOf = [&](const std::string& name) -> const bob::sema::ConstValue* {
        const bob::sema::LocalInfo* local = localNamed(*a, name);
        auto assignment = local != nullptr ? dynamic_cast<const bob::ast::Assignment*>(local->decl) : nullptr;
        const bob::sema::SendInfo* send = assignment != nullptr ? a->model.sendOf(assignment->value) : nullptr;
        return send != nullptr ? send->value : nullptr;
    };
    ASSERT_NE(constantOf("s"), nullptr);
    EXPECT_EQ(constantOf("s")->bits, 8u);
    EXPECT_EQ(constantOf("t")->text, "Point");
    EXPECT_EQ(constantOf("n")->text, "pt");
    EXPECT_EQ(constantOf("c")->bits, 2u);
    EXPECT_EQ(constantOf("m")->elements.size(), 2u);
    EXPECT_EQ(constantOf("e")->text, "int32");
}

TEST(Semantic, ReflectionThroughTheClassObject)
{
    auto a = analyzeMain("b: Box;\nc := b class;\nn := c name;\nk := Box class isKindOf: c;\nr := c respondsTo: \"size\";\ns := c superclass;\n"
                         "stack := b isOnStack;\nd: Class;\nbad := Shape class;\nreturn 0;",
                         "",
                         "@[protocol] class Shape { msg area -> int32; }\n"
                         "@[reflect: invoke] class Box { public { size: int32; } msg class -> int32 { return 1; } }\n"
                         "@[reflect: everything] class Odd { }\n"
                         "class Kept { public { kind: Class; } }\n"
                         "record R { kind: Class; }");
    EXPECT_EQ(localNamed(*a, "c")->type->name, "Class of: Box");
    EXPECT_EQ(localNamed(*a, "n")->type->name, "string");
    EXPECT_EQ(localNamed(*a, "k")->type->name, "bool");
    EXPECT_EQ(localNamed(*a, "r")->type->name, "bool");
    EXPECT_EQ(localNamed(*a, "s")->type->name, "Class?");
    EXPECT_EQ(localNamed(*a, "stack")->type->name, "bool");
    EXPECT_TRUE(a->hasCode("sema.reservedSelector")) << a->text();
    EXPECT_NE(a->text().find("takes a level: none, identity, introspect or invoke"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'d' is a 'Class' and has no default"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'Shape' is a protocol and has no class object"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("a Class has no default, so it can't be a record field"), std::string::npos) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 5u) << a->text();
    EXPECT_EQ(a->model.classNamed("Box")->reflectLevel, bob::sema::ReflectLevel::invoke);
    EXPECT_EQ(a->model.classNamed("Kept")->reflectLevel, bob::sema::ReflectLevel::introspect); // the default
    EXPECT_TRUE(a->model.classNamed("Kept")->field("kind")->required); // a Class field must be passed
}

TEST(Semantic, IntrospectionThroughTheClassObject)
{
    auto a = analyzeMain("b: Box;\nc := b class;\nfs := c fields;\nms := c messages;\nps := c protocols;\nct := Box meta fields;\n"
                         "w: int32 := c get: \"size\" of: b;\nok: int32 := Box class get: \"size\" of: b;\n"
                         "wrong: int64 := Box class get: \"size\" of: b;\nmissing: int32 := Box class get: \"nope\" of: b;\n"
                         "hidden: int32 := Box class get: \"secret\" of: b;\nq: Quiet;\nnone: int32 := Quiet class get: \"n\" of: q;\n"
                         "notObject: int32 := c get: \"size\" of: 3;\nx := 1 + (c get: \"size\" of: b);\n(c get: \"size\" of: b);\nreturn 0;",
                         "",
                         "class Box { public { size: int32; } private { secret: int32; } }\n"
                         "@[reflect: identity] class Quiet { public { n: int32; } }");
    EXPECT_EQ(localNamed(*a, "fs")->type->name, "array of: FieldMeta");
    EXPECT_EQ(localNamed(*a, "ms")->type->name, "array of: MessageMeta");
    EXPECT_EQ(localNamed(*a, "ps")->type->name, "array of: string");
    EXPECT_EQ(localNamed(*a, "ct")->type, localNamed(*a, "fs")->type); // one FieldMeta for compile time and runtime
    EXPECT_NE(a->text().find("'Box size' is a 'int32', not a 'int64'"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'Box' has no public field 'nope'"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'Box' has no public field 'secret'"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'Quiet' is emitted at @[reflect: identity]"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("reads a field of an object, not a"), std::string::npos) << a->text();
    EXPECT_TRUE(a->hasCode("sema.reflectNeedsType")) << a->text();
}

TEST(Semantic, InvokeLevelReflectionNeedsAReflectorOnMain)
{
    // Without a Reflector on main, the first invoke-level send is reported.
    auto a = analyzeMain("b: Box;\nc := b class;\nn: int32 := c perform: \"size\" on: b;\nreturn 0;", "",
                         "@[reflect: invoke] class Box { public { size: int32; } }");
    EXPECT_TRUE(a->hasCode("sema.reflectorRequired")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 1u) << a->text();
    EXPECT_TRUE(a->model.needsReflector);

    // Reading needs nothing.
    auto reading = analyzeMain("b: Box;\nn: int32 := b class get: \"size\" of: b;\nreturn 0;", "", "class Box { public { size: int32; } }");
    EXPECT_EQ(reading->diagnostics.errorCount(), 0u) << reading->text();
    EXPECT_FALSE(reading->model.needsReflector);

    // Reflector is only main's parameter type; compile-time code can't act through reflection.
    auto misplaced = analyzeMain("return 0;", "msg helper: (r: Reflector) -> int32 { return 0; }\n"
                                              "@[compiletime] msg early -> int32 { c := Box class; b: Box := c new; return 0; }",
                                 "@[reflect: invoke] class Box { public { size: int32 := 1; } }");
    EXPECT_TRUE(misplaced->hasCode("sema.invalidReflector")) << misplaced->text();
    EXPECT_NE(misplaced->text().find("'new' acts through reflection, which compile-time code can't do"), std::string::npos) << misplaced->text();
}

TEST(Semantic, InvokeLevelReflectionIsCheckedOnANamedClass)
{
    std::string source = "program p, 1.0.0\n{\n"
                         "@[reflect: invoke] class Box { public { size: int32 := 1; } msg grow: (n: int64) -> int64 { return n; } }\n"
                         "class Plain { public { n: int32 := 1; } msg get -> int32 { return n; } }\n"
                         "@[reflect: invoke] class Tagged { public { kind: Class; } }\n"
                         "msg main: (args: array) reflector: (r: Reflector) -> int32 {\n"
                         "b: Box;\npl: Plain;\n"
                         "g := Box class perform: \"grow:\" on: b with: 2;\n"
                         "Box class perform: \"shrink\" on: b;\n"
                         "Box class perform: \"grow:\" on: b;\n"
                         "Plain class perform: \"get\" on: pl;\n"
                         "Box class set: \"size\" of: b to: 3;\n"
                         "Plain class set: \"n\" of: pl to: 3;\n"
                         "made: Box := Box class new;\n"
                         "notBox: Box := Plain class new;\n"
                         "t: Tagged := Tagged class new;\n"
                         "untyped := Box class new;\n"
                         "found := Class named: \"p.Box\";\n"
                         "c := b class;\nc perform: \"grow:\" on: b with: 2i64 with: 3;\n"
                         "return 0;\n}\n}\n";
    bob::DiagnosticEngine diagnostics;
    bob::parser::ParsedUnit parsed = bob::parser::parseSource(source, diagnostics);
    bob::sema::SemanticModel model;
    bob::sema::analyze(parsed.unit, model, diagnostics);
    std::string text;
    for (const auto& diagnostic : diagnostics.diagnostics()) {
        text += diagnostic.code + ": " + diagnostic.message + "\n";
    }
    auto has = [&](const std::string& part) { return text.find(part) != std::string::npos; };
    EXPECT_TRUE(has("'Box' doesn't understand 'shrink'")) << text;
    EXPECT_TRUE(has("'grow:' takes 1 argument(s), but 0 are passed")) << text;
    EXPECT_TRUE(has("'Plain' is emitted at @[reflect: introspect]; 'perform:' needs 'invoke'")) << text;
    EXPECT_TRUE(has("writing a field by reflection needs 'invoke'")) << text;
    EXPECT_TRUE(has("a new 'Plain' isn't a 'Box'")) << text;
    EXPECT_TRUE(has("'Tagged' can't be created by reflection")) << text;
    EXPECT_TRUE(has("'new' takes its type from context")) << text;
    EXPECT_TRUE(has("'grow:' takes 1 argument(s), but 2 are passed")) << text;
    EXPECT_FALSE(has("reflectorRequired")) << text;
    EXPECT_EQ(diagnostics.errorCount(), 8u) << text;
    for (const auto& local : model.locals) {
        if (local->name == "g") {
            EXPECT_EQ(local->type->name, "int64"); // the message's own result type
        }
        if (local->name == "found") {
            EXPECT_EQ(local->type->name, "Class?");
        }
    }
}

TEST(Semantic, ContainersOfBlocks)
{
    auto a = analyzeMain("f := { [x: int32] x };\nops: array of: block { int32 -> int32 };\nops add: { [x] x + 1 };\nops add: f;\n"
                         "same: array of: block { int32 -> int32 } := ops;\n"
                         "table: dictionary of: block { int32 -> int32 };\nhit := table at: \"a\";\n"
                         "bad := ops includes: f;\n"
                         "later: array;\nlater add: { [x] x };\n"
                         "fixed: array of: block { int32 -> int32 } by: Slot;\n"
                         "keyed: hashtable keys: block { int32 -> int32 } values: int32;\n"
                         "loose: array of: block;\nreturn 0;",
                         "", "enum Slot { a; b; }");
    EXPECT_EQ(localNamed(*a, "same")->type, localNamed(*a, "ops")->type); // one array type per block shape
    EXPECT_EQ(localNamed(*a, "hit")->type->name, "block { int32 -> int32 }?");
    EXPECT_NE(a->text().find("'includes:' needs elements that '=' can compare"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("the type of block parameter 'x' can't be inferred here"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("a block has no default"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("can't be a key"), std::string::npos) << a->text();
    EXPECT_NE(a->text().find("'block' can't be an array element"), std::string::npos) << a->text();
}

TEST(Semantic, PointerRules)
{
    auto a = analyzeMain("x: int32 := 1;\nunguarded := x address;\nb: Box;\n"
                         "unsafe {\n"
                         "  ok := x address;\n  t: Tight;\n  tb := t.b address;\n  s: string := \"a\";\n  sp := s address;\n"
                         "  needs: pointer to: int32;\n  nope := 5 asPointer;\n"
                         "  v: volatilePointer to: int32 := ok asPointer;\n  back: pointer to: int32 := v asPointer;\n  sl := v slice: 2;\n"
                         "  never := ok = nil;\n"
                         "}\nreturn 0;",
                         "unsafe msg param: (n: int32) -> int32 { p := n address; return 0; }",
                         "@[packed] record Tight { a: uint8; b: uint32; }\nrecord Holds { p: pointer to: uint32; }\n"
                         "record Fine { p: [pointer to: uint32]?; }\nclass Box { public { n: int32 := 1; } }\n"
                         "class Strings { public { p: [pointer to: string]?; } }");
    auto has = [&](const char* text) { return a->text().find(text) != std::string::npos; };
    EXPECT_TRUE(has("'address' works with raw memory, so it needs an unsafe region")) << a->text();
    EXPECT_TRUE(has("a record's pointer field must be optional")) << a->text();
    EXPECT_TRUE(has("'n' is read-only, so it has no address")) << a->text();
    EXPECT_TRUE(has("may be unaligned, so it has no address")) << a->text();
    EXPECT_TRUE(has("a 'string' (reference counted or without a fixed layout) has no address")) << a->text();
    EXPECT_TRUE(has("'needs' is a pointer, which is never null")) << a->text();
    EXPECT_TRUE(has("'asPointer' takes its pointer type from context")) << a->text();
    EXPECT_TRUE(has("a volatilePointer can't become a plain pointer")) << a->text();
    EXPECT_TRUE(has("can't be made from a volatilePointer")) << a->text();
    EXPECT_TRUE(has("is never nil")) << a->text();
    EXPECT_TRUE(has("a pointer or slice points at plain data")) << a->text(); // pointer to: string
    EXPECT_TRUE(a->hasCode("sema.unsafeRequired")) << a->text();
}

TEST(Semantic, PointersToLocalsCantOutliveTheFrame)
{
    auto a = analyzeMain("return self fine - 4;",
                         "unsafe msg leak -> pointer to: int32 { x: int32 := 1; return x address; }\n"
                         "unsafe msg stash: (b: Box) { x: int32 := 1; b keep := x address; }\n"
                         "unsafe msg derived -> pointer to: int32 { x: int32 := 1; px := x address; return px advancedBy: 0; }\n"
                         "unsafe msg keeper: (p: pointer to: int32) { all: array of: [pointer to: int32]; all add: p; }\n"
                         "unsafe msg passes { x: int32 := 1; self keeper: x address; }\n"
                         "unsafe msg capture -> block { -> int32 } { x: int32 := 1; px := x address; return { return px contents; }; }\n"
                         "unsafe msg reader: (p: pointer to: int32) -> int32 { return p contents; }\n"
                         "unsafe msg fine -> int32 { x: int32 := 4; return self reader: x address; }\n"
                         "unsafe msg fromMemory: (m: pointer to: [pointer to: int32]) -> pointer to: int32 { return m contents; }",
                         "class Box { public { keep: [pointer to: int32]?; } }");
    auto count = [&](const char* text) {
        size_t n = 0;
        for (size_t at = a->text().find(text); at != std::string::npos; at = a->text().find(text, at + 1)) {
            ++n;
        }
        return n;
    };
    EXPECT_EQ(count("[sema.pointerEscapes]"), 5u) << a->text(); // leak, stash, derived, passes, capture
    EXPECT_EQ(count("but it does: returned"), 2u) << a->text();
    EXPECT_EQ(count("but it does: stored into a field"), 1u) << a->text();
    EXPECT_EQ(count("but it does: passed to a message that keeps it"), 1u) << a->text();
    EXPECT_EQ(count("but it does: captured by a block that outlives its frame"), 1u) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 5u) << a->text(); // fine and fromMemory are accepted
}

TEST(Semantic, AlignmentRules)
{
    auto a = analyzeMain("lines: array of: Line;\ntable: dictionary of: Line;\nok: array of: Sixteen;\n@[align: 4096] page: array of: uint8 by: [0 to: 9];\n"
                         "@[align: 8] text: string := \"x\";\nreturn 0;",
                         "",
                         "@[align: 64] record Line { a: uint8; }\n@[align: 16] record Sixteen { a: uint8; }\n"
                         "@[align: 3] record Odd { a: uint8; }\n@[align: 8192] record Huge { a: uint8; }\n"
                         "@[packed] @[align: 8] record Both { a: uint8; }\n@[packed] record Inner { a: uint8; @[align: 4] b: uint32; }\n"
                         "class Holder { public { line: Line; } }\nclass Fine { public { s: Sixteen; } }");
    auto has = [&](const char* text) { return a->text().find(text) != std::string::npos; };
    EXPECT_TRUE(has("'Line' needs 64-byte alignment, but a container's buffer is only 16-byte aligned")) << a->text();
    EXPECT_TRUE(has("'Line' needs 64-byte alignment, but an object is only 16-byte aligned")) << a->text();
    EXPECT_TRUE(has("takes a power of two from 1 to 4096")) << a->text();
    EXPECT_TRUE(has("'@[align:]' together with '@[packed]' isn't supported yet")) << a->text();
    EXPECT_TRUE(has("'@[align:]' on a field of a @[packed] record isn't supported yet")) << a->text();
    EXPECT_TRUE(has("'@[align:]' places plain data")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 8u) << a->text(); // two containers, the object, Odd, Huge, Both, Inner, the string
    EXPECT_EQ(localNamed(*a, "page")->align, 4096u);

    // A variable a heap closure keeps a copy of can't need more than 16 bytes.
    auto captured = analyzeMain("return 0;", "msg keep -> block { -> uint8 } { line: Line; return { return line.a; }; }", "@[align: 64] record Line { a: uint8; }");
    EXPECT_TRUE(captured->hasCode("sema.alignTooLarge")) << captured->text();
}

TEST(Semantic, ExternCRules)
{
    auto a = analyzeMain("n := 3;\nt := self tick;\nf: Op := { [x] return x + n; };\ng: Op := { [x] return x * 2; };\nr := g run: 1;\nmissing: Op;\n"
                         "unsafe { ok := (self tick) asInt32 + (g run: 2); }\nreturn 0;",
                         "@[extern: \"C\", symbol: \"GetTickCount\"] msg tick -> uint32;\n"
                         "@[extern: \"C\"] msg takesString: (s: string) { }\n"
                         "@[extern: \"C\"] msg takesSlice: (s: slice of: uint8);\n"
                         "@[extern: \"C\"] msg exported: (x: int32) -> int32 { return x; }\n"
                         "@[extern: \"Pascal\"] msg wrong;\n"
                         "@[symbol: \"lonely\"] msg alone { }",
                         "type Op := cFunction { int32 -> int32 };\nrecord Table { f: Op; }\nrecord Fine { f: Op?; }\n"
                         "type Bad := cFunction { string };");
    auto has = [&](const char* text) { return a->text().find(text) != std::string::npos; };
    EXPECT_TRUE(has("'GetTickCount' is a C function the compiler can't check")) << a->text();
    EXPECT_TRUE(has("can't use 'n' from the code around it")) << a->text();
    EXPECT_TRUE(has("a C function pointer may point anywhere, so calling it needs an unsafe region")) << a->text();
    EXPECT_TRUE(has("'missing' is a C function, which is never null")) << a->text();
    EXPECT_TRUE(has("a record's C function field must be optional")) << a->text();
    EXPECT_TRUE(has("'s' is a string, and only a C function bob calls takes strings; an exported one takes '[pointer to: uint8]?' (or uint16) "
                    "and makes a string with 'string fromCString:' or 'fromCString:count:' ('fromUtf16:')"))
        << a->text();
    EXPECT_TRUE(has("pass the slice's pointer and count separately")) << a->text();
    EXPECT_TRUE(has("a C function takes C types, not 'string'")) << a->text();
    EXPECT_TRUE(has("takes the calling convention \"C\"")) << a->text();
    EXPECT_TRUE(has("goes with '@[extern: \"C\"]'")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 10u) << a->text();
    const bob::sema::MessageInfo* exported = a->model.program.bySelector.at("exported:");
    EXPECT_TRUE(exported->externC);
    EXPECT_FALSE(exported->externImport);
    EXPECT_EQ(exported->cSymbol, "exported");
    EXPECT_EQ(a->model.program.bySelector.at("tick")->cSymbol, "GetTickCount");
    EXPECT_EQ(localNamed(*a, "g")->type->name, "cFunction { int32 -> int32 }");
}

// Blocks written inside an unsafe region are inside it, C function pointer blocks included
// (design §6.4 item 6); the same block outside one isn't.
TEST(Semantic, BlocksInsideAnUnsafeRegionAreInsideIt)
{
    auto a = analyzeMain("unsafe {\n"
                         "    f: Op := { [x] v := x; return ((v address) contents) + 1; };\n"
                         "    r := f run: 3;\n"
                         "    if r > 0 { r := (r address) contents; }\n"
                         "}\n"
                         "h: Op := { [x] v := x; return (v address) contents; };\n"
                         "return 0;",
                         "", "type Op := cFunction { int32 -> int32 };");
    EXPECT_EQ(a->diagnostics.errorCount(), 1u) << a->text();
    EXPECT_NE(a->text().find("'address' works with raw memory, so it needs an unsafe region: 'unsafe msg', 'unsafe { … }' or 'unsafe ( … )'"),
              std::string::npos)
        << a->text();
}

TEST(Semantic, PortAndCpuRules)
{
    auto a = analyzeMain("com: port of: uint8 := 0x3F8 asPort;\n"
                         "unsafe { q: port of: uint16 := 0x1F0 asPort; w := q contents; r := com asPort: uint32; s := com advancedBy: 1; }\n"
                         "n := com asUInt16;\nv := com contents;\ncom contents := 1;\nt := com advancedBy: 2;\nloose := 5 asPort;\n"
                         "big: port of: uint16 := unsafe (70000 asPort);\n"
                         "Cpu halt;\nx := Cpu cr3;\nCpu pause;\nc := Cpu timestamp;\nid := Cpu cpuid: 7 subleaf: 0;\nb := id.ebx;\n"
                         "Cpu reboot;\nreturn 0;",
                         "", "record Ports { a: port of: uint8; }\ntype Signed := port of: int16;\ntype Wide := port of: uint64;");
    auto has = [&](const char* text) { return a->text().find(text) != std::string::npos; };
    EXPECT_TRUE(has("'asPort' talks to hardware directly, so it needs an unsafe region")) << a->text();
    EXPECT_TRUE(has("'contents' talks to hardware directly")) << a->text();
    EXPECT_TRUE(has("'contents :=' talks to hardware directly")) << a->text();
    EXPECT_TRUE(has("'advancedBy:' talks to hardware directly")) << a->text();
    EXPECT_TRUE(has("'asPort' takes its port type from context")) << a->text();
    EXPECT_TRUE(has("'Cpu halt' runs a privileged processor instruction, so it needs an unsafe region")) << a->text();
    EXPECT_TRUE(has("'Cpu cr3' runs a privileged processor instruction")) << a->text();
    EXPECT_TRUE(has("'Cpu' doesn't understand 'reboot'")) << a->text();
    EXPECT_TRUE(has("an I/O port moves a uint8, uint16 or uint32 ('in'/'out' have no other widths), not a 'int16'")) << a->text();
    EXPECT_TRUE(has("not a 'uint64'")) << a->text();
    EXPECT_TRUE(a->hasCode("sema.literalOutOfRange")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 11u) << a->text();
    EXPECT_EQ(localNamed(*a, "com")->type->name, "port of: uint8");
    EXPECT_EQ(localNamed(*a, "w")->type->name, "uint16");
    EXPECT_EQ(localNamed(*a, "r")->type->name, "port of: uint32");
    EXPECT_EQ(localNamed(*a, "n")->type->name, "uint16");
    EXPECT_EQ(localNamed(*a, "c")->type->name, "uint64");
    EXPECT_EQ(localNamed(*a, "b")->type->name, "uint32");
}

TEST(Semantic, InterruptHandlerDeclarations)
{
    const std::string frame = "(frame: pointer to: InterruptFrame)";
    auto a = analyzeMain("K ok: 0;\ne := K interruptEntry: \"ok\";\nf := K interruptEntry: \"df\";\nK interruptEntry: \"nope\";\n"
                         "name := \"ok\";\nK interruptEntry: name;\nreturn 0;",
                         "@[interrupt] msg progIrq: " + frame + " { }",
                         "class K {\n"
                         "@[interrupt: 14, static] msg pf: " + frame + " { }\n"
                         "@[interrupt: 3, static] msg bp: " + frame + " errorCode: (uint64) { }\n"
                         "@[interrupt, static] msg irq: " + frame + " errorCode: (uint64) { }\n"
                         "@[interrupt: 300, static] msg big: " + frame + " { }\n"
                         "@[interrupt, static] msg ret: " + frame + " -> int32 { return 0; }\n"
                         "@[interrupt: 8, static] msg df: " + frame + " errorCode: (uint64) { }\n"
                         "@[interrupt, static] msg ok: " + frame + " { }\n"
                         "}\n"
                         "@[protocol] class P { @[interrupt] msg x: " + frame + "; }");
    auto has = [&](const char* text) { return a->text().find(text) != std::string::npos; };
    EXPECT_TRUE(has("declared as 'msg pf: (frame: pointer to: InterruptFrame) errorCode: (uint64)': the CPU pushes an error code for vector 14"))
        << a->text();
    EXPECT_TRUE(has("the CPU pushes no error code for vector 3")) << a->text();
    EXPECT_TRUE(has("a plain '@[interrupt]' handler (IRQs and software interrupts) gets no error code")) << a->text();
    EXPECT_TRUE(has("'@[interrupt: n]' takes the vector, from 0 to 255")) << a->text();
    EXPECT_TRUE(has("an interrupt handler returns nothing")) << a->text();
    EXPECT_TRUE(has("a protocol can't declare interrupt handlers")) << a->text();
    EXPECT_TRUE(has("an interrupt handler is a message of a class (its objects', or @[static]), not of the program")) << a->text();
    EXPECT_TRUE(has("'ok:' is an interrupt handler: the CPU enters it through the IDT, so bob code can't call it")) << a->text();
    EXPECT_TRUE(has("'K' has no interrupt handler 'nope'")) << a->text();
    EXPECT_TRUE(has("'interruptEntry:' takes the handler's name as a string literal")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 10u) << a->text();
    EXPECT_EQ(localNamed(*a, "e")->type->name, "uint64");
    const bob::sema::MessageInfo* df = a->model.classNamed("K")->classMethods.at("df:errorCode:");
    EXPECT_TRUE(df->isInterrupt);
    EXPECT_EQ(df->interruptVector, 8);
    EXPECT_FALSE(df->isInstance);
    EXPECT_EQ(a->model.classNamed("K")->classMethods.at("ok:")->interruptVector, -1);
}

TEST(Semantic, InterruptHandlersMustNotAllocateOrTouchReferenceCounting)
{
    const std::string handler = "@[interrupt, static] unsafe msg tick: (frame: pointer to: InterruptFrame) { ";
    auto analyzeHandler = [&](const std::string& body, const std::string& more = "") {
        return analyzeMain("return 0;", "",
                           "class C { public { n: int32; } }\n"
                           "class K {\n" + handler + body + " }\n" + more + "\n}\n"
                           "class Port { @[extern: \"C\", noalloc] msg poke: (v: uint64); @[extern: \"C\"] msg peek; }\n"
                           "class Big { public { data: array of: uint8 by: [0 to: 4999]; } }");
    };
    // Plain data, pointers, reals, Cpu instructions, @[noalloc] C imports, static calls of clean code,
    // string literals, stack objects and stack blocks are all fine (a handler is @[noalloc]).
    auto clean = analyzeHandler("rip := frame.rip; half: real64 := rip asReal64 / 2.0; Port poke: (K twice: rip) + half asUInt64; Cpu pause; "
                                "s := \"hello\"; c: C; f: block { int32 -> int32 } := { [x] return x + 1; }; n := f run: 3;",
                                "@[static] msg twice: (v: uint64) -> uint64 { return v * 2; }");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_TRUE(clean->model.classNamed("K")->classMethods.at("tick:")->noalloc);

    struct Case {
        const char* body;
        const char* more;
        const char* expected;
    };
    const Case cases[] = {
        {"s := frame.rip printString;", "", "interrupt handler 'tick:' must not allocate or touch reference counting"},
        {"K log: 3;", "@[static] msg log: (n: int32) { K format: n; }\n@[static] msg format: (n: int32) { t := n printString; }",
         "tick: → log: → format: makes a string"},
        {"b: Big;", "", "tick: creates a 'Big' on the heap"},
        {"xs: array of: int32; xs add: 1;", "", "tick: changes the size of a container"},
        {"f := K make;", "@[static] msg make -> block { int32 -> int32 } { return { [x] return x + 1; }; }", "tick: sends 'make', which answers a reference"},
        {"Port peek;", "", "tick: calls the C function 'peek', which isn't declared @[noalloc]"},
    };
    for (const Case& c : cases) {
        auto a = analyzeHandler(c.body, c.more);
        EXPECT_TRUE(a->hasCode("sema.interruptUnsafe")) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.body << "\n" << a->text();
    }
}

// `@[noalloc]` (phase 16): the promise, its defaults and contracts, pass-through block
// parameters and @[noalloc] block types.
TEST(Semantic, Noalloc)
{
    const std::string items = "@[noalloc] type ByteHandler := block { uint8 };\n"
                              "class Ring {\n"
                              "    public { count: int32; name: string; }\n"
                              "    @[noalloc] msg each: (f: block { int32 }) { 1 to: count do: { [i] f run: i; }; }\n"
                              "    @[noalloc] msg forward: (f: block { int32 }) { self each: f; }\n"
                              "    @[noalloc] msg sum -> int32 { total := 0; self each: { [x] total := total + x; }; return total; }\n"
                              "    @[noalloc] msg label -> int64 { n := name; return n bytes count; }\n"
                              "    msg plain -> int32 { return count * 2; }\n"
                              "}\n"
                              "class Device {\n"
                              "    public { onByte: ByteHandler := { [b] }; }\n"
                              "    @[noalloc] msg receive: (b: uint8) { onByte run: b; }\n"
                              "}\n";
    auto clean = analyzeMain("r: Ring; t := r sum; names: array of: string; r each: { [x] names add: x printString; };\n"
                             "d: Device; d onByte := { [b] t := t + b asInt32; }; plain: block { uint8 } := d onByte; return t;",
                             "", items);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    const bob::sema::ClassInfo* ring = clean->model.classNamed("Ring");
    EXPECT_FALSE(ring->methods.at("each:")->mayAllocate) << ring->methods.at("each:")->allocationReason;
    EXPECT_EQ(ring->methods.at("each:")->runsBlockParam, std::vector<bool>{true});
    EXPECT_EQ(ring->methods.at("forward:")->runsBlockParam, std::vector<bool>{true});
    EXPECT_FALSE(ring->methods.at("plain")->noalloc);
    EXPECT_FALSE(ring->methods.at("plain")->mayAllocate);
    EXPECT_EQ(clean->model.borrowedMessages.count(ring->methods.at("label")), 1u);
    EXPECT_EQ(clean->model.borrowedMessages.count(ring->methods.at("each:")), 0u);
    EXPECT_TRUE(clean->model.program.main->mayAllocate);
    EXPECT_NE(clean->model.program.main->allocationReason.find("main: "), std::string::npos) << clean->model.program.main->allocationReason;

    struct Case {
        std::string items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"class C { public { n: int32; } @[noalloc] msg go { t := n printString; } }", "sema.noalloc.allocates",
         "'C go' is @[noalloc] but may allocate: go makes a string"},
        {"class Big { public { data: array of: uint8 by: [0 to: 4999]; } }\nclass C { @[noalloc] msg go { b: Big; } }", "sema.noalloc.heapObject",
         "go creates a 'Big' on the heap"},
        {"class C { public { f: block { int32 } := { [x] }; } @[noalloc] msg go { f run: 1; } }", "sema.noalloc.unknownTarget",
         "go runs a block whose code isn't known here"},
        {items + "class C { public { f: block { int32 } := { [x] }; r: Ring; } @[noalloc] msg go { r each: f; } }", "sema.noalloc.unknownTarget",
         "go passes a block that may allocate to 'each:', which runs it"},
        {items + "class C { public { r: Ring; } @[noalloc] msg go { r each: { [x] t := x printString; }; } }", "sema.noalloc.allocates",
         "go makes a string"},
        {"class C { public { name: string; } @[noalloc] msg go -> string { return name; } }", "sema.noalloc.allocates",
         "go returns a reference, which its caller then owns"},
        {"class C { public { name: string; } @[noalloc] msg go { name := \"x\"; } }", "sema.noalloc.allocates",
         "go stores into the field 'name'"},
        {"class N { } class C { public { @[weak] next: N?; } @[noalloc] msg go { n := next; } }", "sema.noalloc.allocates",
         "go reads @[weak] 'next', which retains the object it finds"},
        {"class C { @[noalloc] msg go { self helper; } msg helper { t := 3 printString; } }", "sema.noalloc.allocates",
         "go → helper makes a string"},
        {"@[noalloc] class C { msg go { t := 3 printString; } @[allocates] msg free { t := 4 printString; } }", "sema.noalloc.allocates",
         "'C go' is @[noalloc]"},
        {"@[protocol] class Handler { @[noalloc] msg handle: (v: int32); }\nclass C implements Handler { msg handle: (v: int32) { t := v printString; } }",
         "sema.noalloc.allocates", "'C handle:' is @[noalloc] but may allocate: handle: makes a string"},
        {"class A { @[noalloc] msg go { } }\nclass B inherits A { @[override] msg go { t := 3 printString; } }", "sema.noalloc.allocates",
         "'B go' is @[noalloc] but may allocate"},
        {"@[protocol] class Handler { @[noalloc] msg handle: (v: int32); }\nclass C implements Handler { @[allocates] msg handle: (v: int32) { } }",
         "sema.overrideMismatch", "implements 'Handler handle:', which is @[noalloc], so it can't be @[allocates]"},
        {"@[protocol] class Handler { msg handle: (v: int32); }\nclass C { public { h: Handler?; } @[noalloc] msg go { h ifNotNil: { [x] x handle: 1; }; } }",
         "sema.noalloc.unknownTarget", "through the protocol 'Handler', which doesn't declare it @[noalloc]"},
        {"class C { @[interrupt, static, allocates] msg tick: (frame: pointer to: InterruptFrame) { } }", "sema.invalidAttribute",
         "an interrupt handler is always @[noalloc]"},
        {"class C { @[noalloc, allocates] msg go { } }", "sema.invalidAttribute", "@[noalloc] or @[allocates], not both"},
        {"class C { msg go { h: @[noalloc] block { int32 } := { [x] t := x printString; }; } }", "sema.noalloc.allocates",
         "this block is @[noalloc] but may allocate: makes a string"},
        {"class C { msg go { g: block { int32 } := { [x] }; h: @[noalloc] block { int32 } := g; } }", "sema.typeMismatch", "@[noalloc] block { int32 }"},
        {"@[noalloc] type Count := int32;", "sema.invalidAttribute", "'@[noalloc]' on a type applies to a block type"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;", "", c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.items << "\n" << a->text();
    }

    // The unit's default, and a message opting out of it.
    auto unit = analyzeMain("return 0;", "", "class C { msg go { t := 3 printString; } @[allocates] msg free { t := 4 printString; } }", {}, "@[noalloc] ");
    EXPECT_TRUE(unit->hasCode("sema.noalloc.allocates")) << unit->text();
    EXPECT_NE(unit->text().find("'C go' is @[noalloc]"), std::string::npos) << unit->text();
    EXPECT_EQ(unit->text().find("'C free'"), std::string::npos) << unit->text();
}

namespace {

std::unique_ptr<Analyzed> analyzeFreestanding(const std::string& items, const std::string& programMessages, const bob::sema::AnalyzeOptions& options)
{
    auto result = std::make_unique<Analyzed>();
    result->source = "program k, 1.0.0\n{\n" + items + "\n" + programMessages + "\n}\n";
    result->parsed = bob::parser::parseSource(result->source, result->diagnostics);
    EXPECT_EQ(result->diagnostics.errorCount(), 0u) << result->text();
    bob::sema::analyze(result->parsed.unit, result->model, result->diagnostics, options);
    return result;
}

std::unique_ptr<Analyzed> analyzeFreestanding(const std::string& items, const std::string& programMessages, bool freestanding = true)
{
    bob::sema::AnalyzeOptions options;
    options.freestanding = freestanding;
    options.entrySymbol = freestanding ? "kernelStart" : "";
    return analyzeFreestanding(items, programMessages, options);
}

const char* const kernelEntry = "@[extern: \"C\"] msg kernelStart: (info: uint64) -> uint64 { return info; }";

}

TEST(Semantic, ThreadOptionsNeedAnOperatingSystem)
{
    auto kernel = analyzeFreestanding("extends Platform {\n    unsafe msg allocatePages: (count: uint64) -> [pointer to: uint8]? { return nil; }\n"
                                      "    unsafe msg freePages: (p: pointer to: uint8) count: (count: uint64) { }\n"
                                      "    msg write: (b: slice of: uint8) stream: (s: int32) { }\n    msg halt: (reason: int32) { }\n}\n",
                                      "@[extern: \"C\"] msg start -> int32 { t := { return 1; } startOnNewThread: (ThreadOptions name: \"a\"); return t wait; }\n");
    EXPECT_TRUE(kernel->hasCode("sema.platformHosted")) << kernel->text();
}

TEST(Semantic, ConditionsDecidedWhenCompiling)
{
    const std::string items = "enum Level: uint8 { low := 10; middle := 20; high := 30; }\n"
                              "@[constant] LEVEL := Level middle;\n@[constant] SIZE: int32 := 4;\n@[constant] DOUBLE := SIZE * 2;\n"
                              "@[constant] TOP: int32 := 2147483647;\n@[constant] IS_WINDOWS := Target os = TargetOs windows;\n"
                              "@[constant] RUN := self slow;\nmsg slow -> int32 { return 4; }\nmsg ask -> bool { return true; }\n";
    const std::pair<const char*, std::optional<bool>> cases[] = {
        {"Target os = TargetOs windows", true},
        {"Target os = TargetOs linux", false},
        {"Target isUnix", false},
        {"Target isUnix isFalse", true},
        {"IS_WINDOWS", true},
        {"true", true},
        {"Target pointerSize * 8 = 64", true},
        {"Target pointerSize % 3 <= 1", false},
        {"DOUBLE = 8", true},
        {"SIZE negated < 0", true},
        {"LEVEL < Level high", true},
        {"LEVEL >= Level high", false},
        {"Target isUnix and self ask", false},
        {"self ask and Target isUnix", false},
        {"self ask or IS_WINDOWS", true},
        {"IS_WINDOWS and DOUBLE = 8", true},
        // Ordinary conditions.
        {"IS_WINDOWS and self ask", std::nullopt},
        {"self ask", std::nullopt},
        {"args count = 0", std::nullopt},
        {"RUN = 4", std::nullopt},
        {"TOP + SIZE > 0", std::nullopt},   // traps as it runs
        {"1.5 < 2.5", std::nullopt},
        {"\"a\" = \"a\"", std::nullopt},
        {"(SIZE shl 1) = 8", std::nullopt},
    };
    for (const auto& [condition, expected] : cases) {
        const std::string text = condition;
        for (const std::string& body : {"if " + text + " { return 1; } return 0;", "return if " + text + " { 1 } else { 0 };"}) {
            auto a = analyzeMain(body, "", items);
            EXPECT_TRUE(expected || a->diagnostics.errorCount() == 0 || a->hasCode("sema.alwaysTraps")) << a->text();
            std::optional<bool> decided;
            for (const auto& [id, found] : a->model.decidedConditions) {
                const bob::SourceRange range = a->parsed.arena->byId(id)->range;
                const size_t start = a->source.rfind("if " + text) + 3;
                if (range.begin <= start + (text[0] == '(' ? 1 : 0) && range.end + 1 >= start + text.size()) {
                    decided = found.value;
                }
            }
            EXPECT_EQ(decided, expected) << body;
        }
    }

    // A `case` takes one entry, or its `else`.
    auto taken = analyzeMain("case LEVEL of { Level low: { return 1; } Level middle: { return 2; } Level high: { return 3; } }", "", items);
    ASSERT_EQ(taken->model.decidedCases.size(), 1u) << taken->text();
    const bob::ast::CaseEntry* entry = taken->model.decidedCases.begin()->second;
    ASSERT_NE(entry, nullptr);
    EXPECT_NE(taken->source.substr(entry->range.begin, entry->range.end - entry->range.begin).find("return 2"), std::string::npos);
    EXPECT_EQ(taken->model.unusedSides.size(), 2u);
    auto rest = analyzeMain("case SIZE of { 1: { return 1; } (5 to: 9): { return 2; } } else { return 3; }", "", items);
    ASSERT_EQ(rest->model.decidedCases.size(), 1u) << rest->text();
    EXPECT_EQ(rest->model.decidedCases.begin()->second, nullptr);
    EXPECT_EQ(rest->model.unusedSides.size(), 2u);
}

TEST(Semantic, UnusedSidesAreCheckedButForTheTarget)
{
    // Ordinary mistakes show whatever the target.
    const std::pair<const char*, const char*> mistakes[] = {
        {"nobody;", "sema.undeclared"},
        {"n: int32 := \"text\"; check that: n = 1;", "sema.typeMismatch"},
        {"p: [pointer to: int32]? := nil; if p <> nil { check that: p contents = 1; }", "sema.unsafeRequired"},
        {"check that: (File readText: \"a\") = \"\";", "sema.unhandledFailure"},
    };
    for (const auto& [code, expected] : mistakes) {
        auto a = analyzeMain(std::string("if Target isUnix { ") + code + " } return 0;");
        EXPECT_TRUE(a->hasCode(expected)) << a->text();
    }
    auto returns = analyzeMain("return 0;", "msg f -> int32 { if Target isUnix isFalse { return 1; } else { } }");
    EXPECT_TRUE(returns->hasCode("sema.missingReturn")) << returns->text();
    auto allocates = analyzeMain("return 0;", "@[noalloc] msg f { if Target isUnix { t := 3 printString; check that: t = \"3\"; } }");
    EXPECT_TRUE(allocates->hasCode("sema.noalloc.allocates")) << allocates->text();

    const auto kernel = [](const std::string& body, const std::string& items = "") {
        return analyzeFreestanding("extends Platform {\n    unsafe msg allocatePages: (count: uint64) -> [pointer to: uint8]? { return nil; }\n"
                                   "    unsafe msg freePages: (p: pointer to: uint8) count: (count: uint64) { }\n"
                                   "    msg write: (b: slice of: uint8) stream: (s: int32) { }\n    msg halt: (reason: int32) { }\n}\n" + items,
                                   "msg use {\n" + body + "\n}\n" + kernelEntry);
    };
    const std::string hosted = "Target profile = TargetProfile hosted";
    const std::string file = "_ := File readText: \"a\" ifFailed { \"\" };";
    const char* const needsSystem[] = {
        "_ := File readText: \"a\" ifFailed { \"\" };",
        "f: File? := nil; check that: f = nil;",
        "_ := { return 1; } startOnNewThread: (ThreadOptions name: \"a\" apartment: ComApartment sta);",
        "_ := unsafe (Thread current nativeHandle);",
    };
    for (const std::string code : needsSystem) {
        auto kept = kernel(code);
        EXPECT_TRUE(kept->hasCode("sema.platformHosted")) << kept->text();
        for (const std::string& body : {"if " + hosted + " { " + code + " }", "if Target os = TargetOs none { } else { " + code + " }",
                                        "case Target profile of { TargetProfile hosted: { " + code + " } } else { }",
                                        "if " + hosted + " { w := { " + code + " }; w run; }", "if " + hosted + " { defer { " + code + " } }"}) {
            auto unused = kernel(body);
            EXPECT_EQ(unused->diagnostics.errorCount(), 0u) << unused->text();
        }
        // The side that's kept, and a condition nobody can decide.
        for (const std::string& body : {"if " + hosted + " { } else { " + code + " }", "if Console readLine = nil { " + code + " }"}) {
            auto used = kernel(body);
            EXPECT_TRUE(used->hasCode("sema.platformHosted")) << body << used->text();
        }
    }

    // Kept code is told, also when an unused side was first to name the type.
    auto after = kernel("if " + hosted + " { " + file + " }\n" + file);
    EXPECT_TRUE(after->hasCode("sema.platformHosted")) << after->text();
    // What an unused side uses isn't on it: another message, a generic class.
    auto message = kernel("if " + hosted + " { self other; }", "msg other { " + file + " }\n");
    EXPECT_TRUE(message->hasCode("sema.platformHosted")) << message->text();
    auto generic = kernel("if " + hosted + " { b: Box of: int32; b fill; }", "generic [T: type] { class Box { public { item: T?; } msg fill { " + file + " } } }\n");
    EXPECT_TRUE(generic->hasCode("sema.platformHosted")) << generic->text();
    // The rest of an `and` that's false, and of an `or` that's true.
    EXPECT_EQ(kernel("if " + hosted + " and (File readText: \"a\" ifFailed { \"\" }) = \"b\" { }")->diagnostics.errorCount(), 0u);
    EXPECT_EQ(kernel("_ := Target os = TargetOs none or (File readText: \"a\" ifFailed { \"\" }) = \"b\";")->diagnostics.errorCount(), 0u);
    EXPECT_TRUE(kernel("if " + hosted + " or (File readText: \"a\" ifFailed { \"\" }) = \"b\" { }")->hasCode("sema.platformHosted"));

    // The other way round: what only a freestanding program has.
    EXPECT_EQ(analyzeMain("if Target os = TargetOs none { _ := Interrupts runDeferred; } return 0;")->diagnostics.errorCount(), 0u);
}

// LD4: what only Windows has is an error for the other systems, in code they keep.
TEST(Semantic, ApartmentsAreWindowsOnly)
{
    using bob::TargetSystem;
    const std::pair<const char*, size_t> uses[] = {
        {"o := ThreadOptions apartment: ComApartment sta; _ := o;", 1},
        {"o := ThreadOptions name: \"ui\" apartment: ComApartment mta; _ := o;", 1},
        {"_ := { return 1; } startOnNewThread: (ThreadOptions apartment: ComApartment sta);", 1},
        {"o: ThreadOptions; o apartment := nil;", 1},
        {"o: ThreadOptions; if o apartment = nil { return 1; }", 1},
        // The rest of them is on every system, the enum's names too.
        {"o := ThreadOptions name: \"ui\" stackSize: 65536 priority: ThreadPriority low processors: [0]; o name := \"b\";", 0},
        {"a := ComApartment sta; check that: a = ComApartment sta;", 0},
    };
    for (const auto& [code, errors] : uses) {
        for (TargetSystem target : {TargetSystem::windows, TargetSystem::linuxGnu, TargetSystem::macos}) {
            bob::sema::AnalyzeOptions options;
            options.target = target;
            const size_t expected = target == TargetSystem::windows ? 0 : errors;
            auto kept = analyzeMain(std::string(code) + " return 0;", "", "", options);
            EXPECT_EQ(kept->diagnostics.errorCount(), expected) << code << kept->text();
            EXPECT_EQ(kept->hasCode("sema.notOnTarget"), expected != 0) << code << kept->text();
            if (expected != 0) {
                const std::string message = std::string("'ThreadOptions apartment:' is for COM, which only windows has, and this program is for ") + bob::targetName(target);
                EXPECT_NE(kept->text().find(message), std::string::npos) << kept->text();
            }
            auto unused = analyzeMain(std::string("if Target os = TargetOs windows { ") + code + " } return 0;", "", "", options);
            EXPECT_EQ(unused->diagnostics.errorCount(), 0u) << code << unused->text();
        }
    }
    bob::sema::AnalyzeOptions options;
    options.target = TargetSystem::linuxGnu;
    // Named at the field, not at the whole send.
    auto where = analyzeMain("_ := ThreadOptions name: \"ui\" apartment: ComApartment sta; return 0;", "", "", options);
    ASSERT_EQ(where->diagnostics.errorCount(), 1u) << where->text();
    const bob::SourceRange range = where->diagnostics.diagnostics().front().range;
    EXPECT_EQ(where->source.substr(range.begin, 9), "apartment") << where->text();
    // A subclass reaches it by name.
    for (const std::string& use : {"apartment := ComApartment sta;", "self.apartment := nil;", "_ := apartment;", "_ := self.apartment;", "self apartment := nil;"}) {
        const std::string items = "class Mine inherits ThreadOptions { msg go { " + use + " } }";
        auto inside = analyzeMain("m: Mine; m go; return 0;", "", items, options);
        EXPECT_EQ(inside->diagnostics.errorCount(), 1u) << inside->text();
        EXPECT_TRUE(inside->hasCode("sema.notOnTarget")) << inside->text();
        EXPECT_EQ(analyzeMain("m: Mine; m go; return 0;", "", items)->diagnostics.errorCount(), 0u) << use;
    }
    // Tools have no target, so they refuse nothing.
    EXPECT_EQ(analyzeMain("_ := ThreadOptions apartment: ComApartment sta; return 0;")->diagnostics.errorCount(), 0u);
}

TEST(Semantic, BoundInterruptHandlers)
{
    const std::string frame = "(frame: pointer to: InterruptFrame)";
    const std::string device = "record Keys { count: uint64; }\n"
                               "class Device {\n"
                               "    public { name: string; }\n"
                               "    private { @[atomic] ticks: uint64; @[mutex] log: array of: int64; }\n"
                               "    @[interrupt] msg irq: " + frame + " { ticks add: 1; ticks incr; }\n"
                               "    @[interrupt, static] msg fault: " + frame + " { }\n"
                               "}\n";
    auto clean = analyzeMain("d: Device;\ne := d interruptEntry: \"irq\";\nf := Device interruptEntry: \"fault\";\nreturn 0;", "", device);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_TRUE(clean->model.classNamed("Device")->methods.at("irq:")->isInstance);
    EXPECT_EQ(localNamed(*clean, "e")->type->name, "uint64");

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case hosted[] = {
        {"e := Device interruptEntry: \"irq\"; return 0;", "", "sema.unboundInterrupt", "belongs to a 'Device' object"},
        {"d: Device; e := d interruptEntry: \"fault\"; return 0;", "", "sema.unboundInterrupt", "is a @[static] handler"},
        {"return 0;", "class Bad { public { name: string; } @[interrupt] msg irq: (frame: pointer to: InterruptFrame) { n := name; } }",
         "sema.interruptUnsafe", "uses the field 'name', which the interrupted code may be in the middle of changing"},
        {"return 0;", "class Bad { public { n: int32; } @[interrupt] msg irq: (frame: pointer to: InterruptFrame) { n incr; } }",
         "sema.interruptUnsafe", "uses the field 'n'"},
        // `self size incr` also sends `size :=`, which waits for a lock; the getter alone is fine.
        {"return 0;", "class Bad { private { @[mutex] sum: int32; } msg size -> int32 { return 1; } msg size := (v: int32) { sum use: { [s] s := v; }; }\n"
                      "    @[interrupt] msg irq: (frame: pointer to: InterruptFrame) { self size incr; } }",
         "sema.interruptCannotWait", "waits for a lock"},
        {"return 0;", "class Bad { private { @[mutex] log: array of: int64; } @[interrupt] msg irq: (frame: pointer to: InterruptFrame) { log use: { [l] }; } }",
         "sema.interruptCannotWait", "waits for a lock"},
        {"return 0;", "class Bad { private { @[spinLock] n: uint64; } }", "sema.invalidSpinLock", "only a freestanding program may do"},
        {"return 0;", "class Bad { @[deferred] msg later { } }", "sema.invalidDeferred", "only a freestanding program takes"},
        {"n := Interrupts runDeferred; return 0;", "", "sema.invalidDeferred", "only a freestanding program takes"},
    };
    for (const Case& c : hosted) {
        auto a = analyzeMain(c.body, "", device + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }

    // Under a freestanding profile: @[spinLock] fields and @[deferred] work.
    const std::string keyboard = "record Keys { count: uint64; }\n"
                                 "class Keyboard {\n"
                                 "    public { handled: uint64; }\n"
                                 "    private { @[spinLock] keys: Keys; }\n"
                                 "    @[interrupt] msg irq: " + frame + " { keys use: { [v] v.count := v.count + 1; }; self drain; }\n"
                                 "    @[deferred] msg drain { keys use: { [v] handled := handled + v.count; v.count := 0; }; }\n"
                                 "}\n";
    const std::string start = "@[extern: \"C\"] msg kernelStart: (info: uint64) -> uint64 { kb: Keyboard; e := kb interruptEntry: \"irq\"; "
                              "n := Interrupts runDeferred; return info; }";
    auto kernel = analyzeFreestanding(keyboard, start);
    EXPECT_EQ(kernel->diagnostics.errorCount(), 0u) << kernel->text();
    EXPECT_TRUE(kernel->model.classNamed("Keyboard")->methods.at("drain")->isDeferred);
    EXPECT_NE(kernel->model.classNamed("Keyboard")->field("deferred drain"), nullptr);

    const Case freestanding[] = {
        {"class Bad { private { @[spinLock] name: string; } }", "", "sema.invalidSpinLock", "holds plain data"},
        {"class Bad { private { @[spinLock] n: Keys; } msg go { n waitUntil: { [v] v.count > 0 } then: { [v] }; } }", "", "sema.invalidSpinLock",
         "while 'waitUntil:' waits"},
        {"class Bad { @[deferred] msg later: (n: int32) { } }", "", "sema.invalidDeferred", "takes no arguments and answers nothing"},
        {"class Bad { private { @[deferred] msg later { } } }", "", "sema.invalidDeferred", "compile-time code or private"},
        {"class Bad { @[deferred, private] msg later { } }", "", "sema.invalidDeferred", "compile-time code or private"},
        {"class Bad { @[interrupt] msg irq: (frame: pointer to: InterruptFrame) { n := Interrupts runDeferred; } }", "", "sema.interruptUnsafe",
         "runs deferred work, which belongs in normal code"},
        {"class Bad { private { @[spinLock] n: Keys; } msg peek -> uint64 { return n.count; } }", "", "sema.mutexOutsideUse",
         "'n' is @[spinLock]"},
    };
    for (const Case& c : freestanding) {
        auto a = analyzeFreestanding(keyboard + c.body, kernelEntry);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

TEST(Semantic, PlatformHooks)
{
    const std::string hooks = "extends Platform {\n"
                              "    unsafe msg allocatePages: (count: uint64) -> [pointer to: uint8]? { return (count * 4096) asPointer; }\n"
                              "    msg freePages: (pages: pointer to: uint8) count: (uint64) { }\n"
                              "    msg write: (bytes: slice of: uint8) stream: (int32) { for b in bytes { } }\n"
                              "    msg halt: (reason: int32) { Cpu pause; }\n"
                              "}";
    auto clean = analyzeFreestanding(hooks, kernelEntry);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(clean->model.platform.messages.size(), 4u);
    EXPECT_TRUE(clean->model.freestanding);
    EXPECT_EQ(clean->model.platform.bySelector.at("halt:")->symbolName, "bob.Platform.halt:");

    // No hooks at all is fine: the compiler supplies the defaults.
    auto none = analyzeFreestanding("", kernelEntry);
    EXPECT_EQ(none->diagnostics.errorCount(), 0u) << none->text();

    struct Case {
        std::string items;
        std::string messages;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"extends Platform { msg reboot { } }", kernelEntry, "sema.unknownPlatformHook",
         "'Platform' has no hook 'reboot'; its hooks are allocatePages:, freePages:count:, write:stream:, halt:, nanoseconds"},
        {"extends Platform { msg write: (bytes: string) stream: (int32) { } }", kernelEntry, "sema.invalidPlatform",
         "the runtime calls 'write:stream:' as 'msg write: (bytes: slice of: uint8) stream: (int32)'"},
        {"extends Platform { msg halt: (reason: int32) -> int32 { return reason; } }", kernelEntry, "sema.invalidPlatform",
         "as 'msg halt: (reason: int32)'"},
        {"extends Platform { @[extern: \"C\"] msg halt: (reason: int32) { } }", kernelEntry, "sema.invalidPlatform", "can't be a C function"},
        {"extends Platform { msg halt: (reason: int32) { k log: reason; } }",
         kernelEntry + std::string("\nmsg log: (n: int32) { t := n printString; }"), "sema.platformUnsafe",
         "Platform hook 'halt:' must not allocate or touch reference counting (the runtime calls it from inside its allocator and its traps): "
         "halt: → log: makes a string"},
        {"", "msg main: (args: array) -> int32 { return 0; }\n" + std::string(kernelEntry), "sema.invalidMain",
         "a freestanding program has no 'main'"},
        {"", "msg helper -> int32 { return 0; }", "sema.noEntry", "has no entry point 'kernelStart'; export it"},
    };
    for (const Case& c : cases) {
        auto a = analyzeFreestanding(c.items, c.messages);
        EXPECT_TRUE(a->hasCode(c.code)) << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.items << "\n" << a->text();
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.items << "\n" << a->text();
    }

    // Hosted programs have no Platform; a class of that name is still an ordinary class.
    auto hosted = analyzeMain("return 0;", "", "extends Platform { msg halt: (reason: int32) { } }");
    EXPECT_TRUE(hosted->hasCode("sema.platformHosted")) << hosted->text();
    auto own = analyzeMain("return 0;", "", "class Platform { }\nextends Platform { @[static] msg halt: (reason: int32) { } }");
    EXPECT_EQ(own->diagnostics.errorCount(), 0u) << own->text();
}

// Each answer is a constant of the program's target, whichever machine analyzes it (docs/semantics.md "Target").
TEST(Semantic, TargetAnswersForTheProgram)
{
    using namespace bob;
    using Answers = std::map<std::string, std::string>;
    const auto answersOf = [](const sema::AnalyzeOptions& options) {
        std::string body;
        size_t count = 0;
        for (const sema::BuiltinMessages& group : sema::builtinMessageTable()) {
            if (std::string(group.name) == "Target") {
                for (const sema::BuiltinMessage& message : group.messages) {
                    body += "v" + std::to_string(count++) + " := Target " + message.selector + ";\n";
                }
            }
        }
        const std::string entry = options.freestanding ? "@[extern: \"C\"] msg kernelStart -> int32" : "msg main: (args: array) -> int32";
        auto a = analyzeFreestanding("", entry + " {\n" + body + "return 0;\n}", options);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
        Answers answers;
        for (const auto& [node, send] : a->model.sends) {
            if (send.operandType == nullptr || send.operandType->instance != a->model.types.target()) {
                continue;
            }
            EXPECT_EQ(send.kind, sema::SendKind::constant);
            const sema::Type* type = send.resultType;
            answers[send.op] = type->enumInfo != nullptr                    ? type->enumInfo->name + " " + type->enumInfo->memberWithValue(send.constant)->name
                               : type->kind == sema::TypeKind::boolType ? (send.constant != 0 ? "true" : "false")
                                                                            : type->name + " " + std::to_string(send.constant);
        }
        EXPECT_EQ(answers.size(), count);
        return answers;
    };

    Answers expected{{"os", "TargetOs windows"}, {"isUnix", "false"}, {"isApple", "false"}, {"architecture", "TargetArchitecture x64"},
                     {"profile", "TargetProfile hosted"}, {"pointerSize", "int64 8"}, {"isLittleEndian", "true"}, {"cacheLineSize", "int64 64"},
                     {"vectorSize", "int64 16"}, {"cLongSize", "int64 4"}, {"wideCharSize", "int64 2"}, {"isCCharSigned", "true"}};
    for (const TargetFeature& feature : targetFeatures) {
        expected[feature.message] = "false";
    }
    const auto with = [&](const Answers& changed) {
        Answers all = expected;
        for (const auto& [selector, answer] : changed) {
            all[selector] = answer;
        }
        return all;
    };
    sema::AnalyzeOptions options;
    EXPECT_EQ(answersOf(options), expected);
    options.target = TargetSystem::windows;
    EXPECT_EQ(answersOf(options), expected);
    options.target = TargetSystem::linuxGnu;
    EXPECT_EQ(answersOf(options), with({{"os", "TargetOs linux"}, {"isUnix", "true"}, {"cLongSize", "int64 8"}, {"wideCharSize", "int64 4"}}));
    options.target = TargetSystem::macos;
    options.processor = {{"hasNeon", "hasLse"}, 16};
    EXPECT_EQ(answersOf(options),
              with({{"os", "TargetOs macos"}, {"isUnix", "true"}, {"isApple", "true"}, {"architecture", "TargetArchitecture arm64"}, {"cacheLineSize", "int64 128"},
                    {"cLongSize", "int64 8"}, {"wideCharSize", "int64 4"}, {"hasNeon", "true"}, {"hasLse", "true"}}));

    options = {};
    options.processor = {{"hasAvx2"}, 32};
    options.freestanding = true;
    options.entrySymbol = "kernelStart";
    const Answers kernel{{"os", "TargetOs none"}, {"profile", "TargetProfile freestanding"}, {"vectorSize", "int64 32"}, {"hasAvx2", "true"}};
    EXPECT_EQ(answersOf(options), with(kernel));
    options.uefi = true;
    Answers uefi = kernel;
    uefi["profile"] = "TargetProfile uefi";
    EXPECT_EQ(answersOf(options), with(uefi));
}

TEST(Semantic, TargetRules)
{
    // In types, in a `case` that covers every system, and passed on.
    auto clean = analyzeMain("lanes: array of: real64 by: [0 to: LANES - 1];\n"
                             "bytes: array of: uint8 by: [0 to: Target pointerSize - 1];\n"
                             "case Target os of {\n    TargetOs windows: { return 1; }\n    TargetOs linux, TargetOs macos: { return 2; }\n    TargetOs none: { return 3; }\n}",
                             "msg where: (os: TargetOs) on: (a: TargetArchitecture) as: (p: TargetProfile) -> string { return \"\\(os name) \\(a name) \\(p name)\"; }",
                             "@[constant] LANES := Target vectorSize / 8;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(bob::sema::typeName(localNamed(*clean, "lanes")->type), "array of: real64 by: [0 to: 1]");
    EXPECT_EQ(bob::sema::typeName(localNamed(*clean, "bytes")->type), "array of: uint8 by: [0 to: 7]");

    auto a = analyzeMain("x := Target endian;\nTarget os: 1;\nt: Target;\n"
                         "s: array of: uint8 by: [0 to: Target size];\n"
                         "case Target os of { TargetOs windows: { } TargetOs linux: { } }\n"
                         "if Target os = TargetOs android { }\ny := Target hasMmx;\nreturn 0;");
    const auto has = [&](const char* text) { return a->text().find(text) != std::string::npos; };
    EXPECT_TRUE(has("'Target' doesn't understand 'endian'; it understands os, isUnix, ")) << a->text();
    EXPECT_TRUE(has("'Target' doesn't understand 'os:'")) << a->text();
    EXPECT_TRUE(has("'Target' only takes messages; it has no values to store or pass")) << a->text();
    EXPECT_TRUE(has("'Target' doesn't understand 'size'")) << a->text();
    EXPECT_TRUE(has("(missing: macos, none)")) << a->text();
    EXPECT_TRUE(has("'TargetOs' has no member 'android'; it has windows, linux, macos and none")) << a->text();
    EXPECT_TRUE(has("'Target' doesn't understand 'hasMmx'; the processor features are hasSse3, ")) << a->text();
    EXPECT_EQ(a->diagnostics.errorCount(), 7u) << a->text();

    // A unit's own declarations win.
    auto ownOs = analyzeMain("n := Target os ordinal;\no := TargetOs mine;\nreturn 0;", "", "enum TargetOs { mine; yours; }");
    EXPECT_EQ(ownOs->diagnostics.errorCount(), 0u) << ownOs->text();
    auto own = analyzeMain("t: Target := Target distance: 3;\nn := t distance;\no := TargetOs mine;\nreturn 0;", "",
                           "class Target { public { distance: int32; } }\nenum TargetOs { mine; yours; }");
    EXPECT_EQ(own->diagnostics.errorCount(), 0u) << own->text();
}

TEST(Semantic, ConsoleFileAndClockRules)
{
    auto clean = analyzeMain("Console printLine: \"hi\";\n"
                             "t := File readText: \"a.txt\" ifFailed { [e] \"\" };\n"
                             "b := (File readBytes: \"a.bin\") ifFailed { [e] [0] };\n"
                             "File write: [1, 2] to: \"b.bin\" ifFailed { [e: IoError] return 2; };\n"
                             "f := File open: \"a\" mode: FileMode read ifFailed { [e] return 1; };\n"
                             "buffer: array of: uint8 by: [0 to: 7];\n"
                             "n := f readInto: buffer ifFailed { [e] 0 };\n"
                             "s := f size ifFailed { 0 };\n"
                             "f close;\n"
                             "ns := Clock nanosecondsToRun: { x := 1; };\n"
                             "return 0;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    ASSERT_NE(clean->model.fileClass, nullptr);
    EXPECT_EQ(localNamed(*clean, "t")->type, clean->model.types.string());
    EXPECT_EQ(localNamed(*clean, "b")->type->kind, bob::sema::TypeKind::array);
    EXPECT_EQ(localNamed(*clean, "f")->type, clean->model.fileClass->type);
    EXPECT_EQ(localNamed(*clean, "n")->type, clean->model.types.int64());
    EXPECT_EQ(localNamed(*clean, "s")->type, clean->model.types.int64());
    EXPECT_EQ(localNamed(*clean, "ns")->type, clean->model.types.int64());

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"Console shout: \"x\"; return 0;", "sema.unknownMessage", "it understands print:, printLine:, error:, readLine, writeTrace and trace"},
        {"File write: 3 to: \"p\" ifFailed { }; return 0;", "sema.typeMismatch", "'write:to:' writes a string, an 'array of: uint8'"},
        {"f := File open: \"a\" mode: FileMode read ifFailed { [e] return 1; }; n := f readInto: [1, 2] ifFailed { 0 }; return 0;",
         "sema.typeMismatch", "'readInto:' reads into a fixed array of uint8"},
        {"t := File readText: \"a\" ifFailed { [e, f] \"\" }; return 0;", "sema.inlinedNeedsBlock", "has at most one parameter, the error"},
        {"t := 3 ifFailed { 0 }; return 0;", "sema.cannotFail", "only a send can fail"},
        {"t := File readText: \"a\" ifFailed { [e: int32] \"\" }; return 0;", "sema.typeMismatch", "the error, a 'IoError'"},
        {"t := File readText: \"a\"; return 0;", "sema.unhandledFailure", "'readText:' can fail with 'IoError'"},
        {"f := File open: \"a\" mode: FileMode read ifFailed { [e] return 1; }; f close ifFailed { }; return 0;", "sema.cannotFail",
         "can't fail"},
        {"f := File open: \"a\" mode: FileMode read ifFailed { [e] return 1; }; f rewind; return 0;", "sema.unknownMessage",
         "'File' doesn't understand 'rewind'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }

    // A unit's own File is an ordinary class; freestanding programs have no File.
    auto own = analyzeMain("return File answer;", "", "class File { @[static] msg answer -> int32 { return 42; } }");
    EXPECT_EQ(own->diagnostics.errorCount(), 0u) << own->text();
    EXPECT_EQ(own->model.fileClass, nullptr);
    auto bare = analyzeFreestanding("", kernelEntry + std::string("\nmsg log { Console print: \"x\"; t := File readText: \"a\" ifFailed { \"\" }; }"));
    EXPECT_TRUE(bare->hasCode("sema.platformHosted")) << bare->text();
    EXPECT_EQ(bare->diagnostics.errorCount(), 1u) << bare->text();
}

TEST(Semantic, TasksAndDurations)
{
    auto clean = analyzeMain("n := 5;\n"
                             "t := { return n * 2; } start;\n"
                             "r := t wait;\n"
                             "m := t wait: 500 milliseconds;\n"
                             "k := t wait: 2 seconds ifTimedOut: { return 0; };\n"
                             "q: Task of: int32 := t;\n"
                             "none := { x := 1; } start;\n"
                             "ok := none wait: 1 seconds;\n"
                             "ns := (3 microseconds) asNanoseconds;\n"
                             "return r;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(localNamed(*clean, "t")->type, clean->model.types.taskOf(clean->model.types.int32()));
    EXPECT_EQ(localNamed(*clean, "r")->type, clean->model.types.int32());
    EXPECT_EQ(localNamed(*clean, "m")->type, clean->model.types.optionalOf(clean->model.types.int32()));
    EXPECT_EQ(localNamed(*clean, "ok")->type, clean->model.types.boolType());
    EXPECT_EQ(localNamed(*clean, "ns")->type, clean->model.types.int64());
    EXPECT_EQ(clean->model.startedBlocks.size(), 2u);

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"c: C; t := { c n } start; return 0;", "sema.notShareable", "a started block can't use 'c' (a 'C'): it's an object"},
        {"n := 1; t := { n := 2; } start; return 0;", "sema.startedBlockAssigns", "works on its own copy of 'n', so it can't change it"},
        {"xs := [1]; t := { xs add: 2; } start; return 0;", "sema.startedBlockAssigns", "own copy of 'xs'"},
        {"t := { return C n: 1; } start; return 0;", "sema.notShareable", "can't answer a 'C'"},
        {"b := { return 1; }; t := b start; return 0;", "sema.startNeedsBlock", "'start' needs a block literal without parameters"},
        {"t := { 1 } start; r := t wait: 5; return 0;", "sema.durationNeedsUnit", "write the unit: '5 milliseconds'"},
        {"t := { 1 } start; n: int64 := 5; r := t wait: n; return 0;", "sema.typeMismatch", "'Duration'"},
        {"t := { 1 } start; t cancel; return 0;", "sema.unknownMessage", "it understands wait, wait:, wait:ifTimedOut:, isDone, nativeHandle and duplicateNativeHandle"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", "class C { public { n: int32; } }");
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

TEST(Semantic, TaskGroups)
{
    auto clean = analyzeMain("r := Tasks run: { [g]\n"
                             "    a := g start: { return 2; };\n"
                             "    for i in 1 to: 3 { g start: { return i * 2; }; }\n"
                             "    return a wait;\n"
                             "};\n"
                             "Tasks run: { [g] };\n"
                             "return r;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(localNamed(*clean, "r")->type, clean->model.types.int32());
    EXPECT_EQ(localNamed(*clean, "a")->type, clean->model.types.taskOf(clean->model.types.int32()));
    EXPECT_EQ(clean->model.startedBlocks.size(), 2u);

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"Tasks run: { 1 }; return 0;", "sema.inlinedNeedsBlock", "a block literal with one parameter, the group"},
        {"Tasks start: { 1 }; return 0;", "sema.unknownMessage", "'Tasks' doesn't understand 'start:'"},
        {"Tasks run: { [g] g wait; }; return 0;", "sema.unknownMessage", "a task group understands 'start: { … }'"},
        {"Tasks run: { [g] b := { g start: { 1 }; }; b value; }; return 0;", "sema.groupOutsideRun", "directly inside its 'Tasks run:' block"},
        {"Tasks run: { [g] g start: { g start: { 1 } }; }; return 0;", "sema.notShareable", "a group belongs to its 'Tasks run:' block"},
        {"Tasks run: { [g] b := { return 1; }; g start: b; }; return 0;", "sema.startNeedsBlock", "'start:' needs a block literal"},
        {"c: C; Tasks run: { [g] g start: { c n }; }; return 0;", "sema.notShareable", "it's an object"},
        {"n := 1; Tasks run: { [g] g start: { n := 2; }; }; return 0;", "sema.startedBlockAssigns", "own copy of 'n'"},
        {"x: Tasks; return 0;", "sema.notAValue", "exists only as the parameter of 'Tasks run:"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", "class C { public { n: int32; } }");
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

TEST(Semantic, TaskPools)
{
    auto clean = analyzeMain("io := TaskPool threads: 2;\n"
                             "t := io start: { return 2; };\n"
                             "r := Tasks run: { [g]\n"
                             "    a := g start: { return 3; };\n"
                             "    b := g start: { return 4; } on: io;\n"
                             "    return a wait + b wait;\n"
                             "} on: io;\n"
                             "s := Tasks run: { [g] return (g start: { return 5; } on: (TaskPool threads: 1)) wait; };\n"
                             "u := { return (io start: { return 1; }) wait; } start;\n"
                             "return t wait + r + s + u wait;");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(localNamed(*clean, "io")->type, clean->model.types.taskPool());
    EXPECT_EQ(localNamed(*clean, "t")->type, clean->model.types.taskOf(clean->model.types.int32()));
    EXPECT_EQ(localNamed(*clean, "b")->type, clean->model.types.taskOf(clean->model.types.int32()));
    EXPECT_EQ(localNamed(*clean, "r")->type, clean->model.types.int32());

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"io := TaskPool new; return 0;", "sema.unknownMessage", "'TaskPool' doesn't understand"},
        {"io := TaskPool threads: \"two\"; return 0;", "sema.typeMismatch", "int64"},
        {"io := TaskPool threads: 2; io stop: 1; return 0;", "sema.unknownMessage", "a TaskPool doesn't understand 'stop:'; it understands 'start: { … }'"},
        {"io := TaskPool threads: 2; b := { return 1; }; t := io start: b; return 0;", "sema.startNeedsBlock", "'start:' needs a block literal"},
        {"c: C; io := TaskPool threads: 2; t := io start: { c n }; return 0;", "sema.notShareable", "it's an object"},
        {"n := 1; io := TaskPool threads: 2; t := io start: { n := 2; }; return 0;", "sema.startedBlockAssigns", "own copy of 'n'"},
        {"Tasks run: { [g] g start: { 1 }; } on: 3; return 0;", "sema.typeMismatch", "'TaskPool'"},
        {"Tasks run: { [g] g start: { 1 } on: 3; }; return 0;", "sema.typeMismatch", "'TaskPool'"},
        {"io := TaskPool threads: 2; Tasks run: { [g] b := { g start: { 1 } on: io; }; b value; }; return 0;", "sema.groupOutsideRun",
         "'start:on:' must be sent to the group directly"},
        {"Tasks run: { [g] g start: { 1 } after: 2; }; return 0;", "sema.unknownMessage", "it understands 'start: { … }', 'start: { … } on: pool' and 'start: { … } onNewThread: options'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", "class C { public { n: int32; } }");
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

TEST(Semantic, LockFields)
{
    const char* stats = "record Totals { n: int64; }\n"
                        "class Stats {\n"
                        "    public { @[atomic] hits: int64; }\n"
                        "    private { @[mutex] totals: Totals; @[mutex] log: array of: int64; }\n"
                        "    msg hit -> int64 { return hits add: 1; }\n"
                        "    msg total -> int64 { return totals use: { [t] return t.n; }; }\n"
                        "    msg next -> int64 { return log waitUntil: { [l] return l count > 0; } then: { [l] return l removeLast; }; }\n"
                        "}\n"
                        "class Index { }\n"
                        "class Loose { private { @[atomic] hits: int64; name: string; } }\n";
    auto clean = analyzeMain("s: Stats;\n"
                             "t := { return s hit + s total; } start;\n"
                             "n := s hits add: 2;\n"
                             "slots := Semaphore count: 2;\n"
                             "u := slots use: { return 3; };\n"
                             "slots acquire;\n"
                             "slots release;\n"
                             "return (t wait + n + u) asInt32;",
                             "", stats);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_TRUE(clean->model.classNamed("Stats")->isSynchronized);
    EXPECT_FALSE(clean->model.classNamed("Loose")->isSynchronized);
    EXPECT_FALSE(clean->model.classNamed("Index")->isSynchronized);
    EXPECT_EQ(localNamed(*clean, "u")->type, clean->model.types.int32());
    EXPECT_EQ(localNamed(*clean, "slots")->type, clean->model.types.semaphore());

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"l: Loose; t := { l } start; return 0;", "", "sema.notShareable", "its field 'name' could be changed by another task"},
        {"return 0;", "class Bad { private { @[atomic] name: string; } }", "sema.invalidAtomic", "isn't one, so make it @[mutex]"},
        {"return 0;", "class Bad { private { @[mutex] ix: Index; } }", "sema.invalidMutex", "a @[mutex] field holds values"},
        {"return 0;", "class Bad { private { @[atomic, mutex] n: int64; } }", "sema.invalidAttribute", "one of @[atomic], @[mutex] or @[spinLock], not two"},
        {"return 0;", "@[shareable] class Bad { private { @[atomic] n: int64; } }", "sema.invalidAttribute", "a plain field is enough"},
        {"return 0;", "record Bad { @[atomic] n: int64; }", "sema.invalidAttribute", "a record is a value"},
        {"@[atomic] n: int64 := 0; return 0;", "", "sema.invalidAttribute", "a local belongs to one task"},
        {"return 0;", "class Bad inherits Stats { private { name: string; } }", "sema.synchronizedSubclass", "make 'name' @[atomic] or @[mutex]"},
        {"return 0;", "class Bad { private { @[atomic] n: int64; } msg bump { n := n + 1; } }", "sema.atomicUpdate", "use 'n add: n'"},
        {"s: Stats; s hits: s hits + 1; return 0;", "", "sema.atomicUpdate", "in two steps"},
        {"return 0;", "class Bad { private { @[mutex] log: array of: int64; } msg size -> int64 { return log count; } }", "sema.mutexOutsideUse",
         "'log use: { [v] … }'"},
        {"return 0;", "class Bad { private { @[mutex] log: array of: int64; } msg reset { log := [1]; } }", "sema.mutexOutsideUse",
         "while holding its lock"},
        {"return 0;", "class Bad { private { @[mutex] log: array of: int64; } msg go { log use: { 1 }; } }", "sema.inlinedNeedsBlock",
         "one parameter, the value inside the lock"},
        {"return 0;", "class Bad { private { @[atomic] on: bool; } msg go -> bool { return on add: true; } }", "sema.unknownMessage",
         "'add:' works on @[atomic] integer fields"},
        {"s := Semaphore count: 1; s wait; return 0;", "", "sema.unknownMessage", "it understands 'use: { … }', 'acquire' and 'release'"},
        {"s := Semaphore new; return 0;", "", "sema.unknownMessage", "'Semaphore' doesn't understand 'new'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", std::string(stats) + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, AsyncMessages)
{
    auto clean = analyzeMain("t := async self work: 3;\n"
                             "w := async Worker double: 4;\n"
                             "q := async self quiet;\n"
                             "return t wait + w wait;",
                             "@[async] msg work: (n: int32) -> int32 { return n * 2; }\n"
                             "@[async] msg quiet { }\n",
                             "class Worker { @[static, async] msg double: (n: int32) -> int32 { return n + n; } }");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    auto& types = clean->model.types;
    EXPECT_EQ(localNamed(*clean, "t")->type, types.taskOf(types.int32()));
    EXPECT_EQ(localNamed(*clean, "w")->type, types.taskOf(types.int32()));
    EXPECT_EQ(localNamed(*clean, "q")->type, types.taskOf(types.voidType()));

    struct Case {
        const char* messages;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"@[async] msg take: (c: C) -> int32 { return 0; }", "sema.notShareable", "the parameter 'c' can't be a 'C'"},
        {"@[async] msg make -> C { return C n: 1; }", "sema.notShareable", "its result can't be a 'C'"},
        {"@[async, compiletime] msg early -> int32 { return 1; }", "sema.invalidAsync", "compile-time code runs inside the compiler"},
        {"@[async, extern: \"C\"] msg callback: (x: int32) -> int32 { return x; }", "sema.invalidAsync", "a C function"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;", c.messages, "class C { public { n: int32; } }");
        EXPECT_TRUE(a->hasCode(c.code)) << c.messages << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.messages << "\n" << a->text();
    }
    auto instance = analyzeMain("return 0;", "", "class C { public { n: int32; } @[async] msg grow -> int32 { return n; } }");
    EXPECT_TRUE(instance->hasCode("sema.invalidAsync")) << instance->text();
    EXPECT_NE(instance->text().find("would let another task use 'self' (a 'C')"), std::string::npos) << instance->text();
}

// D8.1: a send of an @[async] message is marked `async`, and only such a send is.
TEST(Semantic, AsyncMarksExactlyTheAsyncSends)
{
    const char* messages = "@[async] msg work: (n: int32) -> int32 { return n * 2; }\n"
                           "@[async] msg later -> int32 { return 1; }\n"
                           "msg now: (n: int32) -> int32 { return n; }\n";
    auto marked = analyzeMain("t := async self work: 3; u := (async self later) wait; return t wait + u + (self now: 1);", messages);
    EXPECT_EQ(marked->diagnostics.errorCount(), 0u) << marked->text();

    auto check = [&](const std::string& body, const char* code, const std::string& fixed) {
        auto a = analyzeMain(body, messages);
        std::vector<bob::lint::Edit> edits;
        size_t reported = 0;
        for (const bob::Diagnostic& diagnostic : a->diagnostics.diagnostics()) {
            EXPECT_EQ(diagnostic.code, code) << a->text();
            ++reported;
            for (const bob::FixIt& fix : diagnostic.fixIts) {
                edits.push_back({fix.range, fix.replacement});
            }
        }
        EXPECT_EQ(reported, 1u) << body << "\n" << a->text();
        std::string expected = a->source;
        expected.replace(expected.find(body), body.size(), fixed);
        EXPECT_EQ(bob::lint::applyEdits(a->source, edits), expected);
    };
    check("t := self work: 3; return t wait;", "sema.asyncUnmarked", "t := async self work: 3; return t wait;");
    check("return self later wait;", "sema.asyncUnmarked", "return (async self later) wait;");
    check("return (self later) wait;", "sema.asyncUnmarked", "return (async self later) wait;");
    check("return async self now: 1;", "sema.asyncMark", "return self now: 1;");
    check("x := async 3; return 0;", "sema.asyncMark", "x := 3; return 0;");
}

// D8.2: `ifFailed { }` is only a clause; a message may have `ifFailed:` in its selector like any other word
// (while the old form is a migration error, its argument there can't be a block literal).
TEST(Semantic, IfFailedSelectorIsAnOrdinaryMessage)
{
    auto a = analyzeMain("b := { return 2; }; return self load: 1 ifFailed: b;",
                         "msg load: (n: int32) ifFailed: (b: block { -> int32 }) -> int32 { return n + b run; }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
}

// D8.3: `import` brings a module in; `use` only shortens names.
TEST(Semantic, ImportAndUseHints)
{
    auto analyzeUnit = [](const std::string& header) {
        auto result = std::make_unique<Analyzed>();
        result->source = "program p, 1.0.0\n" + header + "{\nnamespace geo { namespace flat { record P { x: int32; } } }\n"
                         "msg main: (args: array) -> int32 { return 0; }\n}\n";
        result->parsed = bob::parser::parseSource(result->source, result->diagnostics);
        bob::sema::analyze(result->parsed.unit, result->model, result->diagnostics, {});
        return result;
    };
    auto useModule = analyzeUnit("use strings;\n");
    EXPECT_TRUE(useModule->hasCode("sema.unknownNamespace")) << useModule->text();
    EXPECT_NE(useModule->text().find("did you mean 'import strings'?"), std::string::npos) << useModule->text();

    auto importNamespace = analyzeUnit("import geo;\n");
    EXPECT_TRUE(importNamespace->hasCode("sema.importNotFound")) << importNamespace->text();
    EXPECT_NE(importNamespace->text().find("namespaces are opened with 'use': 'use geo;'"), std::string::npos) << importNamespace->text();

    auto importInner = analyzeUnit("import geo.flat;\n");
    EXPECT_NE(importInner->text().find("namespaces are opened with 'use'"), std::string::npos) << importInner->text();

    auto opened = analyzeUnit("use geo.flat;\n");
    EXPECT_EQ(opened->diagnostics.errorCount(), 0u) << opened->text();
}

TEST(Semantic, FailingAsyncMessages)
{
    const char* messages = "@[async] msg parse: (n: int32) -> int32 { if n < 0 { fail \"negative\"; } return n; }\n"
                           "@[async] msg check: (n: int32) { if n < 0 { fail 7; } }\n";
    auto clean = analyzeMain("t := async self parse: 1;\n"
                             "u: Task of: int32 fails: string := async self parse: 2;\n"
                             "v := async self check: -1;\n"
                             "a := t wait ifFailed { [e] 0 };\n"
                             "b := u wait: 5 milliseconds ifFailed { [e] nil };\n"
                             "c := t wait: 5 milliseconds ifTimedOut: { return 0; } ifFailed { [e] -1 };\n"
                             "v wait ifFailed { [e] };\n"
                             "done := v isDone;\n"
                             "return a + c;",
                             messages, "");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    auto& types = clean->model.types;
    EXPECT_EQ(localNamed(*clean, "t")->type, types.taskOf(types.int32(), types.string()));
    EXPECT_EQ(localNamed(*clean, "u")->type, types.taskOf(types.int32(), types.string()));
    EXPECT_EQ(localNamed(*clean, "v")->type, types.taskOf(types.voidType(), types.int32()));
    EXPECT_EQ(localNamed(*clean, "t")->type->name, "Task of: int32 fails: string");
    EXPECT_EQ(localNamed(*clean, "v")->type->name, "Task fails: int32");

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"t := async self parse: 1; return t wait;", "sema.unhandledFailure", "'wait' can fail with 'string'"},
        {"t := async self parse: 1; x := t wait: 1 seconds; return 0;", "sema.unhandledFailure", "'wait:' can fail with 'string'"},
        {"async self parse: 1; return 0;", "sema.droppedFailure", "drops it, so its failure could never be handled"},
        {"t := async self parse: 1; u: Task of: int32 := t; return 0;", "sema.typeMismatch", "Task of: int32 fails: string"},
        {"t := async self parse: 1 ifFailed { 0 }; return 0;", "sema.cannotFail", "'parse:' can't fail"},
        {"x: Task fails: [array of: int32]; return 0;", "sema.invalidFailure", "can't be an error"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, messages, "");
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
    auto objectError = analyzeMain("return 0;", "@[async] msg bad -> int32 { fail C n: 1; }", "class C { public { n: int32; } }");
    EXPECT_TRUE(objectError->hasCode("sema.notShareable")) << objectError->text();
    EXPECT_NE(objectError->text().find("so its error can't be a 'C'"), std::string::npos) << objectError->text();
}

TEST(Semantic, BuiltinErrorEnumsByName)
{
    // Named in an expression before any type mentions them.
    auto a = analyzeMain("x := ContractPart post; k := TraceKind caught; m := FileMode read;\n"
                         "return if x = ContractPart post and k <> TraceKind fails { 0 } else { 1 };",
                         "", "");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    auto mine = analyzeMain("x := ContractPart mine; return 0;", "", "enum ContractPart { mine; theirs; }");
    EXPECT_EQ(mine->diagnostics.errorCount(), 0u) << mine->text();
}

TEST(Semantic, ShareableClasses)
{
    const char* counter = "@[shareable] class Counter {\n"
                          "    public { count: int64 := 0; }\n"
                          "    private { index: Index; msg fill: (ix: Index) { } }\n"
                          "    msg bump -> int64 { count := count + 1; self fill: index; self count := count; return self count; }\n"
                          "    @[async] msg later -> int64 { return count; }\n"
                          "    msg schedule -> Task of: int64 { return async self later; }\n"
                          "}\n"
                          "class Index { }\n"
                          "class Faster inherits Counter { }\n";
    auto clean = analyzeMain("c: Counter;\n"
                             "n := c bump;\n"
                             "k := c count;\n"
                             "t := async c later;\n"
                             "s := { return c bump; } start;\n"
                             "return (n + k + t wait + s wait) asInt32;",
                             "", counter);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_TRUE(clean->model.classNamed("Faster")->isShareable);
    auto& types = clean->model.types;
    EXPECT_EQ(localNamed(*clean, "n")->type, types.int64());
    EXPECT_EQ(localNamed(*clean, "t")->type, types.taskOf(types.int64()));
    int outside = 0;
    int inside = 0;
    for (const auto& [id, send] : clean->model.sends) {
        if (send.classInfo != nullptr && send.classInfo->isShareable) {
            (send.takesTurn ? outside : inside) += 1;
        }
    }
    EXPECT_EQ(outside, 4) << "c bump (twice), c count, c later";
    EXPECT_EQ(inside, 4) << "self fill:, self count:, self count, self later";

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"c: Counter;\nc count := 5;\nreturn 0;", "", "sema.readOnlyField", "read-only from outside"},
        {"return 0;", "@[shareable] class Pair { public { n: int64; } msg same: (o: Pair) -> int64 { return o.n; } }", "sema.shareableField",
         "'Pair' is @[shareable]"},
        {"return 0;", "@[shareable] class Bad { msg take: (ix: Index) { } }", "sema.notShareable", "the parameter 'ix' can't be a 'Index'"},
        {"return 0;", "@[shareable] class Bad { public { ix: Index; } }", "sema.notShareable", "public field of @[shareable] 'Bad'"},
        {"return 0;", "@[shareable] class Bad inherits Index { }", "sema.shareableBase", "which isn't shareable"},
        {"return 0;", "@[extensionsInside] class Bad { }", "sema.invalidAttribute", "needs @[shareable]"},
        {"return 0;", "@[protocol, shareable] class P { msg go; }", "sema.invalidAttribute", "a protocol has no objects"},
        {"return 0;", "@[protocol] class P { msg go { } }\n@[shareable] class Bad implements P { }", "sema.shareableDefault",
         "must define 'go' itself"},
        {"return 0;", "@[shareable] class Bad { @[async] msg later -> int64 { return 1; } msg now -> int64 { return (async self later) wait; } }",
         "sema.waitOnOwnQueue", "queued behind the message"},
        {"return 0;", "@[shareable] class Bad { @[async] msg later -> int64 { return 1; } msg now -> int64 { t := async self later; return t wait; } }",
         "sema.waitOnOwnQueue", "queued behind the message"},
        {"return 0;", "@[shareable] class Bad { public { n: int64; } msg go -> Task of: int64 { return { n } start; } }", "sema.shareableField",
         "can't use the field 'n' directly"},
        {"return 0;", "class Plain { @[async] msg later -> int64 { return 1; } }", "sema.invalidAsync", "make the class @[shareable]"},
        {"c: Counter;\nd := c copy;\nreturn 0;", "", "sema.shareableCopy", "its field 'index' (a 'Index') isn't shareable"},
        {"return 0;", "@[shareable] class Bad { private { ix: Index; } msg twin -> Bad { return self copy; } }", "sema.shareableCopy",
         "'Bad' can't be copied"},
        {"return 0;", "@[shareable] class Bad { private { all: array of: Index; } msg twin -> Bad { return self copy; } }", "sema.shareableCopy",
         "its field 'all' (a 'array of: Index')"},
        {"ix: Index; xs := [ix]; t := { xs count } start; return 0;", "", "sema.notShareable", "its elements can't be shared: it's an object"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", std::string(counter) + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, PrivateMessages)
{
    const char* cache = "class Cache {\n"
                        "    public { size: int32 := 0; }\n"
                        "    private {\n"
                        "        hits: int32 := 0;\n"
                        "        msg bump: (n: int32) { hits := hits + n; }\n"
                        "        @[static] msg seed -> int32 { return 7; }\n"
                        "    }\n"
                        "    msg touch -> int32 { self bump: 1; return hits + Cache seed; }\n"
                        "}\n"
                        "class Big inherits Cache {\n"
                        "    private { @[override] msg bump: (n: int32) { super bump: n + 1; } }\n"
                        "    msg twice { self bump: 2; }\n"
                        "}\n";
    auto clean = analyzeMain("c: Cache;\nreturn c touch;", "", cache);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_TRUE(clean->model.classNamed("Cache")->methods.at("bump:")->isPrivate);
    EXPECT_FALSE(clean->model.classNamed("Cache")->methods.at("touch")->isPrivate);

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"c: Cache;\nc bump: 1;\nreturn 0;", "", "sema.privateMessage", "'bump:' is a private message of 'Cache'"},
        {"return Cache seed;", "", "sema.privateMessage", "private class-side message of 'Cache'"},
        {"return 0;", "class Other { msg poke: (c: Cache) { c bump: 1; } }", "sema.privateMessage", "only the messages of 'Cache' can send it"},
        {"return 0;", "class Loud inherits Cache { @[override] msg bump: (n: int32) { } }", "sema.overrideMismatch", "so it must be private too"},
        {"return 0;", "class Quiet inherits Cache { private { @[override] msg touch -> int32 { return 0; } } }", "sema.overrideMismatch",
         "so it must be public too"},
        {"return 0;", "@[protocol] class P { msg go; }\nclass Q implements P { private { msg go { } } }", "sema.privateMessage",
         "required by protocol 'P'"},
        {"return 0;", "class R { @[private] msg go { } }", "sema.invalidAttribute", "'private { }' section"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", std::string(cache) + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }
}

TEST(Semantic, Extensions)
{
    auto clean = analyzeMain("s := Size w: 2 h: 3;\n"
                             "a := s area;\n"
                             "t := \"hi\" shout;\n"
                             "n: int32 := 4;\n"
                             "q := n squared;\n"
                             "u := Size unit;\n"
                             "return a;",
                             "", "record Size { w: int32; h: int32; }\n"
                                 "extends Size { msg area -> int32 { return w * h; } @[static] msg unit -> Size { return Size w: 1 h: 1; } }\n"
                                 "extends string { msg shout -> string { return self + \"!\"; } }\n"
                                 "extends int32 { msg squared -> int32 { return self * self; } }\n");
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(localNamed(*clean, "a")->type, clean->model.types.int32());
    EXPECT_EQ(localNamed(*clean, "t")->type, clean->model.types.string());
    EXPECT_EQ(clean->model.extensions.size(), 3u);

    struct Case {
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"extends string { msg isEmpty -> bool { return true; } }", "sema.extensionClash", "'string' already understands 'isEmpty'"},
        {"extends int32 { msg asInt64 -> int64 { return 0; } }", "sema.extensionClash", "already understands 'asInt64'"},
        {"extends Size { msg w -> int32 { return 0; } }", "sema.extensionClash", "'Size' already understands 'w'"},
        {"extends Size { @[static] msg w: (a: int32) h: (b: int32) -> Size { return Size w: a h: b; } }", "sema.extensionClash", "on its class side"},
        {"extends Size { msg grow { w := w + 1; } }", "sema.assignToReadOnly", "a copy of the record"},
        {"extends Size implements P { }", "sema.cannotExtend", "only classes implement protocols"},
        {"extends Size { msg + (other: Size) -> Size { return self; } }", "sema.cannotExtend", "binary operators are built in"},
        {"extends string { msg a -> int32 { return 1; } }\nextends string { msg a -> int32 { return 2; } }", "sema.redeclared",
         "already has 'a' from an extension"},
        {"extends Console { msg a -> int32 { return 1; } }", "sema.cannotExtend", "can't be extended"},
        {"extends Nope { msg a -> int32 { return 1; } }", "sema.unknownType", "Nope"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;", "", std::string("record Size { w: int32; h: int32; }\n@[protocol] class P { msg m; }\n") + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.items << "\n" << a->text();
    }
}

// `@[mutating]` (phase 23): what may be sent one, and that every check which looks for
// assignments sees the send as one.
TEST(Semantic, MutatingMessages)
{
    const std::string items = "record Point { x: int32; y: int32; }\n"
                              "@[constant] origin := Point x: 0 y: 0;\n"
                              "class Box { public { at: Point; @[atomic] hits: int32; } msg push: (o: Box) { at move: 1; o.at move: 1; self.at.x := 2; o.at.y := 3; } }\n"
                              "extends Point {\n"
                              "    @[mutating] msg move: (d: int32) { x := x + d; self.y := self.y + d; }\n"
                              "    @[mutating] msg twice { self move: 1; { x := 4; } run; for i in 1 to: 2 { self := Point x: i y: i; } }\n"
                              "    @[mutating] msg take -> int32 { return x; }\n"
                              "}\n"
                              "extends int32 { @[mutating] msg bump { self := self + 1; } }\n";
    auto clean = analyzeMain("a := origin; q := a move: 2; n := a take; a.x bump; b: Box; b push: b; return q.x + n;", "", items);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(bob::sema::typeName(localNamed(*clean, "q")->type), "Point");
    EXPECT_EQ(localNamed(*clean, "n")->type, clean->model.types.int32());

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"origin move: 1; return 0;", "", "sema.notAssignable", "'origin' is a constant"},
        {"(Point x: 1 y: 2) move: 1; return 0;", "", "sema.notAssignable", "a value that isn't stored anywhere"},
        {"5 bump; return 0;", "", "sema.notAssignable", "a value that isn't stored anywhere"},
        {"for i in 1 to: 3 { i bump; } return 0;", "", "sema.notAssignable", "'i' is a loop variable"},
        {"f := { [k: int32] k bump; }; return 0;", "", "sema.notAssignable", "'k' is a block parameter"},
        {"b: Box; (b at).x bump; return 0;", "", "sema.notAssignable", "'at' answers a copy"},
        {"xs := [1, 2]; (xs at: 0) bump; return 0;", "", "sema.notAssignable", "store it with 'at:put:'"},
        {"a := origin; (a move: 1) move: 1; return 0;", "", "sema.notAssignable", "changes what it's sent to"},
        {"return 0;", "msg f: (p: Point) { p move: 1; }", "sema.notAssignable", "'p' is a parameter"},
        {"return 0;", "msg f: (p: Point) { p.x bump; }", "sema.notAssignable", "'p' is a parameter"},
        {"return 0;", "extends Point { msg still { self move: 1; } }", "sema.notAssignable", "make this message @[mutating] too"},
        {"return 0;", "extends Point { msg still { x bump; } }", "sema.notAssignable", "make this message @[mutating] too"},
        {"return 0;", "extends Point { msg still { self := origin; } }", "sema.assignToReadOnly", "'self' is a copy here"},
        {"return 0;", "extends Point { msg still { self.x := 1; } }", "sema.assignToReadOnly", "'self' is read-only"},
        {"return 0;", "class C { msg m { self := C new; } }", "sema.assignToReadOnly", "'self' can't be assigned"},
        {"return 0;", "extends Point { @[mutating] msg wrong { self := 5; } }", "sema.typeMismatch", ""},
        {"return 0;", "class D { public { @[atomic] n: int32; } msg m { n bump; } }", "sema.notAssignable", "'n' is @[atomic]"},
        // Where the attribute may go.
        {"return 0;", "class C { @[mutating] msg m { } }", "sema.invalidMutating", "any message of an object can change the object"},
        {"return 0;", "@[mutating] msg free { }", "sema.invalidMutating", "messages an extension adds to a value"},
        {"return 0;", "@[protocol] class P { @[mutating] msg m; }", "sema.invalidMutating", ""},
        {"return 0;", "extends Box { @[mutating] msg m { } }", "sema.invalidMutating", ""},
        {"return 0;", "extends Point { @[static, mutating] msg m { } }", "sema.invalidMutating", "class-side"},
        {"return 0;", "extends Point { @[mutating, async] msg m { } }", "sema.invalidMutating", "on another thread"},
        // Handles: the base's message would store a base handle in the variable.
        {"d: Derived; d swap; return 0;",
         "type Base := opaque;\ntype Derived := opaque inherits Base;\nextends Base { @[mutating] msg swap { self := self; } }", "sema.notAssignable",
         "it changes a 'Base', and this holds a 'Derived'"},
        // A block that outlives the message.
        {"return 0;", "class Keeper { public { f: block { } := { }; } msg keep: (g: block { }) { f := g; } }\n"
                      "extends int32 { @[mutating] msg hold: (k: Keeper) { k keep: { self := 1; }; } }",
         "sema.mutatingSelfEscapes", "copy what the block needs"},
        {"return 0;", "class Keeper { public { f: block { } := { }; } msg keep: (g: block { }) { f := g; } }\n"
                      "extends Point { @[mutating] msg hold: (k: Keeper) { k keep: { n := x; }; } }",
         "sema.mutatingSelfEscapes", "may run after the @[mutating] message has ended"},
        // Tasks work on copies.
        {"n := 1; t := { n bump; } start; return 0;", "", "sema.startedBlockAssigns", "own copy of 'n'"},
        {"a := origin; t := { a.x bump; } start; return 0;", "", "sema.startedBlockAssigns", "own copy of 'a'"},
        {"return 0;", "extends Point { @[mutating] msg later { t := { x := 1; } start; } }", "sema.startedBlockAssigns", "own copy of 'self'"},
        {"return 0;", "extends Point { @[mutating] msg later { t := { self move: 1; } start; } }", "sema.startedBlockAssigns", "own copy of 'self'"},
        // Contracts only check.
        {"return 0;", "class C { public { at: Point; } msg m { pre { at move: 1; } } }", "sema.contractChanges", "may only change a local here"},
        {"return 0;", "extends Point { @[mutating] msg m { pre { self := origin; } } }", "sema.contractChanges", ""},
        {"return 0;", "extends Point { @[mutating] msg m { post { self move: 1; } } }", "sema.contractChanges", "may only change a local here"},
        // The effect of the message is the sender's.
        {"return 0;", "extends string { @[mutating] msg drop { self := \"\"; } }\n@[noalloc] msg f { s := \"a\"; s drop; }", "sema.noalloc.allocates",
         "assigns 'self' again"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", items + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }

    const char* fine[] = {
        // What is proven stays proven: a value can't become nil, and a loop variable can't be sent one.
        "n: int32? := 3; if n <> nil { n bump; m: int32 := n; } return 0;",
        "s: array of: Point by: [0 to: 3]; (s at: 1) move: 1; (s at: 1).x bump; return 0;",
        "a := origin; t := { q := a; q move: 1; return q.x; } start; return t wait;",
    };
    for (const char* body : fine) {
        auto a = analyzeMain(body, "", items + "@[noalloc] msg quick -> int32 { q := origin; q move: 1; q.x bump; return q.x; }");
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
    }
}

TEST(Semantic, ChangesThroughAccessors)
{
    const std::string items = "record Point { x: int32; y: int32; }\n"
                              "extends Point { @[mutating] msg move: (d: int32) { x := x + d; } msg wide -> int32 { return x; } msg wide := (n: int32) { x := n; }\n"
                              "    msg name -> string { return \"p\"; } msg name := (s: string) { x := s bytes count asInt32; } }\n"
                              "extends int32 { @[mutating] msg bump { self := self + 1; } }\n"
                              "enum E { bad; }\n"
                              "class Box { public { at: Point; list: array of: int64; @[atomic] hits: int32; } private { secret: int32; }\n"
                              "    msg only -> int32 { return 1; } msg wider -> int64 { return 1; } msg wider := (n: int32) { }\n"
                              "    msg risky -> int32 { return 1; } msg risky := (n: int32) { if n < 0 { fail E bad; } }\n"
                              "    msg loads -> int32 { if secret < 0 { fail E bad; } return 1; } msg loads := (n: int32) { }\n"
                              "    msg reach: (o: Box) { o secret bump; self at move: 1; } }\n"
                              "@[shareable] class Shared { public { n: int32; xs: array of: int64; } msg own { self n bump; self xs add: 1; } }\n";
    auto clean = analyzeMain("b: Box; q := b at move: 2; b list add: 3; ys := b list add: 4; b at wide bump; a := q; a wide := 5; a wide bump; a name := \"abc\"; "
                             "return q.x + ys count asInt32;", "", items);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(bob::sema::typeName(localNamed(*clean, "q")->type), "Point");

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"b: Box; b only bump; return 0;", "", "sema.notAssignable", "has no setter 'only :='"},
        {"b: Box; b secret bump; return 0;", "", "sema.privateField", ""},
        {"b: Box; b hits bump; return 0;", "", "sema.notAssignable", "'hits' is @[atomic]"},
        {"b: Box; b risky bump; return 0;", "", "sema.notAssignable", "its setter 'risky :=' can fail"},
        {"return 0;", "msg f: (b: Box) { b loads bump; error { } }", "sema.notAssignable", "'loads' can fail"},
        {"b: Box; b wider up; return 0;", "extends int64 { @[mutating] msg up { self := 1; } }", "sema.notAssignable", "its setter takes a 'int32'"},
        {"b: Box; b at at move: 1; return 0;", "", "sema.unknownMessage", ""},
        {"b: Box; (b list at: 0) up; return 0;", "extends int64 { @[mutating] msg up { self := 1; } }", "sema.notAssignable", "'at:put:'"},
        {"s: Shared; s n bump; return 0;", "", "sema.notAssignable", "would be two turns"},
        {"s: Shared; s xs add: 1; return 0;", "", "sema.notAssignable", "would be two turns"},
        {"return 0;", "msg f: (p: Point) { p wide := 1; }", "sema.notAssignable", "'p' is a parameter"},
        {"return 0;", "msg f: (p: Point) { p wide bump; }", "sema.notAssignable", "'p' is a parameter"},
        {"(Point x: 1 y: 2) wide := 3; return 0;", "", "sema.notAssignable", "isn't stored anywhere"},
        {"a := Point x: 1 y: 2; t := { a wide := 3; } start; return 0;", "", "sema.startedBlockAssigns", "own copy of 'a'"},
        {"a := Point x: 1 y: 2; t := { a wide bump; } start; return 0;", "", "sema.startedBlockAssigns", "own copy of 'a'"},
        {"return 0;", "@[shareable] class S { public { n: int32; } msg m { t := { self n bump; } start; } }", "sema.readOnlyField", "can't change 'n'"},
        {"return 0;", "class C { public { b: Box; } msg m { pre { b at move: 1; } } }", "sema.contractChanges", "this changes 'at' of an object"},
        {"return 0;", "class C { public { b: Box; } msg m { pre { b list add: 1; } } }", "sema.contractChanges", ""},
        {"return 0;", "class C { private { s: string; } msg n -> int32 { return 1; } msg n := (v: int32) { s := s + \"a\"; } }\n"
                      "@[noalloc] msg f: (c: C) { c n bump; }", "sema.noalloc.allocates", ""},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", items + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }

    const char* fine[] = {
        "a := Point x: 1 y: 2; t := { q := a; q wide bump; return q.x; } start; return t wait;",
        "s: Shared; s own; return 0;",
        "b: Box; c := b; c at move: 1; (c at) wide bump; return 0;",
    };
    for (const char* body : fine) {
        auto a = analyzeMain(body, "", items + "@[noalloc] msg quick: (b: Box) { b at move: 1; b at wide bump; }");
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
    }

    // The setter keeps its object, so the object isn't on the stack.
    const std::string keeps = "class Registry { public { last: Keeper?; } }\n"
                              "class Keeper { public { home: Registry; } msg count -> int32 { return 1; } msg count := (v: int32) { home last := self; } }\n";
    auto kept = analyzeMain("r: Registry; k := Keeper home: r; k count bump; return 0;", "", items + keeps);
    EXPECT_EQ(kept->diagnostics.errorCount(), 0u) << kept->text();
    EXPECT_EQ(kept->model.stackOnlyLocals.count(localNamed(*kept, "k")), 0u);
    auto read = analyzeMain("r: Registry; k := Keeper home: r; return k count;", "", items + keeps);
    EXPECT_EQ(read->model.stackOnlyLocals.count(localNamed(*read, "k")), 1u) << read->text();
}

// A subclass overrides the accessors of a public field (P24-03).
TEST(Semantic, AccessorOverrides)
{
    const std::string animal = "class Animal { public { name: string; legs: int32; @[atomic] hits: int64; } private { secret: int32; } "
                               "msg peek -> int32 { return self secret; } }\n";
    auto sendKinds = [](const Analyzed& a, const std::string& selector) {
        std::multiset<std::string> kinds;
        for (const auto& [id, send] : a.model.sends) {
            if (send.op == selector) {
                kinds.insert(send.kind == bob::sema::SendKind::vtableCall ? "vtable" : send.kind == bob::sema::SendKind::fieldGet ? "load" : "other");
            }
        }
        return kinds;
    };
    // Only the overridden accessor costs a call, and only where the object may be a Dog.
    auto a = analyzeMain("a: Animal; d: Dog; n := a name; m := d name; k := a legs; h := a hits; return 0;", "",
                         animal + "class Dog inherits Animal { @[override] msg name -> string { return super name; } }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(sendKinds(*a, "name"), (std::multiset<std::string>{"load", "other", "vtable"}));
    EXPECT_EQ(sendKinds(*a, "legs"), std::multiset<std::string>{"load"});

    const char* fine[] = {
        "class Dog inherits Animal { private { m: int32; } @[override] msg legs := (n: int32) { m := n; } }",
        "class Dog inherits Animal { } class Puppy inherits Dog { @[override] msg legs -> int32 { return 1; } }",
        // A private field has no accessor outside its class, so the name is free.
        "class Dog inherits Animal { msg secret -> string { return \"\"; } }",
        "class Own { public { n: int32; } msg n -> int32 { return 1; } }",
        "@[protocol] class P { msg name -> string { return \"p\"; } } class Dog inherits Animal implements P { }",
        "class Dog inherits Animal { msg risky -> int32 { fail 1; } @[override] msg legs -> int32 { return self risky ifFailed { return 0; }; } }",
    };
    for (const char* extra : fine) {
        auto ok = analyzeMain("return 0;", "", animal + extra);
        EXPECT_EQ(ok->diagnostics.errorCount(), 0u) << extra << "\n" << ok->text();
    }

    struct Case {
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"class Dog inherits Animal { @[override] msg name -> int32 { return 1; } }", "sema.overrideMismatch", "public field 'name', so it must answer 'string'"},
        {"class Dog inherits Animal { @[override] msg legs := (n: int64) { } }", "sema.overrideMismatch", "public field 'legs', so it must take one 'int32'"},
        {"class Dog inherits Animal { @[override] msg hits -> int64 { return 1; } }", "sema.overrideMismatch", "which is @[atomic]"},
        {"class Dog inherits Animal { private { @[override] msg name -> string { return \"\"; } } }", "sema.overrideMismatch", "must be public too"},
        {"@[shareable] class M { public { n: int32; } } @[shareable] class N inherits M { @[override, async] msg n -> int32 { return 1; } }", "sema.overrideMismatch", "not be @[async]"},
        {"class Dog inherits Animal { @[override] msg legs -> int32 { fail 1; } }", "sema.overrideMismatch", "whose senders expect it not to fail"},
        {"class Dog inherits Animal { } class Puppy inherits Dog { @[override] msg legs -> int32 { fail 1; } }", "sema.overrideMismatch", "expect it not to fail"},
        {"class Dog inherits Animal { @[override] msg legs -> int32 { return 1; } } class Puppy inherits Dog { @[override] msg legs -> int32 { fail 1; } }",
         "sema.overrideMismatch", "expect it not to fail"},
        {"@[protocol] class P { msg name -> int32 { return 1; } } class Dog inherits Animal implements P { }", "sema.overrideMismatch",
         "can't take the place of the default 'name'"},
        {"class Dog inherits Animal { @[override] msg legs -> int32 { s := \"a\"; t := s + \"b\"; return 1; } } @[noalloc] msg f: (a: Animal) -> int32 { return a legs; }",
         "sema.noalloc.allocates", "legs makes a string"},
        {"@[shareable] class M { public { n: int32; } } @[shareable] class N inherits M { @[override] msg n := (v: int32) { n := v; } } "
         "msg f: (m: M) { m n := 1; }", "sema.readOnlyField", "read-only from outside"},
    };
    for (const Case& c : cases) {
        auto bad = analyzeMain("return 0;", "", animal + c.items);
        EXPECT_TRUE(bad->hasCode(c.code)) << c.items << "\n" << bad->text();
        EXPECT_NE(bad->text().find(c.expected), std::string::npos) << c.items << "\n" << bad->text();
    }
}

// P24-02: replacing a message says so, and saying so means replacing one.
TEST(Semantic, OverridesAreMarked)
{
    const std::string base = "@[protocol] class Named { msg name -> string; msg title -> string { return \"t\"; } }\n"
                             "class Base { public { n: int32; } msg go: (k: int32) -> int32 { return k; } msg n2 { } private { msg hid { } }\n"
                             "    @[static] msg make -> int32 { return 1; } }\n";
    const char* fine[] = {
        "class Sub inherits Base implements Named { msg name -> string { return \"\"; } @[override] msg title -> string { return \"\"; }\n"
        "    @[override] msg go: (k: int32) -> int32 { return 1; } private { @[override] msg hid { } } @[override] msg n -> int32 { return 1; }\n"
        "    @[override] msg n := (v: int32) { } @[static, override] msg make -> int32 { return 2; } msg init { } msg destroy { } }",
        "class Own { msg copy -> Own { return Own k: 1; } public { k: int32; } } class Below inherits Own { msg copy -> Own { return Own k: 2; } }",
        // A superclass's answer to a protocol is its own message, so replacing that is an override.
        "class A implements Named { msg name -> string { return \"a\"; } } class B inherits A { @[override] msg name -> string { return \"b\"; } "
        "@[override] msg title -> string { return \"b\"; } }",
        "@[protocol] class More inherits Named { @[override] msg title -> string { return \"more\"; } }",
        "class Sub inherits Base { } extends Sub { @[override] msg go: (k: int32) -> int32 { return 2; } }",
        "class Sub inherits Base { @[static] msg make -> string { return \"\"; } }",   // other types: a new message
    };
    for (const char* items : fine) {
        auto ok = analyzeMain("return 0;", "", base + items);
        EXPECT_EQ(ok->diagnostics.errorCount(), 0u) << items << "\n" << ok->text();
    }

    struct Case {
        const char* items;
        const char* code;
        const char* expected;
        const char* fix;
    };
    const Case cases[] = {
        {"class Sub inherits Base { msg go: (k: int32) -> int32 { return 1; } }", "sema.missingOverride", "'go:' replaces the one 'Sub' inherits from 'Base'", "@[override] "},
        {"class Sub inherits Base { @[noalloc] msg go: (k: int32) -> int32 { return 1; } }", "sema.missingOverride", "has to say '@[override]'", "override, "},
        {"class Sub inherits Base { @[static] msg make -> int32 { return 1; } }", "sema.missingOverride", "'make' replaces", ", override"},
        {"class Sub inherits Base { msg n -> int32 { return 1; } }", "sema.missingOverride", "the accessor of 'Base's public field 'n'", "@[override] "},
        {"class Sub inherits Base { private { msg hid { } } }", "sema.missingOverride", "'hid' replaces", "@[override] "},
        {"class Sub implements Named { msg name -> string { return \"\"; } msg title -> string { return \"\"; } }", "sema.missingOverride",
         "'title' replaces the default of protocol 'Named'", "@[override] "},
        {"@[protocol] class More inherits Named { msg title -> string { return \"\"; } }", "sema.missingOverride", "the default of protocol 'Named'", "@[override] "},
        {"class Sub inherits Base { @[override] msg goes: (k: int32) -> int32 { return 1; } }", "sema.nothingToOverride", "'Base' has no such message", nullptr},
        {"class Alone { @[override] msg go { } }", "sema.nothingToOverride", "'Alone' has no superclass", nullptr},
        {"class Sub implements Named { @[override] msg name -> string { return \"\"; } }", "sema.nothingToOverride", "the protocol only requires it", nullptr},
        {"class Sub inherits Base { @[static, override] msg make -> string { return \"\"; } }", "sema.nothingToOverride", "other parameter or return types", nullptr},
        {"class Sub inherits Base { @[override] msg init { } }", "sema.nothingToOverride", "every class's own 'init' runs", nullptr},
        {"class Sub inherits Base { @[override] msg destroy { } }", "sema.nothingToOverride", "every class's own 'destroy' runs", nullptr},
        {"class Sub inherits Base { @[override] msg copy -> Sub { return Sub n: 1; } }", "sema.nothingToOverride", "every class has its own 'copy'", nullptr},
        {"extends int32 { @[override] msg twice -> int32 { return self * 2; } }", "sema.nothingToOverride", "only adds messages", nullptr},
        {"@[override] msg helper { }", "sema.nothingToOverride", "a unit's own messages", nullptr},
    };
    // An unknown superclass is one error, not one more for each override.
    auto unknown = analyzeMain("return 0;", "", "class Sub inherits Missing { @[override] msg go { } }");
    EXPECT_FALSE(unknown->hasCode("sema.nothingToOverride")) << unknown->text();
    for (const Case& c : cases) {
        auto bad = analyzeMain("return 0;", "", base + c.items);
        EXPECT_TRUE(bad->hasCode(c.code)) << c.items << "\n" << bad->text();
        EXPECT_NE(bad->text().find(c.expected), std::string::npos) << c.items << "\n" << bad->text();
        ASSERT_EQ(bad->diagnostics.errorCount(), 1u) << c.items << "\n" << bad->text();
        const auto& fixes = bad->diagnostics.diagnostics().front().fixIts;
        ASSERT_EQ(fixes.size(), c.fix != nullptr ? 1u : 0u) << c.items;
        if (c.fix != nullptr) {
            EXPECT_EQ(fixes.front().replacement, c.fix) << c.items;
            const std::string fixed = bob::lint::applyEdits(bad->source, {{fixes.front().range, fixes.front().replacement}});
            const size_t begin = fixed.find("class ", fixed.find(base) + base.size());
            const std::string items = (std::string(c.items).rfind("@[protocol]", 0) == 0 ? "@[protocol] " : "") + fixed.substr(begin, std::string(c.items).size() + fixes.front().replacement.size());
            auto good = analyzeMain("return 0;", "", base + items.substr(0, items.find('\n')));
            EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
        }
    }
}

TEST(Semantic, InheritedClassSideMessages)
{
    const std::string animal = "class Animal { public { name: string; legs: int32 := 4; }\n"
                               "    @[static] msg named: (n: string) -> Self { return self name: n; }\n"
                               "    @[static] msg pair: (n: string) -> Animal { return self named: n; }\n"
                               "    @[static] msg kind -> int32 { return 1; }\n"
                               "    @[static] msg twice -> int32 { return self kind * 2; }\n"
                               "    private { @[static] msg hidden -> int32 { return 3; } }\n}\n";
    auto a = analyzeMain("d := Dog named: \"a\"; pet := Dog pair: \"b\"; n := Dog twice; return 0;", "",
                         animal + "class Dog inherits Animal { @[static, override] msg kind -> int32 { return super kind + self hidden; } }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "d")->type), "Dog");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "pet")->type), "Animal");
    // Only a send to `self` that a subclass replaces goes through the class table.
    std::multiset<std::string> tables;
    for (const auto& [id, send] : a->model.sends) {
        if (send.kind == bob::sema::SendKind::classVtableCall) {
            tables.insert(send.op);
        }
    }
    EXPECT_EQ(tables, std::multiset<std::string>{"kind"});

    const char* fine[] = {
        "class Dog inherits Animal { public { breed: block { -> int32 }; } }",   // nothing sends it `named:`
        "class Dog inherits Animal { public { breed: block { -> int32 }; } @[static, override] msg named: (n: string) -> Self { return self name: n breed: { return 1; }; } }\n"
        "msg f { d := Dog named: \"a\"; e := Dog pair: \"b\"; }",
        "class Dog inherits Animal { @[static] msg any: (n: string) -> Self { return if n = \"\" { self name: \"x\" } else { super named: n }; } }",
        "class Dog inherits Animal { @[static] msg any: (n: string) -> Self? { if n = \"\" { return nil; } return self named: n; } "
        "@[static] msg sure: (n: string) -> Self { return (self any: n) ifNil: (self named: n); } }",
        "class A { @[static, extern: \"C\"] msg abs: (n: int32) -> int32; } class B inherits A { @[static] msg abs: (n: int64) -> int64 { return n; } }",
        "class A { @[static, extern: \"C\"] msg abs: (n: int32) -> int32; @[static] unsafe msg f -> int32 { return self abs: 1; } } "
        "class B inherits A { @[static, extern: \"C\"] msg abs: (n: int32) -> int32; }",
        "class Point { public { x: int32; } @[static] msg origin -> Point { return self x: 0; } }",
        // A different signature replaces the message for Leaf and Twig; Root's own is untouched.
        "class Root { private { at: int32; @[static] msg put: (r: Root) at: (n: int32) { r.at := n; } } @[static, fails: string] msg holding: (n: int32) -> Root { pre { check that: n > 0; } r: Root; r.at := n; return r; } "
        "@[static] msg other -> Root? { return Root holding: 1 ifFailed { return nil; }; } }\n"
        "class Leaf inherits Root { @[static] msg holding: (n: string) -> Leaf { r: Leaf; self put: r at: 1; fail 5; } } class Twig inherits Leaf { }\n"
        "msg f { a := Leaf holding: \"x\" ifFailed { [e] n: int32 := e; return; }; b := Twig holding: \"y\" ifFailed { return; }; c: Leaf := b; }",
        "class Quiet { @[static, noalloc] msg size: (n: int32) -> int32 { return n; } } "
        "class Loud inherits Quiet { @[static] msg size: (s: string) -> string { return s + \"!\"; } }",
        // The inherited message comes before the constructor generated for Dog.
        "class Base { public { size: int32; } @[static] msg size: (n: int32) -> int32 { return n; } } class Sub inherits Base { } msg f -> int32 { return Sub size: 3; }",
    };
    for (const char* extra : fine) {
        auto ok = analyzeMain("return 0;", "", animal + extra);
        EXPECT_EQ(ok->diagnostics.errorCount(), 0u) << extra << "\n" << ok->text();
    }

    struct Case {
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"class Dog inherits Animal { public { breed: block { -> int32 }; } } msg f { d := Dog named: \"a\"; }", "sema.missingConstructorArgument",
         "'Dog named:' can't build a 'Dog': 'named:' comes from 'Animal' and doesn't give 'breed'"},
        {"class Dog inherits Animal { public { breed: block { -> int32 }; } } class Puppy inherits Dog { } msg f { d := Puppy pair: \"a\"; }",
         "sema.missingConstructorArgument", "'Puppy pair:' can't build a 'Puppy'"},
        {"class Dog inherits Animal { public { breed: block { -> int32 }; } @[static] msg any: (n: string) -> Self { return super named: n; } } msg f { d := Dog any: \"a\"; }",
         "sema.missingConstructorArgument", "doesn't give 'breed'"},
        // Only a message that inherited code sends to `self` has to keep its signature.
        {"class Dog inherits Animal { @[static] msg kind -> int64 { return 1; } }", "sema.overrideMismatch",
         "as 'Animal kind', because 'Animal twice' sends it to 'self', which can be 'Dog'"},
        {"class Dog inherits Animal { @[static] msg named: (n: string) -> Dog { return self name: n; } }", "sema.overrideMismatch", "'Animal pair:' sends it"},
        {"class Dog inherits Animal { @[static, extern: \"C\"] msg kind -> int64; }", "sema.overrideMismatch", "which can be 'Dog'"},
        {"class Dog inherits Animal { @[static, override] msg hidden -> int32 { return 1; } }", "sema.overrideMismatch", "must be private too"},
        {"class Dog inherits Animal { @[static, override, async] msg kind -> int32 { return 1; } }", "sema.overrideMismatch", "not be @[async]"},
        {"class Dog inherits Animal { @[static, override, compiletime] msg kind -> int32 { return 1; } }", "sema.overrideMismatch", "isn't @[compiletime]"},
        {"class Dog inherits Animal { @[static, extern: \"C\"] msg kind -> int32; }", "sema.overrideMismatch", "a C function can't override 'Animal kind'"},
        {"class Dog inherits Animal { @[static] msg any -> Self { return Dog name: \"x\"; } }", "sema.typeMismatch", "its objects come from 'self'"},
        {"class Dog inherits Animal { @[static] msg any: (n: string) -> Self { return if n = \"\" { self name: n } else { Dog name: n }; } }", "sema.typeMismatch",
         "its objects come from 'self'"},
        {"class Dog inherits Animal { msg twin -> Self { return self; } }", "sema.invalidSelf", "result ('-> Self' or '-> Self?') of a class-side message"},
        {"class Dog inherits Animal { @[static] msg all -> array of: Self { return []; } }", "sema.invalidSelf", "class-side message"},
        {"class Dog inherits Animal { @[static] msg of: (other: Self) { } }", "sema.invalidSelf", "class-side message"},
        {"msg any -> Self { return 1; }", "sema.invalidSelf", "class-side message"},
        {"msg f { n := Dog hidden; } class Dog inherits Animal { }", "sema.privateMessage", "private class-side message of 'Animal'"},
        {"class A { @[static, extern: \"C\"] msg abs: (n: int32) -> int32; } class B inherits A { } msg f { unsafe { n := B abs: 1; } }", "sema.unknownMessage",
         "'B' has no class-side message 'abs:'"},
        {"class Top { @[static] msg any -> int32 { return super any; } }", "sema.invalidSuper", "a class with a superclass"},
        {"class Dog inherits Animal { } class Vet { @[static] msg f { } } class Cat inherits Animal { @[static] msg any { @[stack] c := self name: \"x\"; } } "
         "class Kitten inherits Cat { }", "sema.invalidAttribute", "'self' may be a subclass of 'Cat'"},
        {"class Dog inherits Animal { } msg f { Dog named; }", "sema.unknownMessage", "'Dog' has no class-side message 'named'"},
    };
    for (const Case& c : cases) {
        auto bad = analyzeMain("return 0;", "", animal + c.items);
        EXPECT_TRUE(bad->hasCode(c.code)) << c.items << "\n" << bad->text();
        EXPECT_NE(bad->text().find(c.expected), std::string::npos) << c.items << "\n" << bad->text();
    }
}

// A send to `self` in a class-side message can reach any class below, so what those do counts.
TEST(Semantic, ClassValues)
{
    const std::string pets = "class Animal { public { name: string; }\n"
                             "    @[static] msg named: (n: string) -> Self { return self name: n; }\n"
                             "    @[static] msg kind -> int32 { return 1; }\n"
                             "    @[static] msg alike -> int32 { return 1; }\n"
                             "    @[static] msg hello { }\n"
                             "    msg pal -> Class of: Animal { return self class; } }\n"
                             "class Dog inherits Animal { @[static, override] msg kind -> int32 { return 2; } }\n"
                             "class Cat inherits Animal { }\n"
                             "class Rock { }\n";
    auto a = analyzeMain("c := Animal; d := c kind; e := c alike; x := c named: \"a\"; y := c name: \"b\"; l := [Dog, Cat]; m := [Dog, Rock]; k := Dog;\n"
                         "any: Class := k; s := k name; t := c hello; u := x class; w: [Class of: Animal]? := Dog; v := (Dog named: \"q\") pal; b := c = Dog; @[stack] z := k name: \"z\"; return 0;",
                         "", pets);
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    const auto typeOf = [&](const char* name) { return bob::sema::typeName(localNamed(*a, name)->type); };
    EXPECT_EQ(typeOf("c"), "Class of: Animal");
    EXPECT_EQ(typeOf("k"), "Class of: Dog");
    EXPECT_EQ(typeOf("x"), "Animal");
    EXPECT_EQ(typeOf("y"), "Animal");
    EXPECT_EQ(typeOf("l"), "array of: [Class of: Animal]");
    EXPECT_EQ(typeOf("m"), "array of: Class");
    EXPECT_EQ(typeOf("s"), "string");   // no class-side `name`, so the class's own
    EXPECT_EQ(typeOf("t"), "Class of: Animal");
    EXPECT_EQ(typeOf("u"), "Class of: Animal");
    EXPECT_EQ(typeOf("v"), "Class of: Animal");
    EXPECT_EQ(typeOf("b"), "bool");
    // The class table only where a subclass has its own.
    std::multiset<std::string> tables;
    for (const auto& [id, send] : a->model.sends) {
        if (send.kind == bob::sema::SendKind::classVtableCall) {
            tables.insert(send.op);
        }
    }
    EXPECT_EQ(tables, std::multiset<std::string>{"kind"});

    const std::string breeds = "@[protocol] class P { msg x; }\n"
                               "class Animal { public { name: string; }\n"
                               "    @[static] msg named: (n: string) -> Self { return self name: n; }\n"
                               "    @[static] msg make: (n: int32) -> int32 { return n; }\n"
                               "    @[static] msg risky -> int32 { return 1; }\n"
                               "    @[static, extern: \"C\"] msg cfun: (n: int32) -> int32 { return n; } }\n"
                               "class Dog inherits Animal { public { breed: block { -> int32 }; } @[static, override] msg risky -> int32 { fail 3; } }\n"
                               "class Cat inherits Animal { @[static] msg make: (n: string) -> int32 { return 1; } }\n";
    struct Case {
        const char* body;
        const char* code;
        const char* text;
    };
    const Case cases[] = {
        {"c := Animal; a := c named: \"x\";", "sema.missingConstructorArgument", "'named:' can't be sent to a 'Class of: Animal': it can be 'Dog', and 'named:' doesn't give 'breed'"},
        {"c := Animal; a := c name: \"x\";", "sema.missingConstructorArgument", "it can be 'Dog', and 'name:' doesn't give 'breed'"},
        {"c := Animal; n := c make: 3;", "sema.overrideMismatch", "it can be 'Cat', whose own 'make:' has other parameter or result types"},
        {"c := Animal; n := c cfun: 3;", "sema.unknownMessage", "'cfun:' is a C function, which subclasses don't inherit"},
        {"c := Animal; n := c risky;", "sema.unhandledFailure", "'risky' can fail with 'int32'"},
        {"c := Animal; c nothing;", "sema.unknownMessage", "'Class of: Animal' doesn't understand 'nothing'"},
        {"c: Class := Animal; n := c risky;", "sema.unknownMessage", "'Class' doesn't understand 'risky'"},
        {"d: Class of: Dog := Animal;", "sema.typeMismatch", "can't initialize a value of type 'Class of: Animal' as 'Class of: Dog'"},
        {"a: Class := Dog; d: Class of: Dog := a;", "sema.typeMismatch", "a value of type 'Class' as 'Class of: Dog'"},
        {"d: Class of: P := Animal;", "sema.expectedType", "'P' is a protocol and has no class object"},
        {"d: Class of: int32 := Animal;", "sema.expectedType", "'Class of:' takes a class, not a 'int32'"},
        {"d: Class of: File := Animal;", "sema.expectedType", "'File' is built in and nothing inherits from it"},
        {"d: Class of: Animal;", "sema.uninitializedReference", "give it one ('d := Animal') or declare it '[Class of: Animal]?'"},
    };
    for (const Case& each : cases) {
        auto bad = analyzeMain(std::string(each.body) + " return 0;", "", breeds);
        EXPECT_TRUE(bad->hasCode(each.code)) << each.body << "\n" << bad->text();
        EXPECT_NE(bad->text().find(each.text), std::string::npos) << each.body << "\n" << bad->text();
        EXPECT_EQ(bad->diagnostics.errorCount(), 1u) << each.body << "\n" << bad->text();
    }
    auto stack = analyzeMain("c := Animal; @[stack] a := c name: \"x\"; r := Rock; return 0;", "", pets);
    EXPECT_NE(stack->text().find("the class it's sent to may be a subclass of 'Animal'"), std::string::npos) << stack->text();
}

TEST(Semantic, ClassSideOverridesAreChecked)
{
    const std::string factory = "class Item { public { n: int32; } }\n"
                                "class Shelf { public { item: Item; } @[static] msg make: (i: Item) -> int32 { return i n; } }\n";
    const std::string base = "class Maker { @[static] msg step: (i: Item) -> int32 { return i n; }\n"
                             "    @[static] msg run: (i: Item) -> int32 { return self step: i; } }\n";

    // Failures: the override's reaches the inherited message's senders.
    const std::string failing = "class Bad inherits Maker { @[static, override] msg step: (i: Item) -> int32 { if i n > 1 { fail 7; } return 1; } }";
    auto inside = analyzeMain("return 0;", "", factory + base + failing);
    EXPECT_TRUE(inside->hasCode("sema.unhandledFailure")) << inside->text();
    const std::string passing = "class Maker { @[static] msg step: (i: Item) -> int32 { return i n; }\n"
                                "    @[static] msg run: (i: Item) -> int32 { return self step: i ifFailed { [e] fail e; }; } }\n";
    auto unhandled = analyzeMain("i: Item; n := Bad run: i; return 0;", "", factory + passing + failing);
    EXPECT_TRUE(unhandled->hasCode("sema.unhandledFailure")) << unhandled->text();
    auto handled = analyzeMain("i: Item; n := Bad run: i ifFailed { [e] return e; }; return 0;", "", factory + passing + failing);
    EXPECT_EQ(handled->diagnostics.errorCount(), 0u) << handled->text();
    auto declared = analyzeMain("return 0;", "",
                                "class M { @[static, fails: int32] msg go -> int32 { fail 1; } } class N inherits M { @[static, override] msg go -> int32 { fail \"no\"; } }");
    EXPECT_TRUE(declared->hasCode("sema.declaredFailure")) << declared->text();

    // Allocation: `@[noalloc]` counts the override, and an override of a @[noalloc] message has to be one.
    const std::string allocating = "class Heavy inherits Maker { @[static, override] msg step: (i: Item) -> int32 { s := \"a\"; t := s + \"b\"; return 1; } }";
    auto allocates = analyzeMain("return 0;", "", factory + "class Maker { @[static] msg step: (i: Item) -> int32 { return i n; }\n"
                                                            "    @[static, noalloc] msg run: (i: Item) -> int32 { return self step: i; } }\n" + allocating);
    EXPECT_TRUE(allocates->hasCode("sema.noalloc.allocates")) << allocates->text();
    auto inherits = analyzeMain("return 0;", "", factory + "class Maker { @[static, noalloc] msg step: (i: Item) -> int32 { return i n; } }\n" + allocating);
    EXPECT_TRUE(inherits->hasCode("sema.noalloc.allocates")) << inherits->text();

    // Contracts: the inherited ones hold for an override, and not for a message with other types.
    auto contracts = analyzeMain("return 0;", "",
                                 "class M { @[static] msg go: (k: int32) -> int32 { pre { check that: k > 0; } return k; } }\n"
                                 "class N inherits M { @[static, override] msg go: (k: int32) -> int32 { return 1; } }\n"
                                 "class O inherits M { @[static] msg go: (k: string) -> int32 { return 1; } }");
    EXPECT_EQ(contracts->diagnostics.errorCount(), 0u) << contracts->text();
    const bob::sema::MessageInfo* go = contracts->model.classNamed("M")->classMethods.at("go:");
    EXPECT_EQ(contracts->model.classNamed("N")->classMethods.at("go:")->inheritedContracts, std::vector<const bob::sema::MessageInfo*>{go});
    EXPECT_TRUE(contracts->model.classNamed("O")->classMethods.at("go:")->inheritedContracts.empty());

    // Interrupts: a handler's send to `self` may run the override.
    const std::string handler = "class Irq { public { n: int32; } @[interrupt, static] msg tick: (frame: pointer to: InterruptFrame) { k := Irq step; }\n"
                                "    @[static] msg step -> int32 { return self size; } @[static] msg size -> int32 { return 1; } }\n";
    auto safe = analyzeMain("return 0;", "", handler + "class Fast inherits Irq { @[static, override] msg size -> int32 { return 2; } }");
    EXPECT_EQ(safe->diagnostics.errorCount(), 0u) << safe->text();
    auto unsafe = analyzeMain("return 0;", "", handler + "class Slow inherits Irq { @[static, override] msg size -> int32 { t := 5 printString; return 2; } }");
    EXPECT_TRUE(unsafe->hasCode("sema.interruptUnsafe")) << unsafe->text();

    // Escape: an override that keeps its argument keeps the object off the stack.
    const std::string keeping = "class Keeper inherits Maker { @[static, override] msg step: (i: Item) -> int32 { s := Shelf item: i; return Keeper hold: s; }\n"
                                "    @[static] msg hold: (s: Shelf) -> int32 { t := s start; return 1; } }\n"
                                "extends Shelf { msg start -> Shelf { return self; } }";
    auto stays = analyzeMain("i: Item; return Maker run: i;", "", factory + base);
    EXPECT_EQ(stays->diagnostics.errorCount(), 0u) << stays->text();
    EXPECT_EQ(stays->model.stackObjects.size(), 1u);
    auto kept = analyzeMain("i: Item; return Maker run: i;", "", factory + base + keeping);
    EXPECT_EQ(kept->diagnostics.errorCount(), 0u) << kept->text();
    const auto inMain = [](const Analyzed& a) {
        size_t count = 0;
        for (const auto& [id, object] : a.model.stackObjects) {
            count += object.message != nullptr && object.message->isMain ? 1 : 0;
        }
        return count;
    };
    EXPECT_EQ(inMain(*stays), 1u);
    EXPECT_EQ(inMain(*kept), 0u);
}

TEST(Semantic, IncrAndDecr)
{
    const std::string items = "enum Color { red; green; }\nenum Shape { dot; circle: int32; }\ntype Percent := 0 to: 100;\n"
                              "class Stats { public { @[atomic] hits: int64; @[atomic] on: Color; count: int32; } private { @[mutex] sum: int32; }\n"
                              "    msg both { hits incr; self.hits decr: 2; count incr; sum use: { [v] v incr; }; } }\n"
                              "@[shareable] class Shared { public { n: int32; } }\n";
    auto clean = analyzeMain("n := 1; a := n incr; b := n decr: 2; r: real64 := 1.0; r incr; pct: Percent := 1; pct incr: 5; c := Color red; d := c incr; "
                             "s: Stats; s count incr; h := s hits incr; u: uint8 := 1; u incr: 3; return 0;", "", items);
    EXPECT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    EXPECT_EQ(localNamed(*clean, "a")->type, clean->model.types.int32());
    EXPECT_EQ(localNamed(*clean, "h")->type, clean->model.types.int64());
    EXPECT_EQ(bob::sema::typeName(localNamed(*clean, "d")->type), "Color");

    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"5 incr; return 0;", "", "sema.notAssignable", "isn't stored anywhere"},
        {"for i in 1 to: 3 { i incr; } return 0;", "", "sema.notAssignable", "'i' is a loop variable"},
        {"return 0;", "msg f: (n: int32) { n incr; }", "sema.notAssignable", "'n' is a parameter"},
        {"xs := [1, 2]; (xs at: 0) incr; return 0;", "", "sema.notAssignable", "store it with 'at:put:'"},
        {"n := 1; n incr: 2.5; return 0;", "", "sema.typeMismatch", ""},
        {"n: int8 := 1; m: int64 := 1; n incr: m; return 0;", "", "sema.typeMismatch", ""},
        {"c := Color red; c incr: 2; return 0;", "", "sema.unknownMessage", "goes one member at a time, with 'incr'"},
        {"c := Shape dot; c incr; return 0;", "", "sema.notOrdinal", "'incr'"},
        {"t := \"a\"; t incr; return 0;", "", "sema.unknownMessage", ""},
        {"b := true; b incr; return 0;", "", "sema.unknownMessage", ""},
        {"return 0;", "class O { private { n: int32?; } msg m { n incr; } }", "sema.optionalReceiver", ""},
        {"s: Stats; s on incr; return 0;", "", "sema.notAssignable", "'on' is @[atomic]"},
        {"s: Shared; s n incr; return 0;", "", "sema.notAssignable", "would be two turns"},
        {"n := 1; t := { n incr; } start; return 0;", "", "sema.startedBlockAssigns", "own copy of 'n'"},
        {"return 0;", "class C { public { n: int32; } msg m { pre { n incr; } } }", "sema.contractChanges", "may only change a local here"},
        {"return 0;", "class C { private { @[atomic] n: int64; } msg m { pre { n incr; } } }", "sema.contractChanges", "'incr' may only change"},
        {"return 0;", "extends int32 { @[mutating] msg incr { self := self + 1; } }", "sema.extensionClash", "already understands 'incr'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", items + c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << c.items << "\n" << a->text();
    }

    const char* fine[] = {
        // Records and classes may have their own.
        "record P { x: int32; } extends P { @[mutating] msg incr { x incr; } @[mutating] msg incr: (n: int32) { x incr: n; } }",
        "class C { public { n: int32; } msg incr { n incr; } msg use: (o: C) { o incr; o n incr; self incr; } }",
        "extends int32 { @[mutating] msg up { self incr; } }",
        "@[noalloc] msg quiet: (s: Stats) { n := 1; n incr; s count incr; s hits incr; }",
    };
    for (const char* extra : fine) {
        auto a = analyzeMain("return 0;", "", items + extra);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << extra << "\n" << a->text();
    }
}

TEST(Semantic, ReflectionLevelDefaultsAndTheBuildCap)
{
    bob::sema::AnalyzeOptions capped;
    capped.reflectMax = bob::sema::ReflectLevel::identity;
    auto a = analyzeMain("return 0;", "", "class Plain { }\n@[reflect: invoke] class Asks { }\n@[reflect: none] class Hidden { }", capped,
                         "@[reflect: none] ");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_TRUE(a->hasCode("sema.reflectCapped")) << a->text();
    EXPECT_EQ(a->model.classNamed("Plain")->reflectLevel, bob::sema::ReflectLevel::none); // the unit's default
    EXPECT_EQ(a->model.classNamed("Asks")->reflectLevel, bob::sema::ReflectLevel::identity);
    EXPECT_EQ(a->model.classNamed("Hidden")->reflectLevel, bob::sema::ReflectLevel::none);
}

TEST(Semantic, FailureIsInferredFromFail)
{
    const char* items = "enum E { bad; worse; }\n"
                        "class Base { public { code: int32; } }\n"
                        "class Left inherits Base { }\n"
                        "class Right inherits Base { }\n"
                        "class C {\n"
                        "  msg digit: (n: int32) -> int32 { if n < 0 { fail E bad; } return n; }\n"
                        "  msg safe: (n: int32) -> int32 { return self digit: n ifFailed { [e] 0 }; }\n"
                        "  msg passOn: (n: int32) -> int32 { return self digit: n; error { [e] fail e; } }\n"
                        "  msg shared: (n: int32) -> int32 { if n = 1 { fail Left code: 1; } if n = 2 { fail Right code: 2; } return n; }\n"
                        "  msg wide: (n: int32) -> int64 { x: int64 := 4; y: int32 := 5; if n = 1 { fail x; } if n = 2 { fail 3; } fail y; }\n"
                        "}\n";
    auto a = analyzeMain("c: C; return c safe: 1;", "", items);
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    const bob::sema::ClassInfo* c = a->model.classNamed("C");
    const bob::sema::Type* e = a->model.enumNamed("E")->type;
    EXPECT_EQ(c->lookup("digit:")->failureType, e);
    EXPECT_EQ(c->lookup("safe:")->failureType, nullptr);
    EXPECT_EQ(c->lookup("passOn:")->failureType, e);
    EXPECT_EQ(c->lookup("passOn:")->sectionErrorType, e);
    EXPECT_EQ(c->lookup("shared:")->failureType, a->model.classNamed("Base")->type);
    EXPECT_EQ(c->lookup("wide:")->failureType, a->model.types.int64());
}

TEST(Semantic, FailureRules)
{
    struct Case {
        const char* body;
        std::string messages;
        const char* items;
        const char* code;
        const char* expected;
    };
    const char* fails = "msg f: (n: int32) -> int32 { if n = 0 { fail 1; } return n; }\n"
                        "msg g: (n: int32) -> int32 { return n; }\n";
    const Case cases[] = {
        {"x := self f: 1; return 0;", fails, "", "sema.unhandledFailure", "'f:' can fail with 'int32', and nothing handles it"},
        {"b := { self f: 1 }; return 0;", fails, "", "sema.unhandledFailure", "this block runs as its own function"},
        {"b := { fail 1; }; return 0;", "", "", "sema.failInBlock", "can't leave the message"},
        {"x := self g: 1 ifFailed { 0 }; return 0;", fails, "", "sema.cannotFail", "'g:' can't fail"},
        {"x := (self g: 1) ifFailed { 0 }; return 0;", fails, "", "sema.cannotFail", "'g:' can't fail"},
        {"fail 1;", "", "", "sema.entryCantFail", "is the program's entry point"},
        {"return self h: 1;", "msg h: (n: int32) -> int32 { if n = 0 { fail 1; } fail \"two\"; }", "", "sema.mixedFailure",
         "already fails with 'int32'"},
        {"return self h: 1;", std::string(fails) + "msg h: (n: int32) -> int32 { x := n; return self f: x; error { [e] return x; } }\n", "",
         "sema.undeclared", "'x'"},
        {"return self h: 1;", "msg h: (n: int32) -> int32 { return n; error { [e] return 0; } }\n", "", "sema.nothingFails",
         "never runs"},
        {"return self h: 1;", std::string(fails) + "msg h: (n: int32) -> int32 { return self f: n; error { [e] } }\n", "",
         "sema.missingReturn", "must return a value or fail on every path"},
        {"return self h: 1;", std::string(fails) + "msg h: (n: int32) -> int32 { return self f: n; error { [e] return self f: n; } }\n",
         "", "sema.unhandledFailure", "the 'error' section's own failures aren't caught"},
        {"return self h;", "msg h -> int32 { fail nil; }", "", "sema.invalidFailure", "can't be an error"},
        {"return 0;", "", "class A { msg m -> int32 { fail 1; } }\nclass B inherits A { @[override] msg m -> int32 { fail \"no\"; } }",
         "sema.overrideFailure", "a message and its overrides fail with one type, or not at all"},
        {"return 0;", "", "@[protocol] class P { msg m -> int32; }\nclass C implements P { msg m -> int32 { fail 1; } }", "sema.protocolFailure",
         "can't fail; declare '@[fails: int32]' on it"},
        {"return 0;", "", "@[protocol] class P { @[fails: string] msg m -> int32; }\nclass C implements P { msg m -> int32 { fail 1; } }",
         "sema.protocolFailure", "fails with 'string'; fail with a 'string'"},
        {"return 0;", "", "@[protocol] class P { @[fails: string] msg m -> int32 { fail 3; } }", "sema.protocolFailure",
         "is declared '@[fails: string]', so it fails with a 'string', not a 'int32'"},
        {"return 0;", "", "@[protocol] class P { @[fails: [array of: int32]] msg m; }", "sema.invalidAttribute", "names the error type"},
        {"return self f: 1 ifFailed { [e: bool] 0 };", fails, "", "sema.typeMismatch", "the block's parameter is the error, a 'int32'"},
        {"for i in 1 to: 3 { x := self f: i ifFailed { [e] if e = 1 { break; } }; } return 0;", fails, "", "sema.typeMismatch",
         "can't produce a value of type 'void' as 'int32'"},
        {"s: S; x := s hits; x add: 1; return 0;", "", "class S { public { @[atomic] hits: int64 := 0; } }", "sema.unknownMessage",
         "'int64' doesn't understand 'add:'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, c.messages, c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
    // An operand is checked for its type and again as a pair: its failure is still reported once.
    const char* once[] = {"a := (self f: 2) > 0; return 0;", "b := (self f: 3) + 1; return 0;", "check that: (self f: 2) > 0; return 0;",
                          "return self g: (self f: 1) - 1;"};
    for (const char* body : once) {
        auto a = analyzeMain(body, fails, "");
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << body << "\n" << a->text();
        EXPECT_TRUE(a->hasCode("sema.unhandledFailure")) << body << "\n" << a->text();
    }
}

TEST(Semantic, UnionRules)
{
    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const char* quad = "record Parts { low: uint32; high: int32; }\n@[union] record Quad { parts: Parts; whole: int64; }\n";
    const Case cases[] = {
        {"q: Quad; x := q.whole; return 0;", quad, "sema.unsafeRequired", "reading '.whole' of the @[union] 'Quad'"},
        {"q: Quad; x := q.parts.low; return 0;", quad, "sema.unsafeRequired", "reading '.parts' of the @[union] 'Quad'"},
        {"q: Quad; q.parts.low := q.parts.low + 1; return 0;", quad, "sema.unsafeRequired", "reading '.parts'"},
        {"q := Quad parts: (Parts low: 1 high: 2) whole: 3; return 0;", quad, "sema.unknownMessage",
         "created from one of its fields, the rest of its bytes zero: 'Quad parts: …'"},
        {"return 0;", "@[union, packed] record U { a: int32; }", "sema.invalidAttribute", "can't be @[packed]"},
        {"return 0;", "@[union] record U { @[align: 8] a: int32; }", "sema.invalidAttribute", "put '@[align:]' on the union itself"},
        {"return 0;", "@[union] record U { }", "sema.invalidAttribute", "needs at least one field"},
        {"return 0;", "record P { a: int32; }\n@[union] record U inherits P { b: int64; }", "sema.invalidBase", "can't inherit"},
        {"return 0;", "@[union] record U { a: int32; }\nrecord R inherits U { b: int64; }", "sema.invalidBase", "embed it as a field"},
        {"return 0;", "@[union] record U { a: int32; }\nextends U { msg f -> int32 { return 1; } }", "sema.cannotExtend", "takes no messages"},
        {"return 0;", "@[union] record U { a: int32; }\n@[constant] K := U a: 1;", "sema.notEmbeddable", "is or holds a @[union]"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }

    // Writing needs no unsafe, at any depth, and neither does creating one.
    auto writes = analyzeMain("q: Quad; q.whole := 5; q.parts.high := -1; r := Quad whole: 7; return 0;", "", quad);
    EXPECT_EQ(writes->diagnostics.errorCount(), 0u) << writes->text();
    auto unsafeRead = analyzeMain("q: Quad; x := unsafe (q.parts.low); return 0;", "", quad);
    EXPECT_EQ(unsafeRead->diagnostics.errorCount(), 0u) << unsafeRead->text();
}

TEST(Semantic, BitFieldRules)
{
    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* expected;
    };
    const char* flags = "record Flags { @[bits: 3] ready: uint32; @[bits: 5] mode: int8; }\n";
    const Case cases[] = {
        {"f: Flags; f.ready := 8; return 0;", flags, "sema.literalOutOfRange", "'ready' is a 3-bit field, so it holds 0 to 7"},
        {"f: Flags; f.mode := -17; return 0;", flags, "sema.literalOutOfRange", "holds -16 to 15"},
        {"f := Flags ready: 9 mode: 0; return 0;", flags, "sema.literalOutOfRange", "holds 0 to 7"},
        {"f: Flags; p := unsafe (f.ready address); return 0;", flags, "sema.bitFieldAddress", "is a bit-field, part of a byte"},
        {"return 0;", "record R { @[bits: 3] b: bool; }", "sema.invalidAttribute", "a bit-field holds an integer"},
        {"return 0;", "record R { @[bits: 33] b: uint32; }", "sema.invalidAttribute", "takes a width from 1 to 32"},
        {"return 0;", "record R { @[bits: 0] b: uint32; }", "sema.invalidAttribute", "takes a width from 1 to 32"},
        {"return 0;", "@[union] record U { @[bits: 3] b: uint32; }", "sema.invalidAttribute", "bit-fields in a @[union]"},
        {"return 0;", "record R { @[bits: 3, align: 4] b: uint32; }", "sema.invalidAttribute", "can't be combined"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
    auto fits = analyzeMain("f: Flags; f.ready := 7; f.mode := -16; g := Flags ready: 0 mode: 15; return 0;", "", flags);
    EXPECT_EQ(fits->diagnostics.errorCount(), 0u) << fits->text();
}

TEST(Semantic, LibraryLoading)
{
    auto noReflector = analyzeMain("lib := Library load: \"p.dll\" ifFailed { [e] return 1; }; return 0;");
    EXPECT_TRUE(noReflector->hasCode("sema.reflectorRequired")) << noReflector->text();
    auto unhandled = analyzeMain("lib := Library load: \"p.dll\"; return 0;");
    EXPECT_TRUE(unhandled->hasCode("sema.unhandledFailure")) << unhandled->text();
    auto notProtocol = analyzeMain("lib := Library load: \"p.dll\" ifFailed { [e] return 1; }; c := lib classesImplementing: int32; return 0;");
    EXPECT_TRUE(notProtocol->hasCode("sema.typeMismatch")) << notProtocol->text();
    EXPECT_NE(notProtocol->text().find("takes a protocol's name"), std::string::npos) << notProtocol->text();
    auto unknown = analyzeMain("lib := Library load: \"p.dll\" ifFailed { [e] return 1; }; lib unload: 1; return 0;");
    EXPECT_NE(unknown->text().find("'Library' doesn't understand 'unload:'"), std::string::npos) << unknown->text();

    // A freestanding program maps a DLL's bytes itself (P12-20); each profile has its own message.
    const std::string load = kernelEntry + std::string("\nunsafe msg load: (p: pointer to: uint8) -> int32 { ");
    auto fromBytes = analyzeFreestanding("", load + "lib := Library loadImage: (p slice: 4) ifFailed { [e] return 1; }; return 0; }");
    EXPECT_EQ(fromBytes->diagnostics.errorCount(), 0u) << fromBytes->text();
    auto byPath = analyzeFreestanding("", load + "lib := Library load: \"p.dll\" ifFailed { [e] return 1; }; return 0; }");
    EXPECT_TRUE(byPath->hasCode("sema.platformHosted")) << byPath->text();
    EXPECT_NE(byPath->text().find("use 'Library loadImage: bytes'"), std::string::npos) << byPath->text();
    auto notBytes = analyzeFreestanding("", load + "lib := Library loadImage: \"p.dll\" ifFailed { [e] return 1; }; return 0; }");
    EXPECT_TRUE(notBytes->hasCode("sema.typeMismatch")) << notBytes->text();
    auto hosted = analyzeMain("s: slice of: uint8; lib := Library loadImage: s ifFailed { [e] return 1; }; return 0;");
    EXPECT_TRUE(hosted->hasCode("sema.platformHosted")) << hosted->text();
    EXPECT_NE(hosted->text().find("a hosted program uses 'Library load: path'"), std::string::npos) << hosted->text();
}

TEST(Semantic, VariadicImports)
{
    struct Case {
        const char* items;
        const char* expected;
    };
    const Case cases[] = {
        {"class C { @[extern: \"C\", variadic: 3] msg f: (a: int32) b: (int32) -> int32; }", "from 0 to 2 here"},
        {"class C { @[extern: \"C\", variadic: x] msg f: (a: int32) -> int32; }", "from 0 to 1 here"},
        {"class C { @[extern: \"C\", variadic: 1] msg f: (a: int32) -> int32 { return a; } }", "can't take variadic arguments"},
        {"class C { @[static, variadic: 1] msg f: (a: int32) -> int32 { return a; } }", "goes with '@[extern: \"C\"]'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;", "", c.items);
        EXPECT_TRUE(a->hasCode("sema.invalidAttribute")) << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.items << "\n" << a->text();
    }
    auto ok = analyzeMain("return 0;", "", "class C { @[extern: \"C\", variadic: 1] msg f: (a: int32) b: (real32) -> int32; }");
    EXPECT_EQ(ok->diagnostics.errorCount(), 0u) << ok->text();
}

TEST(Semantic, ContractRules)
{
    struct Case {
        const char* messages;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"msg h: (n: int32) -> int32 { pre { n > 0; } return n; }", "sema.bareCondition", "write 'check that: …'"},
        {"msg h: (n: int32) -> int32 { pre { check that: n; } return n; }", "sema.conditionNotBool", "must be a bool"},
        {"msg h: (n: int32) -> int32 { pre { fail 1; } return n; }", "sema.failInContract", "add an 'error { [e] … }' block"},
        {"msg h: (n: int32) -> int32 { pre { return 1; } return n; }", "sema.returnInContract", "only checks"},
        {"msg h: (n: int32) -> int32 { pre { check that: n > 0; error { x := 1; } } return n; }", "sema.guardMustLeave",
         "must 'fail' or 'return' on every path"},
        {"msg h: (n: int32) -> int32 { pre { x := n; } x := 2; return x; post { check that: x > 0; } }", "", ""},
        {"msg h: (n: int32) -> int32 { pre { x := n; } return x; }", "sema.undeclared", "'x'"},
        {"msg h: (n: int32) { post { [r] check that: n > 0; } }", "sema.postResult", "has no result"},
        {"msg h: (n: int32) -> int32 { check that: n > 0; return n; }", "", ""},
        {"msg h: (n: int32) -> int32 { check that: n because: \"why\"; return n; }", "sema.conditionNotBool", "must be a bool"},
        {"msg h: (n: int32) -> int32 { check that: n > 0 because: n printString; return n; }", "sema.invalidCheck", "takes a string literal"},
        {"msg h: (n: int32) -> int32 { pre { check that: n > 0; error { check that: n < 9; return 0; } } return n; }",
         "sema.checkOutsideContract", "can't 'check that:' itself"},
        {"msg h: (n: int32) -> int32 { pre { check that: n > 0 because: n printString; } return n; }", "sema.invalidCheck",
         "takes a string literal"},
        {"msg h: (n: int32) -> int32 { pre { check that: n > 0; error { [e] fail e.line; } } return n; }", "", ""},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;", c.messages);
        if (std::string(c.code).empty()) {
            EXPECT_EQ(a->diagnostics.errorCount(), 0u) << c.messages << "\n" << a->text();
            continue;
        }
        EXPECT_TRUE(a->hasCode(c.code)) << c.messages << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.messages << "\n" << a->text();
    }

    const char* items = "class Counter {\n"
                        "  private { n: int32; }\n"
                        "  msg bump -> int32 { pre { n := 1; } return n; }\n"
                        "}\n"
                        "class Base { msg go: (k: int32) -> int32 { return k; } }\n"
                        "class Sub inherits Base { @[override] msg go: (k: int32) -> int32 { pre { check that: k > 0; } return k; } }\n";
    auto rules = analyzeMain("return 0;", "", items);
    EXPECT_TRUE(rules->hasCode("sema.contractChanges")) << rules->text();
    EXPECT_TRUE(rules->hasCode("sema.preOnOverride")) << rules->text();

    // Plain checks are removed by @[contracts: off] (innermost wins) and --contracts=off; guards stay.
    const char* messages = "msg plain: (n: int32) -> int32 { pre { check that: n > 0; } return n; }\n"
                           "msg guard: (n: int32) -> int32 { pre { check that: n > 0; error { return 0; } } return n; }\n"
                           "@[contracts: off] msg quiet: (n: int32) -> int32 { pre { check that: n > 0; } return n; }\n";
    auto enabled = [](const Analyzed& a, const std::string& selector) {
        for (const auto& [id, check] : a.model.contractChecks) {
            if (check.message == selector) {
                return check.enabled;
            }
        }
        ADD_FAILURE() << "no check in " << selector;
        return false;
    };
    auto on = analyzeMain("return 0;", messages);
    ASSERT_EQ(on->diagnostics.errorCount(), 0u) << on->text();
    EXPECT_TRUE(enabled(*on, "plain:"));
    EXPECT_TRUE(enabled(*on, "guard:"));
    EXPECT_FALSE(enabled(*on, "quiet:"));
    bob::sema::AnalyzeOptions off;
    off.contractsOff = true;
    auto built = analyzeMain("return 0;", messages, "", off);
    EXPECT_FALSE(enabled(*built, "plain:"));
    EXPECT_TRUE(enabled(*built, "guard:"));
}

TEST(Semantic, ProtocolContracts)
{
    const char* items = "enum Bad { no; }\n"
                        "@[protocol] class Meter {\n"
                        "  msg level -> int32 { post { [r] check that: r >= 0; } }\n"
                        "  @[fails: Bad] msg take: (n: int32) -> int32 { pre { check that: n > 0; error { fail Bad no; } } }\n"
                        "}\n"
                        "class Gauge implements Meter {\n"
                        "  msg level -> int32 { return 1; }\n"
                        "  msg take: (n: int32) -> int32 { return n; }\n"
                        "}\n"
                        "class Base { msg go: (k: int32) -> int32 { post { [r] check that: r > 0; } return k; } }\n"
                        "class Sub inherits Base { @[override] msg go: (k: int32) -> int32 { return 1; } }\n";
    auto clean = analyzeMain("g: Gauge; x := g take: 1 ifFailed { 0 }; return 0;", "", items);
    ASSERT_EQ(clean->diagnostics.errorCount(), 0u) << clean->text();
    const bob::sema::ClassInfo* meter = clean->model.classNamed("Meter");
    ASSERT_NE(meter, nullptr);
    const bob::sema::MessageInfo* level = meter->methods.at("level");
    EXPECT_TRUE(level->isRequired);
    EXPECT_TRUE(level->contractOnly);
    EXPECT_FALSE(level->isProtocolDefault);
    const bob::sema::MessageInfo* gaugeLevel = clean->model.classNamed("Gauge")->methods.at("level");
    ASSERT_EQ(gaugeLevel->inheritedContracts.size(), 1u);
    EXPECT_EQ(gaugeLevel->inheritedContracts[0], level);
    // The protocol's failing guard makes the implementation fail.
    const bob::sema::MessageInfo* gaugeTake = clean->model.classNamed("Gauge")->methods.at("take:");
    ASSERT_NE(gaugeTake->failureType, nullptr);
    EXPECT_EQ(gaugeTake->failureType, clean->model.enumNamed("Bad")->type);
    const bob::sema::MessageInfo* subGo = clean->model.classNamed("Sub")->methods.at("go:");
    ASSERT_EQ(subGo->inheritedContracts.size(), 1u);
    EXPECT_EQ(subGo->inheritedContracts[0], clean->model.classNamed("Base")->methods.at("go:"));

    struct Case {
        const char* items;
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        // A direct send to an implementation that inherits a failing guard must be handled.
        {items, "g: Gauge; x := g take: 1; return 0;", "sema.unhandledFailure", "'take:' can fail with 'Bad'"},
        // A protocol guard fails with the declared type.
        {"@[protocol] class P { msg go: (n: int32) -> int32 { pre { check that: n > 0; error { fail 3; } } } }", "return 0;", "sema.protocolFailure",
         "can't fail"},
        // An implementation can't add a pre.
        {"@[protocol] class P { msg go: (n: int32) -> int32 { post { [r] check that: r > 0; } } }\n"
         "class C implements P { msg go: (n: int32) -> int32 { pre { check that: n > 0; } return n; } }",
         "return 0;", "sema.preOnOverride", "can't demand more"},
        // A contract-only protocol message is still a requirement.
        {"@[protocol] class P { msg go -> int32 { post { [r] check that: r > 0; } } }\nclass C implements P { }", "return 0;", "", "'go'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", c.items);
        if (std::string(c.code).empty()) {
            EXPECT_GT(a->diagnostics.errorCount(), 0u) << c.items << "\n" << a->text();
        }
        else {
            EXPECT_TRUE(a->hasCode(c.code)) << c.items << "\n" << a->text();
        }
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.items << "\n" << a->text();
    }
}

// `for x in obj` over a class's bool-answering `do:` (D19, P19-09).
TEST(Semantic, ForOverDoChecksTheBlockAndTheBody)
{
    const std::string bag = "class Bag { msg do: (f: block { int32 -> bool }) { f run: 1; } }\n";
    struct Case {
        const char* items;
        const char* body;
        const char* extra;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"class Bag { msg do: (f: block { int32 -> int32 }) { f run: 1; } }\n", "b: Bag;\nfor v in b { }\nreturn 0;", "", "sema.notIterable",
         "answers 'bool'"},
        {"", "b: Bag;\nfor v: int64 in b { }\nreturn 0;", "", "sema.typeMismatch", "but this 'do:' gives 'int32'"},
        // A plain `block` is inferred from `f value: 1` as answering nothing, so it can't drive a loop.
        {"class Bag { msg do: (f: block) { f run: 1; } }\n", "b: Bag;\nfor v: int32 in b { }\nreturn 0;", "", "sema.notIterable",
         "not 'block { int32 }'"},
        {"", "b: Bag;\nfor [x, y] in b { }\nreturn 0;", "", "sema.notIterable", "binds one name"},
        {"", "b: Bag;\nfor v in b { fail 1; }\nreturn 0;", "", "sema.failInBlock", ""},
        {"", "b: Bag;\nfor v in b { n := self risky; }\nreturn 0;", "msg risky -> int32 { fail 1; }\n", "sema.unhandledFailure", ""},
    };
    for (const Case& c : cases) {
        std::string items = std::string(c.items).empty() ? bag : c.items;
        auto a = analyzeMain(c.body, c.extra, items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

// After lowering, a `for` over a `do:` still shows tools its written type.
TEST(Semantic, ForOverDoKeepsItsTypeChild)
{
    auto a = analyzeMain("b: Bag;\nfor v: int32 in b { }\nreturn 0;", "",
                         "class Bag { msg do: (f: block { int32 -> bool }) { f run: 1; } }\n");
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    std::vector<bob::ast::Node*> pending{a->parsed.unit};
    const bob::ast::ForStmt* loop = nullptr;
    while (!pending.empty() && loop == nullptr) {
        bob::ast::Node* node = pending.back();
        pending.pop_back();
        if (node->kind == bob::ast::NodeKind::forStmt) {
            loop = static_cast<const bob::ast::ForStmt*>(node);
            break;
        }
        for (const bob::ast::ChildRef& child : bob::ast::childrenOf(node)) {
            pending.push_back(child.node);
        }
    }
    ASSERT_NE(loop, nullptr);
    ASSERT_NE(loop->lowered, nullptr);
    std::vector<std::string> roles;
    for (const bob::ast::ChildRef& child : bob::ast::childrenOf(loop)) {
        roles.push_back(child.role);
    }
    EXPECT_EQ(roles, (std::vector<std::string>{"type", "iterable", "lowered"}));
}

// D18 (P19-08a): blocks and C function pointers run with `run` / `run:`; a list passes
// one argument per parameter.
TEST(Semantic, BlocksRunWithRun)
{
    auto good = analyzeMain("add := { [a: int32, b: int32] return a + b; };\ntwice := { [x: int32] return x * 2; };\n"
                            "seven := { return 7; };\nfirst := { [pt: tuple [x: int32, y: int32]] return pt.x; };\n"
                            "return (add run: [1, 2]) + (twice run: 4) + seven run + (first run: [x: 1, y: 2]) + (self use: add);",
                            "msg use: (f: block) -> int32 { return f run: [3, 4]; }\n");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"seven := { return 7; };\nreturn seven run: 1;", "sema.blockArity", "takes no arguments; send it 'run'"},
        {"add := { [a: int32, b: int32] return a + b; };\nreturn add run: 1;", "sema.blockArity", "needs a list of 2"},
        {"add := { [a: int32, b: int32] return a + b; };\nreturn add run: [1, 2, 3];", "sema.blockArity", "not 3"},
        {"twice := { [x: int32] return x * 2; };\nreturn twice value: 4;", "sema.blockValue", "fix: replace 'value:' with 'run:'"},
        {"seven := { return 7; };\nreturn seven value;", "sema.blockValue", "fix: replace 'value' with 'run'"},
        {"add := { [a: int32, b: int32] return a + b; };\nreturn add value: 1 value: 2;", "sema.blockValue", "not 'value'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }

    // With the source text (as bobc gives it), the spaces around each `value:` go too.
    Analyzed old;
    old.source = "program p, 1.0.0\n{\nmsg main: (args: array) -> int32 {\nadd := { [a: int32, b: int32] return a + b; };\n"
                 "return add value: (1 + 0) value: 2;\n}\n}\n";
    old.parsed = bob::parser::parseSource(old.source, old.diagnostics);
    bob::SourceFile file("test.bob", old.source);
    bob::sema::AnalyzeOptions withSource;
    withSource.source = &file;
    bob::sema::analyze(old.parsed.unit, old.model, old.diagnostics, withSource);
    std::string fixed = old.source;
    std::vector<bob::FixIt> fixes;
    for (const auto& diagnostic : old.diagnostics.diagnostics()) {
        if (diagnostic.code == "sema.blockValue") {
            fixes = diagnostic.fixIts;
        }
    }
    ASSERT_EQ(fixes.size(), 3u) << old.text();
    for (auto it = fixes.rbegin(); it != fixes.rend(); ++it) {
        fixed.replace(it->range.begin, it->range.end - it->range.begin, it->replacement);
    }
    EXPECT_NE(fixed.find("return add run: [(1 + 0), 2];"), std::string::npos) << fixed;
}

// D17 (P19-04c): the ifTrue: family and `not` are migration errors whose fix-its give `if`
// statements, `if` expressions and `isFalse`; the fixed program has no errors.
TEST(Semantic, OldIfTrueMigration)
{
    auto analyzeSource = [](const std::string& source) {
        auto result = std::make_unique<Analyzed>();
        result->source = source;
        result->parsed = bob::parser::parseSource(result->source, result->diagnostics);
        bob::SourceFile file("test.bob", result->source);
        bob::sema::AnalyzeOptions withSource;
        withSource.source = &file;
        bob::sema::analyze(result->parsed.unit, result->model, result->diagnostics, withSource);
        return result;
    };
    std::string source = "program p, 1.0.0\n{\nmsg main: (args: array) -> int32 {\nn := 3;\ndone := false;\n"
                         "a := n > 2 ifTrue: { 10 } ifFalse: { 20; };\n"
                         "b := (n = 3) ifFalse: { 1 } ifTrue: { 2 };\n"
                         "(n > 1) ifTrue: { a := a + 1; };\n"
                         "n = 4 ifFalse: { b := b + 1; } ifTrue: { b := 0; };\n"
                         "done not ifTrue: { a := a + 1; };\n"
                         "c := (n > 0 ifTrue: { 1 } ifFalse: { 2 }) + 1;\n"
                         "k := { [x: int32] return x > 0 ifTrue: { 5 } ifFalse: { 6 }; };\n"
                         "return a + b + c + (k run: 1);\n}\n}\n";
    auto old = analyzeSource(source);
    std::vector<bob::FixIt> fixes;
    size_t migrations = 0;
    for (const auto& diagnostic : old->diagnostics.diagnostics()) {
        if (diagnostic.code == "sema.oldIfTrue" || diagnostic.code == "sema.oldNot") {
            ++migrations;
            fixes.insert(fixes.end(), diagnostic.fixIts.begin(), diagnostic.fixIts.end());
        }
    }
    EXPECT_EQ(migrations, 8u) << old->text();
    EXPECT_EQ(old->diagnostics.errorCount(), migrations) << old->text();
    std::sort(fixes.begin(), fixes.end(), [](const bob::FixIt& x, const bob::FixIt& y) { return x.range.begin > y.range.begin; });
    std::string fixed = source;
    for (const bob::FixIt& fix : fixes) {
        fixed.replace(fix.range.begin, fix.range.end - fix.range.begin, fix.replacement);
    }
    const char* expected[] = {
        "a := if n > 2 { 10 } else { 20 };",
        "b := if (n = 3) isFalse { 1 } else { 2 };",
        "if n > 1 { a := a + 1; };",
        "if (n = 4) isFalse { b := b + 1; } else { b := 0; };",
        "if done isFalse { a := a + 1; };",
        "c := (if n > 0 { 1 } else { 2 }) + 1;",
        "k := { [x: int32] return if x > 0 { 5 } else { 6 }; };",
    };
    for (const char* line : expected) {
        EXPECT_NE(fixed.find(line), std::string::npos) << line << "\n" << fixed;
    }
    auto again = analyzeSource(fixed);
    EXPECT_EQ(again->diagnostics.errorCount(), 0u) << fixed << "\n" << again->text();

    // An arm with statements, where a value is wanted: the error has no fix-it.
    auto hand = analyzeSource("program p, 1.0.0\n{\nmsg main: (args: array) -> int32 {\nn := 1;\n"
                              "x := n > 0 ifTrue: { y := 2; y } ifFalse: { 3 };\nreturn x;\n}\n}\n");
    EXPECT_TRUE(hand->hasCode("sema.oldIfTrue")) << hand->text();
    EXPECT_NE(hand->text().find("an arm with statements needs the 'if' statement"), std::string::npos) << hand->text();
    // A class's own ifTrue: is an ordinary message.
    auto own = analyzeMain("f: Flag;\nreturn f ifTrue: { return 1; };", "", "class Flag { msg ifTrue: (b: block { -> int32 }) -> int32 { return b run; } }");
    EXPECT_EQ(own->diagnostics.errorCount(), 0u) << own->text();
}

// D4 (P19-01): every block is a function. Its `return` leaves it, it answers only
// through `return`, and `break`, `continue` and `fail` can't leave it.
TEST(Semantic, BlocksAreFunctions)
{
    auto analyzeSource = [](const std::string& source) {
        auto result = std::make_unique<Analyzed>();
        result->source = source;
        result->parsed = bob::parser::parseSource(result->source, result->diagnostics);
        bob::SourceFile file("test.bob", result->source);
        bob::sema::AnalyzeOptions withSource;
        withSource.source = &file;
        bob::sema::analyze(result->parsed.unit, result->model, result->diagnostics, withSource);
        return result;
    };
    std::string source = "program p, 1.0.0\n{\n"
                         "msg first: (o: int32?) -> int32 {\no ifNotNil: { [v] return v + 1; };\nreturn 0;\n}\n"
                         "msg none: (o: int32?) -> int32 {\no ifNil: { return -1; };\nreturn 1;\n}\n"
                         "msg over: (n: int32) -> int32 {\nt := 0;\n1 to: n do: { [i] if i > 3 { break; } t := t + i; };\nreturn t;\n}\n"
                         "msg find: (xs: array of: int32) -> int32 {\nt := 0;\nxs do: { [x: int32] if x > 2 { continue; } t := t + x; };\nreturn t;\n}\n"
                         "msg main: (args: array) -> int32 {\no: int32? := nil;\n"
                         "double := { [x: int32] x * 2 };\n"
                         "m := o ifNil: { 7 } ifNotNil: { [v] v };\n"
                         "return (double run: m) + (self first: o) + (self none: o);\n}\n}\n";
    auto old = analyzeSource(source);
    std::vector<bob::FixIt> fixes;
    size_t fixed = 0;
    for (const auto& diagnostic : old->diagnostics.diagnostics()) {
        EXPECT_FALSE(diagnostic.fixIts.empty()) << diagnostic.message;
        ++fixed;
        fixes.insert(fixes.end(), diagnostic.fixIts.begin(), diagnostic.fixIts.end());
    }
    EXPECT_EQ(fixed, 7u) << old->text();
    std::sort(fixes.begin(), fixes.end(), [](const bob::FixIt& x, const bob::FixIt& y) { return x.range.begin > y.range.begin; });
    std::string written = source;
    for (const bob::FixIt& fix : fixes) {
        written.replace(fix.range.begin, fix.range.end - fix.range.begin, fix.replacement);
    }
    const char* expected[] = {
        "if o <> nil { return o + 1; };",
        "if o = nil { return -1; };",
        "for i in 1 to: n { if i > 3 { break; } t := t + i; };",
        "for x: int32 in xs { if x > 2 { continue; } t := t + x; };",
        "double := { [x: int32] return x * 2; };",
        "m := o ifNil: { return 7; } ifNotNil: { [v] return v; };",
    };
    for (const char* line : expected) {
        EXPECT_NE(written.find(line), std::string::npos) << line << "\n" << written;
    }
    auto again = analyzeSource(written);
    EXPECT_EQ(again->diagnostics.errorCount(), 0u) << written << "\n" << again->text();

    // `return` in an inlined block leaves the block: a loop send's goes on to the next element,
    // a value block's gives the send's value, and the message needs its own `return`.
    auto good = analyzeMain("xs := [1, 2, 3];\nt := 0;\nxs do: { [x] if x = 2 { return; } t := t + x; };\n"
                            "o: int32? := 4;\nk := o ifNil: { return 0; } ifNotNil: { [v] if v > 3 { return 3; } return v; };\n"
                            "xs do: { [x] while true { break; } };\nreturn t + k;");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    EXPECT_EQ(localNamed(*good, "k")->type->name, "int32");
    auto missing = analyzeMain("xs := [1];\nxs do: { [x] return x; };\nreturn 0;");
    EXPECT_TRUE(missing->hasCode("sema.unexpectedReturnValue")) << missing->text();
    auto noReturn = analyzeMain("o: int32? := nil;\nxs := [1];\nk := o ifNil: { xs add: 1; } ifNotNil: { [v] return v; };\nreturn 0;");
    EXPECT_TRUE(noReturn->hasCode("sema.missingBlockValue")) << noReturn->text();
    auto ends = analyzeMain("xs := [1];\nxs do: { [x] return; };\n");
    EXPECT_TRUE(ends->hasCode("sema.missingReturn")) << ends->text();
    // E2: a block that only works out a value; inside a loop send there's nothing to fix it to.
    auto dropped = analyzeMain("xs := [1];\nxs do: { [x] x + 1 };\nreturn 0;");
    EXPECT_TRUE(dropped->hasCode("sema.blockWithoutEffect")) << dropped->text();
    // `fail` can't leave a block, and `break` can't leave a block that isn't a loop send's.
    auto fails = analyzeMain("xs := [1];\nxs do: { [x] fail 1; };\nreturn 0;");
    EXPECT_TRUE(fails->hasCode("sema.failInBlock")) << fails->text();
    auto jump = analyzeMain("while true {\nTasks run: { [g] break; };\n}\nreturn 0;");
    EXPECT_TRUE(jump->hasCode("sema.jumpLeavesBlock")) << jump->text();
    // No fix-it where the rewrite isn't mechanical: `ifNotNil:` on a field can't narrow.
    auto hand = analyzeSource("program p, 1.0.0\n{\n"
                              "class Box {\nprivate { slot: int32?; }\n"
                              "msg peek -> int32 { slot ifNotNil: { [v] return v; }; return 0; }\n}\n"
                              "msg main: (args: array) -> int32 {\nreturn 0;\n}\n}\n");
    EXPECT_TRUE(hand->hasCode("sema.returnInNilBlock")) << hand->text();
    for (const auto& diagnostic : hand->diagnostics.diagnostics()) {
        EXPECT_TRUE(diagnostic.fixIts.empty()) << diagnostic.message;
    }
    // E1: an ifFailed clause whose value comes after statements.
    auto clause = analyzeMain("n := 0;\nv := self risky ifFailed { [e] n := 1; 2 };\nreturn v;",
                              "msg risky -> int32 { fail 1; }\n");
    EXPECT_TRUE(clause->hasCode("sema.clauseValueAfterStatements")) << clause->text();
    // A thrown-away value needs no stand-in: the clause's statements carry on.
    auto discarded = analyzeMain("n := 0;\nself risky ifFailed { [e] n := 1; };\nreturn n;", "msg risky -> int32 { fail 1; }\n");
    EXPECT_EQ(discarded->diagnostics.errorCount(), 0u) << discarded->text();
}

// `x ifNil: default` (E3): the unwrapped value, or the default; an optional default keeps it optional.
TEST(Semantic, IfNilDefault)
{
    auto good = analyzeMain("o: int32? := nil;\ns: string? := nil;\na := o ifNil: 3;\nb := s ifNil: \"none\";\n"
                            "c := o ifNil: (o ifNil: nil);\nreturn a;");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    EXPECT_EQ(localNamed(*good, "a")->type->name, "int32");
    EXPECT_EQ(localNamed(*good, "b")->type->name, "string");
    EXPECT_EQ(localNamed(*good, "c")->type->name, "int32?");
    auto bad = analyzeMain("o: int32? := nil;\na := o ifNil: \"x\";\nreturn 0;");
    EXPECT_TRUE(bad->hasCode("sema.typeMismatch")) << bad->text();
}

// D18 (P19-08b): labelled block types, the shorthand send and the D1 label rules.
TEST(Semantic, LabelledBlocks)
{
    const std::string area = "type Area := block { width: int32, height: int32 -> int32 };\n";
    auto good = analyzeMain("a: Area := { [w, h] return w * h; };\n"
                            "plain: block { int32, int32 -> int32 } := a;\n"
                            "one: block { side: int32 -> int32 } := { [s] return s * s; };\n"
                            "return (a width: 2 height: 5) + (a run: [width: 1, height: 1]) + (a run: [2, 2]) + (plain run: [1, 1]) + "
                            "(one side: 3) + (self measure: { [x, y] return x + y; });",
                            "msg measure: (f: Area) -> int32 { return f width: 3 height: 4; }\n", area);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    EXPECT_EQ(localNamed(*good, "a")->type->name, "block { width: int32, height: int32 -> int32 }");

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"plain: block { int32, int32 -> int32 } := { [x, y] return x; };\na: Area := plain;\nreturn 0;", "sema.typeMismatch", "as 'block { width: int32, height: int32 -> int32 }'"},
        {"a: Area := { [w, h] return w; };\nreturn a run: [height: 1, width: 2];", "sema.typeMismatch", "labels must be those, in order"},
        {"b: block { run: int32 } := { [x] };\nreturn 0;", "sema.blockLabel", "'run' can't label"},
        {"b: block { a: int32, a: int32 } := { [x, y] };\nreturn 0;", "sema.blockLabel", "already has a parameter labelled 'a'"},
        {"c: cFunction { a: int32 } := { [x] };\nreturn 0;", "sema.blockLabel", "have no labels"},
        {"a: Area := { [w, h] return w; };\nreturn a height: 1 width: 2;", "sema.unknownMessage", ""},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", area);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

// D18 (P19-08c): `{ … } context: [name: value]` declares hidden locals the block captures.
TEST(Semantic, BlockContextEntries)
{
    auto good = analyzeMain("n := 1;\ntick := { count := count + n; return count; } context: [count: 10];\n"
                            "same: block { -> int32 } := { return k; } context: [k: 3];\nreturn tick run + same run;");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    const bob::sema::LocalInfo* count = nullptr;
    for (const auto& local : good->model.locals) {
        if (local->name.rfind(" context", 0) == 0 && bob::sema::capturedName(local.get()) == "count") {
            count = local.get();
        }
    }
    ASSERT_NE(count, nullptr);
    EXPECT_EQ(count->type->name, "int32");
    EXPECT_TRUE(count->captured);
    EXPECT_EQ(good->model.blockContexts.size(), 2u);

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"b := { } context: [1];\nreturn 0;", "sema.blockContext", "entries are named"},
        {"b := { [k: int32] return k; } context: [k: 1];\nreturn 0;", "sema.blockContext", "is a parameter of the block"},
        {"b := { } context: [k: 1, k: 2];\nreturn 0;", "sema.blockContext", "already has an entry 'k'"},
        {"b := { } context: [k: nil];\nreturn 0;", "sema.blockContext", "'nil' alone"},
        {"b := { return k; } context: [j: 1];\nreturn 0;", "sema.undeclared", "'k'"},
        {"b := { } context: [k: 1];\nn := k;\nreturn 0;", "sema.undeclared", "'k'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

// D18 (P19-08d): `b meta …` on a block; per-block answers wait for escape analysis.
TEST(Semantic, BlockMetaQueries)
{
    auto good = analyzeMain("n := 1;\nb := { return n; };\nr := b meta representation;\nk := b meta context;\nreturn b run;");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    bool answered = false;
    for (const auto& [id, send] : good->model.sends) {
        if (send.op == "representation" && send.value != nullptr) {
            answered = send.value->text == "stackFunction";
        }
    }
    EXPECT_TRUE(answered);

    struct Case {
        const char* body;
        const char* extra;
        const char* expected;
    };
    const Case cases[] = {
        {"b := { return 1; };\nb := { return 2; };\nr := b meta escapes;\nreturn 0;", "", "needs to know which block this is"},
        {"r := self pick: { return 1; };\nreturn 0;", "msg pick: (f: block { -> int32 }) -> string { return f meta representation; }",
         "needs to know which block this is"},
        {"b := { return 1; };\nr := b meta size2;\nreturn 0;", "", "for a block parameters, resultType, context"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, c.extra);
        EXPECT_TRUE(a->hasCode("sema.invalidMeta") || a->hasCode("sema.unknownMessage")) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

// D17 (P19-04a): an `if` expression's type, narrowing into its arms, and its errors.
TEST(Semantic, IfExpressions)
{
    auto good = analyzeMain("n := 3;\nw := if n > 2 { \"big\" } else { \"small\" };\nk: int64 := if n > 2 { 1 } else { n };\n"
                            "o: int32? := nil;\nv := if o <> nil { o + 1 } else { 0 };\nreturn if w = \"big\" { v } else { 1 };");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    EXPECT_EQ(localNamed(*good, "w")->type->name, "string");
    EXPECT_EQ(localNamed(*good, "v")->type->name, "int32");

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"n := 1;\nx := if n > 0 { 1 } else { \"a\" };\nreturn 0;", "sema.typeMismatch", "no common type"},
        {"n := 1;\nx := if n > 0 { Console printLine: \"a\" } else { 2 };\nreturn 0;", "sema.noInstance", "no instance to answer"},
        {"n := 1;\nx := if n > 0 { nil } else { nil };\nreturn 0;", "sema.cannotInfer", "'nil'"},
        {"n := 1;\nx := if n { 1 } else { 2 };\nreturn 0;", "sema.conditionNotBool", "bool"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

// D9 (P20-01): a payload enum is an error type, whichever member the message fails with.
TEST(Semantic, PayloadEnumErrors)
{
    const char* items = "class Node { public { n: int32; } }\n"
                        "enum LoadError { missing; status: int32; text: string; node: Node; }\n"
                        "enum Other { bad: int32; }\n"
                        "@[protocol] class Source { @[fails: LoadError] msg next -> int32; }\n"
                        "class Disk implements Source { msg next -> int32 { fail LoadError status: 5; } }\n";
    const char* messages = "msg f: (n: int32) -> int32 { if n = 0 { fail LoadError missing; } if n = 1 { fail LoadError text: \"a\"; } return n; }\n";
    auto good = analyzeMain("x := self f: 1 ifFailed { [e] y := e; return 1; };\nd: Disk;\ns: Source := d;\nz := s next ifFailed { 0 };\n"
                            "t: [Task of: int32 fails: Other]? := nil;\nreturn 0;",
                            messages, items);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    ASSERT_NE(localNamed(*good, "y"), nullptr);
    EXPECT_EQ(localNamed(*good, "y")->type->name, "LoadError");

    struct Case {
        const char* body;
        std::string messages;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"return self f: 1;", messages, "sema.unhandledFailure", "'f:' can fail with 'LoadError'"},
        {"return 0;", "msg h: (n: int32) { if n = 0 { fail LoadError missing; } fail Other bad: 1; }", "sema.mixedFailure",
         "already fails with 'LoadError'"},
        {"return 0;", "msg h { fail LoadError status; }", "sema.missingPayload", "status"},
        {"return 0;", "@[async] msg h { fail LoadError missing; }", "sema.notShareable", "'node'"},
        {"x := self f: 1 ifFailed { [e] case e of { LoadError missing: { return 1; } } return 2; };\nreturn 0;", messages,
         "sema.caseNotExhaustive", "status"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, c.messages, items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

// D9 (P20-01b): the `error` section receives every type its body fails with, and `case` tells them apart.
TEST(Semantic, ErrorSectionTypes)
{
    const std::string items = "enum A { x; } enum B { y; n: int32; }\n"
                              "class Net { public { code: int32; } } class Slow inherits Net { } class Lost inherits Net { }\n";
    const std::string messages = "msg a: (n: int32) -> int32 { if n = 0 { fail A x; } return n; }\n"
                                 "msg b: (n: int32) -> int32 { if n = 0 { fail B y; } return n; }\n"
                                 "msg small: (n: int32) -> int32 { if n = 0 { fail n; } return n; }\n"
                                 "msg large: (n: int32) -> int32 { if n = 0 { fail 1i64; } return n; }\n"
                                 "msg slow: (n: int32) -> int32 { if n = 0 { fail Slow code: 1; } return n; }\n"
                                 "msg lost: (n: int32) -> int32 { if n = 0 { fail Lost code: 1; } return n; }\n";
    auto typesOf = [](const Analyzed& analyzed) {
        std::vector<std::string> names;
        for (const bob::sema::Type* type : analyzed.model.program.bySelector.at("h:")->sectionErrors) {
            names.push_back(bob::sema::typeName(type));
        }
        std::sort(names.begin(), names.end());
        return names;
    };
    using Names = std::vector<std::string>;
    // Related types join, whatever order the body fails in.
    const std::pair<const char*, Names> joined[] = {
        {"(self a: n) + (self b: n) + (self a: n)", {"A", "B"}},
        {"(self small: n) + (self large: n)", {"int64"}},
        {"(self large: n) + (self small: n)", {"int64"}},
        {"(self slow: n) + (self a: n) + (self lost: n)", {"A", "Net"}},
        {"(self a: n)", {"A"}},
    };
    for (const auto& [body, expected] : joined) {
        auto a = analyzeMain("return 0;", messages + "msg h: (n: int32) -> int32 { return " + body + "; error { return 0; } }", items);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
        EXPECT_EQ(typesOf(*a), expected) << body;
    }

    struct Case {
        const char* body;
        const char* section;
        const char* code;
        const char* expected;
    };
    const char* both = "(self a: n) + (self b: n)";
    const Case cases[] = {
        {both, "[e] case e of { A: { return 1; } B: { case e of { B y: { return 2; } B n: { [v] return v; } } } }", "", ""},
        {both, "[e] return case e of { A: { 1 } } else { 2 };", "", ""},
        {both, "[e] case e of { A: { return 1; } B: { fail e; } }", "", ""},
        {"self a: n", "[e] case e of { A: { return if e = A x { 1 } else { 2 }; } }", "", ""},
        {both, "[e] y := e; return 1;", "sema.errorTypes", "'e' can be a 'A' or a 'B' here"},
        {both, "[e] fail e;", "sema.errorTypes", "tell them apart with 'case e of"},
        {both, "[e] case e of { A, B: { fail e; } }", "sema.errorTypes", "can be"},
        {both, "[e] case e of { A: { return 1; } }", "sema.caseNotExhaustive", "(missing: B)"},
        {both, "[e] case e of { A: { fail e; } B: { fail e; } }", "sema.mixedFailure", "one message fails with one type"},
        {both, "[e] case e of { A x: { return 1; } } else { return 2; }", "sema.caseLabelNotType", "names a type"},
        {both, "[e] case e of { A: { [v] return if v = A x { 1 } else { 2 }; } B: { fail; } }", "", ""},
        {both, "[e] case e of { A, B: { [v] return 1; } }", "sema.invalidCaseBinding", "binds nothing"},
        {both, "[e] case e of { A: { return 1; } A, B: { return 2; } }", "sema.overlappingCaseLabels", "overlaps"},
        {both, "[e: A] return 1;", "sema.typeMismatch", "'A or B'"},
        {"self a: n", "[e] case e of { A: { return 1; } B: { return 2; } }", "sema.neverFailsWith", "never a 'B'"},
        {"(self slow: n) + (self lost: n)", "[e] case e of { Slow: { return 1; } } else { return 2; }", "", ""},
        {"(self slow: n) + (self lost: n)", "[e] case e of { Slow: { return 1; } Net: { [v] return 2; } }", "", ""},
        {"(self slow: n) + (self lost: n)", "[e] case e of { Slow: { return 1; } }", "sema.caseNotExhaustive", "Net"},
        {"(self slow: n) + (self lost: n)", "[e] case e of { Net: { return 1; } Slow: { return 1; } }", "sema.overlappingCaseLabels", "'Net' takes every"},
        {"(self slow: n) + (self lost: n)", "[e] case e of { A: { return 1; } } else { return 2; }", "sema.neverFailsWith", "never a 'A'"},
        {"(self slow: n) + (self a: n)", "[e] case e of { Slow: { return 1; } A: { return 2; } }", "", ""},
        {"(self slow: n) + (self lost: n) + (self a: n)", "[e] case e of { Slow: { return 1; } A: { return 2; } }", "sema.caseNotExhaustive", "Net"},
        {"(self slow: n) + (self lost: n) + (self a: n)", "[e] case e of { Net: { return 1; } Slow: { return 3; } A: { return 2; } }",
         "sema.overlappingCaseLabels", "'Net' takes every 'Slow' first"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;",
                             messages + "msg h: (n: int32) -> int32 { return " + c.body + "; error { " + c.section + " } }", items);
        if (*c.code == '\0') {
            EXPECT_EQ(a->diagnostics.errorCount(), 0u) << c.section << "\n" << a->text();
            continue;
        }
        EXPECT_TRUE(a->hasCode(c.code)) << c.section << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.section << "\n" << a->text();
    }
}

// P20-02: `@[fails: T]` on any message is a promise the body and the overrides are checked against.
// P20-03: a bare `fail;` in an `error` section passes on the failure being handled.
TEST(Semantic, DeclaredFailuresAndBareFail)
{
    struct Case {
        const char* items;
        const char* code;
        const char* expected;
    };
    const std::string shared = "enum A { x; } enum B { y; }\n"
                               "class Net { public { code: int32; } } class Slow inherits Net { }\n"
                               "class T { @[fails: A] msg a: (n: int32) -> int32 { if n = 0 { fail A x; } return n; }\n"
                               "msg b: (n: int32) -> int32 { if n = 0 { fail B y; } return n; } }\n";
    const Case cases[] = {
        // Declared: kept by the body and by overrides, handled by callers even if nothing fails yet.
        {"class C { @[fails: Net] msg m { fail Slow code: 1; } }", "", ""},
        {"class C { @[fails: Net] msg m { } } class D inherits C { @[override] msg m { fail Slow code: 1; } }", "", ""},
        {"class C { @[fails: int64] msg m: (n: int32) { fail n; } }", "", ""},
        {"class C { @[fails: A] msg m { fail B y; } }", "sema.declaredFailure", "is declared '@[fails: A]'"},
        {"class C { @[fails: A] msg m { } } class D inherits C { @[override] msg m { fail B y; } }", "sema.declaredFailure", "'C m', which it overrides"},
        {"class C { @[fails: Slow] msg m { } } class D inherits C { @[override] msg m { fail Net code: 1; } }", "sema.declaredFailure", "'D m' fails with 'Net'"},
        {"class C { @[fails: A] msg m { } msg go { self m; } }", "sema.unhandledFailure", "'m' can fail with 'A'"},
        {"class C { msg m { pre { check that: 1 > 2; error { fail; } } } } class D inherits C { @[override, fails: A] msg m { } }", "sema.declaredFailure",
         "the contract it takes over from 'C m'"},
        {"class C { @[fails: [array of: int32]] msg m { } }", "sema.invalidAttribute", "names the error type"},
        {"class C { @[fails: Nope] msg m { } }", "sema.unknownType", "Nope"},
        {"class C { @[fails: A] msg init { } }", "sema.unsupported", "'@[fails]'"},
        // Messages that call each other: the declaration is what's known.
        {"class C { msg p: (n: int32) { self q: n; if n = 0 { fail A x; } error { fail; } } msg q: (n: int32) { self p: n; error { fail; } } }",
         "sema.failureCycle", "or declare '@[fails: A]' on it"},
        {"class C { @[fails: A] msg p: (n: int32) { self q: n; if n = 0 { fail A x; } error { fail; } }\n"
         "@[fails: A] msg q: (n: int32) { self p: n; error { fail; } } }", "", ""},
        // Bare fail.
        {"class C { public { t: T; } msg m { t a: 1; error { fail; } } msg n { self m ifFailed { [e: A] return; }; } }", "", ""},
        {"class C { public { t: T; } msg m { t a: 1; t b: 1; error { [e] case e of { A: { fail; } B: { return; } } } }\n"
         "msg n { self m ifFailed { [e: A] return; }; } }", "", ""},
        {"class C { public { t: T; } msg m { t a: 1; t b: 1; error { fail; } } }", "sema.errorTypes", "a 'A' or a 'B' here"},
        {"class C { public { t: T; } msg m { t a: 1; t b: 1; error { [e] case e of { A: { return; } } else { fail; } } } }", "sema.errorTypes", "one message fails with one type"},
        {"class C { msg m { fail; } }", "sema.failValue", "'fail' needs the error value"},
        {"class C { public { t: T; } msg m { t a: 1 ifFailed { fail; }; } }", "sema.failValue", "'fail' needs the error value"},
        {"class C { public { t: T; } msg m { t a: 1; error { t b: 1 ifFailed { fail; }; } } }", "sema.failValue", "say which"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain("return 0;", "", shared + c.items);
        if (*c.code == '\0') {
            EXPECT_EQ(a->diagnostics.errorCount(), 0u) << c.items << "\n" << a->text();
            continue;
        }
        EXPECT_TRUE(a->hasCode(c.code)) << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.items << "\n" << a->text();
    }
    // The attribute lands on `main`.
    auto entry = analyzeMain("return 0;", "@[fails: A]", "enum A { x; }");
    EXPECT_TRUE(entry->hasCode("sema.entryCantFail")) << entry->text();
}

// D16 (P19-07): a send whose message has no result answers the instance it operates on.
TEST(Semantic, NoResultAnswersTheInstance)
{
    const char* items = "class C { public { n: int32; } @[static] msg hello { } msg go { }\n"
                        "@[async, static] msg later { } }\n"
                        "class D inherits C { msg up -> C { return super go; } }\n"
                        "enum Bad { oops; }\n"
                        "@[extern: \"C\"] msg abort;\n";
    const char* messages = "msg quiet { }\nmsg risky: (c: C) { fail Bad oops; }\n";
    auto good = analyzeMain("c: C;\nd: D;\na := c go;\nb := d go;\ncls := C hello;\nadd := { [x: int32] c go; };\nsame := add run: 1;\n"
                            "xs := [1];\nys := xs add: 2;\ninner := { return c go; };\nt := async C later;\nt wait;\nself quiet;\nreturn 0;",
                            messages, items);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    EXPECT_EQ(localNamed(*good, "a")->type->name, "C");
    EXPECT_EQ(localNamed(*good, "b")->type->name, "D");
    EXPECT_EQ(localNamed(*good, "cls")->type->name, "Class of: C");
    EXPECT_EQ(localNamed(*good, "same")->type, localNamed(*good, "add")->type);
    EXPECT_EQ(localNamed(*good, "ys")->type->name, "array of: int32");
    EXPECT_EQ(bob::sema::typeName(localNamed(*good, "inner")->type), "block { -> C }");
    EXPECT_EQ(localNamed(*good, "t")->type->name, "Task");

    // Only a send whose value is used answers; a statement stays as it was.
    size_t answering = 0;
    for (const auto& [id, send] : good->model.sends) {
        answering += send.answers != nullptr ? 1 : 0;
    }
    EXPECT_EQ(answering, 7u);

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"a := self quiet;\nreturn 0;", "sema.noInstance", "'quiet' has no result"},
        {"a := Console printLine: \"x\";\nreturn 0;", "sema.noInstance", "no instance to answer"},
        {"a := unsafe (self abort);\nreturn 0;", "sema.noInstance", "C function with no result"},
        {"c: C;\na: int32 := c go;\nreturn 0;", "sema.typeMismatch", "'C'"},
        {"xs := [1];\n(xs add: 2) add: 3;\nreturn 0;", "sema.notAssignable", "changes the container"},
        {"c: C;\no: C? := c;\na := o ifNil: { c go; } ifNotNil: { [v] return v; };\nreturn 0;", "sema.missingBlockValue", "return value"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, messages, items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

// D17 (P19-04b): a `case` expression's type, coverage and payload bindings.
TEST(Semantic, CaseExpressions)
{
    const char* items = "enum Color { red; green; blue; }\nenum Token { number: int64; open; }\n";
    auto good = analyzeMain("c := Color red;\nt := Token number: 3;\nw := case c of { Color red: { \"r\" } } else { \"other\" };\n"
                            "k := case t of { Token number: { [n] n }  Token open: { 0 } };\n"
                            "s := case c of { Color red, Color green: { 1 }  Color blue: { 2 } };\nreturn 0;",
                            "", items);
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    EXPECT_EQ(localNamed(*good, "w")->type->name, "string");
    EXPECT_EQ(localNamed(*good, "k")->type->name, "int64");

    struct Case {
        const char* body;
        const char* code;
        const char* expected;
    };
    const Case cases[] = {
        {"c := Color red;\nx := case c of { Color red: { 1 } };\nreturn 0;", "sema.caseNotExhaustive", "missing: green, blue"},
        {"n := 1;\nx := case n of { 0: { 1 } };\nreturn 0;", "sema.caseNotExhaustive", "needs an 'else'"},
        {"c := Color red;\nx := case c of { Color red: { 1 } } else { \"a\" };\nreturn 0;", "sema.typeMismatch", "no common type"},
        {"c := Color red;\nx := case c of { Color red: { [v] 1 } } else { 2 };\nreturn 0;", "sema.invalidCaseBinding", "doesn't bind"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", items);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
    }
}

TEST(Semantic, CFunctionsRunWithRun)
{
    auto good = analyzeMain("one: cFunction { int32 -> int32 } := { [x] return x * 2; };\n"
                            "two: cFunction { int32, int32 -> int32 } := { [a, b] return a + b; };\n"
                            "return unsafe ((one run: 3) + (two run: [1, 2]));");
    EXPECT_EQ(good->diagnostics.errorCount(), 0u) << good->text();
    auto old = analyzeMain("one: cFunction { int32 -> int32 } := { [x] return x * 2; };\nreturn unsafe (one value: 3);");
    EXPECT_TRUE(old->hasCode("sema.blockValue")) << old->text();
    EXPECT_NE(old->text().find("a C function runs with"), std::string::npos) << old->text();
}

// Step 3 on: generic classes in the types of messages, fields and constants.
TEST(Semantic, GenericClassesInDeclarations)
{
    // A message's types are read once the classes they name can be made.
    auto messages = analyzeMain("r: Ring of: [int32, SIZE]; return (p cap: r) - 4;", "", "@[constant] SIZE := 4;\n"
                                "generic [T: type, size: int32] { class Ring { private { a: array of: T? by: [0 to: size - 1]; } msg cap -> int32 { return size; } } }\n"
                                "msg cap: (r: Ring of: [int32, SIZE]) -> int32 { return r cap; }");
    EXPECT_EQ(messages->diagnostics.errorCount(), 0u) << messages->text();
    // An implemented protocol may be a filled-in one.
    auto implements = analyzeMain("s: Source of: int32 := (Three n: 3); return 0;", "", "generic [T: type] { @[protocol] class Source { msg next -> T?; } }\n"
                                  "@[protocol] class Named { msg label -> string; }\n"
                                  "class Three implements Source of: int32, Named { public { n: int32; } msg next -> int32? { return n; } msg label -> string { return \"3\"; } }");
    EXPECT_EQ(implements->diagnostics.errorCount(), 0u) << implements->text();

    auto spaced = analyzeMain("return 0;", "", "namespace n { generic [T: type] { class Box { } } }");
    EXPECT_EQ(spaced->diagnostics.errorCount(), 1u) << spaced->text();
    EXPECT_TRUE(spaced->hasCode("sema.invalidNamespace")) << spaced->text();

    // `of:` with a list on something that isn't generic.
    auto unknown = analyzeMain("a: Nothing of: [int32, 64]; return 0;");
    EXPECT_TRUE(unknown->hasCode("sema.expectedType")) << unknown->text();
}

// Step 8: `extends array of: T`, with the blanks from the receiver.
TEST(Semantic, GenericExtensions)
{
    struct Case {
        const char* items;
        const char* body;
        const char* code;
        const char* expected;   // the only error
    };
    const std::string foo = "msg foo -> int32 { return 1; } } }";
    const Case cases[] = {
        {"record Packet { x: int32; } generic [T: type] { requires T { msg rank -> int32; } extends array of: T { msg largest -> T? { return nil; } } }",
         "a := [Packet x: 1]; b := a largest; c := a largest;", "sema.genericRequirement", "'largest' needs 'rank', and 'Packet' doesn't have it"},
        {"generic [T: type, R: type] { extends array of: T { msg foo { } } }", "a := [1]; a foo;", "sema.genericArguments", "nothing can fill in 'R' when 'foo' is sent"},
        {"generic [T: type] { extends T { msg foo { } } }", "", "sema.cannotExtend", "'T' can be any type"},
        {"generic [T: type] { extends int32 { msg foo { } } }", "", "sema.cannotExtend", "one for another type goes outside the block"},
        {"@[alias] type Nums := array of: int32; extends Nums { msg foo { } }", "", "sema.cannotExtend", "in a generic block: 'generic [T: type] { extends array of: T"},
        {"generic [T: type] { extends array of: T { msg count -> int64 { return 1; } } }", "", "sema.extensionClash", "'array of: T' already understands 'count'"},
        {"generic [T: type] { extends array of: T { msg foo { } } } generic [E: type] { extends array of: E { msg foo { } } }", "a := [1]; a foo;", "sema.redeclared",
         "'array of: E' already has 'foo' from another generic block"},
        {"generic [T: type] { extends array of: T { msg wrap -> int64 { return ([self]) wrap; } } }", "a := [1]; a wrap;", "sema.genericTooDeep",
         "'wrap' never stops needing more types"},
        {"generic [T: type] { extends array of: T { msg foo { (self at: 0) bar; } } }", "a := [1]; a foo;", "sema.notRequired",
         "if this extension needs it, list it in 'requires T"},
        {"generic [T: type] { class V { public { v: T?; } } class S inherits V of: T { msg foo { } } extends V { msg foo { } } }", "", "sema.extensionClash",
         "'S of: T' has a 'foo' of its own"},
        {"generic [T: type] { class V { public { v: T?; } } class S inherits V of: T { } extends array of: T { msg s -> S of: T { r: S of: T; return r; } } }",
         "v: V of: int32; a := [1]; a s;", "sema.unsupported", "name it in the program too, as in '@[alias] type Name := S of: int32;'"},
        {"generic [T: type] { extends array of: T { msg foo { } @[noalloc] msg slow -> array of: T { r: array of: T; for e in self { r add: e; } return r; } } }",
         "a := [1]; a foo;", "sema.noalloc.allocates", "'array of: int32' can't have 'foo': 'slow' is @[noalloc] but may allocate"},
        {"generic [T: type] { extends array of: T { msg foo { } } }", "a := [\"x\"]; a foo; a bar;", "sema.unknownMessage", "'array of: string' doesn't understand 'bar'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(std::string(c.body) + " return 0;", "", c.items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.items << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.expected << "\n" << a->text();
    }

    // One copy for each type, whoever sends it; none for a type nothing is sent to.
    auto a = analyzeMain("a := [1]; b := a second; c := [2] second; d := [\"x\"] second; e := [1.5]; return 0;", "",
                         "generic [T: type] { extends array of: T { msg second -> T? { return nil; } } }");
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(a->model.genericCopies.size(), 2u);
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "b")->type), "int32?");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "d")->type), "string?");
    // The name of the alias that avoids the limit above.
    auto named = analyzeMain("v: V of: int32; a := [1]; a s; return 0;", "",
                             "generic [T: type] { class V { public { v: T?; } } class S inherits V of: T { } extends array of: T { msg s -> S of: T { r: S of: T; return r; } } }\n"
                             "@[alias] type Name := S of: int32;");
    EXPECT_EQ(named->diagnostics.errorCount(), 0u) << named->text();
}

// Brackets after `of:` are a list with one item for each blank; a tuple says so.
TEST(Semantic, GenericListsAndTuples)
{
    const char* const items = "generic [T: type] { class Delegate { public { last: T?; } } }\ngeneric [K: type, V: type] { class Cache { public { k: K?; v: V?; } } }";
    auto fine = analyzeMain("a: Delegate of: tuple [x: int32, y: string]; b: Cache of: [tuple [int32, int32], block { int32 -> bool }]; c: Cache of: [K: int32, V: string]; "
                            "d: Delegate of: [T: int32]; e: Delegate of: int32 := d; f: Delegate of: block { int32 }; return 0;", "", items);
    EXPECT_EQ(fine->diagnostics.errorCount(), 0u) << fine->text();
    for (const char* name : {"Delegate of: tuple [x: int32, y: string]", "Cache of: [tuple [int32, int32], block { int32 -> bool }]", "Delegate of: block { int32 }"}) {
        EXPECT_NE(fine->model.classNamed(name), nullptr) << name;
    }

    struct Case {
        const char* body;
        const char* expected;
    };
    const Case cases[] = {
        {"a: Delegate of: [sender: string, at: int32]; return 0;",
         "'Delegate' has one blank; to fill it with a tuple, write 'tuple [sender: string, at: int32]' [sema.genericArguments]"},
        {"a: Delegate of: [int32, string]; return 0;", "'Delegate' has one blank; to fill it with a tuple, write 'tuple [int32, string]' [sema.genericArguments]"},
        {"a: Delegate of: [x: int32]; return 0;", "'Delegate' has one blank; to fill it with a tuple, write 'tuple [x: int32]' [sema.genericArguments]"},
        {"a: Cache of: tuple [int32, string]; return 0;", "'Cache' has 2 blanks to fill in (K, V), and this gives 1; write 'Cache of: [K, V]' [sema.genericArguments]"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(c.body, "", items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.body << "\n" << a->text();
        const auto& fixes = a->diagnostics.diagnostics().front().fixIts;
        ASSERT_EQ(fixes.size(), std::string(c.body).rfind("a: Cache", 0) == 0 ? 0u : 1u) << c.body;
        if (!fixes.empty()) {
            EXPECT_EQ(fixes.front().replacement, "tuple ");
            EXPECT_EQ(fixes.front().range.begin, a->source.find("of: [", a->source.find("a: Delegate")) + 4);
        }
    }

    // Printed as they're written, with brackets only around a type message.
    const std::pair<const char*, const char*> printed[] = {
        {"block { int32 -> bool }", "block { int32 -> bool }"},
        {"block { int32 }?", "block { int32 }?"},
        {"array of: block { int32 }", "array of: block { int32 }"},
        {"array of: [array of: tuple [int32, string]]", "array of: [array of: tuple [int32, string]]"},
        {"hashtable keys: tuple [a: int32, b: string] values: int32", "hashtable keys: tuple [a: int32, b: string] values: int32"},
        {"tuple [int32, block { }]?", "tuple [int32, block { }]?"},
        {"[array of: int32]?", "[array of: int32]?"},
        {"cFunction { int32 -> int32 }?", "cFunction { int32 -> int32 }?"},
        {"block { @[noalloc] block { uint8 } }", "block { @[noalloc] block { uint8 } }"},
    };
    for (const auto& [written, name] : printed) {
        auto a = analyzeMain("return 0;", std::string("msg take: (value: ") + written + ") { x := value; }");
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << written << "\n" << a->text();
        ASSERT_NE(localNamed(*a, "value"), nullptr);
        EXPECT_EQ(bob::sema::typeName(localNamed(*a, "value")->type), name);
    }
}

// GN9: in a generic block a blank's name means the blank, and nothing else.
TEST(Semantic, GenericBlankNames)
{
    // A blank can't have a type's name: one error, at the name.
    for (const char* name : {"int32", "real64", "string", "bool", "char", "array", "dictionary", "hashtable", "set", "slice", "pointer", "Task", "Class", "File",
                             "IoError", "FileMode", "Semaphore", "Point", "Mode", "Shape", "Meters", "Short", "Other", "Box", "Pair", "Kind"}) {
        for (const char* kind : {"type", "int64"}) {
            const std::string blank = name;
            auto a = analyzeMain("return 0;", "",
                                 "record Point { x: int32; } enum Mode { a; } class Shape { } type Meters := int32; @[alias] type Short := int32; generic [U: type] { class Other { } }\n"
                                 "generic [" + blank + ": " + kind + "] { requires " + blank + " { msg go; } class Box { public { v: " + blank + "?; } msg f { x: " + blank +
                                     "; x nope; } } record Pair { n: int32; } enum Kind { a; } }\n@[alias] type Use := Box of: string;");
            EXPECT_EQ(a->diagnostics.errorCount(), 1u) << name << "\n" << a->text();
            EXPECT_NE(a->text().find("'" + blank + "' is already a type; choose another name for the blank, such as 'T'"), std::string::npos) << a->text();
        }
    }
    auto named = analyzeMain("return 0;", "", "record T { n: int32; } generic [T: type] { class Box { } }");
    EXPECT_NE(named->text().find("'T' is already a type; choose another name for the blank, such as 'Item' [sema.invalidBlankName]"), std::string::npos) << named->text();
    // Names that only look like it, a type in a namespace, and another block's blank.
    auto fine = analyzeMain("b: Box of: [int32, 4]; return b f - b f;", "",
                            "namespace n { class Item { } } generic [T: type] { class Other { public { v: T?; } } }\n"
                            "generic [Item: type, size: int32] { class Box { public { v: Item?; n: Other of: Item; } msg f -> int32 { return size; } } }");
    EXPECT_EQ(fine->diagnostics.errorCount(), 0u) << fine->text();

    struct Case {
        const char* items;
        const char* name;
        size_t count;
    };
    const Case cases[] = {
        {"class C { public { size: int32; } }", "size", 1},
        {"class C { private { size: int32 := 1; } }", "size", 1},
        {"class C { readable { T: int32; } }", "T", 1},
        {"record R { size: int32; x: T; }", "size", 1},
        {"enum E { size: T; no; }", "size", 1},
        {"class C { msg size -> int32 { return 1; } }", "size", 1},
        {"class C { msg size: (n: int32) { } }", "size", 1},
        {"class C { msg at: (i: int32) size: (n: int32) { } }", "size", 1},
        {"class C { msg T { } }", "T", 1},
        {"class C { @[static] msg size -> int32 { return 1; } }", "size", 1},
        {"extends array of: T { msg size -> int32 { return 1; } }", "size", 1},
        {"class C { msg f: (size: int32) { } }", "size", 1},
        {"class C { msg f: (T: int32) { } }", "T", 1},
        {"class C { msg size: (size: int32) { } }", "size", 2},
        {"class C { msg f { size: int32 := 1; } }", "size", 1},
        {"class C { msg f { T := 1; T := 2; } }", "T", 1},
        {"class C { msg f { size := 1; } msg g { size := 1; } }", "size", 2},
        {"class C { msg f { [size, b] := [1, 2]; } }", "size", 1},
        {"class C { msg f { for size in [1, 2] { } } }", "size", 1},
        {"class C { msg f { for T in [1, 2] { } } }", "T", 1},
        {"class C { msg f { b := { [size: int32] return size; }; } }", "size", 1},
        {"class C { msg f { b := { [T: int32] return 1; }; } }", "T", 1},
        {"class C { msg f { if true { while false { size: int32 := 1; } } } }", "size", 1},
        {"requires T { msg size -> int32; } class C { }", "size", 1},
        {"requires T { msg at: (i: int32) size: (n: int32); } class C { }", "size", 1},
        {"requires T { msg f: (size: int32); } class C { }", "size", 1},
    };
    for (const Case& c : cases) {
        const std::string expected = "'" + std::string(c.name) + "' is a blank of this generic block; choose another name [";
        auto a = analyzeMain("return 0;", "", "generic [T: type, size: int32] { " + std::string(c.items) + " }");
        EXPECT_EQ(a->diagnostics.errorCount(), c.count) << c.items << "\n" << a->text();
        EXPECT_NE(a->text().find(expected), std::string::npos) << c.items << "\n" << a->text();
    }
    // Sending another type's message is fine, and so are the parts of a tuple and naming blanks in `of:`.
    auto sends = analyzeMain("r: Reader of: [T: int32, size: 4]; return r f - 4;", "",
                             "class Buffer { msg at: (i: int32) size: (n: int32) -> int32 { return i + n; } msg size -> int32 { return 0; } }\n"
                             "generic [T: type, size: int32] { class Reader { msg f -> int32 { b: Buffer; t: tuple [size: int32, n: int32] := [size: 1, n: 2];\n"
                             "    return (b at: 0 size: size) + b size + t.size - 1; } } }");
    EXPECT_EQ(sends->diagnostics.errorCount(), 0u) << sends->text();
}

// `requires` can't ask for a message that changes its receiver, and says so for bob's own too.
TEST(Semantic, GenericRequirementsThatChangeTheReceiver)
{
    const std::pair<const char*, const char*> cases[] = {
        {"generic [T: type] { requires T { msg incr; } class A { } }\n@[alias] type X := A of: int32;",
         "'A' needs 'incr', and the one 'int32' has changes its receiver, which 'requires' can't ask for [sema.genericRequirement]"},
        {"generic [T: type] { requires T { msg add: (v: int32); } class A { } }\n@[alias] type X := A of: [array of: int32];",
         "'A' needs 'add:', and the one 'array of: int32' has changes its receiver, which 'requires' can't ask for [sema.genericRequirement]"},
        {"generic [T: type] { requires T { msg incr; } class A { } }\n@[alias] type X := A of: string;", "'A' needs 'incr', and 'string' doesn't have it [sema.genericRequirement]"},
    };
    for (const auto& [items, expected] : cases) {
        auto a = analyzeMain("return 0;", "", items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << a->text();
        EXPECT_NE(a->text().find(expected), std::string::npos) << expected << "\n" << a->text();
    }
}

// GN13: a record's field meets a requirement for a message with its name, no arguments and its type, for reading.
TEST(Semantic, GenericRequirementsMetByFields)
{
    const std::string a = "generic [T: type] { requires T { msg start -> int32; } class A { msg of: (v: T) -> int32 { return v start; } } }\n";
    const std::string span = "generic [T: type] { record S { start: T; end: T; } }\n";
    const std::string run = "record R { start: int32; }\n";
    const std::pair<const char*, std::string> fits[] = {
        {"x: A of: R; r := R start: 1; return x of: r;", a + run},
        {"x: A of: Wide; return 0;", a + run + "record Wide inherits R { more: int32; }"},
        {"x: A of: [S of: int32]; return 0;", a + span},
        // The extension's message is the only one there.
        {"x: A of: P; return 0;", a + "record P { s: int32; } extends P { msg start -> int32 { return s; } }"},
        // Without a type, any field will do.
        {"x: B of: R; return 0;", run + "generic [T: type] { requires T { msg start; } class B { msg of: (v: T) { v start; } } }"},
        {"x: B of: [R, int32]; return 0;", run + "generic [T: type, V: type] { requires T { msg start -> V; } class B { msg of: (v: T) -> V { return v start; } } }"},
        {"l := [R start: 1]; return l firstStart;", run + "generic [T: type] { requires T { msg start -> int32; } extends array of: T { msg firstStart -> int32 { return (self at: 0) start; } } }"},
    };
    for (const auto& [body, items] : fits) {
        auto e = analyzeMain(body, "", items);
        EXPECT_EQ(e->diagnostics.errorCount(), 0u) << body << "\n" << e->text();
    }

    struct Case {
        const char* body;
        std::string items;
        const char* expected;   // the only error
    };
    const Case cases[] = {
        {"x: A of: R; return 0;", a + "record R { from: int32; }", "'A' needs 'start', and 'R' doesn't have it [sema.genericRequirement]"},
        {"x: A of: R; return 0;", a + "record R { start: int64; }", "'A' needs 'start -> int32', and 'R' answers 'int64' [sema.genericRequirement]"},
        {"x: A of: [S of: int64]; return 0;", a + span, "'A' needs 'start -> int32', and 'S of: int64' answers 'int64' [sema.genericRequirement]"},
        {"x: A of: R?; return 0;", a + run, "'A' needs 'start', and 'R?' doesn't have it [sema.genericRequirement]"},
        {"x: A of: [pointer to: R]; return 0;", a + run, "'A' needs 'start', and 'pointer to: R' doesn't have it [sema.genericRequirement]"},
        // Only messages without arguments.
        {"x: B of: R; return 0;", run + "generic [T: type] { requires T { msg start: (n: int32); } class B { } }", "'B' needs 'start:', and 'R' doesn't have it [sema.genericRequirement]"},
        {"x: B of: R; return 0;", run + "generic [T: type] { requires T { msg start := (n: int32); } class B { } }", "'B' needs 'start:=', and 'R' doesn't have it [sema.genericRequirement]"},
        // A union's fields are read in unsafe code only, and the block has none.
        {"x: A of: U; return 0;", a + "@[union] record U { start: int32; other: real32; }",
         "'A' needs 'start', and 'U' is a @[union], whose fields are only read in 'unsafe' code [sema.genericRequirement]"},
        // Everywhere else it's still `r.start`: outside a block, and in one for a record it names.
        {"r := R start: 1; return r start;", run, "'R' doesn't understand 'start' [sema.unknownMessage]"},
        {"x: B of: int32; return 0;", run + "generic [T: type] { class B { public { t: T; } msg of: (r: R) -> int32 { return r start; } } }", "'R' doesn't understand 'start' [sema.unknownMessage]"},
        // Reading only.
        {"x: B of: R; return 0;", run + "generic [T: type] { requires T { msg start -> int32; } class B { msg of: (v: T) { w := v; w start := 4; } } }",
         "'T' can be any type, and not every type has 'start:='"},
        {"x: B of: R; return 0;", run + "generic [T: type] { requires T { msg start -> int32; } class B { msg of: (v: T) { w := v; w start incr; } } }", "'start' answers a copy"},
        {"x: B of: R; return 0;", run + "generic [T: type] { requires T { msg start -> int32; } class B { msg of: (v: T) -> int32 { return v.start; } } }", "'.start' needs a record"},
    };
    for (const Case& c : cases) {
        auto e = analyzeMain(c.body, "", c.items);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.body << "\n" << c.items << "\n" << e->text();
        EXPECT_NE(e->text().find(c.expected), std::string::npos) << c.expected << "\n" << e->text();
    }
}

// GN11: `requires M: View { … }`.
TEST(Semantic, GenericRequiresAClass)
{
    const std::string view = "class View { public { width: int32; } private { secret: int32; msg hidden { } } msg draw { } msg text: (n: int32) { } @[static] msg make -> int32 { return 1; } }\n"
                             "class Label inherits View { public { text: string; } }\nclass Dog { public { text: string; } }\n";
    const auto rows = [](const std::string& code) { return "generic [M: type] { requires M: View { msg text -> string; } class Rows { " + code + " } }\n"; };
    const std::string plain = rows("msg of: (m: M) -> string { m draw; return m text; }");
    const std::pair<const char*, std::string> fits[] = {
        {"r: Rows of: Label; l := Label text: \"a\"; r of: l; return 0;", view + plain},
        // The block before the class, an alias of it, and an abstract one.
        {"r: Rows of: Label; return 0;", plain + view},
        {"r: Rows of: Label; return 0;", view + "@[alias] type Seen := View;\ngeneric [M: type] { requires M: Seen { msg text -> string; } class Rows { msg of: (m: M) -> View { return m; } } }"},
        {"r: Rows of: Mid; return 0;", rows("msg of: (m: M) -> int32 { return m deep; }") + "class View { msg deep -> int32; } class Mid inherits View { public { text: string; } msg deep -> int32 { return 1; } }"},
        // What View has already is no more than that, so a View will do.
        {"r: Rows of: View; return 0;", view + "generic [M: type] { requires M: View { msg draw; msg width -> int32; msg = (o: M) -> bool; } class Rows { msg of: (m: M) -> int32 { m draw; if m = m { } return m width; } } }"},
        {"o: Outer of: Label; return 0;", view + plain + "generic [E: type] { requires E: Label { msg draw; } class Outer { private { r: Rows of: E; } } }"},
        // Two blocks' blanks of one name are two types.
        {"a: Rows of: Label; b: Others of: Label; return 0;", view + plain + "generic [M: type] { requires M: View { msg text -> string; } class Others { private { r: Rows of: M; } msg of: (m: M) { r of: m; } } }"},
    };
    for (const auto& [body, items] : fits) {
        auto e = analyzeMain(body, "", items);
        EXPECT_EQ(e->diagnostics.errorCount(), 0u) << body << "\n" << items << "\n" << e->text();
    }

    struct Case {
        const char* body;
        std::string items;
        const char* expected;   // the only error
    };
    const Case cases[] = {
        // What fills it in.
        {"r: Rows of: Dog; return 0;", view + plain, "'Rows' needs a 'View', or a class that inherits it, and 'Dog' isn't one [sema.genericRequirement]"},
        {"r: Rows of: int32; return 0;", view + plain, "'Rows' needs a 'View', or a class that inherits it, and 'int32' isn't one [sema.genericRequirement]"},
        {"r: Rows of: Label?; return 0;", view + plain, "'Rows' needs a 'View', or a class that inherits it, and 'Label?' isn't one [sema.genericRequirement]"},
        {"r: Rows of: View; return 0;", view + plain, "'Rows' needs 'text', and 'View' doesn't have it [sema.genericRequirement]"},
        {"r: Rows of: Odd; return 0;", view + plain + "class Odd inherits View { public { text: int32; } }", "'Rows' needs 'text -> string', and 'Odd' answers 'int32' [sema.genericRequirement]"},
        {"return 0;", view + plain + "generic [E: type] { class Outer { private { r: Rows of: E; } } }",
         "'Rows' needs a 'View', or a class that inherits it, and 'E' may not be one; write 'requires E: View { … }' too [sema.genericRequirement]"},
        {"return 0;", view + plain + "generic [E: type] { requires E: View { msg draw; } class Outer { private { r: Rows of: E; } } }",
         "'Rows' needs 'text', and 'E' may not have it; list it in 'requires E: View { … }' too [sema.genericRequirement]"},
        // What the block may do.
        {"return 0;", view + rows("msg of: (m: M) { m bark; }"), "'M' doesn't understand 'bark'"},
        {"return 0;", view + rows("msg of: (m: M) { m hidden; }"), "'hidden' is a private message of 'View'"},
        {"return 0;", view + rows("msg of: (m: M) -> int32 { return m secret; }"), "'secret' is a private field of 'View'"},
        {"return 0;", view + rows("msg of: (v: View) -> M { return v; }"), "'View' as 'M'"},
        {"return 0;", view + rows("msg of: (l: Label) -> M { return l; }"), "'Label' as 'M'"},
        {"return 0;", view + rows("msg of -> M { m: M; return m; }"), "'M' can be any class that inherits 'View'"},
        {"return 0;", view + rows("private { m: M; }"), "'M' can be any class that inherits 'View'"},
        {"return 0;", view + rows("msg of -> M { return M width: 3; }"), "'M' can be any class that inherits 'View', so it takes no messages itself; only its values do [sema.notRequired]"},
        {"return 0;", view + rows("msg of -> int32 { return M make; }"), "so it takes no messages itself; only its values do [sema.notRequired]"},
        {"return 0;", view + "generic [M: type] { requires M: View { msg text -> string; } class Rows inherits M { } }", "a class can only inherit another class, not 'M' [sema.invalidBase]"},
        // The declaration.
        {"return 0;", view + "generic [M: type] { requires M: View; class Rows { } }",
         "'requires M: View' lists no messages, so 'M' would do no more than a plain 'View'; take a 'View' instead of a blank [sema.invalidRequirement]"},
        {"return 0;", view + "generic [M: type] { requires M: View { } class Rows { } }",
         "'requires M: View' lists no messages, so 'M' would do no more than a plain 'View'; take a 'View' instead of a blank [sema.invalidRequirement]"},
        {"return 0;", view + "generic [M: type] { requires M: View { msg text -> string { return \"\"; } } class Rows { } }", "end this one with ';' [sema.invalidRequirement]"},
        {"return 0;", "generic [M: type] { requires M: Nope { msg f; } class Rows { } }", "unknown type 'Nope' [sema.unknownType]"},
        {"return 0;", "@[protocol] class P { msg g; } generic [M: type] { requires M: P { msg f; } class Rows { } }", "a protocol in 'requires' isn't supported yet"},
        {"return 0;", "record P { a: int32; } generic [M: type] { requires M: P { msg f; } class Rows { } }", "a record in 'requires' isn't supported yet"},
        {"return 0;", "generic [T: type] { class P { } } generic [M: type] { requires M: P of: int32 { msg f; } class Rows { } }", "a generic class in 'requires' isn't supported yet"},
        {"return 0;", "generic [T: type] { class P { } } generic [M: type] { requires M: P { msg f; } class Rows { } }", "a generic class in 'requires' isn't supported yet"},
        {"return 0;", "generic [T: type] { class P { } } @[alias] type Q := P of: int32; generic [M: type] { requires M: Q { msg f; } class Rows { } }", "a generic class in 'requires' isn't supported yet"},
        {"return 0;", "generic [M: type] { class P { } requires M: P { msg f; } class Rows { } }", "a generic class in 'requires' isn't supported yet"},
        {"return 0;", "generic [M: type, N: type] { requires M: N { msg f; } class Rows { } }", "a blank in 'requires' isn't supported yet"},
        {"return 0;", "generic [M: type] { requires M: int32 { msg f; } class Rows { } }", "'requires M: …' names a class, and 'int32' isn't one [sema.invalidRequirement]"},
        {"return 0;", view + "generic [M: type] { requires M: View? { msg f; } class Rows { } }", "'requires M: …' names a class, and 'View?' isn't one [sema.invalidRequirement]"},
        {"return 0;", view + "generic [size: int32] { requires size: View { msg f; } class Rows { } }", "'size' is a value"},
        // No subclass could have it.
        {"return 0;", view + "generic [M: type] { requires M: View { msg draw -> int32; } class Rows { } }",
         "no class that inherits 'View' fits: 'requires' lists 'draw -> int32', and 'View' answers 'View' [sema.invalidRequirement]"},
        // Bob's own words for what's always or never true look at every class that could be an 'M'.
        {"return 0;", view + rows("msg of: (m: M) -> bool { return m supports: View; }"), "this is always true: every 'M' is a 'View' [sema.alwaysSupports]"},
        {"return 0;", view + rows("msg of: (m: M) -> bool { return m supports: Dog; }"), "this is always false: no 'View' is a 'Dog' [sema.neverSupports]"},
        // A class it can be filled in with may need more to be constructed.
        {"return 0;", view + "class Odd inherits View { public { peer: block { int32 }; } }\n" + rows("msg of -> M { c: Class of: M := M; return c width: 3; }"),
         "it can be 'Odd', and 'width:' doesn't give 'peer'"},
    };
    for (const Case& c : cases) {
        auto e = analyzeMain(c.body, "", c.items);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.body << "\n" << c.items << "\n" << e->text();
        EXPECT_NE(e->text().find(c.expected), std::string::npos) << c.expected << "\n" << e->text();
    }
}

// GN10: every type that can be a key has `hash`, and nothing else does.
TEST(Semantic, KeysHaveAHash)
{
    const std::string items = "enum Color { red; green; }\nenum Token { open; number: int64; word: string?; }\nenum Blocky { none; run: block { -> int32 }; }\nenum Odd { hash; other: int32; }\n"
                              "type Meters := int32;\ntype Id := uint64;\ntype Flag := bool;\ntype Letter := char;\ntype Percent := 0 to: 100;\nrecord Span { start: int32; }\n"
                              "class Conn { }\nclass Own { msg hash -> int32 { return 1; } }\nrecord Named { hash: int32; }\n";
    for (const char* type : {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "bool", "char", "string", "ThreadId", "Color", "Token", "Odd", "Meters", "Id",
                             "Flag", "Letter", "Percent", "Duration", "tuple [int32, string]", "tuple [a: Color, b: tuple [real64, Conn]]"}) {
        const std::string name = type;
        auto a = analyzeMain("return 0;", "", items + "msg of: (v: " + name + ") -> uint64 { h := v hash; s: set of: " + name + " := [v]; t: hashtable keys: " + name + " values: int32; return h; }");
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << type << "\n" << a->text();
        ASSERT_NE(localNamed(*a, "h"), nullptr) << type;
        EXPECT_EQ(localNamed(*a, "h")->type->name, "uint64") << type;
        // What the compiler gives a type can't be replaced.
        if (name.find("tuple") == std::string::npos) {
            auto replaced = analyzeMain("return 0;", "", items + "extends " + name + " { msg hash -> uint64 { return 1; } }");
            EXPECT_EQ(replaced->diagnostics.errorCount(), 1u) << type << "\n" << replaced->text();
        }
    }
    for (const char* type : {"real64", "Span", "Conn", "Blocky", "int32?", "array of: int32", "tuple [int32, Span]", "tuple [Blocky, int32]"}) {
        auto a = analyzeMain("return 0;", "", items + "msg of: (v: " + type + ") { h := v hash; }");
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << type << "\n" << a->text();
    }
    // A class's or a record's own is an ordinary message, and doesn't make it a key.
    auto own = analyzeMain("o: Own; n := o hash; return n;", "", items + "extends Span { msg hash -> uint64 { return start hash; } }");
    EXPECT_EQ(own->diagnostics.errorCount(), 0u) << own->text();
    for (const char* type : {"Own", "Span", "Named"}) {
        auto a = analyzeMain(std::string("s: set of: ") + type + "; return 0;", "", items + "extends Span { msg hash -> uint64 { return start hash; } }");
        EXPECT_TRUE(a->hasCode("sema.invalidKeyType")) << type << "\n" << a->text();
    }
    auto clash = analyzeMain("return 0;", "", "enum Clash { none; hash: int32; }");
    EXPECT_TRUE(clash->hasCode("sema.memberNameClash")) << clash->text();
}

// GN10: a blank is a key when `requires` lists `=` and `hash`.
TEST(Semantic, GenericKeys)
{
    const std::string both = "requires K { msg = (other: K) -> bool; msg hash -> uint64; } ";
    const auto block = [](const std::string& needs, const std::string& code) { return "generic [K: type] { " + needs + code + " }\n"; };
    const std::string cacheCode = "class Cache { private { known: hashtable keys: K values: int32; seen: set of: K; }\n"
                                  "msg add: (k: K) -> bool { known at: k put: 1; seen add: k; l := [k]; return (seen includes: k) and (known includesKey: k) and (l includes: k) and k = k and k hash = k hash; } }";
    const std::string cache = block(both, cacheCode);
    const std::string items = "enum Color { red; green; }\nenum Token { open; word: string; }\nclass Conn { msg hash -> uint64 { return 1; } }\nclass Plain { }\n"
                              "record Span { hash: uint64; }\nrecord Bare { a: int32; }\nextends real64 { msg hash -> uint64 { return 1; } }\ntype Id := uint64;\n";
    const std::pair<const char*, std::string> fits[] = {
        {"a: Cache of: string; b: Cache of: Color; c: Cache of: Token; d: Cache of: tuple [int32, string]; e: Cache of: Id; f: Cache of: ThreadId; g: Cache of: char; h: Cache of: bool; i: Cache of: uint8; "
         "if (a add: \"x\") { return 0; } return 1;",
         cache + items},
        {"b: Box of: int32; return 0;", block(both, "class Box { private { s: set of: tuple [K, int32]; } msg of: (k: K) -> uint64 { pair: tuple [K, int32] := [k, 1]; s add: pair; return pair hash; } }")},
        // Another generic's blank, and in extensions.
        {"o: Outer of: string; return 0;", cache + "generic [E: type] { requires E { msg hash -> uint64; msg = (o: E) -> bool; } class Outer { private { c: Cache of: E; } } }"},
        {"d := [1, 2, 1] distinct; return d;", block(both, "extends array of: K { msg distinct -> int32 { s: set of: K; for each in self { s add: each; } return s count asInt32; } }")},
        {"h: hashtable keys: string values: int32; s: set of: int32; return h size + s size;",
         "generic [K: type, V: type] { " + both + "extends hashtable keys: K values: V { msg size -> int32 { return self count asInt32; } } }\n" +
             block(both, "extends set of: K { msg size -> int32 { return self count asInt32; } }")},
        // Asking for `hash` alone says nothing about keys.
        {"a: A of: Conn; b: A of: Span; return 0;", block("requires K { msg hash -> uint64; }", "class A { msg of: (k: K) -> uint64 { return k hash; } }") + items},
    };
    for (const auto& [body, code] : fits) {
        auto a = analyzeMain(body, "", code);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
    }

    struct Case {
        const char* body;
        std::string items;
        const char* expected;
    };
    const Case cases[] = {
        {"return 0;", block("", "class A { private { s: set of: K; } }"),
         "'K' can be a key only if 'requires K { … }' lists 'msg = (other: K) -> bool;' and 'msg hash -> uint64;' [sema.invalidKeyType]"},
        {"return 0;", block("requires K { msg hash -> uint64; } ", "class A { private { s: set of: K; } }"),
         "'K' can be a key only if 'requires K { … }' lists 'msg = (other: K) -> bool;' [sema.invalidKeyType]"},
        {"return 0;", block("requires K { msg = (other: K) -> bool; } ", "class A { private { s: hashtable keys: K values: int32; } }"),
         "'K' can be a key only if 'requires K { … }' lists 'msg hash -> uint64;' [sema.invalidKeyType]"},
        {"return 0;", block("requires K { msg = (other: K) -> bool; msg hash -> int32; } ", "class A { private { s: set of: K; } }"),
         "'K' can be a key only if 'requires K { … }' lists 'msg hash -> uint64;' [sema.invalidKeyType]"},
        {"return 0;", block("requires K { msg = (other: K) -> bool; } ", "class A { msg f: (k: K) { s: set of: tuple [int32, K]; } }"),
         "'K' can be a key only if 'requires K { … }' lists 'msg hash -> uint64;' [sema.invalidKeyType]"},
        {"return 0;", block("requires K { msg = (other: K) -> bool; } ", "extends set of: K { msg f { } }"),
         "'K' can be a key only if 'requires K { … }' lists 'msg hash -> uint64;' [sema.invalidKeyType]"},
        {"return 0;", block("", "class A { msg f: (k: K) -> uint64 { return k hash; } }"), "not every type has 'hash'"},
        // At the use, in terms of the type.
        {"c: Cache of: Conn; return 0;", cache + items, "'Cache' needs 'K' to be a key, and 'Conn' can't be a key; use integers, enums"},
        {"c: Cache of: Plain; return 0;", cache + items, "'Cache' needs 'K' to be a key, and 'Plain' can't be a key"},
        {"c: Cache of: Span; return 0;", cache + items, "'Cache' needs 'K' to be a key, and 'Span' can't be a key"},
        {"c: Cache of: Bare; return 0;", cache + items, "'Cache' needs 'K' to be a key, and 'Bare' can't be a key"},
        {"c: Cache of: real64; return 0;", cache + items, "'Cache' needs 'K' to be a key, and 'real64' can't be a key"},
        {"c: Cache of: int32?; return 0;", cache + items, "'Cache' needs 'K' to be a key, and 'int32?' can't be a key"},
        {"c: Cache of: tuple [int32, Bare]; return 0;", cache + items, "can't be a key: its element '1' is a 'Bare', which has no '='"},
        {"return 0;", cache + "generic [E: type] { requires E { msg = (o: E) -> bool; } class Outer { private { c: Cache of: E; } } }",
         "'Cache' needs 'hash', and 'E' may not have it; list it in 'requires E { … }' too [sema.genericRequirement]"},
        // A blank that is a class can't be one either.
        {"return 0;", items + "generic [M: type] { requires M: Conn { msg = (o: M) -> bool; msg hash -> uint64; msg f; } class A { private { s: set of: M; } } }", "'M' can't be a key"},
        {"return 0;", "class A { msg = (o: A) -> bool { return true; } }", "[sema.reservedSelector]"},
    };
    for (const Case& c : cases) {
        auto e = analyzeMain(c.body, "", c.items);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.body << "\n" << c.items << "\n" << e->text();
        EXPECT_NE(e->text().find(c.expected), std::string::npos) << c.expected << "\n" << e->text();
    }
}

// GN12: a blank held weakly or unowned, which only a class can fill in.
TEST(Semantic, GenericBlanksHeldWeakly)
{
    const std::string weak = "generic [M: type] { class Listener { public { @[weak] target: M?; } msg has -> bool { return target <> nil; } } }\n";
    const std::string unowned = "generic [M: type] { class Part { public { @[unowned] owner: M; } msg of -> M { return owner; } } }\n";
    const std::string view = "class View { public { n: int32; } }\n@[protocol] class Shown { msg show; }\n";
    const std::pair<const char*, std::string> fits[] = {
        {"l: Listener of: View; if l has { return 1; } return 0;", weak + view},
        {"l: Listener of: Shown; return 0;", weak + view},
        {"v: View; part := Parts owner: v; return part of n;", unowned + view + "@[alias] type Parts := Part of: View;"},
        // Another generic's blank: it's checked where that one is filled in.
        {"o: Outer of: View; return 0;", weak + view + "generic [E: type] { class Outer { private { l: Listener of: E; } } }"},
    };
    for (const auto& [body, items] : fits) {
        auto e = analyzeMain(body, "", items);
        EXPECT_EQ(e->diagnostics.errorCount(), 0u) << body << "\n" << e->text();
    }
    auto held = analyzeMain("l: Listener of: View; return 0;", "", weak + view);
    ASSERT_NE(held->model.classNamed("Listener of: View"), nullptr);
    EXPECT_EQ(held->model.classNamed("Listener of: View")->field("target")->ownership, bob::sema::Ownership::weak);

    struct Case {
        const char* body;
        std::string items;
        const char* expected;   // the only error
    };
    const Case cases[] = {
        // Once, at the first use.
        {"l: Listener of: int32; m: Listener of: int32; return 0;", weak, "error: 'Listener' holds 'M' weakly, and 'int32' isn't a class [sema.invalidOwnership]"},
        {"l: Listener of: string; return 0;", weak, "error: 'Listener' holds 'M' weakly, and 'string' isn't a class [sema.invalidOwnership]"},
        {"l: Listener of: View?; return 0;", weak + view, "error: 'Listener' holds 'M' weakly, and 'View?' isn't a class [sema.invalidOwnership]"},
        {"l: Listener of: [array of: View]; return 0;", weak + view, "error: 'Listener' holds 'M' weakly, and 'array of: View' isn't a class [sema.invalidOwnership]"},
        {"return 0;", unowned + "record R { a: int32; } class C { public { p: [Part of: R]?; } }", "error: 'Part' holds 'M' without owning it, and 'R' isn't a class [sema.invalidOwnership]"},
        {"l: Two of: int32; return 0;", "generic [M: type] { class Two { public { @[weak] a: M?; @[weak] b: M?; } } }", "error: 'Two' holds 'M' weakly, and 'int32' isn't a class [sema.invalidOwnership]"},
        {"o: Outer of: int32; return 0;", weak + "generic [E: type] { class Outer { private { l: Listener of: E; } } }",
         "error: 'Outer of: int32' can't be made: it needs 'Listener of: int32', and there 'Listener' holds 'M' weakly, and 'int32' isn't a class [sema.invalidOwnership]"},
        // Written in another block, filled in or not.
        {"return 0;", weak + "generic [E: type] { class Outer { public { e: E; } private { l: Listener of: int32; } } }", "error: 'Listener' holds 'M' weakly, and 'int32' isn't a class [sema.invalidOwnership]"},
        {"o: Outer of: int32; return 0;", weak + "generic [E: type] { class Outer { private { l: Listener of: E?; } } }", "error: 'Listener' holds 'M' weakly, and 'E?' isn't a class [sema.invalidOwnership]"},
        {"w: Watch of: int32; w of: 1; return 0;", "generic [M: type] { class Watch { msg of: (m: M) { @[weak] seen := m; } } }", "error: 'Watch' holds 'M' weakly, and 'int32' isn't a class [sema.invalidOwnership]"},
        {"a := [1]; a peek; return 0;", "generic [T: type] { extends array of: T { msg peek { @[weak] seen := self at: 0; } } }", "error: 'peek' holds 'T' weakly, and 'int32' isn't a class [sema.invalidOwnership]"},
        // In the block itself, as for any type.
        {"return 0;", "generic [M: type] { class A { public { @[weak] target: M; } } }", "so its type must be optional: 'M?' [sema.invalidOwnership]"},
        {"return 0;", "generic [M: type] { class A { public { @[weak, unowned] target: M?; } } }", "either @[weak] or @[unowned], not both [sema.invalidOwnership]"},
        {"return 0;", "generic [M: type] { class A { public { @[weak] all: array of: M; } } }", "only references to objects can be @[weak], not a 'array of: M' [sema.invalidOwnership]"},
        {"return 0;", "generic [M: type] { class A { private { @[unowned] owner: M; } } }", "private field 'owner' needs an initializer"},
        // A record holds no references.
        {"return 0;", "generic [M: type] { record R { @[weak] target: M?; } }", "'@[weak]'"},
        {"return 0;", "generic [M: type] { record R { @[unowned] target: M; } }", "'@[unowned]'"},
    };
    for (const Case& c : cases) {
        auto e = analyzeMain(c.body, "", c.items);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.body << "\n" << c.items << "\n" << e->text();
        EXPECT_NE(e->text().find(c.expected), std::string::npos) << c.expected << "\n" << e->text();
    }
}

// Generic records and enums: from filling in on, each is an ordinary one.
TEST(Semantic, GenericRecordsAndEnums)
{
    const std::string both = "generic [T: type] { record Span { from: T; to: T; } enum Found { at: T; nothing; } }\n";
    struct Case {
        const char* items;   // after `both`, or alone when it has a generic block
        const char* body;
        const char* code;
        const char* expected;   // the only error
    };
    const Case cases[] = {
        {"", "s: Span of: string;", "sema.referenceInRecord", "'Span of: string' can't be made: records hold plain data; a 'string'"},
        {"class C { } record D { s: Span of: C; }", "", "sema.referenceInRecord", "'Span of: C' can't be made: records hold plain data; a 'C'"},
        {"record D { f: Found of: string; }", "", "sema.referenceInRecord", "'Found of: string' can hold a reference: its member 'at' carries a 'string'"},
        {"", "s: Span of: [pointer to: int32];", "sema.invalidElementType", "a record's pointer field must be optional"},
        {"", "s: Span;", "sema.genericArguments", "'Span' is generic, so say what fills in T: 'Span of: …'"},
        {"", "f := Found at: 5;", "sema.genericArguments", "'Found' is generic, so say what fills in T: '(Found of: …)'"},
        {"", "f := Found of: int32 nothing;", "sema.genericArguments", "in an expression, a type such as 'Found of: …' goes in parentheses: '(Found of: …)'"},
        {"", "s := (Span of: string) from: \"a\" to: \"b\";", "sema.referenceInRecord", "'Span of: string' can't be made"},
        {"record Span { x: int32; }", "", "sema.redeclared", "'Span' is already declared"},
        // Found in the block, filled in or not.
        {"generic [T: type] { record R { x: T; r: R of: T; } }", "", "sema.recursiveRecord", "record 'R of: T' contains itself"},
        {"generic [T: type] { enum E { a: T; b: E; } }", "", "sema.recursiveEnum", "such as 'array of: [E of: T]'"},
        {"generic [T: type] { enum E { a: T; } class C { msg f { x: E; } } }", "", "sema.missingInitializer", "its first member 'a' carries a 'T', which has none"},
        {"generic [T: type] { record R { a: T; } extends R { msg big -> bool { return a < a; } } }", "", "sema.notRequired", "not every type has '<'"},
        {"generic [T: type] { record R { @[bits: 3] a: T; } }", "", "sema.invalidAttribute", "a bit-field holds an integer"},
        {"generic [T: type] { record R { a: T; } extends R of: T { msg a -> T { return a; } } }", "", "sema.extensionClash", "'R of: T' already understands 'a'"},
        {"generic [T: type] { enum E { a: T; b: array of: [E of: [array of: T]]; } }", "e: E of: int32;", "sema.genericTooDeep",
         "'E' never stops needing more enums: 'E of: int32' needs 'E of: [array of: int32]'"},
        {"generic [T: type] { record R { a: T; } extends array of: T { msg foo { r: R of: T; } } }", "a := [\"x\"]; a foo;", "sema.referenceInRecord",
         "'array of: string' can't have 'foo': it needs 'R of: string', and there records hold plain data"},
        {"generic [T: type] { requires T { msg rank -> int32; } record R { a: T; } }", "r: R of: bool;", "sema.genericRequirement", "'R' needs 'rank', and 'bool' doesn't have it"},
    };
    for (const Case& c : cases) {
        const std::string items = c.items;
        auto a = analyzeMain(std::string(c.body) + " return 0;", "", (items.rfind("generic", 0) == 0 ? "" : both) + items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.items << c.body << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.expected << "\n" << a->text();
    }

    // One type for the same blanks, whichever way it's named; types of a block that need one another, in any order.
    auto a = analyzeMain("a: Span of: int32; b: S; b := a; e := E y; return 0;", "",
                         both + "@[alias] type S := Span of: int32; @[alias] type E := One of: int32;\n"
                                "generic [T: type] { enum Two { b: array of: One; x; } enum One { a: array of: Two; r: Rec; y; } record Rec { t: T; } }");
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(a->model.genericCopies.size(), 4u);
    EXPECT_EQ(bob::sema::canonical(localNamed(*a, "a")->type), bob::sema::canonical(localNamed(*a, "b")->type));
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "e")->type), "One of: int32");
}

// P32-01: `(Box of: string)` in an expression is what an alias for that type is.
TEST(Semantic, TypeMessagesInExpressions)
{
    const std::string items = "enum Perm { r; w; } class Ask { @[static] msg of: (n: int32) -> int32 { return n; } }\n"
                              "generic [T: type] { class Box { public { v: T; } } class box { public { n: int32 := 0; } } record Span { from: T; to: T; } }\n"
                              "generic [K: type, V: type] { class Pair { public { left: K; right: V; } } }\n"
                              "class Own { private { box: Fits; set: Fits; } msg f -> int32 { return (box of: 3) + (set of: 3); } }\n"
                              "class Below inherits Own { msg g -> int32 { return (box of: 3) + (set of: 3); } }\n"
                              "class Fits { msg of: (n: int32) -> int32 { return n; } }\n";
    const std::pair<const char*, const char*> types[] = {
        {"x := (Box of: string) v: \"a\";", "Box of: string"},
        {"x := (Span of: int32) from: 1 to: 2;", "Span of: int32"},
        {"x := (Box of: int32?) v: nil;", "Box of: int32?"},
        {"x := (Pair of: [int32, string]) left: 1 right: \"a\";", "Pair of: [int32, string]"},
        {"x := (Pair of: [V: string, K: int32]) left: 1 right: \"a\";", "Pair of: [int32, string]"},
        {"x := (Box of: [array of: int32]) v: [1];", "Box of: [array of: int32]"},
        {"x := (Box of: tuple [a: int32, b: int32]) v: [1, 2];", "Box of: tuple [a: int32, b: int32]"},
        {"x := (Box of: int32);", "Class of: Box of: int32"},
        {"x := (Ask of: 3);", "int32"},
        {"x := (set of: Perm) fromValue: 1;", "[set of: Perm]?"},
    };
    for (const auto& [body, type] : types) {
        auto a = analyzeMain(std::string(body) + " return 0;", "", items);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
        EXPECT_EQ(bob::sema::typeName(localNamed(*a, "x")->type), type) << body;
    }

    const std::pair<const char*, const char*> errors[] = {
        {"x := (Nope of: int32?) v: 1;", "undeclared identifier 'Nope'"},
        {"y := 1; x := (y of: int32?);", "'y' isn't a generic type, so it can't be given one here"},
        {"x := (Box of: Nope) v: 1;", "unknown type 'Nope'"},
        {"x := (Box of: string) v: 1;", "'int32'"},
        {"x := (Box of: int32) size;", "'Box of: int32' has no class-side message 'size'"},
        {"x := (array of: int32);", "can't infer the type of 'x' from a value of type 'array of: int32 class'"},
    };
    for (const auto& [body, message] : errors) {
        auto a = analyzeMain(std::string(body) + " return 0;", "", items);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << body << "\n" << a->text();
        EXPECT_NE(a->text().find(message), std::string::npos) << a->text();
    }

    // Without the parentheses: an error whose fix adds them.
    const std::pair<const char*, const char*> fixes[] = {
        {"x := Box of: string v: \"a\";", "x := (Box of: string) v: \"a\";"},
        {"x := Pair of: [int32, string] left: 1 right: \"a\";", "x := (Pair of: [int32, string]) left: 1 right: \"a\";"},
        {"x := Box of: int32;", "x := (Box of: int32);"},
        {"x := Box of: int32 class;", "x := (Box of: int32) class;"},
        {"x := set of: Perm fromValue: 1;", "x := (set of: Perm) fromValue: 1;"},
        {"x := hashtable keys: string values: int32;", "x := (hashtable keys: string values: int32);"},
        {"x := Box of: Box of: int32;", ""},   // which of the two ends where isn't clear
        {"x := Box of: array of: int32;", ""},
    };
    for (const auto& [body, fixed] : fixes) {
        auto a = analyzeMain(std::string(body) + " return 0;", "", items);
        ASSERT_EQ(a->diagnostics.errorCount(), 1u) << body << "\n" << a->text();
        EXPECT_TRUE(a->hasCode("sema.genericArguments")) << a->text();
        std::string text = a->source;
        std::vector<bob::FixIt> edits = a->diagnostics.diagnostics().front().fixIts;
        EXPECT_EQ(edits.empty(), std::string(fixed).empty()) << body;
        std::reverse(edits.begin(), edits.end());
        for (const bob::FixIt& edit : edits) {
            text.replace(edit.range.begin, edit.range.end - edit.range.begin, edit.replacement);
        }
        EXPECT_NE(text.find(fixed), std::string::npos) << text;
    }
}

// Step 9: an argument fills in the blanks the receiver doesn't.
TEST(Semantic, GenericBlanksFromArguments)
{
    const std::string map = "record Packet { x: int32; } generic [T: type, R: type] { extends array of: T { msg map: (change: block { T -> R }) -> array of: R { r: array of: R; return r; }\n"
                            "msg zip: (other: array of: R) -> R? { return nil; } msg both: (a: R) and2: (b: R) { } msg conv: (c: block { R -> T }) -> R? { return nil; } } }\n";
    struct Case {
        const char* items;   // null for `map`
        const char* body;
        const char* code;
        const char* expected;   // the only error
    };
    const Case cases[] = {
        {nullptr, "a := [1]; b := a map: { [x] };", "sema.missingBlockValue", "this block must give a value"},
        {nullptr, "a := [1]; b := a map: { [x] x + 1 };", "sema.missingBlockValue", "end it with 'return value;'"},
        {nullptr, "a := [1]; b := a map: { [x] return x foo; };", "sema.unknownMessage", "'int32' doesn't understand 'foo'"},
        {nullptr, "a := [1]; b := a map: { [x: string] return 1; };", "sema.typeMismatch", "'string' but 'int32' is expected"},
        {nullptr, "a := [1]; n := 0; c := { [x: int32] n := x; }; b := a map: c;", "sema.genericArguments", "the block has to give a value"},
        {nullptr, "a := [1]; a zip: 3;", "sema.genericArguments", "what fills in 'R' of 'zip:'"},
        {nullptr, "a := [1]; a zip: [];", "sema.genericArguments", "what fills in 'R' of 'zip:'"},
        {nullptr, "a := [1]; a both: nil and2: 2;", "sema.typeMismatch", "'nil'"},
        {nullptr, "a := [1]; a both: 1 and2: \"x\";", "sema.typeMismatch", "can't pass a value of type 'int32' as 'string'"},
        {nullptr, "a := [1]; a conv: { [x] return 1; };", "sema.cannotInferBlock", "the type of block parameter 'x' can't be inferred here"},
        {"record Packet { x: int32; } generic [T: type, K: type] { requires K { msg rank -> int32; } extends array of: T { msg by: (k: block { T -> K }) { } } }",
         "a := [1]; a by: { [x] return Packet x: x; }; a by: { [x] return Packet x: x; };", "sema.genericRequirement", "'by:' needs 'rank', and 'Packet' doesn't have it"},
        {"generic [T: type, R: type] { extends array of: T { msg foo: (r: R) { } msg size2 -> int64 { return 1; } } }", "a := [1]; a foo: 2;", "sema.genericArguments",
         "nothing can fill in 'R' when 'size2' is sent"},
        {"generic [T: type, R: type] { extends array of: T { msg grow: (c: R) -> int64 { return self grow: [c]; } } }", "a := [1]; a grow: 1;", "sema.genericTooDeep",
         "R 'int32' it needs the one for 'array of: int32' with T 'int32', R 'array of: int32'"},
        {"generic [T: type, R: type] { extends array of: T { msg foo: (r: R) { } } } generic [T: type] { extends array of: T { msg foo: (r: int32) { } } }", "a := [1]; a foo: 2;",
         "sema.redeclared", "'array of: T' already has 'foo:' from another generic block"},
        {"generic [T: type, R: type] { extends array of: T { msg bad: (c: R) -> R { return self at: 0; } } }", "", "sema.typeMismatch", "'T' as 'R'"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(std::string(c.body) + " return 0;", "", c.items != nullptr ? c.items : map);
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.body << "\n" << a->text();
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_NE(a->text().find(c.expected), std::string::npos) << c.expected << "\n" << a->text();
    }

    // One copy for each set of types; a literal adapts to what the other arguments say.
    auto a = analyzeMain("a := [1]; texts := a map: { [x] return x printString; }; c := a map: { [x] return \"s\"; }; reals := a map: { [x] return 1.5; };\n"
                         "big: int64 := 5; a both: 1 and2: big; back := a conv: { [s: string] return 1; }; return 0;", "", map);
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "texts")->type), "array of: string");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "reals")->type), "array of: real64");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "back")->type), "string?");
}

// Step 2: a use of a generic class is a class of its own, from a copy of the tree.
TEST(Semantic, GenericClassesAreCopied)
{
    const std::string vector = "generic [T: type] { class Vector { private { items: array of: T; } msg add: (v: T) { items add: v; }\n"
                               "msg at: (i: int64) -> T { return items at: i; } } }\n";
    auto a = analyzeMain("n: Vector of: int32; n add: 1; x := n at: 0;\n"
                         "s: Vector of: string; s add: \"a\"; y := s at: 0; return x;", "", vector);
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    ASSERT_EQ(a->model.genericCopies.size(), 2u);
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "x")->type), "int32");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "y")->type), "string");
    const auto& copies = a->model.genericCopies;
    EXPECT_EQ(copies[0]->pattern, copies[1]->pattern);
    EXPECT_NE(copies[0]->classInfo, copies[1]->classInfo);
    EXPECT_NE(copies[0]->classInfo->decl->id, copies[1]->classInfo->decl->id);
    EXPECT_GE(copies[0]->classInfo->decl->id, a->model.copiedNodes.firstId());

    // The type is looked up where it's written: the block's own T isn't the caller's.
    auto scoped = analyzeMain("return 0;", "msg f: (v: n.Holder) -> int32 { return (v held at: 0).a; }",
                              vector + "namespace n { record T { a: int32; } class Holder { public { held: Vector of: T; } } }\n");
    EXPECT_EQ(scoped->diagnostics.errorCount(), 0u) << scoped->text();

    struct Case {
        const char* body;
        const char* items;
        const char* expected;
    };
    const char* const pair = "generic [K: type, V: type] { class Pair { public { key: K?; value: V?; } } }";
    const Case errors[] = {
        {"v: Vector; return 0;", "", "'Vector' is generic, so say what fills in T: 'Vector of: …' [sema.genericArguments]"},
        {"v := Vector new; return 0;", "", "'Vector' is generic, so say what fills in T: 'Vector of: …' [sema.genericArguments]"},
        {"v: Vector of: 5; return 0;", "", "expected a type [sema.expectedType]"},
        {"v: Vector of: Nope; return 0;", "", "unknown type 'Nope' [sema.unknownType]"},
        {"v: Vector of: array; return 0;", "", "'array' can't fill in 'T'; write it in full, such as 'array of: int32' or 'block { int32 -> bool }' [sema.genericArguments]"},
        {"q: Pair of: int32; return 0;", pair, "'Pair' has 2 blanks to fill in (K, V), and this gives 1; write 'Pair of: [K, V]' [sema.genericArguments]"},
        {"q: Pair of: [int32, int32, int32]; return 0;", pair, "'Pair' has 2 blanks to fill in (K, V), and this gives 3; write 'Pair of: [K, V]' [sema.genericArguments]"},
        {"q: Pair of: [K: int32, X: int32]; return 0;", pair, "'Pair' has 2 blanks to fill in (K, V); there's no 'X' [sema.genericArguments]"},
        {"q: Pair of: [K: int32, K: int32]; return 0;", pair, "'Pair' has 2 blanks to fill in (K, V); 'K' is filled in twice [sema.genericArguments]"},
        {"q: Pair of: [K: int32, int32]; return 0;", pair, "'Pair' has 2 blanks to fill in (K, V): name all of them or none [sema.genericArguments]"},
        {"return 0;", "class Vector { }", "'Vector' is already declared [sema.redeclared]"},
        {"v := (Vector of: int32) new; return 0;", "", "there's no 'new'; declare 'x: Vector of: int32;' to construct one with default fields"},
        {"v := (Vector of: \"a\") new; return 0;", "", "this can't fill in T of 'Vector'; write it as where a type is declared, as in '(Vector of: int32)' [sema.genericArguments]"},
        // Another block's class has blanks of its own.
        {"q: Other of: int32; return 0;", "generic [T: type] { class Other { public { v: Vector?; } } }",
         "'Vector' is generic, so say what fills in T: 'Vector of: …' [sema.genericArguments]"},
        // Two names for the same thing: the class is called by its types.
        {"v: Vector of: int32; v add: \"a\"; return 0;", "", "can't pass a value of type 'string' as 'int32'"},
        {"v: Vector of: int32; w: Vector of: [Vector of: int32] := v; return 0;", "", "can't initialize a value of type 'Vector of: int32' as 'Vector of: [Vector of: int32]' [sema.typeMismatch]"},
        // Endless nesting: as a chain, through another generic, doubling each time, and with a name that doubles.
        {"l: Loop of: int32; return 0;", "generic [T: type] { class Loop { public { next: [Loop of: [array of: T]]?; } } }",
         "'Loop' never stops needing more classes: 'Loop of: int32' needs 'Loop of: [array of: int32]', and so on; use 'Loop' with the same blanks inside itself "
         "[sema.genericTooDeep]"},
        {"l: Loop of: int32; return 0;",
         "generic [T: type] { class Loop { public { next: [Back of: [dictionary of: T]]?; } } }\ngeneric [T: type] { class Back { public { to: [Loop of: T]?; } } }",
         "'Loop' never stops needing more classes: 'Loop of: int32' needs 'Loop of: [dictionary of: int32]', and so on; use 'Loop' with the same blanks inside itself "
         "[sema.genericTooDeep]"},
        {"l: Loop of: int32; return 0;", "generic [T: type] { class Loop { public { a: [Loop of: [array of: T]]?; b: [Loop of: [dictionary of: T]]?; } } }",
         "'Loop' never stops needing more classes: 'Loop of: int32' needs 'Loop of: "},
        {"l: Loop of: int32; return 0;", "generic [T: type] { class Loop { public { next: [Loop of: tuple [T, T]]?; } } }",
         "'Loop of: int32' can't be made: it needs another 'Loop', and there this type takes more than 10000 characters to write out; make part of it a record or a class "
         "[sema.typeTooLarge]"},
    };
    for (const Case& c : errors) {
        auto e = analyzeMain(c.body, "", vector + c.items);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.body << "\n" << e->text();
        EXPECT_NE(e->text().find(std::string("error: ") + c.expected), std::string::npos) << c.body << "\n" << e->text();
    }
}

TEST(Semantic, GenericClassesAreInherited)
{
    const std::string vector = "generic [T: type] { class Vector { private { items: array of: T; } msg add: (v: T) { items add: v; }\n"
                               "msg first -> T? { if items count = 0 { return nil; } return items at: 0; } } }\n";
    auto a = analyzeMain("s: Scores; s add: 1; x := s first; w: Words; y := w top; return 0;", "",
                         "class Scores inherits Vector of: int32 { }\n" + vector +
                             "generic [E: type] { class Stack inherits Vector of: E { msg top -> E? { return self first; } } }\n"
                             "class Words inherits Stack of: string { }");
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(a->model.genericCopies.size(), 3u);
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "x")->type), "int32?");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "y")->type), "string?");

    struct Case {
        const char* items;
        const char* expected;
    };
    const Case errors[] = {
        {"class A inherits array of: int32 { }", "a class can only inherit another class, not 'array of: int32' [sema.invalidBase]"},
        {"class A inherits Vector { }", "'Vector' is generic, so say what fills in T: 'Vector of: …' [sema.genericArguments]"},
        {"class A inherits Vector of: Nope { }", "unknown type 'Nope' [sema.unknownType]"},
        {"@[protocol] class P inherits Vector of: int32 { }", "a protocol can only inherit (refine) another protocol [sema.invalidBase]"},
        {"class A inherits Vector of: int32 { msg add: (v: int32) { } }", "'add:' replaces the one 'A' inherits from 'Vector of: int32'"},
        {"generic [T: type] { class Self inherits Self of: T { } }\nclass A inherits Self of: int32 { }", "'Self of: T' inherits from itself [sema.recursiveClass]"},
        {"generic [T: type] { class Loop inherits Loop of: [array of: T] { } }\nclass A inherits Loop of: int32 { }", "'Loop' never stops needing more classes"},
    };
    for (const Case& c : errors) {
        auto e = analyzeMain("return 0;", "", vector + c.items);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.items << "\n" << e->text();
        EXPECT_NE(e->text().find(std::string("error: ") + c.expected), std::string::npos) << c.items << "\n" << e->text();
    }
}

// `T?` is `T` when what fills in `T` is optional already; written out, an optional of an optional is still an error.
TEST(Semantic, GenericOptionalsOfOptionals)
{
    const std::string box = "generic [T: type] { class Box { public { value: T?; } msg read -> T? { return value; } msg list -> array of: T? { return [value]; } } }\n";
    auto a = analyzeMain("b: Box of: int32?; x := b read; l := b list; c: Box of: int32; y := c read;\n"
                         "n: Box of: Maybe; z := n read; return 0;", "", box + "@[alias] type Maybe := string?;");
    ASSERT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "x")->type), "int32?");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "l")->type), "array of: int32?");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "y")->type), "int32?");
    EXPECT_EQ(bob::sema::typeName(localNamed(*a, "z")->type), "string?");

    auto written = analyzeMain("x: Maybe?; return 0;", "", "@[alias] type Maybe := int32?;");
    EXPECT_EQ(written->diagnostics.errorCount(), 1u) << written->text();
    EXPECT_TRUE(written->hasCode("sema.invalidOptional")) << written->text();
}

// Step 4: a type fits if it has what `requires` lists, with those types; one that doesn't is reported at the use, once.
TEST(Semantic, GenericRequirementsAreMet)
{
    const std::string sorted = "generic [T: type] { requires T { msg < (rhs: T) -> bool; } class Sorted { private { items: array of: T; }\n"
                               "msg add: (v: T) { if items count = 0 { items add: v; return; } if v < (items at: 0) { items add: v; } } } }\n";
    const std::string goer = "generic [T: type] { requires T { msg go; } class Goer { msg go: (v: T) { v go; } } }\n";
    auto fits = analyzeMain("a: Sorted of: int32; a add: 1; b: Sorted of: string; c: Sorted of: Day; d: Sorted of: Color; e: Sorted of: real64; g: Goer of: Point; return 0;", "",
                            sorted + goer + "class Day { msg < (rhs: Day) -> bool { return true; } }\nenum Color { red; green; }\n"
                            "record Point { x: int32; }\nextends Point { msg go { } }");
    EXPECT_EQ(fits->diagnostics.errorCount(), 0u) << fits->text();

    struct Case {
        const char* body;
        const char* items;
        const char* expected;
    };
    const Case errors[] = {
        // Written twice, reported at the first.
        {"a: Sorted of: Packet; b: Sorted of: Packet; a add: (Packet a: 1); return 0;", "record Packet { a: int32; }", "'Sorted' needs '<', and 'Packet' doesn't have it [sema.genericRequirement]"},
        {"a: Sorted of: Plain; return 0;", "class Plain { }", "'Sorted' needs '<', and 'Plain' doesn't have it [sema.genericRequirement]"},
        {"a: Sorted of: bool; return 0;", "", "'Sorted' needs '<', and 'bool' doesn't have it [sema.genericRequirement]"},
        {"a: Sorted of: int32?; return 0;", "", "'Sorted' needs '<', and 'int32?' doesn't have it [sema.genericRequirement]"},
        {"a: Sorted of: Odd; return 0;", "class Odd { msg < (rhs: Odd) -> int32 { return 1; } }", "'Sorted' needs '< Odd -> bool', and 'Odd' answers 'int32' [sema.genericRequirement]"},
        {"a: Sorted of: Odd; return 0;", "class Odd { msg < (rhs: int32) -> bool { return true; } }", "'Sorted' needs '< Odd -> bool', and 'Odd' has '< int32 -> bool' [sema.genericRequirement]"},
        {"a: Goer of: Point; return 0;", "record Point { x: int32; }\nextends Point { @[mutating] msg go { x := 1; } }",
         "'Goer' needs 'go', and the one 'Point' has is @[mutating] [sema.genericRequirement]"},
        {"a: Goer of: Risky; return 0;", "class Risky { msg go { fail 3; } }", "'Goer' needs 'go', and the one 'Risky' has can fail [sema.genericRequirement]"},
        {"a: Goer of: Shy; return 0;", "class Shy { private { msg go { } } }", "'Goer' needs 'go', and 'Shy' doesn't have it [sema.genericRequirement]"},
        // A generic that uses another has to require as much itself; reported there, not where it's used.
        {"a: Best of: int32; return 0;", "generic [E: type] { class Best { private { list: Sorted of: E; } } }",
         "'Sorted' needs '<', and 'E' may not have it; list it in 'requires E { … }' too [sema.genericRequirement]"},
    };
    for (const Case& c : errors) {
        auto e = analyzeMain(c.body, "", sorted + goer + c.items);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.body << "\n" << e->text();
        EXPECT_NE(e->text().find(std::string("error: ") + c.expected), std::string::npos) << c.body << "\n" << e->text();
    }

    const Case declarations[] = {
        {"", "requires U { msg a; }", "'U' isn't one of this generic block's blanks [sema.unknownType]"},
        {"", "requires T { msg a; } requires T { msg b; }", "this block already has a 'requires T'; put all it needs in one [sema.redeclared]"},
        {"", "requires T { msg a; msg a; }", "'a' is already required [sema.redeclared]"},
        {"", "requires T { msg a { } }", "'requires' only says which messages 'T' must have; end this one with ';' [sema.invalidRequirement]"},
        {"", "requires T { @[static] msg a; }", "a required message is a plain one, with no attributes and not 'unsafe' [sema.invalidRequirement]"},
        {"", "requires T { msg a: (x: Nope); }", "unknown type 'Nope' [sema.unknownType]"},
        {"", "requires T { msg a: (x: array); }", "write the type out in full, such as 'array of: int32' or 'block { int32 -> bool }' [sema.invalidRequirement]"},
    };
    for (const Case& c : declarations) {
        // Two classes, and a use: still one error.
        auto e = analyzeMain("b: Box of: int32; return 0;", "", std::string("generic [T: type] { ") + c.items + " class Box { } class Other { } }");
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.items << "\n" << e->text();
        EXPECT_NE(e->text().find(std::string("error: ") + c.expected), std::string::npos) << c.items << "\n" << e->text();
    }
}

// A block's code is checked once with its blanks open, used or not, and may do with a `T` only what every type that fits allows.
TEST(Semantic, GenericBlocksAreCheckedOnTheirOwn)
{
    struct Case {
        const char* code;
        const char* expected;
    };
    const Case errors[] = {
        {"msg a: (v: T) { x := v + v; }", "'T' can be any type, and not every type has '+'; if this class needs it, list it in 'requires T { … }' [sema.notRequired]"},
        {"msg a: (v: T) { x := v = v; }", "'T' can be any type, and not every type has '='"},
        {"msg a: (v: T) { x := v printString; }", "'T' can be any type, and not every type has 'printString'"},
        {"msg a: (v: T) { x := v class; }", "'T' can be any type, and not every type has 'class'"},
        {"msg a: (v: T) { x := T meta; }", "'T' can be any type, so it takes no messages itself"},
        {"msg a: (v: T) { x := v name: 3; }", "'T' can be any type, and not every type has 'name:'"},
        {"msg a: (v: T) { x: int32 := v; }", "can't initialize a value of type 'T' as 'int32' [sema.typeMismatch]"},
        {"msg a: (v: T) { x: T; }", "'x' needs a value: 'T' can be any type, and not every type has a default; use 'T?' to start with nil [sema.missingInitializer]"},
        {"msg a: (v: T) { x: array of: T by: [0 to: 3]; }", "'x' needs a value: 'array of: T by: [0 to: 3]' has no default, since nothing makes the 'T' it holds"},
        {"private { held: T; }", "private field 'held' needs an initializer, since only public fields can be passed when constructing: 'T' can be any type"},
        {"private { held: hashtable keys: T values: int32; }", "'T' can be a key only if 'requires T { … }' lists 'msg = (other: T) -> bool;' and 'msg hash -> uint64;' [sema.invalidKeyType]"},
        {"msg a: (v: T) { t := Tasks run: { [g: Tasks] g start: { w := v; return 1; }; return 1; }; }", "a started block can't use 'v' (a 'T'): 'T' can be any type"},
        {"msg a -> Nope { return 1; }", "unknown type 'Nope' [sema.unknownType]"},
        {"msg a { x: array; }", "the element type of 'x' can't be inferred"},
        {"msg a { x := self b; }", "'Box of: T' doesn't understand 'b' [sema.unknownMessage]"},
    };
    for (const Case& c : errors) {
        const std::string block = std::string("generic [T: type] { requires T { msg name -> string; } class Box { ") + c.code + " } }\n";
        for (const char* body : {"return 0;", "b: Box of: Named; c: Box of: Other; return 0;"}) {
            auto e = analyzeMain(body, "", block + "class Named { public { name: string; } }\nclass Other { msg name -> string { return \"\"; } }");
            EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.code << "\n" << e->text();
            EXPECT_NE(e->text().find(std::string("error: ") + c.expected), std::string::npos) << c.code << "\n" << e->text();
        }
    }

    // What a block may do, and nothing of the check left in the model.
    auto a = analyzeMain("return 0;", "",
                         "generic [T: type, U: type] { requires T { msg name -> string; msg name := (v: string); msg joined: (o: T) with: (n: int32) -> U; }\n"
                         "class Box { public { first: T; } private { rest: array of: T; last: T?; named: dictionary of: T; pair: tuple [T, U]?; }\n"
                         "msg a: (v: T) also: (u: U) -> U { v name := v name + \"a\"; rest add: v; last := v; first := v; named at: \"x\" put: v; pair := [v, u];\n"
                         "kept := last; if kept <> nil { rest add: kept; } copy := Box first: v; other: Box? := copy; return v joined: first with: 3; }\n"
                         "msg each: (body: block { T -> U }) -> array of: U { r: array of: U; for x in rest { r add: (body run: x); } return r; } } }");
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    EXPECT_TRUE(a->model.genericCopies.empty());
    EXPECT_TRUE(a->model.classes.empty());

    // The unit's own errors are said once, whatever the blocks use of it.
    auto unit = analyzeMain("return self bad: 1;", "msg bad: (x: int32) -> int32 { y: string := x; return x; }",
                            "generic [T: type] { class Box { msg a: (v: Thing) -> int32 { return v go; } } }\nclass Thing { msg go -> int32 { return \"\"; } }");
    EXPECT_EQ(unit->diagnostics.errorCount(), 2u) << unit->text();
}

// Step 5: what goes wrong only with some types is an error where they're filled in, once for each class, with a
// note at the block's code. No phase reports it inside the copy.
TEST(Semantic, GenericErrorsAreAtTheUse)
{
    struct Case {
        const char* body;
        const char* items;
        const char* code;
        const char* use;      // where the error is
        const char* message;
        const char* inBlock;  // where the note is
    };
    const char* const vec = "@[align: 64] record Wide { x: int32; }\ngeneric [T: type] { class Vec { private { a: array of: T; } msg add: (v: T) { a add: v; } } }\n"
                            "generic [T: type] { class Stack { private { held: Vec of: T; } } }";
    const Case cases[] = {
        // Resolving the class; twice in the unit, and through another generic.
        {"a: Vec of: int32; b: Vec of: Wide; c: Vec of: Wide; return 0;", vec, "sema.alignTooLarge", "Vec of: Wide", "'Vec of: Wide' can't be made: 'Wide' needs 64-byte alignment", "T; } msg add"},
        {"a: Stack of: Wide; return 0;", vec, "sema.alignTooLarge", "Stack of: Wide", "'Stack of: Wide' can't be made: it needs 'Vec of: Wide', and there 'Wide' needs", "T; } msg add"},
        // Checking its messages: only the first of what's wrong.
        {"a: Seen of: int32; b: Seen of: int32?; return 0;",
         "generic [T: type] { class Seen { private { o: T?; } msg go { x := o; if x <> nil { z: array of: T := []; y := [x]; z := y; z := y; } } } }", "sema.typeMismatch",
         "Seen of: int32?", "'Seen of: int32?' can't be made: can't assign a value of type 'array of: int32'", "y; z := y; }"},
        // Escape analysis, which depends on what the filled-in type's message does.
        {"a: Goes of: Look; b: Goes of: Keep; return 0;",
         "class N { }\nclass Keep { private { n: N?; } msg take: (x: N) { n := x; } }\nclass Look { msg take: (x: N) { } }\n"
         "generic [T: type] { requires T { msg take: (x: N); } class Goes { msg go: (v: T) { @[stack] n: N; v take: n; } } }",
         "sema.stackEscape", "Goes of: Keep", "'Goes of: Keep' can't be made: 'n' is @[stack], but the object escapes", "n; } }"},
        // Allocation effects.
        {"a: Slot of: int32; b: Slot of: string; return 0;", "generic [T: type] { class Slot { private { v: T?; } @[noalloc] msg put: (x: T) { v := x; } } }",
         "sema.noalloc.allocates", "Slot of: string", "'Slot of: string' can't be made: 'Slot of: string put:' is @[noalloc] but may allocate", "v := x"},
    };
    for (const Case& c : cases) {
        auto e = analyzeMain(c.body, "", c.items);
        const auto& found = e->diagnostics.diagnostics();
        ASSERT_EQ(found.size(), 2u) << c.body << "\n" << e->text();
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << e->text();
        EXPECT_EQ(found[0].code, c.code) << e->text();
        EXPECT_EQ(found[0].message.rfind(c.message, 0), 0u) << e->text();
        EXPECT_EQ(found[0].range.begin, e->source.find(c.use)) << c.body << "\n" << e->text();
        EXPECT_EQ(found[1].severity, bob::Severity::note);
        EXPECT_EQ(found[1].range.begin, e->source.find(c.inBlock)) << c.body << "\n" << e->text();
    }

    // A warning is about the block, so it's there, once.
    auto warned = analyzeMain("a: Tidy of: int32; b: Tidy of: string; a go; b go; return 0;", "", "generic [T: type] { class Tidy { msg go { Console print: \"x\"; error { [e] } } } }");
    ASSERT_EQ(warned->diagnostics.diagnostics().size(), 1u) << warned->text();
    EXPECT_TRUE(warned->hasCode("sema.nothingFails")) << warned->text();
}

// P33-02: an expression of constants that can only trap.
TEST(Semantic, ConstantTraps)
{
    const char* const items = "@[constant] ZERO := 0;\n@[constant] BIG: int32 := 2000000000;\n@[constant] NONE: int32 := 1 + 1 - 2;\n@[constant] HALF := 0.5;\n"
                              "@[constant] NAMES := [\"a\"];\nenum Color { red; green; }\nenum Level { low := 5; high := 9; }\ntype Percent := 0 to: 100;\ntype First := Level low to: Level low;\n"
                              "record Flags { @[bits: 3] mode: uint32; rest: uint32; }\n";
    const char* const messages = "msg one -> int32 { return 1; }\nmsg take: (p: Percent) { }\n";
    struct Case {
        const char* body;
        const char* where;     // the code reported, or "" for none
        const char* message;
    };
    const Case cases[] = {
        {"x := 10 / 0;", "10 / 0", "this divides by zero, so it always traps"},
        {"x := n % 0;", "n % 0", "this divides by zero"},
        {"x := n / ZERO;", "n / ZERO", "this divides by zero"},
        {"x := n / NONE;", "n / NONE", "this divides by zero"},
        {"x := n / (3 - 3) + 1;", "n / (3 - 3)", "this divides by zero"},
        {"x: int32 := 2000000000 + 2000000000;", "2000000000 + 2000000000", "this is 4000000000, which doesn't fit in 'int32', so it always traps"},
        {"x := BIG + BIG;", "BIG + BIG", "this is 4000000000, which doesn't fit in 'int32'"},
        {"x: uint32 := 3u32 - 4u32;", "3u32 - 4u32", "this is -1, which doesn't fit in 'uint32'"},
        {"x := 9000000000000000000i64 * 9;", "9000000000000000000i64 * 9", "this takes more than 64 bits, and it doesn't fit in 'int64'"},
        {"x := (-128i8) negated;", "(-128i8) negated", "this is 128, which doesn't fit in 'int8'"},
        {"x := (-128i8) abs;", "(-128i8) abs", "this is 128"},
        {"x := (-128i8) / -1i8;", "(-128i8) / -1i8", "this is 128"},
        {"x := 1 shl 40;", "1 shl 40", "'int32' has 32 bits, and this shifts it by 40, so it always traps"},
        {"x := n shr -1;", "n shr -1", "this shifts it by -1"},
        {"x := 1 shl 31;", "1 shl 31", "this is 2147483648, which doesn't fit in 'int32'"},
        {"x := 300 asUInt8;", "300 asUInt8", "this is 300, which doesn't fit in 'uint8'"},
        {"x := 3.0e10 asInt32;", "3.0e10 asInt32", "this real number doesn't fit in 'int32'"},
        {"x := (1.0 / 0.0) asInt64;", "(1.0 / 0.0) asInt64", "this real number doesn't fit in 'int64'"},
        {"c := Color green succ;", "Color green succ", "'green' is the last member of 'Color', so it always traps"},
        {"c := Level low pred;", "Level low pred", "'low' is the first member of 'Level'"},
        {"q: Percent := 100 + 1;", "100 + 1", "this is 101, which isn't in 'Percent', so it always traps"},
        {"self take: 0 - 1;", "0 - 1", "this is -1, which doesn't fit in 'uint8'"},
        {"f: First := Level high;", "Level high", "this member isn't in 'First'"},
        {"a: array of: int32 by: [0 to: 3]; x := a at: 2 + 2;", "2 + 2", "this is 4, which isn't in '0 to: 3'"},
        {"a := [1, 2]; x := a at: -1;", "-1", "no element has the index -1, so 'at:' always traps"},
        {"a := [1, 2]; a at: 0 - 1 put: 3;", "0 - 1", "no element has the index -1, so 'at:put:' always traps"},
        {"v := real32x4 all: 1.0; x := v at: 2 + 2;", "2 + 2", "'real32x4' has lanes 0 to 3, not 4"},
        {"f: Flags; f.mode := 4u32 + 4u32;", "4u32 + 4u32", "this is 8, which doesn't fit in the 3 bits of 'mode'"},
        {"b := { return 1 / 0; };", "1 / 0", "this divides by zero"},
        {"if n > 5 or n / 0 = 1 { }", "n / 0", "this divides by zero"},
        {"if n > 5 { return 1; } x := 1 / 0;", "1 / 0", "this divides by zero"},
        {"if ZERO = 0 { x := n / ZERO; }", "n / ZERO", "this divides by zero"},
        {"for i in 1 to: n { x := i / ZERO; }", "i / ZERO", "this divides by zero"},
        // Fine as they are.
        {"x: int64 := 1 shl 40; y := 7 / 2 - 3; z := -7 % 3; w := 255 asUInt8;", "", ""},
        {"x := @[overflow: wrap] (2000000000 + 2000000000); y := @[overflow: saturate] (2000000000 + 2000000000); if x < y { }", "", ""},
        {"x := 100 / @[overflow: wrap] (2147483647 + 1);", "", ""},
        {"x := 1.0 / 0.0; y := 2.9 asInt32; z := -0.5 asUInt8;", "", ""},
        {"q: Percent := 99 + 1; c := Color red succ; l := Level high pred;", "", ""},
        {"zero := 0; x := n / zero;", "", ""},          // a variable, whatever it was given
        {"d: dictionary of: int32; d at: \"a\" put: 1;", "", ""},
        {"h: hashtable keys: int32 values: int32; h at: -1 put: 1;", "", ""},
        // A constant condition rules the code out.
        {"if ZERO > 0 { x := n / ZERO; }", "", ""},
        {"if ZERO = 0 { x := 1; } else { x := n / ZERO; }", "", ""},
        {"if n > 5 { x := 1; } else if ZERO <> 0 { x := n / ZERO; }", "", ""},
        {"x := if ZERO > 0 { n / ZERO } else { 0 };", "", ""},
        {"if ZERO > 0 and n / ZERO > 1 { }", "", ""},
        {"if ZERO = 0 or n / ZERO > 1 { }", "", ""},
        {"if ZERO = 0 { return 1; } x := n / ZERO;", "", ""},
        {"for i in 1 to: 3 { if ZERO = 0 { continue; } x := i / ZERO; }", "", ""},
        {"while ZERO > 0 { x := n / ZERO; }", "", ""},
        {"for i in 1 to: ZERO { x := i / ZERO; }", "", ""},
        {"1 to: ZERO do: { [i] x := i / ZERO; };", "", ""},
        {"ZERO timesRepeat: { x := n / ZERO; };", "", ""},
        {"case ZERO of { 0: { } } else { x := n / ZERO; }", "", ""},
        // A constant whose value isn't known here may rule it out too.
        {"if NAMES count = 0 { x := n / ZERO; }", "", ""},
        {"if n meta size > 4 { x := 1 shl 40; }", "", ""},
        {"if NAMES count = 1 { return 1; } x := n / ZERO;", "", ""},
        {"x := n / (ZERO max: 1);", "", ""},
        {"if (ZERO max: 0) > 0 { x := n / ZERO; }", "", ""},
        {"if (if ZERO = 0 { 1 } else { 2 }) = 2 { x := n / ZERO; }", "", ""},
        {"if \"a\" = \"b\" { x := n / ZERO; }", "", ""},
        {"s := \"a\"; if s = \"b\" { x := n / ZERO; }", "n / ZERO", "this divides by zero"},
        {"x := n / (6 and 1);", "n / (6 and 1)", "this divides by zero"},
        {"x := n / (if ZERO = 0 { 0 } else { 1 });", "n / (if ZERO = 0 { 0 } else { 1 })", "this divides by zero"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(std::string("n := self one;\n") + c.body + "\nreturn n;", messages, items);
        std::string where;
        for (const auto& each : a->diagnostics.diagnostics()) {
            if (each.severity == bob::Severity::error) {
                EXPECT_EQ(each.code, "sema.alwaysTraps") << c.body << "\n" << a->text();
                where += a->source.substr(each.range.begin, each.range.end - each.range.begin);
                EXPECT_NE(each.message.find(c.message), std::string::npos) << c.body << "\n" << a->text();
            }
        }
        EXPECT_EQ(where, c.where) << c.body << "\n" << a->text();
    }

    // Where a constant is declared, not at each use; and in fields, contracts and other units' constants.
    auto constant = analyzeMain("return BAD + BAD;", "", "@[constant] BAD: int32 := 1 shl 40;\nclass Box { public { n: int32 := 1 / 0; } }\n");
    EXPECT_EQ(constant->diagnostics.errorCount(), 2u) << constant->text();
    EXPECT_TRUE(constant->hasCode("sema.alwaysTraps")) << constant->text();

    // A generic block is looked at once; what fills in a blank never counts.
    const std::string generic = "generic [size: int32] { class Row { msg part: (n: int32) -> int32 { return n / size + n / (size - size); }\n"
                                "msg bad -> int32 { return 1 / 0; } } }\n";
    auto row = analyzeMain("r: Row of: 0; s: Row of: 1; return (r part: 1) + (s part: 1);", "", generic);
    EXPECT_EQ(row->diagnostics.errorCount(), 1u) << row->text();
    EXPECT_NE(row->text().find("this divides by zero"), std::string::npos) << row->text();
}

// P33-01: a variable that nothing reads, which is what a typo in an assignment makes.
TEST(Semantic, UnusedLocals)
{
    const char* const items = "class Log { public { n: int32; } }\nclass Held { public { log: Log?; } msg destroy { Console print: \"gone\"; } }\n"
                              "class Around { private { h: Held; } }\nclass Base { }\nclass Below inherits Base { private { all: array of: Held; } }\n"
                              "class Plain { public { n: int32; } }\n@[protocol] class Named { msg name -> string; }\n"
                              "record Pair { a: int32; b: int32; }\nenum Tree { leaf; more: array of: Tree; }\nenum Knot { none; more: array of: Knot; held: Held; }\n";
    const char* const messages = "msg one -> int32 { return 1; }\n";
    // The names it reports, in order.
    const auto unused = [&](const std::string& body, const std::string& more = "") {
        auto a = analyzeMain(body + "\nreturn 0;", messages, items + more);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << body << "\n" << a->text();
        std::string names;
        for (const auto& each : a->diagnostics.diagnostics()) {
            EXPECT_EQ(each.code, "sema.unusedLocal") << body << "\n" << a->text();
            EXPECT_EQ(each.severity, bob::Severity::warning);
            EXPECT_TRUE(each.fixIts.empty());   // `--fix` would hide the typo
            names += (names.empty() ? "" : " ") + a->source.substr(each.range.begin, each.range.end - each.range.begin);
        }
        return names;
    };
    struct Case {
        const char* body;
        const char* names;
    };
    const Case cases[] = {
        {"count := 1; coutn := 2; if count > 1 { count := 3; }", "coutn"},
        {"x: int32;", "x"},
        {"x: int32 := 1; x := 2; x := 3;", "x"},
        {"x := 1; if x = 1 { x := 2; }", ""},   // read once is enough
        {"x := 1; x := x + 1;", ""},
        {"x := 1; b := { return x; }; y := b run;", "y"},
        {"b := { inner := 1; return 2; }; if b run = 2 { }", "inner"},
        {"x := 1; b := { x := 2; }; b run;", "x"},
        {"s := \"a\"; Console print: \"\\(s)\";", ""},
        // Changed by a message, and nothing looks at it again.
        {"xs: array of: int32; xs add: 1; xs at: 0 put: 2;", "xs"},
        {"xs := [1, 2]; last := xs removeLast; if last = 2 { }", ""},
        {"n := 1; n incr;", "n"},
        {"q: Pair; q.a := 1;", ""},
        // Taking a tuple apart; `_` is how it leaves something out.
        {"[a, b] := [1, 2]; if a = 1 { }", "b"},
        {"[a, _] := [1, 2]; if a = 1 { }", ""},
        // Not loop variables, parameters or a block's parameters.
        {"for i in 1 to: 3 { self one; }", ""},
        {"pairs: array of: tuple [int32, int32] := [[1, 2]]; for [k, v] in pairs { self one; }", ""},
        {"b := { [x: int32] return 1; }; if (b run: 1) = 1 { }", ""},
        // An object that does something when it goes, or holds one that does, may be there for that.
        {"h := Held log: nil;", ""},
        {"h: Held? := nil; h := Held log: nil;", ""},
        {"a: Around;", ""},
        {"a: array of: Around;", ""},
        {"t: Tree := Tree leaf; u: Tree := Tree more: [t];", "u"},
        {"k: Knot := Knot held: (Held log: nil);", ""},
        {"b: Base;", ""},                       // it may be a Below
        {"q := Plain n: 1;", "q"},
        {"o: Named? := nil;", "o"},
        {"q := [Plain n: 1];", "q"},
        // Dropping a value on purpose.
        {"_ := self one;", ""},
        {"_ := self one; _ := \"text\"; _ := Plain n: 1; _ := { return 1; };", ""},
        {"for _ in 1 to: 2 { _ := self one; }", ""},
        // Compile-time code reads too.
        {"x := 1; size := x meta size; if size = 4 { }", ""},
        {"@[weak] w: Plain? := nil;", "w"},
    };
    for (const Case& c : cases) {
        EXPECT_EQ(unused(c.body), c.names) << c.body;
    }
    // A generic block is looked at once, whatever fills it in; what a blank is may matter when it goes.
    const std::string generic = "generic [T: type] { class Box { private { v: T?; } msg go: (x: T) { y := 1; z := x; v := x; } } }\n";
    EXPECT_EQ(unused("", generic), "y");
    EXPECT_EQ(unused("a: Box of: int32; b: Box of: string; a go: 1; b go: \"x\";", generic), "y");

    auto task = analyzeMain("job := async self later: 1; return 0;", "@[async] msg later: (n: int32) -> int32 { if n < 0 { fail \"negative\"; } return n; }\n");
    ASSERT_EQ(task->diagnostics.diagnostics().size(), 1u) << task->text();
    EXPECT_EQ(task->diagnostics.diagnostics()[0].message, "'job' is never read, so its task's failure is never handled; 'wait' for the task");

    auto a = analyzeMain("total := 0; return 0;");
    ASSERT_EQ(a->diagnostics.diagnostics().size(), 1u) << a->text();
    EXPECT_EQ(a->diagnostics.diagnostics()[0].message, "'total' is never read; if its value isn't needed, write '_ := …'");
    // With an error elsewhere the reading code may be what's missing.
    auto broken = analyzeMain("total := 0; return nope;");
    EXPECT_FALSE(broken->hasCode("sema.unusedLocal")) << broken->text();
}

namespace {

// A button that stores blocks, and a panel with `message` that has one.
std::string panelWith(const std::string& message)
{
    return "@[alias] type Action := block { };\n"
           "class Handler { public { act: Action; } }\n"
           "class Button {\n"
           "    public { onPress: Action?; @[weak] boss: Panel?; inner: Button?; }\n"
           "    private { all: array of: Action; }\n"
           "    msg connect: (b: Action) { onPress := b; }\n"
           "    msg also: (b: Action) { self connect: b; }\n"
           "    msg append: (b: Action) { all add: b; }\n"
           "    msg wrap: (b: Action) { onPress := { b run; }; }\n"
           "    msg runNow: (b: Action) { b run; }\n"
           "    msg nested: (b: Action) { inner ifNotNil: { [i] i connect: b; }; }\n"
           "    msg take: (h: Handler) { onPress := h act; kept := h; }\n"
           "    private { kept: Handler?; }\n"
           "}\n"
           "@[protocol] class Sink { msg accept: (b: Action); }\n"
           "class Store implements Sink { private { last: Action?; } msg accept: (b: Action) { last := b; } }\n"
           "class Runs implements Sink { msg accept: (b: Action) { b run; } }\n"
           "class Panel {\n"
           "    public { ok: Button; maybe: Button?; done: Action?; @[weak] far: Button?; @[unowned] near: Button; sink: Sink?; count: int32; }\n"
           "    private { list: array of: Action; byName: dictionary of: Action; buttons: array of: Button; }\n"
           "    msg click { count := count + 1; }\n"
           "    msg show {\n" + message + "\n    }\n}\n";
}

std::unique_ptr<Analyzed> analyzePanel(const std::string& message, const bob::sema::AnalyzeOptions& options = {})
{
    return analyzeMain("b: Button; panel := Panel near: b; panel show; return 0;", "", panelWith(message), options);
}

}

// P33-09: a block that holds `self` while `self` holds it, so neither is ever freed.
TEST(Semantic, BlocksThatHoldSelf)
{
    struct Case {
        const char* code;
        // The fields it's held through, in order; "-" for none.
        const char* fields;
    };
    const Case cases[] = {
        // (a) A field.
        {"done := { self click; };", "done"},
        {"done := { count := 1; };", "done"},
        {"self done := { self click; };", "done"},
        {"b: Action := { self click; }; done := b;", "done"},
        {"me := self; done := { me click; };", "done"},
        {"done := if count = 0 { { self click; } } else { nil };", "done"},
        {"xs := [1, 2]; done := { xs do: { [n] count := n; }; };", "done"},
        {"inner: Action := { self click; }; done := { inner run; };", "done"},
        {"done := { Console print: \"x\"; };", ""},
        {"b: Action := { self click; }; b run;", ""},
        {"n := count; done := { Console print: \"\\(n)\"; };", ""},
        // (b) A container in a field.
        {"list add: { self click; };", "list"},
        {"list := [{ self click; }];", "list"},
        {"byName at: \"a\" put: { self click; };", "byName"},
        {"mine: array of: Action; mine add: { self click; }; list := mine;", "list"},
        {"mine := list; mine add: { self click; }; (mine at: 0) run;", ""},   // a copy
        // (c) An object self holds, and a message that stores the block there.
        {"ok onPress := { self click; };", "ok"},
        {"ok connect: { self click; };", "ok"},
        {"ok also: { self click; };", "ok"},
        {"ok append: { self click; };", "ok"},
        {"ok wrap: { self click; };", "ok"},
        {"ok nested: { self click; };", "ok"},
        {"ok take: (Handler act: { self click; });", "ok"},
        {"maybe ifNotNil: { [b] b connect: { self click; }; };", "maybe"},
        {"b := ok; b connect: { self click; };", "ok"},
        {"b: Button; b connect: { self click; }; maybe := b;", "maybe"},
        {"b: Button; buttons add: b; b connect: { self click; };", "buttons"},
        {"for b in buttons { b connect: { self click; }; }", "buttons"},
        {"buttons do: { [b] b connect: { self click; }; };", "buttons"},
        {"maybe := Button onPress: { self click; };", "maybe"},
        {"ok inner ifNotNil: { [b] b connect: { self click; }; };", "ok"},
        {"ok runNow: { self click; };", ""},
        {"b: Button; b connect: { self click; };", ""},
        // Which class it is isn't known, but one of them stores it.
        {"sink ifNotNil: { [s] s accept: { self click; }; };", "sink"},
        // Not owned.
        {"far ifNotNil: { [b] b connect: { self click; }; };", ""},
        {"near connect: { self click; };", ""},
        // The block doesn't hold self.
        {"@[weak] me := self; done := { me ifNotNil: { [owner] owner click; }; };", ""},
        {"@[unowned] me := self; done := { me click; };", ""},
        {"@[weak] me := self; done := { owner := me; if owner = nil { return; } owner click; };", ""},
        // A strong reference made of the weak one, held by a block in turn.
        {"@[weak] me := self; done := { me ifNotNil: { [owner] owner done := { owner click; }; }; };", "done"},
        // Two at once.
        {"done := { self click; }; ok connect: { self click; };", "done ok"},
    };
    for (const Case& c : cases) {
        auto a = analyzePanel(c.code);
        EXPECT_EQ(a->diagnostics.errorCount(), 0u) << c.code << "\n" << a->text();
        std::string fields;
        for (const auto& each : a->diagnostics.diagnostics()) {
            if (each.code != "sema.blockHoldsSelf") {
                continue;
            }
            EXPECT_EQ(each.severity, bob::Severity::warning);
            EXPECT_EQ(a->source[each.range.begin], '{') << c.code;
            const size_t at = each.message.find("its field '");
            const std::string rest = at == std::string::npos ? "-'" : each.message.substr(at + 11);
            fields += (fields.empty() ? "" : " ") + rest.substr(0, rest.find('\''));
        }
        EXPECT_EQ(fields, c.fields) << c.code << "\n" << a->text();
    }

    // A task lets go of its block when it has run.
    auto task = analyzeMain("w: Worker; w go; return 0;", "",
                            "@[shareable] class Worker { private { jobs: array of: [Task of: int32]; } msg one -> int32 { return 1; } msg go { jobs add: ({ return self one; } start); } }\n");
    EXPECT_TRUE(task->diagnostics.diagnostics().empty()) << task->text();

    auto message = analyzePanel("done := { self click; };");
    ASSERT_EQ(message->diagnostics.diagnostics().size(), 1u) << message->text();
    EXPECT_EQ(message->diagnostics.diagnostics()[0].message,
              "this block holds 'self', and 'self' holds the block through its field 'done', so neither is ever freed; "
              "declare '@[weak] me := self;' before the block and use 'me' in it");
    auto renamed = analyzePanel("it := self; done := { it click; };");
    EXPECT_NE(renamed->text().find("this block holds 'self' (as 'it'), and"), std::string::npos) << renamed->text();
}

// Its fix leaves code that compiles and has no cycle.
TEST(Semantic, BlocksThatHoldSelfAreFixed)
{
    struct Case {
        const char* code;
        const char* fixed;   // empty: there is no fix
    };
    const Case cases[] = {
        {"done := { self click; };", "@[weak] me := self;\ndone := { owner := me; if owner = nil { return; } owner click; };"},
        {"xs := [1, 2]; done := { xs do: { [n] self click; count := n; }; };",
         "xs := [1, 2]; @[weak] me := self; done := { owner := me; if owner = nil { return; } xs do: { [n] owner click; owner count := n; }; };"},
        {"        done := {\n            count := count + 1;\n            Console print: \"\\(count)\";\n        };",
         "        @[weak] me := self;\n        done := {\n            owner := me;\n            if owner = nil { return; }\n"
         "            owner count := owner count + 1;\n            Console print: \"\\(owner count)\";\n        };"},
        {"if count = 0 { ok connect: { self click; list add: { Console print: \"x\"; }; }; }",
         "if count = 0 { @[weak] me := self; ok connect: { owner := me; if owner = nil { return; } owner click; owner list add: { Console print: \"x\"; }; }; }"},
        // Names that are taken.
        {"me := 1; owner := me; count := owner; done := { self click; };",
         "me := 1; owner := me; count := owner; @[weak] me2 := self; done := { owner2 := me2; if owner2 = nil { return; } owner2 click; };"},
        // Each fix stands on its own.
        {"done := { self click; }; ok connect: { self click; };",
         "@[weak] me := self;\ndone := { owner := me; if owner = nil { return; } owner click; }; "
         "@[weak] me2 := self; ok connect: { owner2 := me2; if owner2 = nil { return; } owner2 click; };"},
        // What the flow proves of a variable doesn't reach into a block that is a value.
        {"done := { ok connect: { self click; }; };", ""},
        {"me := self; done := { me click; };", ""},
    };
    for (const Case& c : cases) {
        auto a = analyzePanel(c.code);
        bob::SourceFile file("test.bob", a->source);
        bob::sema::AnalyzeOptions options;
        options.source = &file;
        a = analyzePanel(c.code, options);
        std::vector<bob::lint::Edit> edits;
        for (const auto& each : a->diagnostics.diagnostics()) {
            for (const bob::FixIt& fix : each.fixIts) {
                edits.push_back({fix.range, fix.replacement});
            }
        }
        const std::string wanted = *c.fixed == '\0' ? c.code : c.fixed;
        const std::string text = bob::lint::applyEdits(a->source, edits);
        EXPECT_NE(text.find("msg show {\n" + wanted + "\n"), std::string::npos) << text;

        auto again = analyzePanel(wanted);
        EXPECT_EQ(again->diagnostics.errorCount(), 0u) << again->text();
    }

    // A block that answers something has no fix: only its writer knows what to answer once the object is gone.
    const std::string answers = "class Meter { public { read: block { -> int32 }?; n: int32; } msg wire { read := { return n; }; } }\n";
    const std::string main = "m: Meter; m wire; return 0;";
    bob::SourceFile file("test.bob", analyzeMain(main, "", answers)->source);
    bob::sema::AnalyzeOptions options;
    options.source = &file;
    auto a = analyzeMain(main, "", answers, options);
    ASSERT_TRUE(a->hasCode("sema.blockHoldsSelf")) << a->text();
    EXPECT_TRUE(a->diagnostics.diagnostics()[0].fixIts.empty());
}

// A generic block's code is looked at once, whatever fills it in.
TEST(Semantic, BlocksThatHoldSelfInGenerics)
{
    const std::string items = "generic [T: type] { class Cell {\n    public { v: T; act: block { }?; }\n    msg wire { act := { self wire; }; }\n"
                              "    msg on: (b: block { }) { act := b; }\n} }\n"
                              "class Panel { public { cell: Cell of: int32; } msg show { cell on: { self show; }; } }\n";
    auto a = analyzeMain("a := (Cell of: int32) v: 1; b := (Cell of: string) v: \"x\"; a wire; b wire; panel := Panel cell: a; panel show; return 0;", "", items);
    EXPECT_EQ(a->diagnostics.errorCount(), 0u) << a->text();
    size_t count = 0;
    for (const auto& each : a->diagnostics.diagnostics()) {
        count += each.code == "sema.blockHoldsSelf" ? 1 : 0;
    }
    EXPECT_EQ(count, 2u) << a->text();
}

// P33-01: `_ := value;` works the value out and lets it go.
TEST(Semantic, DiscardingAValue)
{
    const char* const messages = "msg one -> int32 { return 1; }\nmsg nothing { }\nmsg parse: (n: int32) -> int32 { if n < 0 { fail \"negative\"; } return n; }\n"
                                 "@[async] msg later: (n: int32) -> int32 { if n < 0 { fail \"negative\"; } return n; }\n";
    struct Case {
        const char* body;
        const char* code;
    };
    const Case cases[] = {
        {"_ := self nothing;", "sema.noInstance"},
        {"_ := nil;", "sema.cannotInfer"},
        {"_ := self one; return _;", "sema.undeclared"},
        {"_: int32 := self one;", "sema.invalidDiscard"},
        {"_: int32;", "sema.invalidDiscard"},
        {"@[weak] _ := self one;", "sema.invalidDiscard"},
        {"_ := self parse: 1;", "sema.unhandledFailure"},
        {"_ := async self later: 1;", "sema.droppedFailure"},
    };
    for (const Case& c : cases) {
        auto a = analyzeMain(std::string(c.body) + "\nreturn 0;", messages);
        EXPECT_TRUE(a->hasCode(c.code)) << c.body << "\n" << a->text();
        EXPECT_EQ(a->diagnostics.errorCount(), 1u) << c.body << "\n" << a->text();
    }
}

// Step 6: a parameter may be a value, a constant in the class's code.
TEST(Semantic, GenericValueParameters)
{
    const char* const ring = "@[constant] SIZE := 4;\n@[constant] TWICE: int64 := SIZE * 2;\n@[constant] NAME := \"x\";\n@[constant] LATE := 5 max: 6;\nenum Day { mon; tue; wed; }\n"
                             "generic [T: type, size: int32] { class Ring { private { a: array of: T? by: [0 to: size - 1]; } msg cap -> int32 { return size; } } }\n"
                             "generic [last: Day, on: bool] { class Week { private { a: array of: int32 by: [Day mon to: last]; } msg isOn -> bool { return on; } } }\n"
                             "generic [T: type, n: int32] { class Two { private { x: Ring of: [T, n]; y: Ring of: [T, n * 2]; } } }\n"
                             "generic [n: uint8] { class Fifth { private { a: array of: int32 by: [0 to: n - 1]; } msg fifth -> int32 { return a at: 4; } } }\n"
                             "generic [n: int32] { class Up { public { next: [Up of: n + 1]?; } } }";
    // Equal values make one class, however they're written.
    const char* const good[] = {
        "a: Ring of: [int32, 4]; b: Ring of: [int32, SIZE] := a; c: Ring of: [size: (SIZE + TWICE) / 3, T: int32] := a; return 0;",
        "a: Week of: [Day tue, true]; b: Fifth of: 5; c: Two of: [string, TWICE - 1]; return 0;",
        "a: array of: int32 by: [0 to: SIZE - 1]; b: array of: int32 by: [0 to: 3] := a; return 0;",
        "a: array of: int32 by: [SIZE negated to: SIZE % 3]; a at: -4 put: 1; return 0;",
    };
    for (const char* body : good) {
        auto e = analyzeMain(body, "", ring);
        EXPECT_EQ(e->diagnostics.errorCount(), 0u) << body << "\n" << e->text();
    }
    auto named = analyzeMain("a: Ring of: [string, TWICE]; b: Week of: [Day tue, true]; return 0;", "", ring);
    for (const char* name : {"Ring of: [string, 8]", "Week of: [Day tue, true]"}) {
        EXPECT_NE(named->model.classNamed(name), nullptr) << name;
    }

    struct Case {
        const char* body;
        const char* items;   // null: the classes above
        const char* expected;
    };
    const Case bad[] = {
        {"a: Ring of: [int32, 4]; b: Ring of: [int32, 5]; a := b; return 0;", nullptr, "can't assign a value of type 'Ring of: [int32, 5]' as 'Ring of: [int32, 4]' [sema.typeMismatch]"},
        {"a: Ring of: [int32, int32]; return 0;", nullptr, "'size' is a value of type 'int32', and 'int32' isn't a constant [sema.genericArguments]"},
        {"a: Ring of: [int32, true]; return 0;", nullptr, "'size' is a value of type 'int32', and this is a 'bool' [sema.genericArguments]"},
        {"a: Ring of: [int32, 5000000000]; return 0;", nullptr, "'size' is a value of type 'int32', and 5000000000 doesn't fit in it [sema.literalOutOfRange]"},
        {"a: Ring of: [4, 4]; return 0;", nullptr, "expected a type [sema.expectedType]"},
        {"a: Ring of: [int32, 4 / 0]; return 0;", nullptr, "this divides by zero [sema.invalidTypeConstant]"},
        {"a: Ring of: [int32, 9223372036854775807 + 1]; return 0;", nullptr, "this works out to more than an int64 holds [sema.invalidTypeConstant]"},
        {"a: array of: int32 by: [0 to: LATE]; return 0;", nullptr,
         "the value of 'LATE' can't be used in a type: it's worked out by running code, and a type is needed before that [sema.invalidTypeConstant]"},
        {"a: array of: int32 by: [0 to: NAME]; return 0;", nullptr,
         "the value of 'NAME' can't be used in a type: only whole numbers, enum members, 'true' and 'false' can be used in one [sema.invalidTypeConstant]"},
        {"n := 3; a: array of: int32 by: [0 to: n]; return 0;", nullptr,
         "'n' isn't a constant; a type can use literals, enum members, constants, and '+', '-', '*', '/' and '%' of those [sema.invalidTypeConstant]"},
        // Wrong only for some values, so it's an error where they're given.
        {"a: Ring of: [int32, 4]; b: Ring of: [int32, 0]; return 0;", nullptr, "'Ring of: [int32, 0]' can't be made: the subrange is empty: its first value is greater than its last [sema.emptySubrange]"},
        {"a: Two of: [int32, 0]; return 0;", nullptr, "'Two of: [int32, 0]' can't be made: it needs 'Ring of: [int32, 0]', and there the subrange is empty"},
        {"a: Fifth of: 5; b: Fifth of: 4; return 0;", nullptr, "'Fifth of: 4' can't be made: the integer literal 4 doesn't fit in '0 to: 3'"},
        {"a: Up of: 1; return 0;", nullptr, "'Up' never stops needing more classes: 'Up of: 1' needs 'Up of: 2', and so on"},
        // The block's own mistakes, used or not.
        {"return 0;", "generic [n: string] { class A { } }", "'n' can't be a 'string': a generic's value is a whole number, a 'bool' or an enum whose members carry nothing [sema.invalidGenericValue]"},
        {"return 0;", "generic [n: int32] { requires n { msg a; } class A { } }", "'n' is a value, and 'requires' says which messages a type must have [sema.invalidRequirement]"},
        {"return 0;", "generic [n: int32] { class A { msg go { n := 3; } } }", "'n' is a blank of this generic block; choose another name [sema.invalidBlankName]"},
        {"return 0;", "generic [n: int32] { class A { private { x: n; } } }", "'n' is a constant, not a type [sema.unknownType]"},
    };
    for (const Case& c : bad) {
        auto e = analyzeMain(c.body, "", c.items != nullptr ? c.items : ring);
        EXPECT_EQ(e->diagnostics.errorCount(), 1u) << c.body << "\n" << e->text();
        EXPECT_NE(e->text().find(std::string("error: ") + c.expected), std::string::npos) << c.body << "\n" << e->text();
    }
}

// A thousand classes in a unit are the most, nested or not; the one after it is reported, once.
TEST(Semantic, GenericClassesHaveALimit)
{
    const auto uses = [](int count) {
        std::string items = "generic [T: type] { class Box { public { held: T?; } } }\n";
        for (int i = 0; i < count; ++i) {
            items += "@[alias] type B" + std::to_string(i) + " := Box of: [array of: int32 by: [0 to: " + std::to_string(i) + "]];\n";
        }
        return items;
    };
    auto most = analyzeMain("return 0;", "", uses(1000));
    EXPECT_EQ(most->diagnostics.errorCount(), 0u) << most->text();
    auto more = analyzeMain("return 0;", "", uses(1003));
    ASSERT_EQ(more->diagnostics.errorCount(), 1u) << more->text();
    EXPECT_NE(more->text().find("error: filling in this unit's generic blocks makes too many types; 'Box of: [array of: int32 by: [0 to: 1000]]' is one more than it may "
                                "[sema.genericTooDeep]"), std::string::npos) << more->text();
}

// Step 3: one class for each set of types, however they're written, named by them.
TEST(Semantic, GenericClassesAreSharedByTypes)
{
    const auto names = [](const Analyzed& a) {
        std::vector<std::string> result;
        for (const auto& copy : a.model.genericCopies) {
            EXPECT_EQ(copy->classInfo->name, bob::sema::typeName(copy->classInfo->type));
            result.push_back(copy->classInfo->name);
        }
        std::sort(result.begin(), result.end());
        return result;
    };
    using Names = std::vector<std::string>;
    const std::string items = "namespace n { record Date { d: int32; } type Id := int32; }\nrecord Date { d: int32; }\n@[alias] type Word := string;\n"
                              "generic [T: type] { class Box { public { held: T?; } } }\n"
                              "generic [T: type] { class List2 { public { items: array of: T; } } }\n"
                              "generic [K: type, V: type] { class Pair { public { key: K?; value: V?; } } }\n"
                              "generic [T: type] { class Node { public { next: Node?; } } class List { public { head: Node?; } } class Unused { public { list: List; } } }\n";
    auto same = analyzeMain("a: Box of: int32; b: Box of: int32 := a; c: Box of: Word; d: Box of: string := c;\n"
                            "e: Pair of: [int32, string]; f: Pair of: [V: Word, K: int32] := e;\n"
                            "g: Box of: block { int32 -> bool }; h: Box of: block { int32 -> bool } := g;\n"
                            "i: Box of: tuple [f: block { int32 -> bool }, x: int32]; j: Box of: tuple [f: block { int32 -> bool }, x: int32] := i; return 0;",
                            "", items);
    EXPECT_EQ(same->diagnostics.errorCount(), 0u) << same->text();
    EXPECT_EQ(names(*same), (Names{"Box of: block { int32 -> bool }", "Box of: int32", "Box of: string", "Box of: tuple [f: block { int32 -> bool }, x: int32]",
                                   "Pair of: [int32, string]"}));

    auto different = analyzeMain("a: Box of: Date; b: Box of: n.Date; c: Box of: n.Id; d: Box of: tuple [x: int32, y: int32]; e: Box of: tuple [int32, int32]; \n"
                                 "g: Box of: [array of: n.Date]; h: List2 of: string?; return 0;", "", items);
    EXPECT_EQ(different->diagnostics.errorCount(), 0u) << different->text();
    EXPECT_EQ(names(*different), (Names{"Box of: Date", "Box of: [array of: n.Date]", "Box of: n.Date", "Box of: n.Id",
                                        "Box of: tuple [int32, int32]", "Box of: tuple [x: int32, y: int32]", "List2 of: string?"}));

    // The bare names of one block's classes, and only the ones used.
    auto block = analyzeMain("l: List of: int32; return 0;", "", items);
    EXPECT_EQ(block->diagnostics.errorCount(), 0u) << block->text();
    EXPECT_EQ(names(*block), (Names{"List of: int32", "Node of: int32"}));

    // A module and a namespace of one name: two classes, so two names.
    bob::sema::AnalyzeOptions options;
    options.interfaces["n"].path = "n.bobi";
    options.interfaces["n"].text = "@[interface: \"1\"]\nmodule n, 1.0.0\n{\n    record Day { d: int32; }\n}\n";
    Analyzed clash;
    clash.source = "program p, 1.0.0\nimport n;\n{\n namespace n { record Day { d: int32; } class In { public { v: Box of: Day; } } }\n"
                   "generic [T: type] { class Box { public { held: T?; } } }\n"
                   "msg main: (args: array) -> int32 { a: Box of: Day; b: n.In; return 0; }\n}\n";
    clash.parsed = bob::parser::parseSource(clash.source, clash.diagnostics);
    bob::sema::analyze(clash.parsed.unit, clash.model, clash.diagnostics, options);
    EXPECT_EQ(clash.diagnostics.errorCount(), 0u) << clash.text();
    EXPECT_EQ(names(clash).size(), 2u);
}

// Results are kept by node id, so no two trees of one analysis may share any.
TEST(Semantic, NodeIdsOfOneAnalysisAreDisjoint)
{
    bob::sema::AnalyzeOptions options;
    std::string imports;
    for (int i = 0; i < 100; ++i) {
        const std::string name = "m" + std::to_string(i);
        options.interfaces[name].path = name + ".bobi";
        options.interfaces[name].text = "@[interface: \"1\"]\nmodule " + name + ", 1.0.0\n{\n    record R" + std::to_string(i) + " { x: int32; }\n}\n";
        imports += "import " + name + ";\n";
    }
    Analyzed a;
    a.source = "program p, 1.0.0\n" + imports +
               "{\n generic [T: type] { class Box { public { held: T; } msg do: (f: block { T -> bool }) { f run: held; } } }\n"
               "msg main: (args: array) -> int32 { b: Box of: R99; for r in b { x := r.x; } return 0; }\n}\n";
    a.parsed = bob::parser::parseSource(a.source, a.diagnostics);
    bob::sema::analyze(a.parsed.unit, a.model, a.diagnostics, options);
    ASSERT_EQ(a.diagnostics.errorCount(), 0u) << a.text();
    ASSERT_EQ(a.model.modules.size(), 100u);
    ASSERT_GT(a.model.syntheticNodes.size(), 0u);
    ASSERT_GT(a.model.copiedNodes.size(), 0u);
    std::vector<const bob::ast::AstArena*> arenas{a.parsed.arena.get()};
    for (const auto& module : a.model.modules) {
        arenas.push_back(module->parsed->arena.get());
    }
    arenas.push_back(&a.model.syntheticNodes);
    arenas.push_back(&a.model.copiedNodes);
    for (size_t i = 1; i < arenas.size(); ++i) {
        EXPECT_LE(arenas[i - 1]->firstId() + arenas[i - 1]->size(), arenas[i]->firstId()) << i;
    }
}
