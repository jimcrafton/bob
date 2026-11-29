#include "query.h"

#include <gtest/gtest.h>

#include <llvm/ADT/StringRef.h>
#include <llvm/Support/Program.h>

#include <algorithm>
#include <string>

// The query API (src/semantic/query.h) that the Python bindings wrap (docs/python.md).
TEST(Query, SessionListsWhatTheUnitDeclares)
{
    const char* source = "program shop, 1.0.0\n"
                         "{\n"
                         "    record Price { cents: int64; }\n"
                         "    enum Size { small; large; }\n"
                         "    class Item {\n"
                         "        public { price: int64 := 0; }\n"
                         "        msg cost -> int64 { return price * 2; }\n"
                         "    }\n"
                         "    extends shop {\n"
                         "        @[static] msg main: args:array -> int32 { item: Item; return item cost asInt32; }\n"
                         "    }\n"
                         "}\n";
    auto session = bob::query::Session::analyzeSource(source, "shop.bob", {});
    ASSERT_EQ(session->diagnostics().errorCount(), 0u);
    ASSERT_EQ(session->classes().size(), 1u) << "File and the reflection meta classes are built in, not the unit's";
    EXPECT_EQ(session->classes()[0]->name, "Item");
    ASSERT_EQ(session->records().size(), 1u);
    EXPECT_EQ(session->records()[0]->name, "Price");
    ASSERT_EQ(session->enums().size(), 1u) << "IoError and FileMode are built in";
    EXPECT_EQ(session->programMessages().size(), 1u);

    std::vector<bob::query::SendSite> sends = session->sends();
    ASSERT_FALSE(sends.empty());
    EXPECT_TRUE(std::is_sorted(sends.begin(), sends.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; }));
    auto cost = std::find_if(sends.begin(), sends.end(), [](const auto& s) { return s.selector == "cost"; });
    ASSERT_NE(cost, sends.end());
    EXPECT_STREQ(bob::query::sendKindName(cost->info->kind), "directMethodCall");
    EXPECT_EQ(session->position(cost->offset).line, 10u);

    const bob::sema::MessageInfo* costMessage = session->classes()[0]->methods.at("cost");
    std::vector<bob::query::SendSite> inCost = session->sendsIn(costMessage);
    ASSERT_EQ(inCost.size(), 1u);
    EXPECT_EQ(inCost[0].selector, "*");
    EXPECT_STREQ(bob::query::sendKindName(inCost[0].info->kind), "arithmetic");
    EXPECT_STREQ(bob::query::typeKindName(bob::sema::canonical(inCost[0].info->resultType)->kind), "integer");
}

TEST(Query, ErrorsStillGiveAModel)
{
    auto session = bob::query::Session::analyzeSource("program p, 1.0.0 { class A { msg go -> int32 { return \"x\"; } } }", "p.bob", {});
    EXPECT_GT(session->diagnostics().errorCount(), 0u);
    EXPECT_EQ(session->classes().size(), 1u);

    std::string error;
    EXPECT_EQ(bob::query::Session::analyzeFile("no such file.bob", {}, error), nullptr);
    EXPECT_NE(error.find("cannot read"), std::string::npos);
}

// tests/python/moduleTests.py, with the bundled Python, against the built bob.pyd.
TEST(Python, ModuleScriptPasses)
{
#ifndef BOB_TEST_PYTHON
    GTEST_SKIP() << "the Python module isn't built (no 3rdparty/python, see docs/python.md)";
#else
    std::string script = std::string(BOB_TEST_PROGRAMS_DIR) + "/../python/moduleTests.py";
    llvm::StringRef args[] = {BOB_TEST_PYTHON, "-I", script, BOB_TEST_PYTHON_MODULE_DIR, BOB_TEST_PROGRAMS_DIR};
    std::string error;
    int failures = llvm::sys::ExecuteAndWait(BOB_TEST_PYTHON, args, std::nullopt, {}, 120, 0, &error);
    EXPECT_EQ(failures, 0) << error << " (run the script by hand to see which checks failed)";
#endif
}
