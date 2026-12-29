#pragma once

#include "bob/tooling/workspace.h"
#include "toolingFixtures.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

// Two modules and a program with something of everything that has uses (referenceTests.cpp, renameTests.cpp).
namespace fixtures {

using bob::tooling::Range;
using bob::tooling::Reference;
using bob::tooling::References;
using bob::tooling::Workspace;

// Modules `shapes` and `marks` and the program `app`, opened under names that don't exist.
inline const char* const kShapes = R"bob(module shapes, 1.0.0
{
    interface {
        record Point { x: int32; y: int32; }
        enum Color { red; green; blue; }
        enum Token { number: int64; open; }
        @[constant] LIMIT := 10;
        @[constant] ORIGIN := Point x: 0 y: 0;
        @[protocol] class Counted {
            msg count -> int32;
            msg count := (n: int32);
            msg draw: (depth: int32) -> int32;
            msg label -> string { return "counted"; }
        }
        class Shape implements Counted {
            public { count: int32 := 0; tint: Color := Color red; next: Shape?; }
            @[static] msg unit -> Shape { return Shape count: LIMIT; }
            msg draw: (depth: int32) -> int32 { count := count + 1; return depth; }
            msg twice -> int32 { return (self draw: 1) + (self draw: 2); }
            msg from: (int32) to: (last: int32) step: (by: int32) -> int32 { return (last - from) / by; }
        }
        class Square inherits Shape {
            @[override] msg draw: (depth: int32) -> int32 { return (super draw: depth) * 2; }
            @[override] msg label -> string { return "square"; }
        }
        class Tile inherits Square {
            @[override] msg draw: (depth: int32) -> int32 { return 3; }
        }
        class Row {
            private { items: array of: int32; }
            msg do: (body: block { int32 -> bool }) {
                for i in items { if (body run: i) isFalse { return; } }
            }
        }
        @[alias] type Shapes := array of: Shape;
        type Weekend := Color green to: Color blue;
        namespace net { class Socket { public { port: int32 := 0; } } }
    }
}
)bob";

inline const char* const kMarks = R"bob(module marks, 1.0.0
import shapes, 1.0;
{
    interface {
        class Mark implements Counted {
            private { hits: int32 := 0; }
            msg count -> int32 { return hits; }
            msg count := (n: int32) { hits := n; }
            msg draw: (depth: int32) -> int32 { return hits; }
        }
        extends Shape { msg area -> int32 { return count; } }
        extends int32 { msg area -> int32 { return self * self; } }
    }
}
)bob";

inline const char* const kApp = R"bob(program app, 1.0.0
import shapes, 1.0;
import marks, 1.0;
use shapes.net { Socket };
{
    record Box { corner: Point; }
    msg total: (items: Shapes) -> int32 {
        # total draw: count LIMIT Shape
        total := 0;
        items do: { [each] total := total + each count; };
        items do: { [other] if other count > LIMIT { total := 0; } };
        return total;
    }
    msg pick: (c: Color) -> int32 {
        case c of { Color red: { return 1; } Color green: { return 2; } } else { return 3; }
    }
    msg main: (args: array) -> int32 {
        shape := Shape count: 3 tint: Color green;
        shape count := shape count + LIMIT;
        counted: Counted := shape;
        counted count := 4;
        mark: Mark;
        text := "draw: count LIMIT Shape \(counted draw: LIMIT)";
        list: array of: Shape := [shape, Tile count: 2];
        t := Token number: 5;
        if (t is: Token open) or (t number ifNil: 0) = 5 { shape draw: 1; }
        row: Row;
        for n in row { shape draw: n; }
        s: Socket;
        s port := (shape from: 1 to: 9 step: 2) + 3 area + shape area + ORIGIN.x;
        other: shapes.net.Socket := s;
        return (self total: list) + (self pick: Color red) + mark count + Shape unit count;
    }
}
)bob";

inline std::string at(const std::string& name) { return "C:/bobReferencesNowhere/" + name + ".bob"; }

struct Three {
    std::map<std::string, std::string> texts{{"shapes", kShapes}, {"marks", kMarks}, {"app", kApp}};
    Workspace workspace;

    explicit Three(const std::vector<std::string>& order = {"shapes", "marks", "app"})
    {
        for (const std::string& name : order) {
            workspace.open(at(name), texts.at(name), 1);
        }
    }

    // `file:line kind text`, the pieces of a keyword selector joined.
    std::vector<std::string> lines(const References& found) const
    {
        static const char* const kinds[] = {"declaration", "read", "write", "send", "override", "implements", "typeUse", "import"};
        std::vector<std::string> result;
        for (const Reference& reference : found.references) {
            const std::string name = std::filesystem::path(reference.location.path).stem().string();
            std::string line = name + ":" + std::to_string(reference.location.range.start.line) + " " + kinds[static_cast<int>(reference.kind)] + " ";
            for (const Range& part : reference.parts) {
                line += texts.at(name).substr(part.offset, part.endOffset - part.offset);
            }
            result.push_back(line + (reference.implied ? " (implied)" : ""));
        }
        return result;
    }

    std::vector<std::string> references(const std::string& name, const std::string& word, int nth = 0, bool includeDeclaration = true)
    {
        return lines(workspace.references(at(name), fixtures::positionOf(texts.at(name), word, nth), includeDeclaration));
    }

    // The same answer wherever it's asked from: at every piece of everything it lists.
    void expectSameFromEach(const std::string& name, const std::string& word, int nth = 0)
    {
        const std::vector<std::string> expected = references(name, word, nth);
        EXPECT_FALSE(expected.empty()) << word;
        const References found = workspace.references(at(name), fixtures::positionOf(texts.at(name), word, nth), true);
        for (const Reference& reference : found.references) {
            if (reference.implied) {
                continue;
            }
            for (const Range& part : reference.parts) {
                EXPECT_EQ(lines(workspace.references(reference.location.path, part.start, true)), expected) << word;
            }
        }
    }
};

}
