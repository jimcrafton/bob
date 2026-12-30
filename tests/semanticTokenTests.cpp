#include "referenceFixtures.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// What each identifier in a document is (docs/tooling.md, "Semantic tokens").
namespace {

using bob::tooling::SemanticToken;
using bob::tooling::Workspace;
using namespace fixtures;

const char* const kKit = R"bob(module kit, 1.0.0
{
    interface {
        @[constant] LIMIT := 10;
        record Point { x: int32; y: int32; }
        enum Shade { dark; mixed: int32; }
        @[alias] type Points := array of: Point;
        type Meters := int32;
        @[protocol] class Named { msg name -> string; msg shown -> string { return self name; } }
        class Shape implements Named {
            public { title: string; }
            readable { hits: int32; }
            msg name -> string { return title; }
            msg area -> int32;
            msg grow: (by: int32) times: (n: int32) { hits := hits + by * n; }
            @[static] msg kinds -> int32 { return 1; }
        }
        class Square inherits Shape { msg area -> int32 { return 4; } }
        extends Point { @[mutating] msg flip { x := 0 - x; } msg plus: (other: Point) -> Point { return Point x: x + other.x y: y; } }
        namespace net.http { class Socket { public { port: int32; } } }
        generic [T: type, size: int32] {
            requires T { msg rank -> int32; }
            class Pile { public { top: T?; } msg room -> int32 { return size; } msg of: (T) -> int32 { return of rank; } }
        }
    }
}
)bob";

const char* const kUse = R"bob(program show, 1.0.0
import kit;
use kit.net.http { Socket };
use web := kit.net.http;
{
    @[threadLocal] depth: int32;
    msg pair -> tuple [low: int32, high: int32] { return [low: 1, high: 2]; }
    msg main: (args: array) -> int32 {
        point := Point x: LIMIT y: 2;
        point flip;
        point.x := point.y;
        far := point plus: point;
        list: Points := [point];
        list add: far;
        square := Square title: "count \(list count)";
        square title := "b";
        square grow: 1 times: 2;
        shape: Shape := square;
        named: Named := shape;
        [low: a, high: b] := self pair;
        depth := depth + a + b;
        list do: { [each] depth := each.x; };
        for one in list { Console printLine: one.x printString; }
        long: Meters := 3;
        shade := Shade mixed: 4;
        socket: kit.net.http.Socket := web.Socket port: LIMIT;
        code := (case shade of { Shade dark: { 1 } Shade mixed: { [n] n } });
        return Shape kinds + shape area + shape hits + named shown bytes count asInt32 + code + (show pair).low;
    }
}
)bob";

std::string wordOf(const std::string& text, const SemanticToken& token)
{
    return text.substr(token.range.offset, token.range.endOffset - token.range.offset);
}

std::string kindOf(const SemanticToken& token)
{
    static const char* const kinds[] = {"class", "protocol", "record", "enum", "enumCase", "alias", "distinctType", "message", "classMessage",
                                        "field", "local", "parameter", "blockParameter", "constant", "module", "namespace"};
    return std::string(kinds[static_cast<int>(token.kind)]) + (token.isDeclaration ? "!" : "") + (token.isReadonly ? " readonly" : "") +
           (token.isMutating ? " mutating" : "") + (token.isAbstract ? " abstract" : "");
}

// A line for each of the text's that has tokens: `9: x field!, area message! abstract`; `!` is a declaration.
std::string dump(const std::string& text, const std::vector<SemanticToken>& tokens)
{
    std::string result;
    uint32_t line = 0;
    for (const SemanticToken& token : tokens) {
        result += token.range.start.line != line ? (line == 0 ? "" : "\n") + std::to_string(token.range.start.line) + ": " : ", ";
        line = token.range.start.line;
        result += wordOf(text, token) + " " + kindOf(token);
    }
    return result + "\n";
}

struct Kit {
    Workspace workspace;
    std::string text = kUse;

    Kit()
    {
        workspace.open(at("kit"), kKit, 1);
        workspace.open(at("show"), text, 1);
    }

    std::vector<SemanticToken> tokens() { return workspace.semanticTokens(at("show")); }

    void change(const std::string& from, const std::string& to)
    {
        ASSERT_NE(text.find(from), std::string::npos) << from;
        text.replace(text.find(from), from.size(), to);
        workspace.change(at("show"), text, 2);
    }
};

const char* const kKitTokens = R"(1: kit module!
4: LIMIT constant! readonly
5: Point record!, x field!, y field!
6: Shade enum!, dark enumCase!, mixed enumCase!
7: Points alias!, Point record
8: Meters distinctType!
9: Named protocol!, name message! abstract, shown message!, name message abstract
10: Shape class! abstract, Named protocol
11: title field!
12: hits field! readonly
13: name message!, title field
14: area message! abstract
15: grow: message!, by parameter! readonly, times: message!, n parameter! readonly, hits field readonly, hits field readonly, by parameter readonly, n parameter readonly
16: kinds classMessage!
18: Square class!, Shape class abstract, area message!
19: Point record, flip message! mutating, x field, x field, plus: message!, other parameter! readonly, Point record, Point record, Point record, x field, x field, other parameter readonly, x field, y field, y field
20: net namespace!, http namespace!, Socket class!, port field!
21: T alias!, size constant! readonly
22: T alias, rank message! abstract
23: Pile class!, top field!, T alias, room message!, size constant readonly, of: message!, T alias, of parameter readonly, rank message abstract
)";
const char* const kUseTokens = R"(1: show module!
2: kit module
3: kit module, net namespace, http namespace, Socket class
4: web namespace!, kit module, net namespace, http namespace
6: depth field!
7: pair message!, low field!, high field!, low field, high field
8: main: message!, args parameter! readonly
9: point local!, Point record, x field, LIMIT constant readonly, y field
10: point local, flip message mutating
11: point local, x field, point local, y field
12: far local!, point local, plus: message, point local
13: list local!, Points alias, point local
14: list local, add: message mutating, far local
15: square local!, Square class, title field, list local, count message
16: square local, title field
17: square local, grow: message, times: message
18: shape local!, Shape class abstract, square local
19: named local!, Named protocol, shape local
20: low field, a local!, high field, b local!, pair message
21: depth field, depth field, a local, b local
22: list local, do: message, each blockParameter! readonly, depth field, each blockParameter readonly, x field
23: one local! readonly, list local, Console class, printLine: classMessage, one local readonly, x field, printString message
24: long local!, Meters distinctType
25: shade local!, Shade enum, mixed enumCase
26: socket local!, kit module, net namespace, http namespace, Socket class, web namespace, Socket class, port field, LIMIT constant readonly
27: code local!, shade local, Shade enum, dark enumCase, Shade enum, mixed enumCase, n blockParameter! readonly, n blockParameter readonly
28: Shape class abstract, kinds classMessage, shape local, area message abstract, shape local, hits field readonly, named local, shown message, bytes message, count message, asInt32 message, code local, show module, pair message, low field
)";

TEST(SemanticTokens, EachKindAndModifier)
{
    Kit kit;
    for (const char* name : {"kit", "show"}) {
        for (const auto& problem : fixtures::problemsOf(kit.workspace, at(name))) {
            ADD_FAILURE() << name << ":" << problem.range.start.line << " " << problem.message;
        }
    }
    EXPECT_EQ(dump(kKit, kit.workspace.semanticTokens(at("kit"))), kKitTokens);
    EXPECT_EQ(dump(kUse, kit.tokens()), kUseTokens);
}

// Lines and columns as in the other answers: columns are code points, offsets bytes.
TEST(SemanticTokens, RangesInEveryUnit)
{
    Workspace workspace;
    const std::string text = "program p\r\n{\r\n    msg main -> int32 { s := \"\xC3\xA9\xE2\x82\xAC\"; long := s; return 0; }\r\n}\r\n";
    workspace.open("p.bob", text, 1);
    const std::vector<SemanticToken> tokens = workspace.semanticTokens("p.bob");
    ASSERT_EQ(tokens.size(), 5u);
    EXPECT_EQ(wordOf(text, tokens[3]), "long");
    EXPECT_EQ(tokens[3].range.start.line, 3u);
    EXPECT_EQ(tokens[3].range.start.column, 36u);
    EXPECT_EQ(tokens[3].range.end.column, 40u);
    EXPECT_EQ(tokens[3].range.offset, text.find("long"));
}

// Only a syntax error hides the analysis; a name that means nothing has no token.
TEST(SemanticTokens, WithOtherErrors)
{
    Kit kit;
    kit.change("far := point plus: point;", "far := point nonsense: missing;");
    EXPECT_FALSE(kit.workspace.hasSyntaxError(at("show")));
    EXPECT_NE(dump(kit.text, kit.tokens()).find("\n12: far local!, point local\n13: "), std::string::npos) << dump(kit.text, kit.tokens());
}

std::string without(const std::string& lines, const std::vector<std::string>& numbers)
{
    std::istringstream in(lines);
    std::string result;
    for (std::string line; std::getline(in, line);) {
        if (std::find(numbers.begin(), numbers.end(), line.substr(0, line.find(':'))) == numbers.end()) {
            result += line + "\n";
        }
    }
    return result;
}

TEST(SemanticTokens, ASyntaxErrorKeepsTheOtherLines)
{
    for (const bool asked : {true, false}) {
        Kit kit;
        if (asked) {
            kit.tokens();
        }
        kit.change("far := point plus: point;", "far := point plus: (;");
        ASSERT_TRUE(kit.workspace.hasSyntaxError(at("show")));
        EXPECT_EQ(dump(kit.text, kit.tokens()), without(kUseTokens, {"12"})) << asked;
        // Still from the last text without an error, however often it's changed since.
        kit.change("point flip;", "point flip");
        EXPECT_EQ(dump(kit.text, kit.tokens()), without(kUseTokens, {"10", "12"})) << asked;
        kit.change("point flip", "point flip;");
        EXPECT_EQ(dump(kit.text, kit.tokens()), without(kUseTokens, {"12"})) << asked;
        // Correct again.
        kit.change("plus: (;", "plus: point;");
        EXPECT_EQ(dump(kit.text, kit.tokens()), kUseTokens) << asked;
    }
}

// Lines that moved keep theirs, each where it is now.
TEST(SemanticTokens, LinesMoveAroundASyntaxError)
{
    Kit kit;
    kit.change("        point flip;\n", "        point flip;\n        new := (\n\n");
    kit.change("        square title := \"b\";\n", "");
    kit.change("        long: Meters := 3;\n", "        long: Meters := 3;\n        # \xE2\x82\xAC\n");
    const std::vector<SemanticToken> tokens = kit.tokens();
    std::istringstream expected(kUseTokens);
    std::string moved;
    for (std::string line; std::getline(expected, line);) {
        const int number = std::stoi(line);
        if (number != 16) {
            moved += std::to_string(number + (number > 10 ? 2 : 0) - (number > 16 ? 1 : 0) + (number > 24 ? 1 : 0)) + line.substr(line.find(':')) + "\n";
        }
    }
    EXPECT_EQ(dump(kit.text, tokens), moved);
    for (const SemanticToken& token : tokens) {
        const bob::tooling::Position start = token.range.start;
        size_t offset = 0;
        for (uint32_t line = 1; line < start.line; ++line) {
            offset = kit.text.find('\n', offset) + 1;
        }
        EXPECT_EQ(token.range.offset, offset + start.column - 1);
    }
}

TEST(SemanticTokens, NothingWithoutACleanText)
{
    Kit kit;
    const std::string broken = "program show {\n    msg main -> int32 { return (; }\n}\n";
    kit.workspace.open(at("show"), broken, 1);   // opened anew: what it was before doesn't count
    EXPECT_TRUE(kit.tokens().empty());
    kit.workspace.change(at("show"), broken + "\n", 2);
    EXPECT_TRUE(kit.tokens().empty());
    kit.workspace.change(at("show"), "", 3);
    EXPECT_TRUE(kit.tokens().empty());
    EXPECT_THROW(kit.workspace.semanticTokens(at("nowhere")), std::out_of_range);
}

// The clean text means what it does with the modules as they are now.
TEST(SemanticTokens, AModuleChangesDuringASyntaxError)
{
    Kit kit;
    kit.change("far := point plus: point;", "far := point plus: (;");
    kit.tokens();
    std::string changed = kKit;
    changed.replace(changed.find("@[constant] LIMIT := 10;"), 24, "@[threadLocal] LIMIT: int32;");
    const std::vector<std::string> importers = kit.workspace.change(at("kit"), changed, 2);
    EXPECT_EQ(importers, std::vector<std::string>{at("show")});
    kit.change("point flip;", "point flip;;");
    const std::string now = dump(kit.text, kit.tokens());
    EXPECT_EQ(now.find("LIMIT constant"), std::string::npos) << now;
    EXPECT_NE(now.find("9: point local!, Point record"), std::string::npos) << now;
}

// In order, apart, and each one identifier or keyword on one line, for every test program.
TEST(SemanticTokens, OfEveryTestProgram)
{
    size_t count = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(BOB_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() != ".bob") {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::ostringstream read;
        read << in.rdbuf();
        const std::string text = read.str();
        Workspace workspace;
        const std::string path = entry.path().generic_string();
        workspace.open(path, text, 1);
        uint32_t end = 0;
        for (const SemanticToken& token : workspace.semanticTokens(path)) {
            const std::string word = wordOf(text, token);
            const std::string letters = word.back() == ':' ? word.substr(0, word.size() - 1) : word;
            EXPECT_GE(token.range.offset, end) << path << " " << word;
            EXPECT_EQ(token.range.start.line, token.range.end.line) << path << " " << word;
            EXPECT_TRUE(!letters.empty() && std::all_of(letters.begin(), letters.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; })) << path << " " << word;
            end = token.range.endOffset;
            ++count;
        }
    }
    EXPECT_GT(count, 20000u);
}

}
