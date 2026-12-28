#include "ast/astClone.h"
#include "syntaxTestSupport.h"

#include <gtest/gtest.h>
#include <sstream>
#include <set>
#include <fstream>
#include <filesystem>

using namespace bob::ast;
using bobTest::parse;

TEST(Ast, ParentsAreLinked)
{
    auto parsed = parse("{ class C { msg m { x := 1 + 2; } } }");
    Unit* unit = parsed->unit.unit;
    std::vector<Node*> pending{unit};
    size_t visited = 0;
    while (!pending.empty()) {
        Node* node = pending.back();
        pending.pop_back();
        ++visited;
        for (const ChildRef& child : childrenOf(node)) {
            EXPECT_EQ(child.node->parent, node) << nodeKindName(child.node->kind);
            pending.push_back(child.node);
        }
    }
    EXPECT_GT(visited, 8u);
    EXPECT_EQ(unit->parent, nullptr);
}

TEST(Ast, IdsResolveThroughTheArena)
{
    auto parsed = parse("{ a := 1; }");
    Node* item = parsed->unit.unit->items.front();
    EXPECT_EQ(parsed->unit.arena->byId(item->id), item);
    EXPECT_EQ(parsed->unit.arena->byId(0), nullptr);
}

TEST(Ast, ChildRangesNestInsideParents)
{
    auto parsed = parse("program p, 1.0.0 {\n@[protocol] class S { msg area -> real64; }\nrecord R { x: uint8; }\nv := (a + b) * c foo: [1, 2];\n}");
    ASSERT_EQ(parsed->diagnostics.errorCount(), 0u) << parsed->diagnosticsText();
    std::vector<Node*> pending{parsed->unit.unit};
    while (!pending.empty()) {
        Node* node = pending.back();
        pending.pop_back();
        for (const ChildRef& child : childrenOf(node)) {
            EXPECT_GE(child.node->range.begin, node->range.begin) << nodeKindName(child.node->kind);
            EXPECT_LE(child.node->range.end, node->range.end) << nodeKindName(child.node->kind);
            pending.push_back(child.node);
        }
    }
}

TEST(Ast, FindInnermostNode)
{
    std::string source = "{ total := count + 42; }";
    auto parsed = parse(source);
    uint32_t offset = static_cast<uint32_t>(source.find("42"));
    Node* node = findInnermostNode(parsed->unit.unit, offset);
    ASSERT_NE(node, nullptr);
    EXPECT_EQ(node->kind, NodeKind::integerLiteral);
    EXPECT_EQ(node->parent->kind, NodeKind::binarySend);

    uint32_t countOffset = static_cast<uint32_t>(source.find("count"));
    Node* identifier = findInnermostNode(parsed->unit.unit, countOffset);
    ASSERT_NE(nodeCast<Identifier>(identifier), nullptr);
    EXPECT_EQ(nodeCast<Identifier>(identifier)->name, "count");
}

TEST(Ast, NameRangesPointAtTheName)
{
    std::string source = "{ class Widget { msg resize: (w: int32) by: (h: int32) { } } }";
    auto parsed = parse(source);
    auto classDecl = nodeCast<ClassDecl>(parsed->unit.unit->items.front());
    ASSERT_NE(classDecl, nullptr);
    EXPECT_EQ(source.substr(classDecl->nameRange.begin, classDecl->nameRange.end - classDecl->nameRange.begin), "Widget");
    auto message = nodeCast<MessageDecl>(classDecl->members.front());
    ASSERT_NE(message, nullptr);
    auto second = nodeCast<MessageParam>(message->params[1]);
    EXPECT_EQ(source.substr(second->labelRange.begin, second->labelRange.end - second->labelRange.begin), "by");
    EXPECT_EQ(source.substr(second->nameRange.begin, second->nameRange.end - second->nameRange.begin), "h");
}

TEST(Ast, JsonDumpHasStableShape)
{
    std::string source = "{ x := 'é'; }";
    auto parsed = parse(source);
    bob::SourceFile file("t.bob", source);
    std::string json = dumpAstJson(parsed->unit.unit, &file);
    EXPECT_NE(json.find("\"kind\": \"Unit\""), std::string::npos) << json;
    EXPECT_NE(json.find("\"role\": \"item\""), std::string::npos) << json;
    EXPECT_NE(json.find("\"codepoint\": \"U+00E9\""), std::string::npos) << json;
    EXPECT_NE(json.find("\"line\": 1, \"column\": 3"), std::string::npos) << json;
}

// A copy of every test program: the same tree, made only of new nodes with ids from its own arena.
TEST(Ast, ClonesAreTheSameTreeWithIdsOfTheirOwn)
{
    constexpr bob::ast::NodeId first = 0x80000000;
    std::set<bob::ast::NodeKind> kinds;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(BOB_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() != ".bob") {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        auto parsed = bobTest::parse(text.str());
        bob::ast::AstArena arena(first);
        bob::ast::Node* copy = bob::ast::cloneTree(arena, parsed->unit.unit);
        ASSERT_EQ(bob::ast::dumpAstText(copy), bob::ast::dumpAstText(parsed->unit.unit)) << entry.path().string();

        std::vector<std::pair<const bob::ast::Node*, const bob::ast::Node*>> pending{{parsed->unit.unit, copy}};
        std::set<bob::ast::NodeId> ids;
        while (!pending.empty()) {
            auto [original, made] = pending.back();
            pending.pop_back();
            kinds.insert(made->kind);
            ASSERT_NE(original, made) << entry.path().string();
            ASSERT_EQ(arena.byId(made->id), made) << entry.path().string();
            ASSERT_TRUE(ids.insert(made->id).second) << entry.path().string();
            ASSERT_EQ(original->range.begin, made->range.begin);
            ASSERT_EQ(original->range.end, made->range.end);
            const auto before = bob::ast::childrenOf(original);
            const auto after = bob::ast::childrenOf(made);
            ASSERT_EQ(before.size(), after.size());
            for (size_t i = 0; i < after.size(); ++i) {
                ASSERT_EQ(after[i].node->parent, made);
                pending.push_back({before[i].node, after[i].node});
            }
        }
    }
    // Every kind of node, so one added to the language can't be left out of the copy.
    for (int kind = 0; kind <= static_cast<int>(bob::ast::NodeKind::error); ++kind) {
        EXPECT_EQ(kinds.count(static_cast<bob::ast::NodeKind>(kind)), 1u) << bob::ast::nodeKindName(static_cast<bob::ast::NodeKind>(kind));
    }
}
