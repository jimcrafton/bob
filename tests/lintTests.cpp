#include "lint/lint.h"
#include "syntaxTestSupport.h"

#include <gtest/gtest.h>

#include <string>

namespace {

struct Linted {
    std::unique_ptr<bobTest::Parsed> parsed;
    std::vector<bob::lint::Finding> findings;
    std::string fixed;
};

Linted lint(const std::string& source)
{
    Linted out;
    out.parsed = bobTest::parse(source);
    EXPECT_EQ(out.parsed->diagnostics.errorCount(), 0u) << out.parsed->diagnosticsText();
    out.findings = bob::lint::lintUnit(out.parsed->unit, source);
    std::vector<bob::lint::Edit> edits;
    for (const auto& finding : out.findings) {
        edits.insert(edits.end(), finding.edits.begin(), finding.edits.end());
    }
    out.fixed = bob::lint::applyEdits(source, edits);
    return out;
}

std::string inClass(const std::string& members)
{
    return "{ class C {\n" + members + "\n} }\n";
}

}

TEST(Lint, AttributesGoInOneGroupInTheCanonicalOrder)
{
    Linted stacked = lint(inClass("@[noalloc] @[static] msg go { }"));
    ASSERT_EQ(stacked.findings.size(), 1u);
    EXPECT_EQ(stacked.findings[0].code, "lint.attributeGroups");
    EXPECT_EQ(stacked.fixed, inClass("@[static, noalloc] msg go { }"));

    Linted ordered = lint(inClass("@[async, static] msg go { }"));
    ASSERT_EQ(ordered.findings.size(), 1u);
    EXPECT_EQ(ordered.findings[0].code, "lint.attributeOrder");
    EXPECT_EQ(ordered.fixed, inClass("@[static, async] msg go { }"));

    Linted values = lint(inClass("@[symbol: \"Beep\"] @[extern: \"C\"] @[static] msg Beep: (f: uint32) -> bool;"));
    EXPECT_EQ(values.fixed, inClass("@[static, extern: \"C\", symbol: \"Beep\"] msg Beep: (f: uint32) -> bool;"));

    // Unknown names keep their place after the known ones.
    Linted unknown = lint(inClass("@[zeta] @[static] @[alpha] msg go { }"));
    EXPECT_EQ(unknown.fixed, inClass("@[static, zeta, alpha] msg go { }"));
}

TEST(Lint, CanonicalCodeHasNoFindings)
{
    Linted clean = lint(inClass("private { @[weak] next: C?; }\n@[static, noalloc] unsafe msg go { if n = 0 { } while (a + b) * 2 > c { } }"));
    EXPECT_TRUE(clean.findings.empty()) << (clean.findings.empty() ? "" : clean.findings.front().message);
}

TEST(Lint, StatementAndExpressionAttributes)
{
    Linted group = lint("{\n@[overflow: wrap] @[noalloc] unsafe { x := 1; }\ny := @[noalloc] @[overflow: wrap] unsafe (a + b);\n}\n");
    ASSERT_EQ(group.findings.size(), 2u);
    EXPECT_EQ(group.fixed, "{\n@[noalloc, overflow: wrap] unsafe { x := 1; }\ny := @[noalloc, overflow: wrap] unsafe (a + b);\n}\n");
}

TEST(Lint, ConditionsWithoutParentheses)
{
    Linted wrapped = lint(inClass("msg go { if (n = 0) { } else if (n > 9) { } while (n < 3) { } }"));
    ASSERT_EQ(wrapped.findings.size(), 3u);
    EXPECT_EQ(wrapped.findings[0].code, "lint.conditionParentheses");
    EXPECT_EQ(wrapped.fixed, inClass("msg go { if n = 0 { } else if n > 9 { } while n < 3 { } }"));

    Linted tight = lint(inClass("msg go { if(n = 0){ } }"));
    EXPECT_EQ(tight.fixed, inClass("msg go { if n = 0 { } }"));

    // Parentheses around only part of the condition stay.
    Linted partial = lint(inClass("msg go { if (a) and (b) { } if (a + b) * 2 > c { } }"));
    EXPECT_TRUE(partial.findings.empty());
}

TEST(Lint, ACommentBlocksTheFix)
{
    Linted commented = lint(inClass("@[noalloc] # why\n@[static] msg go { }"));
    ASSERT_EQ(commented.findings.size(), 1u);
    EXPECT_TRUE(commented.findings[0].edits.empty());
    EXPECT_EQ(commented.fixed, inClass("@[noalloc] # why\n@[static] msg go { }"));
}
