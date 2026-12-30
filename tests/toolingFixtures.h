#pragma once

#include "analyzer.h"
#include "bob/tooling/workspace.h"
#include "query.h"

#include <gtest/gtest.h>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// What the tests of the workspace and of `bobc --serve` share.
namespace fixtures {

inline const char* const kShop = "program shop, 1.0.0\n"
                    "{\n"
                    "    class Item {\n"
                    "        public { price: int64 := 0; }\n"
                    "        msg cost -> int64 { return price * 2; }\n"
                    "    }\n"
                    "    msg main: (args: array) -> int32 { item: Item; total := item cost; return total asInt32; }\n"
                    "}\n";

// Where the `nth` (0-based) `word` in `text` starts, 1-based.
inline bob::tooling::Position positionOf(const std::string& text, const std::string& word, int nth = 0)
{
    size_t at = text.find(word);
    for (int i = 0; i < nth && at != std::string::npos; ++i) {
        at = text.find(word, at + 1);
    }
    EXPECT_NE(at, std::string::npos) << word;
    bob::tooling::Position position{1, 1};
    for (size_t i = 0; i < at; ++i) {
        if (text[i] == '\n') {
            ++position.line;
            position.column = 1;
        }
        else if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {   // a character's first byte
            ++position.column;
        }
    }
    return position;
}

// Without the variables that a snippet has only to show their type.
inline std::vector<bob::tooling::Problem> problemsOf(bob::tooling::Workspace& workspace, const std::string& path)
{
    std::vector<bob::tooling::Problem> problems = workspace.diagnostics(path);
    problems.erase(std::remove_if(problems.begin(), problems.end(), [](const auto& each) { return each.code == "sema.unusedLocal"; }), problems.end());
    return problems;
}

// One per process: bobTests and bobToolingTests hold the same tests and may run at the same time.
inline std::filesystem::path temporaryFolder(const std::string& name)
{
#if defined(_WIN32)
    const auto process = _getpid();
#else
    const auto process = getpid();
#endif
    return std::filesystem::temp_directory_path() / (name + std::to_string(process));
}

// tiles.bob on disk and its interface in bin/, written as bobc writes it (with the source it came from).
struct TilesModule {
    std::filesystem::path folder = temporaryFolder("bobServeOrigin");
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

inline const char* const kScene = R"(program scene, 1.0.0
{
    enum Color { red; green; }
    record Where { x: int32; y: int32; tint: Color; }
    @[alias] type Shapes := array of: Shape;
    type Weight := int64;
    @[protocol] class Drawable {
        msg draw: (at: Where) -> bool;
        msg redraw { }
    }
    class View {
        public { title: string := ""; }
    }
    class Shape implements Drawable {
        public {
            origin: Where;
            items: array of: Shape;
            byName: hashtable keys: string values: [array of: Shape?];
            all: Shapes;
            weight: Weight := Weight fromValue: 1;
            @[unowned] view: View;
        }
        private {
            @[weak] parent: Shape?;
            label: string?;
            msg secret -> int32 { return 1; }
        }
        @[static] msg sidesOf: (kind: Color) plus: (extra: int32) -> int32 { return extra; }
        msg init { }
        msg draw: (at: Where) -> bool { return true; }
        msg area -> int64 { return 0; }
        msg name := (n: string) { }
    }
    class Square inherits Shape {
        @[override] msg area -> int64 { return 4; }
        @[override] msg redraw { }
    }
    extends Square {
        msg corners -> int32 { return 4; }
    }
    extends Where {
        msg sum -> int32 { return x + y; }
    }
    msg main: (args: array) -> int32 { return 0; }
}
)";

}
