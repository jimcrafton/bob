#include "ast/astClone.h"
#include "syntaxTestSupport.h"

#include "lint/lint.h"

#include <gtest/gtest.h>

using bobTest::dumpFirstItem;
using bobTest::parse;

namespace {

std::string expectClean(const std::string& statements)
{
    std::string diagnostics;
    std::string dump = dumpFirstItem(statements, &diagnostics);
    EXPECT_EQ(diagnostics, "") << statements;
    return dump;
}

}

TEST(Parser, ArithmeticPrecedence)
{
    EXPECT_EQ(expectClean("t := 2 + 3 * 4;"),
              "Assign\n"
              "  target: Ident name=t\n"
              "  value: Binary selector=+\n"
              "    receiver: Int value=2\n"
              "    argument: Binary selector=*\n"
              "      receiver: Int value=3\n"
              "      argument: Int value=4\n");
}

TEST(Parser, InterpolatedStrings)
{
    EXPECT_EQ(expectClean("s := \"n = \\(n + 1)!\";"),
              "Assign\n"
              "  target: Ident name=s\n"
              "  value: InterpolatedString\n"
              "    part: String value=\"n = \"\n"
              "    part: Binary selector=+\n"
              "      receiver: Ident name=n\n"
              "      argument: Int value=1\n"
              "    part: String value=\"!\"\n");
    EXPECT_EQ(expectClean("s := \"\\(a)\\(b)\";"),
              "Assign\n"
              "  target: Ident name=s\n"
              "  value: InterpolatedString\n"
              "    part: Ident name=a\n"
              "    part: Ident name=b\n");
    std::string diagnostics;
    dumpFirstItem("s := \"\\(a b: )\";", &diagnostics);
    EXPECT_NE(diagnostics, "");
}

TEST(Parser, BitwiseOperatorsAreWords)
{
    // `and` binds tighter than `xor` and `or`, as for bools.
    EXPECT_EQ(expectClean("x and mask xor 1;"),
              "ExprStmt\n"
              "  expression: Binary selector=xor\n"
              "    receiver: Binary selector=and\n"
              "      receiver: Ident name=x\n"
              "      argument: Ident name=mask\n"
              "    argument: Int value=1\n");
    for (const char* source : {"x & 1;", "x | 1;", "x ^ 1;"}) {
        std::string diagnostics;
        dumpFirstItem(source, &diagnostics);
        EXPECT_NE(diagnostics.find("bitwise operations are words"), std::string::npos) << diagnostics;
    }
}

TEST(Parser, BlockTypesAreWrittenInBraces)
{
    EXPECT_EQ(expectClean("f: block { int32, string -> bool };"),
              "VarDecl name=f\n"
              "  type: BlockType\n"
              "    param: Type name=int32\n"
              "    param: Type name=string\n"
              "    result: Type name=bool\n");
    EXPECT_EQ(expectClean("g: block { -> array of: int32 }?;"),
              "VarDecl name=g\n"
              "  type: Optional\n"
              "    inner: BlockType\n"
              "      result: TypeMessage selector=of:\n"
              "        receiver: Type name=array\n"
              "        argument: Type name=int32\n");
    EXPECT_EQ(expectClean("h: block { };"), "VarDecl name=h\n  type: BlockType\n");
    EXPECT_EQ(expectClean("k: block { int32 };"), "VarDecl name=k\n  type: BlockType\n    param: Type name=int32\n");
}

TEST(Parser, BlockTypeParametersMayBeBracketed)
{
    std::string dump = expectClean("f: block { [pointer to: uint8]?, int32 -> block { int32 -> int32 } };");
    EXPECT_NE(dump.find("param: Optional\n      inner: TypeMessage selector=to:"), std::string::npos) << dump;
    EXPECT_NE(dump.find("result: BlockType\n      param: Type name=int32\n      result: Type name=int32"), std::string::npos) << dump;
}

// D18 (P19-08b): `label: Type` per parameter, all or none; brackets stay a tuple.
TEST(Parser, BlockTypeParametersMayBeLabelled)
{
    EXPECT_EQ(expectClean("f: block { width: int32, height: int32 -> int32 };"),
              "VarDecl name=f\n"
              "  type: BlockType labels=width,height\n"
              "    param: Type name=int32\n"
              "    param: Type name=int32\n"
              "    result: Type name=int32\n");
    std::string tuple = expectClean("g: block { tuple [x: int32, y: int32] -> int32 };");
    EXPECT_NE(tuple.find("type: BlockType\n    param: Tuple"), std::string::npos) << tuple;
    std::string diagnostics;
    bobTest::dumpFirstItem("h: block { width: int32, int32 };", &diagnostics);
    EXPECT_NE(diagnostics.find("parse.blockTypeLabels"), std::string::npos) << diagnostics;
}

// D17 (P19-04a): `if` where a value is expected; at the start of a statement it stays the statement.
TEST(Parser, IfExpressions)
{
    EXPECT_EQ(expectClean("x := if c { a } else if d { b } else { fail e };"),
              "Assign\n"
              "  target: Ident name=x\n"
              "  value: IfExpr\n"
              "    condition: Ident name=c\n"
              "    then: Ident name=a\n"
              "    else: IfExpr\n"
              "      condition: Ident name=d\n"
              "      then: Ident name=b\n"
              "      else: Fail\n"
              "        value: Ident name=e\n");
    std::string statement = expectClean("if c { a := 1; } else { a := 2; }");
    EXPECT_EQ(statement.rfind("If\n", 0), 0u) << statement;
    std::string operand = expectClean("x := (if c { 1 } else { 2 }) max: 3;");
    EXPECT_NE(operand.find("receiver: IfExpr"), std::string::npos) << operand;
    std::string argument = expectClean("x := y at: (if c { 1 } else { 2 }) put: if d { 3 } else { 4 };");
    EXPECT_NE(argument.find("selector=at:put:"), std::string::npos) << argument;

    struct Case {
        const char* source;
        const char* code;
    };
    const Case cases[] = {
        {"x := if c { 1 };", "parse.ifNeedsElse"},
        {"x := 1 + if c { 1 } else { 2 };", "parse.conditionalOperand"},
        {"x := if c { 1 } else { 2 } foo;", "parse.conditionalOperand"},
        {"x := if c { y := 1; y } else { 2 };", "parse.armStatements"},
        {"x := if c { } else { 2 };", "parse.armValue"},
        {"if if c { 1 } else { 2 } { }", "parse.blockInCondition"},
    };
    for (const Case& c : cases) {
        std::string diagnostics;
        bobTest::dumpFirstItem(c.source, &diagnostics);
        EXPECT_NE(diagnostics.find(c.code), std::string::npos) << c.source << "\n" << diagnostics;
    }
    // The arm is skipped to its own '}', so nothing else is reported.
    std::string diagnostics;
    bobTest::dumpFirstItem("x := if c { y := 1; y } else { 2 };\nz := 3;", &diagnostics);
    EXPECT_EQ(diagnostics.find("parse.expected"), std::string::npos) << diagnostics;
}

// D17 (P19-04b): `case` where a value is expected, its entries and else holding one value each.
TEST(Parser, CaseExpressions)
{
    EXPECT_EQ(expectClean("x := case t of { Token number: { [n] n }  0: { fail e } } else { 2 };"),
              "Assign\n"
              "  target: Ident name=x\n"
              "  value: CaseExpr\n"
              "    cases: Case\n"
              "      subject: Ident name=t\n"
              "      entry: CaseEntry\n"
              "        label: Unary selector=number\n"
              "          receiver: Ident name=Token\n"
              "        body: Block\n"
              "          param: BlockParam name=n\n"
              "          statement: Ident name=n\n"
              "      entry: CaseEntry\n"
              "        label: Int value=0\n"
              "        body: Block\n"
              "          statement: Fail\n"
              "            value: Ident name=e\n"
              "      else: Int value=2\n");
    std::string statement = expectClean("case t of { 0: { a := 1; } }");
    EXPECT_EQ(statement.rfind("Case\n", 0), 0u) << statement;

    struct Case {
        const char* source;
        const char* code;
    };
    const Case cases[] = {
        {"x := 1 + case t of { 0: { 1 } } else { 2 };", "parse.conditionalOperand"},
        {"x := case t of { 0: { y := 1; y } } else { 2 };", "parse.armStatements"},
        {"x := case t of { 0: { } } else { 2 };", "parse.armValue"},
    };
    for (const Case& c : cases) {
        std::string diagnostics;
        bobTest::dumpFirstItem(c.source, &diagnostics);
        EXPECT_NE(diagnostics.find(c.code), std::string::npos) << c.source << "\n" << diagnostics;
    }
}

TEST(Parser, UnsafeIsAContextualKeyword)
{
    std::string group = expectClean("unsafe { x := p contents; }");
    EXPECT_NE(group.find("Group unsafe=true"), std::string::npos) << group;
    std::string value = expectClean("x := unsafe (p contents);");
    EXPECT_NE(value.find("AttributedExpr unsafe=true"), std::string::npos) << value;
    std::string both = expectClean("x := @[overflow: wrap] unsafe (a + b);");
    EXPECT_NE(both.find("AttributedExpr unsafe=true"), std::string::npos) << both;
    EXPECT_NE(both.find("overflow"), std::string::npos) << both;
    std::string wrapped = expectClean("@[overflow: wrap] unsafe { x := a + b; }");
    EXPECT_NE(wrapped.find("Group unsafe=true"), std::string::npos) << wrapped;

    // Anywhere else it's an ordinary name.
    std::string name = expectClean("unsafe := w unsafe + 1;");
    EXPECT_EQ(name.find("unsafe=true"), std::string::npos) << name;

    auto parsed = parse("{ class C {\n@[static] unsafe msg go { }\nunsafe msg unsafe { }\nmsg plain { }\nprivate { unsafe msg hidden { } }\n} }\n");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    std::string dump = bob::ast::dumpAstText(parsed->unit.unit);
    EXPECT_NE(dump.find("selector=go kind=unary unsafe=true"), std::string::npos) << dump;
    EXPECT_NE(dump.find("selector=unsafe kind=unary unsafe=true"), std::string::npos) << dump;
    EXPECT_NE(dump.find("selector=hidden kind=unary unsafe=true"), std::string::npos) << dump;
    EXPECT_EQ(dump.find("selector=plain kind=unary unsafe=true"), std::string::npos) << dump;
}

TEST(Parser, OldUnsafeAttributeIsAMigrationErrorWithAFix)
{
    const std::string source = "{ class C {\n@[static, unsafe] msg go { @[unsafe] { }\nx := @[unsafe] (y); }\n@[unsafe] @[static] msg two { }\n"
                               "@[unsafe, static] msg three { }\n} }\n";
    auto parsed = parse(source);
    std::vector<bob::lint::Edit> edits;
    size_t reported = 0;
    for (const bob::Diagnostic& diagnostic : parsed->diagnostics.diagnostics()) {
        EXPECT_EQ(diagnostic.code, "parse.unsafeAttribute");
        ++reported;
        for (const bob::FixIt& fix : diagnostic.fixIts) {
            edits.push_back({fix.range, fix.replacement});
        }
    }
    EXPECT_EQ(reported, 5u);
    EXPECT_EQ(bob::lint::applyEdits(source, edits),
              "{ class C {\n@[static] unsafe msg go { unsafe { }\nx := unsafe (y); }\n@[static] unsafe msg two { }\n"
              "@[static] unsafe msg three { }\n} }\n");
    // The construct is still treated as unsafe, so the old spelling causes no other errors.
    std::string dump = bob::ast::dumpAstText(parsed->unit.unit);
    EXPECT_NE(dump.find("selector=two kind=unary unsafe=true"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Group unsafe=true"), std::string::npos) << dump;
}

TEST(Parser, UnitLevelMessages)
{
    auto parsed = parse("program p, 1.0.0\n{\n    class C { @[static] msg make -> C { c: C; return c; } }\n    @[noalloc] unsafe msg go { }\n"
                        "    msg main -> int32 { return 0; }\n}\n");
    EXPECT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    auto& items = parsed->unit.unit->items;
    ASSERT_EQ(items.size(), 3u);
    EXPECT_EQ(items[1]->kind, bob::ast::NodeKind::messageDecl);
    EXPECT_EQ(items[2]->kind, bob::ast::NodeKind::messageDecl);
}

// D6: the `extends <unit>` wrapper and `@[static]` on the unit's messages are migration errors;
// the fix-its remove them and move the wrapper's lines out.
TEST(Parser, OldUnitWrapperIsAMigrationErrorWithAFix)
{
    const std::string source = "program tool, 1.0.0\n{\n    class C { @[static] msg make -> C { c: C; return c; } }\n"
                               "    extends tool {\n"
                               "        # helpers\n"
                               "        @[static, noalloc] msg twice: (n: int32) -> int32 { return n * 2; }\n"
                               "        @[static]\n"
                               "        msg main: (args: array) -> int32 {\n"
                               "            return self twice: 0;\n"
                               "        }\n"
                               "    }\n"
                               "    @[static] msg extra { }\n"
                               "    extends string { @[static] msg dashes -> string { return \"--\"; } }\n"
                               "}\n";
    auto parsed = parse(source);
    std::vector<bob::lint::Edit> edits;
    size_t wrappers = 0;
    size_t statics = 0;
    for (const bob::Diagnostic& diagnostic : parsed->diagnostics.diagnostics()) {
        wrappers += diagnostic.code == "parse.unitExtends" ? 1 : 0;
        statics += diagnostic.code == "parse.unitMessageStatic" ? 1 : 0;
        for (const bob::FixIt& fix : diagnostic.fixIts) {
            edits.push_back({fix.range, fix.replacement});
        }
    }
    EXPECT_EQ(wrappers, 1u) << parsed->diagnosticsText();
    EXPECT_EQ(statics, 3u) << parsed->diagnosticsText();
    const std::string fixed = bob::lint::applyEdits(source, edits);
    EXPECT_EQ(fixed, "program tool, 1.0.0\n{\n    class C { @[static] msg make -> C { c: C; return c; } }\n"
                     "    # helpers\n"
                     "    @[noalloc] msg twice: (n: int32) -> int32 { return n * 2; }\n"
                     "    msg main: (args: array) -> int32 {\n"
                     "        return self twice: 0;\n"
                     "    }\n"
                     "    msg extra { }\n"
                     "    extends string { @[static] msg dashes -> string { return \"--\"; } }\n"
                     "}\n");
    auto again = parse(fixed);
    EXPECT_EQ(again->diagnostics.errorCount(), 0u) << again->diagnosticsText();
}

// D7: `label: (name: Type)`, or `label: (Type)` when the name is the label.
TEST(Parser, ParameterBindings)
{
    auto parsed = parse("{ class C {\n"
                        "msg firstOver: (limit: int32) among: (values: array of: int32) -> int32 { return 0; }\n"
                        "msg toString: (t: int32) isFat: (bool) -> string { return \"\"; }\n"
                        "msg + (other: C) -> C { return self; }\n"
                        "msg count := (n: int64) { }\n"
                        "msg peek: (p: [pointer to: uint8]?) { }\n"
                        "} }");
    ASSERT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    auto classDecl = static_cast<bob::ast::ClassDecl*>(parsed->unit.unit->items[0]);
    auto param = [&](size_t message, size_t index) {
        auto decl = static_cast<bob::ast::MessageDecl*>(classDecl->members[message]);
        return static_cast<bob::ast::MessageParam*>(decl->params[index]);
    };
    EXPECT_EQ(static_cast<bob::ast::MessageDecl*>(classDecl->members[0])->selector, "firstOver:among:");
    EXPECT_EQ(param(0, 1)->label, "among");
    EXPECT_EQ(param(0, 1)->name, "values");
    EXPECT_EQ(param(0, 1)->type->kind, bob::ast::NodeKind::typeMessage);
    EXPECT_EQ(param(1, 1)->label, "isFat");
    EXPECT_EQ(param(1, 1)->name, "isFat");
    EXPECT_EQ(param(2, 0)->name, "other");
    EXPECT_EQ(param(3, 0)->name, "n");
    EXPECT_EQ(param(4, 0)->type->kind, bob::ast::NodeKind::optionalType);

    auto unnamed = parse("{ class C { msg + (C) -> C { return self; } } }");
    EXPECT_NE(unnamed->diagnosticsText().find("a parameter name, as in '(other: Point)'"), std::string::npos) << unnamed->diagnosticsText();
}

TEST(Parser, OldParametersAreAMigrationErrorWithAFix)
{
    const std::string source = "{ class C {\n"
                               "msg at: i:int64 put: value:int32 -> int32 { return value; }\n"
                               "msg toString: t:int32 isFat:bool -> string { return \"\"; }\n"
                               "msg sum: nums:[array of: int32] each: f:{ int32 } { }\n"
                               "msg + other:C -> C { return self; }\n"
                               "msg count := n:int64 { }\n"
                               "msg peek: p:[pointer to: uint8]? same: same:int32 { }\n"
                               "msg mixed: (a: int32) with: b:int32 { }\n"
                               "} }";
    auto parsed = parse(source);
    std::vector<bob::lint::Edit> edits;
    size_t reported = 0;
    for (const bob::Diagnostic& diagnostic : parsed->diagnostics.diagnostics()) {
        EXPECT_EQ(diagnostic.code, "parse.oldParameter");
        ++reported;
        for (const bob::FixIt& fix : diagnostic.fixIts) {
            edits.push_back({fix.range, fix.replacement});
        }
    }
    EXPECT_EQ(reported, 7u);
    const std::string fixed = bob::lint::applyEdits(source, edits);
    EXPECT_EQ(fixed, "{ class C {\n"
                     "msg at: (i: int64) put: (value: int32) -> int32 { return value; }\n"
                     "msg toString: (t: int32) isFat: (bool) -> string { return \"\"; }\n"
                     "msg sum: (nums: array of: int32) each: (f: block { int32 }) { }\n"
                     "msg + (other: C) -> C { return self; }\n"
                     "msg count := (n: int64) { }\n"
                     "msg peek: (p: [pointer to: uint8]?) same: (int32) { }\n"
                     "msg mixed: (a: int32) with: (b: int32) { }\n"
                     "} }");
    auto again = parse(fixed);
    EXPECT_EQ(again->diagnostics.errorCount(), 0u) << again->diagnosticsText();
}

// D8.1: `async` in front of a send; a contextual word, so it still works as a name.
TEST(Parser, AsyncMarksASend)
{
    EXPECT_EQ(expectClean("t := async account withdraw: 20;"),
              "Assign\n"
              "  target: Ident name=t\n"
              "  value: AttributedExpr async=true\n"
              "    expression: Keyword selector=withdraw:\n"
              "      receiver: Ident name=account\n"
              "      argument: Int value=20\n");
    EXPECT_EQ(expectClean("jobs add: async self step;"),
              "ExprStmt\n"
              "  expression: Keyword selector=add:\n"
              "    receiver: Ident name=jobs\n"
              "    argument: AttributedExpr async=true\n"
              "      expression: Unary selector=step\n"
              "        receiver: Self\n");
    EXPECT_EQ(expectClean("async := 1;"),
              "Assign\n"
              "  target: Ident name=async\n"
              "  value: Int value=1\n");
    EXPECT_EQ(expectClean("x := async foo: 2;"),
              "Assign\n"
              "  target: Ident name=x\n"
              "  value: Keyword selector=foo:\n"
              "    receiver: Ident name=async\n"
              "    argument: Int value=2\n");
}

// D8.2: `send ifFailed { [e] … }` is a clause on the whole send in front of it.
TEST(Parser, FailureHandlerIsAClause)
{
    EXPECT_EQ(expectClean("n := self parse: s ifFailed { [e] 0 };"),
              "Assign\n"
              "  target: Ident name=n\n"
              "  value: Keyword selector=ifFailed failureHandler=true\n"
              "    receiver: Keyword selector=parse:\n"
              "      receiver: Self\n"
              "      argument: Ident name=s\n"
              "    argument: Block\n"
              "      param: BlockParam name=e\n"
              "      statement: ExprStmt\n"
              "        expression: Int value=0\n");
    EXPECT_EQ(expectClean("t wait ifFailed { };"),
              "ExprStmt\n"
              "  expression: Keyword selector=ifFailed failureHandler=true\n"
              "    receiver: Unary selector=wait\n"
              "      receiver: Ident name=t\n"
              "    argument: Block\n");

    const std::string source = "{ n := self parse: s ifFailed: { [e] 0 }; m := t wait ifFailed:{ 1 }; }";
    auto parsed = parse(source);
    std::vector<bob::lint::Edit> edits;
    for (const bob::Diagnostic& diagnostic : parsed->diagnostics.diagnostics()) {
        EXPECT_EQ(diagnostic.code, "parse.oldFailureHandler");
        for (const bob::FixIt& fix : diagnostic.fixIts) {
            edits.push_back({fix.range, fix.replacement});
        }
    }
    EXPECT_EQ(parsed->diagnostics.errorCount(), 2u);
    EXPECT_EQ(bob::lint::applyEdits(source, edits), "{ n := self parse: s ifFailed { [e] 0 }; m := t wait ifFailed{ 1 }; }");

    auto inCondition = parse("{ if self parse: s ifFailed { false } { } }");
    EXPECT_NE(inCondition->diagnosticsText().find("parse.blockInCondition"), std::string::npos) << inCondition->diagnosticsText();
}

// Brackets group a type message that is another type's argument or comes before `?`, and nothing else.
TEST(Parser, TypeBracketsOnlyGroupTypeMessages)
{
    auto kept = parse("{ record R { a: array of: [Task of: int32]; b: [array of: int32]?; c: array of: uint8 by: [0 to: 3]; "
                      "d: tuple [count: int32]; e: tuple [int32, string]; }\nclass C { msg f -> [pointer to: uint8]? { return nil; } } }");
    EXPECT_EQ(kept->diagnostics.errorCount(), 0u) << kept->diagnosticsText();

    const std::string source = "{ record R { a: [array of: int32]; b: [Point]?; c: array of: [int32]; d: [ cFunction { int32 } ]?; }\n"
                               "type T := [set of: uint8];\nclass C { msg f -> [array of: int32] { x: [Point] := p; return x; } } }";
    auto parsed = parse(source);
    std::vector<bob::lint::Edit> edits;
    size_t reported = 0;
    for (const bob::Diagnostic& diagnostic : parsed->diagnostics.diagnostics()) {
        EXPECT_EQ(diagnostic.code, "parse.typeBrackets");
        ++reported;
        for (const bob::FixIt& fix : diagnostic.fixIts) {
            edits.push_back({fix.range, fix.replacement});
        }
    }
    EXPECT_EQ(reported, 7u) << parsed->diagnosticsText();
    EXPECT_EQ(bob::lint::applyEdits(source, edits),
              "{ record R { a: array of: int32; b: Point?; c: array of: int32; d: cFunction { int32 }?; }\n"
              "type T := set of: uint8;\nclass C { msg f -> array of: int32 { x: Point := p; return x; } } }");
}

// `block { … }` and `tuple [ … ]` are types; bare braces are code, and bare brackets in a type a list or a group.
TEST(Parser, BlockAndTupleTypesStartWithAWord)
{
    auto fine = parse("{ class C { public { a: block { int32 }?; b: array of: block { int32 }; c: cFunction { int32 }; d: @[noalloc] block { uint8 }; e: block { }; "
                      "f: array of: tuple [int32, string]; g: hashtable keys: tuple [name: string, owner: uint64] values: Prop; h: tuple [int32, string]?; "
                      "i: Cache of: [string, Image]; j: RingBuffer of: [Packet, 64]; k: Delegate of: tuple [sender: View, at: Point]; l: n.Cache of: [Key: string, Value: int32]; "
                      "m: tuple [count: int32]; o: array of: int32 by: [0 to: 3]; p: Cache of: [tuple [int32, int32], block { int32 }]; q: [array of: block { }]?; }\n"
                      "msg sort: (before: block { a: T, b: T -> bool }) { x := { [a, b] return a < b; }; }\n"
                      "msg pick: (f: block { tuple [a: T, b: T] -> bool }) -> tuple [low: int32, high: int32] { t: tuple [int32, string] := [1, \"one\"]; [a, b] := t; return t; }\n"
                      "msg adder: (n: int32) -> block { int32 -> block { int32 -> int32 } } { for [k, v] in d { } }\n"
                      "msg bare: (f: block) { tuple := 1; block := tuple; } }\n"
                      "type Order := block { Date, Date -> bool };\ntype Both := tuple [int32, string]; type H := @[noalloc] block { }; }");
    EXPECT_EQ(fine->diagnostics.errorCount(), 0u) << fine->diagnosticsText();
    // The tree is the one the old spelling made.
    std::string old;
    EXPECT_EQ(dumpFirstItem("f: block { int32, tuple [a: int32, b: bool] -> bool };", nullptr), dumpFirstItem("f: { int32, [a: int32, b: bool] -> bool };", &old));

    // Every bare one is reported and still read, so one pass of the fixes converts a file.
    const std::string source =
        "{ class C { public { a: { int32 }?; b: array of: { -> int32 }; d: @[noalloc] { uint8 }; e: { }; f: array of: [int32, string]; "
        "g: hashtable keys: [name: string] values: { }; h: [int32, string]?; i: Cache of: [[int32, int32], { int32 }]; k: slice of: [x: int32]; }\n"
        "msg pick: (f: { [a: T, b: T] -> bool }) -> [low: int32, high: int32] { t: [int32, string] := [1, \"one\"]; g := { [e: { int32 }] e run: 1; }; } }\n"
        "generic [K: type, V: type] { extends array of: [K, V] { } }\n type Order := { Date -> { Date } }; }";
    auto parsed = parse(source);
    std::vector<bob::lint::Edit> edits;
    for (const bob::Diagnostic& diagnostic : parsed->diagnostics.diagnostics()) {
        EXPECT_TRUE(diagnostic.code == "parse.blockTypeWord" || diagnostic.code == "parse.tupleTypeWord") << diagnostic.code;
        for (const bob::FixIt& fix : diagnostic.fixIts) {
            edits.push_back({fix.range, fix.replacement});
        }
    }
    const std::string text = parsed->diagnosticsText();
    EXPECT_NE(text.find("a block type starts with 'block': 'block { int32 -> bool }' [parse.blockTypeWord]"), std::string::npos) << text;
    EXPECT_NE(text.find("a tuple type starts with 'tuple': 'tuple [int32, string]' [parse.tupleTypeWord]"), std::string::npos) << text;
    const std::string fixed = bob::lint::applyEdits(source, edits);
    EXPECT_EQ(fixed,
              "{ class C { public { a: block { int32 }?; b: array of: block { -> int32 }; d: @[noalloc] block { uint8 }; e: block { }; f: array of: tuple [int32, string]; "
              "g: hashtable keys: tuple [name: string] values: block { }; h: tuple [int32, string]?; i: Cache of: [tuple [int32, int32], block { int32 }]; k: slice of: tuple [x: int32]; }\n"
              "msg pick: (f: block { tuple [a: T, b: T] -> bool }) -> tuple [low: int32, high: int32] { t: tuple [int32, string] := [1, \"one\"]; g := { [e: block { int32 }] e run: 1; }; } }\n"
              "generic [K: type, V: type] { extends array of: tuple [K, V] { } }\n type Order := block { Date -> block { Date } }; }");
    EXPECT_EQ(parse(fixed)->diagnostics.errorCount(), 0u) << parse(fixed)->diagnosticsText();

    // Only a generic's list may hold a constant.
    EXPECT_NE(parse("{ record R { a: array of: tuple [int32, 64]; } }")->diagnosticsText().find("parse.expectedType"), std::string::npos);

    for (const char* one : {"{ record R { a: tuple [int32]; } }", "{ record R { a: Vector of: tuple [int32]; } }"}) {
        auto single = parse(one);
        EXPECT_EQ(single->diagnostics.errorCount(), 1u) << single->diagnosticsText();
        EXPECT_NE(single->diagnosticsText().find("a tuple of one part needs a name for it, as in 'tuple [count: int32]'; without one, write just the type [parse.tupleTypeParts]"),
                  std::string::npos) << single->diagnosticsText();
    }
}

TEST(Parser, OldResultSpellingIsReportedWithTheNewOne)
{
    struct Case {
        const char* source;
        const char* spelling;
    };
    const Case cases[] = {
        {"f: block { int32 [bool] };", "'-> bool'"},
        {"f: block { [array of: int32] };", "'-> array of: int32'"},
        {"f: cFunction { int32 [int32] };", "'-> int32'"},
    };
    for (const Case& c : cases) {
        std::string diagnostics;
        std::string dump = dumpFirstItem(c.source, &diagnostics);
        EXPECT_NE(diagnostics.find("parse.oldResultType"), std::string::npos) << c.source << "\n" << diagnostics;
        EXPECT_NE(diagnostics.find(c.spelling), std::string::npos) << c.source << "\n" << diagnostics;
        EXPECT_NE(dump.find("result:"), std::string::npos) << dump;
    }

    auto parsed = parse("{ class C { msg a [[pointer to: uint8]?] { } msg b [int32, string] { } } }");
    std::string diagnostics = parsed->diagnosticsText();
    EXPECT_NE(diagnostics.find("'-> [pointer to: uint8]?'"), std::string::npos) << diagnostics;
    EXPECT_NE(diagnostics.find("'-> tuple [int32, string]'"), std::string::npos) << diagnostics;
    std::string dump = bob::ast::dumpAstText(parsed->unit.unit);
    EXPECT_NE(dump.find("returns: Optional"), std::string::npos) << dump;
    EXPECT_NE(dump.find("returns: Tuple"), std::string::npos) << dump;
}

TEST(Parser, ShiftsBindLikeMultiplication)
{
    EXPECT_EQ(expectClean("v := 1 + x shl 2;"),
              "Assign\n"
              "  target: Ident name=v\n"
              "  value: Binary selector=+\n"
              "    receiver: Int value=1\n"
              "    argument: Binary selector=shl\n"
              "      receiver: Ident name=x\n"
              "      argument: Int value=2\n");
}

TEST(Parser, NotEqualIsAComparison)
{
    EXPECT_EQ(expectClean("a + 1 <> b;"),
              "ExprStmt\n"
              "  expression: Binary selector=<>\n"
              "    receiver: Binary selector=+\n"
              "      receiver: Ident name=a\n"
              "      argument: Int value=1\n"
              "    argument: Ident name=b\n");
}

TEST(Parser, LogicalOperatorsAreLowest)
{
    EXPECT_EQ(expectClean("a < 1 or b and c;"),
              "ExprStmt\n"
              "  expression: Binary selector=or\n"
              "    receiver: Binary selector=<\n"
              "      receiver: Ident name=a\n"
              "      argument: Int value=1\n"
              "    argument: Binary selector=and\n"
              "      receiver: Ident name=b\n"
              "      argument: Ident name=c\n");
}

TEST(Parser, UnaryBindsTightest)
{
    EXPECT_EQ(expectClean("4 + 5 toString;"),
              "ExprStmt\n"
              "  expression: Binary selector=+\n"
              "    receiver: Int value=4\n"
              "    argument: Unary selector=toString\n"
              "      receiver: Int value=5\n");
}

// P32-01: `( … )` that may name a type keeps both readings; one that no message can be is a type at once.
TEST(Parser, TypeMessagesInParentheses)
{
    const auto valueOf = [](const bob::parser::ParsedUnit& unit) {
        const bob::ast::Node* found = nullptr;
        std::vector<const bob::ast::Node*> pending{unit.unit};
        while (!pending.empty()) {
            const bob::ast::Node* node = pending.back();
            pending.pop_back();
            found = found == nullptr && node->kind == bob::ast::NodeKind::keywordSend ? node : found;
            for (const auto& child : bob::ast::childrenOf(node)) {
                pending.push_back(child.node);
            }
        }
        return bob::ast::nodeCast<bob::ast::KeywordSend>(found);
    };
    struct Case {
        const char* expression;
        bool hasType;
        bool isType;
    };
    const Case cases[] = {
        {"(Box of: int32)", true, false}, {"(a.Box of: [K: int32, V: b.C])", true, false}, {"(hashtable keys: string values: int32)", true, false},
        {"(Box of: int32?)", true, true}, {"(Box of: [array of: int32])", true, false}, {"(Box of: block { int32 -> bool })", true, true},
        {"(Box of: tuple [int32, string])", true, true}, {"(a.Box of: array of: int32?)", true, true},
        {"Box of: int32", false, false}, {"(box of: \"a\")", false, false}, {"(box of: (y foo: 1))", false, false}, {"(box at: int32)", false, false},
    };
    for (const Case& c : cases) {
        auto parsed = parse(std::string("{ x := ") + c.expression + "; }");
        EXPECT_EQ(parsed->diagnostics.errorCount(), 0u) << c.expression << "\n" << (parsed->diagnostics.diagnostics().empty() ? "" : parsed->diagnostics.diagnostics().front().message);
        const bob::ast::KeywordSend* send = valueOf(parsed->unit);
        ASSERT_NE(send, nullptr) << c.expression;
        EXPECT_EQ(send->type != nullptr, c.hasType) << c.expression;
        EXPECT_EQ(send->isType, c.isType) << c.expression;
        if (send->type != nullptr) {
            EXPECT_EQ(send->type->parent, send);
            EXPECT_EQ(send->type->range.begin, send->range.begin) << c.expression;
            EXPECT_EQ(send->type->range.end, send->range.end) << c.expression;
            // A generic block's copy has both readings too.
            auto copy = static_cast<const bob::ast::KeywordSend*>(bob::ast::cloneTree(*parsed->unit.arena, send, 1));
            ASSERT_NE(copy->type, send->type);
            EXPECT_EQ(copy->type->parent, copy);
            EXPECT_EQ(copy->receiver->parent, copy);
            EXPECT_EQ(bob::ast::childrenOf(copy->type).front().node->parent, copy->type);
        }
    }
    // Each level is read twice, not each level twice as often as the one around it.
    std::string deep = "1 + 1";
    for (int i = 0; i < 120; ++i) {
        deep = "(box of: " + deep + ")";
    }
    EXPECT_EQ(parse("{ x := " + deep + "; }")->diagnostics.errorCount(), 0u);
}

TEST(Parser, KeywordSendJoinsSelector)
{
    EXPECT_EQ(expectClean("d at: i + 1 put: v name;"),
              "ExprStmt\n"
              "  expression: Keyword selector=at:put:\n"
              "    receiver: Ident name=d\n"
              "    argument: Binary selector=+\n"
              "      receiver: Ident name=i\n"
              "      argument: Int value=1\n"
              "    argument: Unary selector=name\n"
              "      receiver: Ident name=v\n");
}

TEST(Parser, ContextualWordsAreOrdinaryMessages)
{
    EXPECT_EQ(expectClean("k := obj class;"),
              "Assign\n"
              "  target: Ident name=k\n"
              "  value: Unary selector=class\n"
              "    receiver: Ident name=obj\n");
}

TEST(Parser, NegativeLiteralAndSubtraction)
{
    EXPECT_EQ(expectClean("x := a -1 max: -2;"),
              "Assign\n"
              "  target: Ident name=x\n"
              "  value: Keyword selector=max:\n"
              "    receiver: Binary selector=-\n"
              "      receiver: Ident name=a\n"
              "      argument: Int value=1\n"
              "    argument: Int value=-2\n");
}

TEST(Parser, Declarations)
{
    EXPECT_EQ(expectClean("x: int32;"), "VarDecl name=x\n  type: Type name=int32\n");
    EXPECT_EQ(expectClean("y : int32 := 4;"), "VarDecl name=y\n  type: Type name=int32\n  init: Int value=4\n");
    EXPECT_EQ(expectClean("p: Foo? := nil;"), "VarDecl name=p\n  type: Optional\n    inner: Type name=Foo\n  init: Nil\n");
}

TEST(Parser, FieldAccessAssignment)
{
    EXPECT_EQ(expectClean("p.hdr.kind := 6;"),
              "Assign\n"
              "  target: FieldAccess field=kind\n"
              "    receiver: FieldAccess field=hdr\n"
              "      receiver: Ident name=p\n"
              "  value: Int value=6\n");
}

TEST(Parser, ReturnWithSeveralValues)
{
    EXPECT_EQ(expectClean("return 100, \"hello\";"), "Return\n  value: Int value=100\n  value: String value=\"hello\"\n");
}

TEST(Parser, BlockWithTypedParameter)
{
    EXPECT_EQ(expectClean("sq := { [i: int32, j] i * j };"),
              "Assign\n"
              "  target: Ident name=sq\n"
              "  value: Block\n"
              "    param: BlockParam name=i\n"
              "      type: Type name=int32\n"
              "    param: BlockParam name=j\n"
              "    statement: ExprStmt\n"
              "      expression: Binary selector=*\n"
              "        receiver: Ident name=i\n"
              "        argument: Ident name=j\n");
}

TEST(Parser, BlockParametersWithoutTypes)
{
    EXPECT_EQ(expectClean("f := { [a, b] a };"),
              "Assign\n"
              "  target: Ident name=f\n"
              "  value: Block\n"
              "    param: BlockParam name=a\n"
              "    param: BlockParam name=b\n"
              "    statement: ExprStmt\n"
              "      expression: Ident name=a\n");
}

TEST(Parser, BlockParameterTypesMayBeTypeMessages)
{
    std::string dump = expectClean("f := { [xs: array of: int32, n] n };");
    EXPECT_NE(dump.find("param: BlockParam name=xs\n"), std::string::npos) << dump;
    EXPECT_NE(dump.find("param: BlockParam name=n\n"), std::string::npos) << dump;
}

TEST(Parser, OldBlockParameterSyntaxIsRejected)
{
    std::string diagnostics;
    dumpFirstItem("f := { :a :b | a };", &diagnostics);
    EXPECT_NE(diagnostics.find("parse.oldBlockParameters"), std::string::npos) << diagnostics;
    diagnostics.clear();
    dumpFirstItem("f := { [] 1 };", &diagnostics);
    EXPECT_NE(diagnostics.find("parse.emptyBlockParameters"), std::string::npos) << diagnostics;
}

TEST(Parser, BlockReceiverOnSameLine)
{
    EXPECT_EQ(expectClean("{ i < 10 } whileTrue: { i := i + 1; };"),
              "ExprStmt\n"
              "  expression: Keyword selector=whileTrue:\n"
              "    receiver: Block\n"
              "      statement: ExprStmt\n"
              "        expression: Binary selector=<\n"
              "          receiver: Ident name=i\n"
              "          argument: Int value=10\n"
              "    argument: Block\n"
              "      statement: Assign\n"
              "        target: Ident name=i\n"
              "        value: Binary selector=+\n"
              "          receiver: Ident name=i\n"
              "          argument: Int value=1\n");
}

TEST(Parser, StatementGroupEndsAtNewline)
{
    auto parsed = parse("{\n@[overflow: wrap] {\n a := a + b;\n}\nx: int32;\nn := 1;\n}");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    ASSERT_EQ(parsed->unit.unit->items.size(), 3u);
    EXPECT_EQ(bob::ast::dumpAstText(parsed->unit.unit->items[0]),
              "Group\n"
              "  attribute: Attribute name=overflow\n"
              "    value: Ident name=wrap\n"
              "  statement: Assign\n"
              "    target: Ident name=a\n"
              "    value: Binary selector=+\n"
              "      receiver: Ident name=a\n"
              "      argument: Ident name=b\n");
    EXPECT_EQ(parsed->unit.unit->items[1]->kind, bob::ast::NodeKind::variableDecl);
}

TEST(Parser, AttributedExpression)
{
    EXPECT_EQ(expectClean("h := @[overflow: wrap] (h * 31);"),
              "Assign\n"
              "  target: Ident name=h\n"
              "  value: AttributedExpr\n"
              "    attribute: Attribute name=overflow\n"
              "      value: Ident name=wrap\n"
              "    expression: Binary selector=*\n"
              "      receiver: Ident name=h\n"
              "      argument: Int value=31\n");
}

TEST(Parser, CaseStatementWithPascalLabels)
{
    EXPECT_EQ(expectClean("case c of {\n Color red, Color green: { self go; }\n (1 to: 9): { }\n int32: { [n] n }\n} else {\n x := 1;\n}"),
              "Case\n"
              "  subject: Ident name=c\n"
              "  entry: CaseEntry\n"
              "    label: Unary selector=red\n"
              "      receiver: Ident name=Color\n"
              "    label: Unary selector=green\n"
              "      receiver: Ident name=Color\n"
              "    body: Block\n"
              "      statement: ExprStmt\n"
              "        expression: Unary selector=go\n"
              "          receiver: Self\n"
              "  entry: CaseEntry\n"
              "    label: Keyword selector=to:\n"
              "      receiver: Int value=1\n"
              "      argument: Int value=9\n"
              "    body: Block\n"
              "  entry: CaseEntry\n"
              "    label: Ident name=int32\n"
              "    body: Block\n"
              "      param: BlockParam name=n\n"
              "      statement: ExprStmt\n"
              "        expression: Ident name=n\n"
              "  else: Group\n"
              "    statement: Assign\n"
              "      target: Ident name=x\n"
              "      value: Int value=1\n");
}

TEST(Parser, CaseSubjectCanBeAnExpression)
{
    std::string dump = expectClean("case self state next of { Color blue : { } 0: { } }");
    EXPECT_NE(dump.find("subject: Unary selector=next\n    receiver: Unary selector=state"), std::string::npos) << dump;
    EXPECT_NE(dump.find("label: Unary selector=blue"), std::string::npos) << dump;
    EXPECT_NE(dump.find("label: Int value=0"), std::string::npos) << dump;
}

TEST(Parser, CaseNeedsOf)
{
    std::string diagnostics;
    dumpFirstItem("case c { }", &diagnostics);
    EXPECT_NE(diagnostics.find("'of' after the case subject"), std::string::npos) << diagnostics;
}

TEST(Parser, IfElseIfElse)
{
    EXPECT_EQ(expectClean("if a > b {\n m := a;\n} else if a = b {\n} else {\n m := b;\n}"),
              "If\n"
              "  condition: Binary selector=>\n"
              "    receiver: Ident name=a\n"
              "    argument: Ident name=b\n"
              "  then: Group\n"
              "    statement: Assign\n"
              "      target: Ident name=m\n"
              "      value: Ident name=a\n"
              "  else: If\n"
              "    condition: Binary selector==\n"
              "      receiver: Ident name=a\n"
              "      argument: Ident name=b\n"
              "    then: Group\n"
              "    else: Group\n"
              "      statement: Assign\n"
              "        target: Ident name=m\n"
              "        value: Ident name=b\n");
}

TEST(Parser, IfConditionWithKeywordSend)
{
    EXPECT_EQ(expectClean("if items includes: x {\n}"),
              "If\n"
              "  condition: Keyword selector=includes:\n"
              "    receiver: Ident name=items\n"
              "    argument: Ident name=x\n"
              "  then: Group\n");
}

TEST(Parser, WhileLoopBreakContinue)
{
    EXPECT_EQ(expectClean("while i < 10 {\n continue;\n}\nloop {\n break;\n}"),
              "While\n"
              "  condition: Binary selector=<\n"
              "    receiver: Ident name=i\n"
              "    argument: Int value=10\n"
              "  body: Group\n"
              "    statement: Continue\n");
    auto parsed = parse("{ loop { break; } }");
    EXPECT_EQ(bob::ast::dumpAstText(parsed->unit.unit->items.front()), "Loop\n  body: Group\n    statement: Break\n");
}

TEST(Parser, ForInWithOptionalType)
{
    EXPECT_EQ(expectClean("for i in 1 to: 10 {\n}"),
              "For variable=i\n"
              "  iterable: Keyword selector=to:\n"
              "    receiver: Int value=1\n"
              "    argument: Int value=10\n"
              "  body: Group\n");
    EXPECT_EQ(expectClean("for c: Color in Color {\n}"),
              "For variable=c\n"
              "  type: Type name=Color\n"
              "  iterable: Ident name=Color\n"
              "  body: Group\n");
    EXPECT_EQ(expectClean("for b : uint8 in bytes {\n}"),
              "For variable=b\n"
              "  type: Type name=uint8\n"
              "  iterable: Ident name=bytes\n"
              "  body: Group\n");
}

TEST(Parser, ControlBodiesNeedBraces)
{
    const char* cases[] = {"if a b := 1;", "if a { } else b := 1;", "while a x foo;", "for i in items return;", "loop break;",
                           "case c of { 1: x; }"};
    for (const char* source : cases) {
        std::string diagnostics;
        dumpFirstItem(source, &diagnostics);
        EXPECT_NE(diagnostics.find("parse.expected"), std::string::npos) << source << "\n" << diagnostics;
    }
    std::string diagnostics;
    dumpFirstItem("if a > b return 1;", &diagnostics);
    EXPECT_NE(diagnostics.find("parse.expectedBraces"), std::string::npos) << diagnostics;
}

TEST(Parser, BlockInConditionMustBeParenthesised)
{
    std::string diagnostics;
    dumpFirstItem("if items detect: { [e] e } {\n}", &diagnostics);
    EXPECT_NE(diagnostics.find("parse.blockInCondition"), std::string::npos) << diagnostics;
    EXPECT_EQ(expectClean("if (items anySatisfy: { [e] e }) {\n}").substr(0, 3), "If\n");
}

TEST(Parser, ControlWordsAreReserved)
{
    std::string diagnostics;
    dumpFirstItem("in := 3;", &diagnostics);
    EXPECT_NE(diagnostics.find("parse.expected"), std::string::npos) << diagnostics;
}

TEST(Parser, TypeMessagesInTypePositions)
{
    EXPECT_EQ(expectClean("sector: array of: uint8 by: [0 to: 511];"),
              "VarDecl name=sector\n"
              "  type: TypeMessage selector=of:by:\n"
              "    receiver: Type name=array\n"
              "    argument: Type name=uint8\n"
              "    argument: TypeMessage selector=to:\n"
              "      receiver: Int value=0\n"
              "      argument: Int value=511\n");
    EXPECT_EQ(expectClean("w: Day mon to: Day fri;"),
              "VarDecl name=w\n"
              "  type: TypeMessage selector=to:\n"
              "    receiver: Unary selector=mon\n"
              "      receiver: Ident name=Day\n"
              "    argument: Unary selector=fri\n"
              "      receiver: Ident name=Day\n");
}

TEST(Parser, ConstantAloneIsNotAType)
{
    std::string diagnostics;
    dumpFirstItem("x: 5;", &diagnostics);
    EXPECT_NE(diagnostics.find("parse.expectedType"), std::string::npos) << diagnostics;
}

TEST(Parser, TupleAndGroupTypes)
{
    auto parsed = parse("{ class C { msg a -> bool { } msg b -> tuple [int32, string] { } msg c -> tuple [count: int32, name: string] { } } }");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    std::string dump = bob::ast::dumpAstText(parsed->unit.unit);
    EXPECT_NE(dump.find("selector=a kind=unary\n      returns: Type name=bool"), std::string::npos) << dump;
    EXPECT_NE(dump.find("returns: Tuple\n        element: TupleElement\n          type: Type name=int32"), std::string::npos) << dump;
    EXPECT_NE(dump.find("element: TupleElement name=count"), std::string::npos) << dump;
}

TEST(Parser, MessageDeclarationForms)
{
    auto parsed = parse("{ class C {\n"
                        "  msg increment { }\n"
                        "  msg + (other: Point) -> Point { }\n"
                        "  msg toString : (t: int32) isFat: (bool) -> string { }\n"
                        "  msg at: (i: int64) put: (value: int32) -> int32 { }\n"
                        "  msg sum: (nums: array of: int32) -> int64 { }\n"
                        "  msg area -> real64;\n"
                        "  msg names -> array of: string { }\n"
                        "  msg buf -> [pointer to: uint8]?;\n"
                        "} }");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    std::string dump = bob::ast::dumpAstText(parsed->unit.unit);
    EXPECT_NE(dump.find("Message selector=increment kind=unary"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Message selector=+ kind=binary\n      param: Param name=other"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Message selector=toString:isFat: kind=keyword\n      param: Param label=toString name=t"), std::string::npos) << dump;
    EXPECT_NE(dump.find("param: Param name=isFat\n        type: Type name=bool"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Message selector=at:put:"), std::string::npos) << dump;
    EXPECT_NE(dump.find("param: Param label=put name=value"), std::string::npos) << dump;
    EXPECT_NE(dump.find("param: Param label=sum name=nums\n        type: TypeMessage selector=of:"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Message selector=area kind=unary required=true"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Message selector=names kind=unary\n      returns: TypeMessage selector=of:"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Message selector=buf kind=unary required=true\n      returns: Optional"), std::string::npos) << dump;
}

TEST(Parser, DuplicateParameterName)
{
    auto parsed = parse("{ class C { msg a: (x: int32) b: (x: int32) { } } }");
    EXPECT_NE(parsed->diagnosticsText().find("parse.duplicateParameter"), std::string::npos);
}

TEST(Parser, EnumsAndTypeAliases)
{
    auto parsed = parse("{ enum Color { red; green := 5; blue; }\n"
                        "enum PciClass: uint8 { storage := 0x01; }\n"
                        "type Port : uint16 := 1 to: 65535;\n"
                        "@[alias] type Handle := uint64;\n"
                        "type HBRUSH := opaque inherits HGDIOBJ; }");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    std::string dump = bob::ast::dumpAstText(parsed->unit.unit);
    EXPECT_NE(dump.find("Enum name=Color\n    member: EnumMember name=red\n    member: EnumMember name=green\n      value: Int value=5"),
              std::string::npos)
        << dump;
    EXPECT_NE(dump.find("Enum name=PciClass\n    storage: Type name=uint8"), std::string::npos) << dump;
    EXPECT_NE(dump.find("TypeAlias name=Port\n    storage: Type name=uint16\n    type: TypeMessage selector=to:"), std::string::npos) << dump;
    EXPECT_NE(dump.find("TypeAlias name=Handle\n    attribute: Attribute name=alias"), std::string::npos) << dump;
    EXPECT_NE(dump.find("TypeAlias name=HBRUSH\n    type: Type name=opaque\n    inherits: Type name=HGDIOBJ"), std::string::npos) << dump;
}

TEST(Parser, UnitHeader)
{
    auto parsed = parse("@[overflow: wrap] module kernel.mm, 0.1.0\nimport core.io;\nimport core.x, 2.0;\n{ }");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    EXPECT_EQ(bob::ast::dumpAstText(parsed->unit.unit),
              "Unit kind=module name=kernel.mm version=0.1.0\n"
              "  attribute: Attribute name=overflow\n"
              "    value: Ident name=wrap\n"
              "  import: Import name=core.io\n"
              "  import: Import name=core.x version=2.0\n");
}

TEST(Parser, UseLines)
{
    auto parsed = parse("program app, 1.0.0\nimport io;\nuse io.net;\nuse io.net.http { Request, Response };\nuse w := io.tcp;\n"
                        "{\n    namespace net.http { record R { v: int32; } }\n}");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    EXPECT_EQ(bob::ast::dumpAstText(parsed->unit.unit),
              "Unit kind=program name=app version=1.0.0\n"
              "  import: Import name=io\n"
              "  use: Use path=io.net\n"
              "  use: Use path=io.net.http names=\"Request Response\"\n"
              "  use: Use path=io.tcp alias=w\n"
              "  item: Namespace name=net.http\n"
              "    item: Record name=R\n"
              "      field: Field name=v\n"
              "        type: Type name=int32\n");
}

TEST(Parser, MissingSemicolonIsReportedButParsingContinues)
{
    auto parsed = parse("{ a := 1\nb := 2; }");
    std::string diagnostics = parsed->diagnosticsText();
    EXPECT_NE(diagnostics.find("parse.expectedSemicolon"), std::string::npos) << diagnostics;
}

TEST(Parser, RecoversAfterABadStatement)
{
    auto parsed = parse("{ a := ;\nb := 2;\nclass C { msg 5 { } msg ok { } }\nc := 3; }");
    EXPECT_GE(parsed->diagnostics.errorCount(), 2u);
    const auto& items = parsed->unit.unit->items;
    ASSERT_EQ(items.size(), 4u);
    EXPECT_EQ(items[0]->kind, bob::ast::NodeKind::error);
    EXPECT_EQ(items[1]->kind, bob::ast::NodeKind::assignment);
    EXPECT_EQ(items[2]->kind, bob::ast::NodeKind::classDecl);
    EXPECT_EQ(items[3]->kind, bob::ast::NodeKind::assignment);
    auto classDecl = static_cast<bob::ast::ClassDecl*>(items[2]);
    ASSERT_EQ(classDecl->members.size(), 2u);
    EXPECT_EQ(classDecl->members[0]->kind, bob::ast::NodeKind::error);
    EXPECT_EQ(classDecl->members[1]->kind, bob::ast::NodeKind::messageDecl);
}

TEST(Parser, MessageOutsideClassIsAnError)
{
    auto parsed = parse("{ msg foo { } }");
    EXPECT_NE(parsed->diagnosticsText().find("parse.messageOutsideClass"), std::string::npos);
}

TEST(Parser, InvalidAssignmentTarget)
{
    auto parsed = parse("{ a + b := 3; }");
    EXPECT_NE(parsed->diagnosticsText().find("parse.invalidAssignmentTarget"), std::string::npos);
}

TEST(Parser, SelfIsAnAssignmentTarget)
{
    auto parsed = parse("{ self := 3;\nself.x := 4; }");
    EXPECT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    auto assignment = bob::ast::nodeCast<bob::ast::Assignment>(parsed->unit.unit->items[0]);
    ASSERT_NE(assignment, nullptr);
    EXPECT_EQ(assignment->target->kind, bob::ast::NodeKind::selfExpr);
}

// `r sel := v` is the setter send `sel:=` with `r` as its receiver (phase 15); a setter is
// declared the way it's sent. `name :=` on a new line is still the next statement.
TEST(Parser, SettersAreSendsOfAssignSelectors)
{
    auto parsed = parse("{ a b count := a count + 1;\nclass C { msg count := (n: int64) { } }\nx := 1\ny := 2; }");
    const auto& items = parsed->unit.unit->items;
    ASSERT_EQ(items.size(), 4u);
    auto statement = bob::ast::nodeCast<bob::ast::ExpressionStmt>(items[0]);
    ASSERT_NE(statement, nullptr);
    auto setter = bob::ast::nodeCast<bob::ast::KeywordSend>(statement->expression);
    ASSERT_NE(setter, nullptr);
    EXPECT_EQ(setter->selector, "count:=");
    ASSERT_EQ(setter->partRanges.size(), 1u);
    EXPECT_EQ(parsed->source.substr(setter->partRanges[0].begin, setter->partRanges[0].end - setter->partRanges[0].begin), "count :=");
    EXPECT_EQ(setter->receiver->kind, bob::ast::NodeKind::unarySend);
    ASSERT_EQ(setter->arguments.size(), 1u);
    EXPECT_EQ(setter->arguments[0]->kind, bob::ast::NodeKind::binarySend);

    auto classDecl = static_cast<bob::ast::ClassDecl*>(items[1]);
    auto decl = bob::ast::nodeCast<bob::ast::MessageDecl>(classDecl->members[0]);
    ASSERT_NE(decl, nullptr);
    EXPECT_EQ(decl->messageKind, bob::ast::MessageKind::setter);
    EXPECT_EQ(decl->selector, "count:=");
    ASSERT_EQ(decl->params.size(), 1u);
    EXPECT_EQ(static_cast<bob::ast::MessageParam*>(decl->params[0])->name, "n");

    EXPECT_EQ(items[2]->kind, bob::ast::NodeKind::assignment);
    EXPECT_EQ(items[3]->kind, bob::ast::NodeKind::assignment);
    EXPECT_NE(parsed->diagnosticsText().find("parse.expectedSemicolon"), std::string::npos);

    EXPECT_NE(parse("{ p at: 1 := 3; }")->diagnosticsText().find("parse.invalidAssignmentTarget"), std::string::npos);
    EXPECT_NE(parse("{ class C { msg count := { } } }")->diagnosticsText().find("the setter's parameter"), std::string::npos);
}

TEST(Parser, BlockTypesTakeAttributes)
{
    auto parsed = parse("{ type H := @[noalloc] block { uint8 };\nclass C { msg run: (f: @[noalloc] block { int32 -> bool }) g: (@[noalloc] block { }) { } } }");
    EXPECT_EQ(parsed->diagnosticsText(), "");
    const auto& items = parsed->unit.unit->items;
    ASSERT_EQ(items.size(), 2u);
    auto alias = bob::ast::nodeCast<bob::ast::TypeAliasDecl>(items[0]);
    ASSERT_NE(alias, nullptr);
    auto block = bob::ast::nodeCast<bob::ast::BlockType>(alias->type);
    ASSERT_NE(block, nullptr);
    ASSERT_EQ(block->attributes.size(), 1u);
    EXPECT_EQ(block->attributes[0]->name, "noalloc");
    auto decl = bob::ast::nodeCast<bob::ast::MessageDecl>(static_cast<bob::ast::ClassDecl*>(items[1])->members[0]);
    ASSERT_NE(decl, nullptr);
    ASSERT_EQ(decl->params.size(), 2u);
    for (const bob::ast::Node* param : decl->params) {
        auto type = bob::ast::nodeCast<bob::ast::BlockType>(static_cast<const bob::ast::MessageParam*>(param)->type);
        ASSERT_NE(type, nullptr);
        EXPECT_EQ(type->attributes.size(), 1u);
    }
    EXPECT_NE(parse("{ type H := @[noalloc] uint8; }")->diagnosticsText().find("a block type after the attributes"), std::string::npos);
}

TEST(Parser, TrailingTokensAfterUnit)
{
    auto parsed = parse("{ } x");
    EXPECT_NE(parsed->diagnosticsText().find("parse.trailingTokens"), std::string::npos);
}

TEST(Parser, EmptyInputReportsMissingBody)
{
    auto parsed = parse("");
    EXPECT_NE(parsed->diagnosticsText().find("parse.expected"), std::string::npos);
    ASSERT_NE(parsed->unit.unit, nullptr);
}

TEST(Parser, PrivateSectionTakesMessages)
{
    auto parsed = parse("{ class C { private { n: int32; @[static] msg seed -> int32 { return 1; } msg bump { } } msg go { } } }");
    EXPECT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    auto classDecl = static_cast<bob::ast::ClassDecl*>(parsed->unit.unit->items[0]);
    ASSERT_EQ(classDecl->members.size(), 2u);
    auto group = static_cast<bob::ast::FieldGroup*>(classDecl->members[0]);
    ASSERT_EQ(group->fields.size(), 3u);
    EXPECT_EQ(group->fields[0]->kind, bob::ast::NodeKind::fieldDecl);
    EXPECT_EQ(group->fields[1]->kind, bob::ast::NodeKind::messageDecl);
    EXPECT_EQ(group->fields[1]->attributes.size(), 1u);
    EXPECT_EQ(group->fields[2]->kind, bob::ast::NodeKind::messageDecl);

    auto inPublic = parse("{ class C { public { msg go { } } } }");
    auto inReadable = parse("{ class C { readable { x: int32; msg m { } } } }");
    EXPECT_NE(inReadable->diagnosticsText().find("outside 'readable { }'"), std::string::npos) << inReadable->diagnosticsText();
    EXPECT_NE(inPublic->diagnosticsText().find("parse.messageInPublic"), std::string::npos) << inPublic->diagnosticsText();
}

TEST(Parser, Defer)
{
    auto parsed = parse("{ class C { msg go {\n"
                        "  defer { self close; }\n"
                        "  defer ifFailed { [e] self undo; }\n"
                        "  defer ifFailed { self undo; } } } }");
    ASSERT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    auto classDecl = static_cast<bob::ast::ClassDecl*>(parsed->unit.unit->items[0]);
    auto body = static_cast<bob::ast::StatementGroup*>(static_cast<bob::ast::MessageDecl*>(classDecl->members[0])->body);
    ASSERT_EQ(body->statements.size(), 3u);
    auto plain = bob::ast::nodeCast<bob::ast::DeferStmt>(body->statements[0]);
    ASSERT_NE(plain, nullptr);
    EXPECT_FALSE(plain->onFailure);
    EXPECT_EQ(static_cast<bob::ast::BlockLiteral*>(plain->block)->statements.size(), 1u);
    auto failing = static_cast<bob::ast::DeferStmt*>(body->statements[1]);
    EXPECT_TRUE(failing->onFailure);
    EXPECT_EQ(static_cast<bob::ast::BlockLiteral*>(failing->block)->params.size(), 1u);
    EXPECT_TRUE(static_cast<bob::ast::DeferStmt*>(body->statements[2])->onFailure);

    // `defer` is reserved; `ifFailed` stays an ordinary name elsewhere.
    EXPECT_GT(parse("{ class C { msg go { defer := 1; } } }")->diagnostics.errorCount(), 0u);
    EXPECT_EQ(parse("{ class C { msg go { ifFailed := 1; } } }")->diagnostics.errorCount(), 0u);
    auto noBody = parse("{ class C { msg go { defer self close; } } }");
    EXPECT_NE(noBody->diagnosticsText().find("parse.deferBody"), std::string::npos) << noBody->diagnosticsText();
    auto params = parse("{ class C { msg go { defer { [e] self close; } } } }");
    EXPECT_NE(params->diagnosticsText().find("parse.deferParameters"), std::string::npos) << params->diagnosticsText();
}

TEST(Parser, Tuples)
{
    auto parsed = parse("{ class C { msg go -> tuple [count: int32, name: string] {\n"
                        "  [x, count: y, _] := self triple;\n"
                        "  for [k, v] in pairs { }\n"
                        "  each := { [a, b] := a; };\n"
                        "  return [count: x, name: \"n\"]; } } }");
    ASSERT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    auto classDecl = static_cast<bob::ast::ClassDecl*>(parsed->unit.unit->items[0]);
    auto message = static_cast<bob::ast::MessageDecl*>(classDecl->members[0]);
    EXPECT_EQ(message->returnType->kind, bob::ast::NodeKind::tupleType);
    auto body = static_cast<bob::ast::StatementGroup*>(message->body);
    ASSERT_EQ(body->statements.size(), 4u);

    auto destructuring = bob::ast::nodeCast<bob::ast::Destructuring>(body->statements[0]);
    ASSERT_NE(destructuring, nullptr);
    ASSERT_EQ(destructuring->elements.size(), 3u);
    auto second = static_cast<bob::ast::PatternElement*>(destructuring->elements[1]);
    EXPECT_EQ(second->label, "count");
    EXPECT_EQ(second->name, "y");
    EXPECT_EQ(static_cast<bob::ast::PatternElement*>(destructuring->elements[2])->name, "_");

    auto loop = static_cast<bob::ast::ForStmt*>(body->statements[1]);
    EXPECT_TRUE(loop->variable.empty());
    EXPECT_EQ(loop->pattern.size(), 2u);

    // A block whose body starts with a destructuring has no parameters.
    auto assignment = static_cast<bob::ast::Assignment*>(body->statements[2]);
    auto block = static_cast<bob::ast::BlockLiteral*>(assignment->value);
    EXPECT_TRUE(block->params.empty());
    ASSERT_EQ(block->statements.size(), 1u);
    EXPECT_EQ(block->statements[0]->kind, bob::ast::NodeKind::destructuring);

    auto result = static_cast<bob::ast::ReturnStmt*>(body->statements[3]);
    auto literal = bob::ast::nodeCast<bob::ast::TupleLiteral>(result->values[0]);
    ASSERT_NE(literal, nullptr);
    EXPECT_EQ(literal->labels, (std::vector<std::string>{"count", "name"}));

    struct Case {
        const char* body;
        const char* code;
    };
    const Case rejected[] = {
        {"[a, 1] := t;", "parse.invalidPattern"},
        {"[count: 1, 2];", "parse.unnamedTupleElement"},
    };
    for (const Case& c : rejected) {
        auto bad = parse(std::string("{ class C { msg go { ") + c.body + " } } }");
        EXPECT_NE(bad->diagnosticsText().find(c.code), std::string::npos) << c.body << "\n" << bad->diagnosticsText();
    }
}

TEST(Parser, ErrorSectionAndFail)
{
    auto parsed = parse("{ class C { msg go: (n: int32) -> int32 { if n < 0 { fail n; } return n; error { [e] return 0; } } } }");
    ASSERT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    auto classDecl = static_cast<bob::ast::ClassDecl*>(parsed->unit.unit->items[0]);
    auto message = static_cast<bob::ast::MessageDecl*>(classDecl->members[0]);
    const bob::ast::ErrorSection* section = bob::ast::errorSectionOf(message);
    ASSERT_NE(section, nullptr);
    EXPECT_EQ(static_cast<bob::ast::BlockLiteral*>(section->block)->params.size(), 1u);
    auto body = static_cast<bob::ast::StatementGroup*>(message->body);
    ASSERT_EQ(body->statements.size(), 3u);
    auto ifStmt = static_cast<bob::ast::IfStmt*>(body->statements[0]);
    auto thenBody = static_cast<bob::ast::StatementGroup*>(ifStmt->thenBody);
    EXPECT_EQ(thenBody->statements[0]->kind, bob::ast::NodeKind::failStmt);
    EXPECT_EQ(body->statements[2]->kind, bob::ast::NodeKind::errorSection);

    // `error` is contextual: elsewhere it's a name. `fail` is reserved like `return`.
    auto names = parse("{ class C { msg go -> int32 { error := 1; return error; } } }");
    EXPECT_EQ(names->diagnostics.errorCount(), 0u) << names->diagnosticsText();
    struct Case {
        const char* body;
        const char* code;
    };
    const Case rejected[] = {
        {"fail: 1;", "parse.failColon"},
        {"fail := 3; return 0;", "parse."},
    };
    for (const Case& c : rejected) {
        auto bad = parse(std::string("{ class C { msg go -> int32 { ") + c.body + " } } }");
        EXPECT_NE(bad->diagnosticsText().find(c.code), std::string::npos) << c.body << "\n" << bad->diagnosticsText();
    }
    // A bare `fail;` parses anywhere; the analyzer says where it means something.
    auto bare = parse("{ class C { msg go { x; error { fail; } } } }");
    EXPECT_EQ(bare->diagnostics.errorCount(), 0u) << bare->diagnosticsText();
    auto selector = parse("{ class C { msg fail: (n: int32) -> int32 { return n; } } }");
    EXPECT_GT(selector->diagnostics.errorCount(), 0u);

    auto contracts = parse("{ class C { msg go: (n: int32) -> int32 { pre { check that: n > 0; error { [e] return 0; } } return n; "
                           "post { [r] check that: r = n; } } } }");
    ASSERT_EQ(contracts->diagnostics.errorCount(), 0u) << contracts->diagnosticsText();
    auto contractClass = static_cast<bob::ast::ClassDecl*>(contracts->unit.unit->items[0]);
    auto go = static_cast<bob::ast::MessageDecl*>(contractClass->members[0]);
    const bob::ast::ContractSection* pre = bob::ast::contractSectionOf(go, false);
    const bob::ast::ContractSection* post = bob::ast::contractSectionOf(go, true);
    ASSERT_NE(pre, nullptr);
    ASSERT_NE(post, nullptr);
    EXPECT_NE(bob::ast::guardOf(pre), nullptr);
    EXPECT_EQ(bob::ast::guardOf(post), nullptr);
    EXPECT_EQ(static_cast<bob::ast::BlockLiteral*>(post->block)->params.size(), 1u);
    auto preAndPost = parse("{ class C { msg go -> int32 { pre := 1; post := pre; return post; } } }");
    EXPECT_EQ(preAndPost->diagnostics.errorCount(), 0u) << preAndPost->diagnosticsText();

    const std::pair<const char*, const char*> cases[] = {
        {"{ class C { msg go { pre { } pre { } } } }", "parse.duplicateSection"},
        {"{ class C { msg go { pre { [x] } } } }", "parse.sectionParameters"},
        {"{ class C { msg go { if true { post { } } } } }", "parse.misplacedSection"},
        {"{ class C { msg go { pre { error { } error { } } } } }", "parse.duplicateSection"},
        {"{ class C { msg go { if true { error { } } } } }", "parse.misplacedSection"},
        {"{ class C { msg go { error { } error { } } } }", "parse.duplicateSection"},
        {"{ class C { msg go { error { [a, b] } } } }", "parse.sectionParameters"},
    };
    for (const auto& [source, code] : cases) {
        auto bad = parse(source);
        EXPECT_NE(bad->diagnosticsText().find(code), std::string::npos) << source << "\n" << bad->diagnosticsText();
    }
}

// Constants in a type may be calculated with; types themselves have neither operators nor parentheses.
TEST(Parser, ConstantArithmeticInTypes)
{
    EXPECT_EQ(expectClean("x: 0 to: (SIZE + 1) * 2 - 1;"),
              expectClean("x: 0 to: ((SIZE + 1) * 2) - 1;"));
    const std::pair<std::string, std::string> cases[] = {
        {"{ x: SIZE + 1; }", "parse.expectedType"},
        {"{ x: array of: (int32); }", "expected a type, found '('"},
        {"{ x: 0 to: SIZE +; }", "parse.expected"},
    };
    for (const auto& [source, expected] : cases) {
        auto bad = parse(source);
        EXPECT_NE(bad->diagnosticsText().find(expected), std::string::npos) << source << "\n" << bad->diagnosticsText();
    }
}

// docs/bob-proposal-generics.md §3.1: the block, its parameters and what it holds.
TEST(Parser, GenericBlocks)
{
    EXPECT_EQ(expectClean("generic [T: type, size: int32] {\n"
                          "    requires T { msg < (rhs: T) -> bool; }\n"
                          "    class Ring { private { items: array of: T; } }\n"
                          "    extends array of: T implements Printable { msg largest -> T? { return nil; } }\n"
                          "}"),
              "Generic\n"
              "  param: GenericParam name=T kind=type\n"
              "  param: GenericParam name=size kind=value\n"
              "    type: Type name=int32\n"
              "  item: Requires name=T\n"
              "    message: Message selector=< kind=binary required=true\n"
              "      param: Param name=rhs\n"
              "        type: Type name=T\n"
              "      returns: Type name=bool\n"
              "  item: Class name=Ring\n"
              "    member: FieldGroup visibility=private\n"
              "      field: Field name=items\n"
              "        type: TypeMessage selector=of:\n"
              "          receiver: Type name=array\n"
              "          argument: Type name=T\n"
              "  item: Extends\n"
              "    target: TypeMessage selector=of:\n"
              "      receiver: Type name=array\n"
              "      argument: Type name=T\n"
              "    implements: Type name=Printable\n"
              "    member: Message selector=largest kind=unary\n"
              "      returns: Optional\n"
              "        inner: Type name=T\n"
              "      body: Group\n"
              "        statement: Return\n"
              "          value: Nil\n");
    EXPECT_EQ(expectClean("generic [M: type, N: type] { requires M: ui.View { msg text; } requires N: View; }"),
              "Generic\n"
              "  param: GenericParam name=M kind=type\n"
              "  param: GenericParam name=N kind=type\n"
              "  item: Requires name=M\n"
              "    base: Type name=ui.View\n"
              "    message: Message selector=text kind=unary required=true\n"
              "  item: Requires name=N\n"
              "    base: Type name=View\n");
}

TEST(Parser, OfTakesOneTypeOrAList)
{
    EXPECT_EQ(expectClean("v: Vector of: Date;"),
              "VarDecl name=v\n"
              "  type: TypeMessage selector=of:\n"
              "    receiver: Type name=Vector\n"
              "    argument: Type name=Date\n");
    EXPECT_EQ(expectClean("r: RingBuffer of: [Packet, 64];"),
              "VarDecl name=r\n"
              "  type: TypeMessage selector=of:\n"
              "    receiver: Type name=RingBuffer\n"
              "    argument: Tuple\n"
              "      element: TupleElement\n"
              "        type: Type name=Packet\n"
              "      element: TupleElement\n"
              "        type: Int value=64\n");
    EXPECT_EQ(expectClean("c: Cache of: [Key: string, Value: array of: int32, limit: -1, strict: true];"),
              "VarDecl name=c\n"
              "  type: TypeMessage selector=of:\n"
              "    receiver: Type name=Cache\n"
              "    argument: Tuple\n"
              "      element: TupleElement name=Key\n"
              "        type: Type name=string\n"
              "      element: TupleElement name=Value\n"
              "        type: TypeMessage selector=of:\n"
              "          receiver: Type name=array\n"
              "          argument: Type name=int32\n"
              "      element: TupleElement name=limit\n"
              "        type: Int value=-1\n"
              "      element: TupleElement name=strict\n"
              "        type: Bool value=true\n");
    expectClean("p: Palette of: [Color red, 'a'];");
    expectClean("f: Flag of: true;");
    // Only the list after `of:` holds constants.
    for (const char* source : {"x: [int32, 64];", "x: Task fails: [int32, 64];", "x: Vector of: [[int32, 64], string];", "x: true;"}) {
        std::string diagnostics;
        dumpFirstItem(source, &diagnostics);
        EXPECT_NE(diagnostics.find("[parse.expected"), std::string::npos) << source << "\n" << diagnostics;
    }
}

TEST(Parser, ClassInheritsAFilledInGeneric)
{
    EXPECT_EQ(expectClean("class Words inherits Stack of: string implements Named, n.Sized { }"),
              "Class name=Words\n"
              "  inherits: TypeMessage selector=of:\n"
              "    receiver: Type name=Stack\n"
              "    argument: Type name=string\n"
              "  implements: Type name=Named\n"
              "  implements: Type name=n.Sized\n");
    EXPECT_EQ(expectClean("class Rows inherits Vector of: [array of: int32] { }"),
              "Class name=Rows\n"
              "  inherits: TypeMessage selector=of:\n"
              "    receiver: Type name=Vector\n"
              "    argument: TypeMessage selector=of:\n"
              "      receiver: Type name=array\n"
              "      argument: Type name=int32\n");
    expectClean("class A inherits Event of: block { int32 -> bool } { }");
    expectClean("class A inherits Cache of: [Key: string, Value: int32?] { }");
    expectClean("class A inherits Vector of: int32? implements Named { }");
}

TEST(Parser, GenericAndRequiresAreOrdinaryNames)
{
    const char* source = "program p, 1.0.0\n{\n"
                         "    @[constant] generic: int32 := 1;\n"
                         "    class requires { public { generic: int32; } msg requires: (generic: int32) -> int32 { return generic; } }\n"
                         "    generic [requires: type] { class generic { public { requires: requires; } msg generic { } } }\n"
                         "    msg generic -> int32 { return 1; }\n"
                         "    msg main: (args: array) -> int32 {\n"
                         "        generic: int32 := 1;\n"
                         "        requires := [generic, 2];\n"
                         "        generic := requires at: 0;\n"
                         "        generic requires: generic;\n"
                         "        return generic + 1;\n"
                         "    }\n}\n";
    auto parsed = parse(source);
    EXPECT_EQ(parsed->diagnosticsText(), "");
    ASSERT_EQ(parsed->unit.unit->items.size(), 5u);
    EXPECT_EQ(parsed->unit.unit->items[0]->kind, bob::ast::NodeKind::variableDecl);
    EXPECT_EQ(parsed->unit.unit->items[2]->kind, bob::ast::NodeKind::genericDecl);
}

TEST(Parser, GenericBlockErrors)
{
    struct Case {
        const char* source;
        const char* expected;
    };
    const Case cases[] = {
        {"generic [T: type] { msg largest -> T { return x; } }",
         "error: a message can't stand alone in a 'generic' block; put it in a class or an 'extends' block [parse.messageInGeneric]"},
        {"generic [] { }", "error: expected a parameter, as in 'generic [T: type]' or 'generic [T: type, size: int32]', found ']' [parse.expected]"},
        {"generic [T] { }", "error: expected a parameter, as in 'generic [T: type]' or 'generic [T: type, size: int32]', found 'T' [parse.expected]"},
        {"generic [T: 5] { }", "error: expected 'type', or the type of a value such as 'int32', found '5' [parse.expected]"},
        {"generic [T: type, T: int32] { }", "error: duplicate parameter name 'T' [parse.duplicateParameter]"},
        {"generic [T: type] { generic [U: type] { } }", "error: expected 'requires', 'class', 'record', 'enum' or 'extends' in the generic block, found 'generic' [parse.expected]"},
        {"generic [T: type] { requires T { x: int32; } }", "error: expected 'msg' in the 'requires' block, found 'x:' [parse.expected]"},
    };
    for (const Case& c : cases) {
        auto parsed = parse(std::string("{\n") + c.source + "\nclass After { }\n}\n");
        const std::string text = parsed->diagnosticsText();
        EXPECT_NE(text.find(c.expected), std::string::npos) << c.source << "\n" << text;
        EXPECT_EQ(parsed->diagnostics.errorCount(), 1u) << c.source << "\n" << text;
        // What follows the block is still read.
        ASSERT_FALSE(parsed->unit.unit->items.empty()) << c.source;
        EXPECT_EQ(parsed->unit.unit->items.back()->kind, bob::ast::NodeKind::classDecl) << c.source;
    }
}
