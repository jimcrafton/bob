"""The programs compileBench.py compiles: the same classes, containers and modules in bob and in C++.

Everything comes from a fixed seed, so a size gives the same bytes on every run and machine. A program answers a
checksum as its exit code, the same in both languages: that is how compileBench.py knows that the two are equivalent.
"""

import random
from dataclasses import dataclass
from pathlib import Path

SEED = 20261228
CLASSES_PER_GROUP = 20
CLASSES_PER_MODULE = 20
LINES_PER_CLASS = 54
MODULUS = 1000003


@dataclass
class Shape:
    """What differs from one class to the next: numbers, and the earlier classes it sends to."""

    index: int
    scale: int
    step: int
    limit: int
    first: int
    second: int


def makeShapes(count):
    rng = random.Random(SEED)
    shapes = []
    for index in range(count):
        # Mostly near neighbours, as in real programs. The first class sends to nobody.
        near = max(0, index - 40)
        first = rng.randrange(near, index) if index > 0 else -1
        second = rng.randrange(near, index) if index > 0 else -1
        shapes.append(Shape(index, rng.randrange(2, 90), rng.randrange(1, 50), rng.randrange(1000, 900000), first, second))
    return shapes


# ---------------------------------------------------------------------------
# bob


def bobClass(shape, indent):
    s = shape
    lines = [
        f"class Item{s.index} {{",
        "    private { count: int64; total: int64; ratio: real64 := 1.0; name: string; weights: array of: int64; }",
        "",
        "    msg add: (value: int64) -> int64 {",
        "        count := count + 1;",
        f"        total := total + value * {s.scale};",
        f"        if total > {s.limit} {{",
        f"            total := total % {s.limit};",
        "        }",
        "        return total;",
        "    }",
        "    msg fill: (many: int64) {",
        "        for i in 1 to: many {",
        f"            weights add: i * {s.step} + count;",
        "        }",
        "    }",
        "    msg sum -> int64 {",
        "        result: int64 := 0;",
        "        for weight in weights {",
        f"            result := (result * 3 + weight) % {MODULUS};",
        "        }",
        "        return result;",
        "    }",
        "    msg largest -> int64 {",
        "        found: int64 := 0;",
        "        for i in 0 to: weights count - 1 {",
        "            if (weights at: i) > found {",
        "                found := weights at: i;",
        "            }",
        "        }",
        "        return found;",
        "    }",
        "    msg rename: (text: string) -> int64 {",
        f"        name := text + \"-{s.index}\";",
        "        return name bytes count;",
        "    }",
        "    msg grow: (by: real64) -> bool {",
        "        ratio := ratio * by + 0.5;",
        f"        return ratio > {s.scale}.0;",
        "    }",
    ]
    if s.first >= 0:
        lines += [
            f"    msg combine: (first: Item{s.first}) with: (second: Item{s.second}) -> int64 {{",
            f"        first fill: {s.step % 5 + 2};",
            f"        mixed := (first add: {s.scale}) + (second add: count) + first sum;",
            f"        if second grow: 1.5 {{ return (self add: mixed) % {MODULUS}; }}",
            f"        return (self add: mixed + second largest) % {MODULUS};",
            "    }",
        ]
    lines += ["}", ""]
    return [indent + line if line else "" for line in lines]


def bobUse(shape, indent, survey=False):
    s = shape
    lines = [f"a{s.index}: Item{s.index};", f"a{s.index} fill: {s.step % 7 + 1};",
             f"total := (total * 7 + a{s.index} sum + (a{s.index} rename: \"n\")) % {MODULUS};"]
    if s.first >= 0:
        lines += [f"b{s.index}: Item{s.first};", f"c{s.index}: Item{s.second};",
                  f"total := (total + (a{s.index} combine: b{s.index} with: c{s.index})) % {MODULUS};"]
    if survey:
        lines.append(f"total := (total + a{s.index} survey) % {MODULUS};")
    return [indent + line for line in lines]


def bobGroups(shapes, indent, survey=False):
    lines, names = [], []
    for start in range(0, len(shapes), CLASSES_PER_GROUP):
        group = shapes[start:start + CLASSES_PER_GROUP]
        name = f"run{group[0].index}"
        names.append(name)
        lines += [f"{indent}msg {name} -> int64 {{", f"{indent}    total: int64 := 0;"]
        for shape in group:
            lines += bobUse(shape, indent + "    ", survey)
        lines += [f"{indent}    return total;", f"{indent}}}", ""]
    return lines, names


def bobMain(calls):
    lines = ["    msg main: (args: array) -> int32 {", "        total: int64 := 0;"]
    lines += [f"        total := (total * 31 + {call}) % {MODULUS};" for call in calls]
    lines += ["        return total asInt32;", "    }"]
    return lines


def bobProgram(shapes):
    lines = ["program unit, 1.0.0", "{"]
    for shape in shapes:
        lines += bobClass(shape, "    ")
    groups, names = bobGroups(shapes, "    ")
    return lines + groups + bobMain([f"self {name}" for name in names]) + ["}", ""]


# ---------------------------------------------------------------------------
# C++


CPP_INCLUDES = ["#include <cstdint>", "#include <string>", "#include <vector>"]


def cppDeclaration(shape):
    s = shape
    lines = [
        f"class Item{s.index} {{",
        "public:",
        "    int64_t add(int64_t value);",
        "    void fill(int64_t many);",
        "    int64_t sum() const;",
        "    int64_t largest() const;",
        "    int64_t rename(const std::string& text);",
        "    bool grow(double by);",
    ]
    if s.first >= 0:
        lines.append(f"    int64_t combine(Item{s.first}& first, Item{s.second}& second);")
    lines += [
        "",
        "private:",
        "    int64_t count_ = 0;",
        "    int64_t total_ = 0;",
        "    double ratio_ = 1.0;",
        "    std::string name_;",
        "    std::vector<int64_t> weights_;",
        "};",
        "",
    ]
    return lines


def cppDefinition(shape):
    s = shape
    c = f"Item{s.index}"
    lines = [
        f"int64_t {c}::add(int64_t value)",
        "{",
        "    count_ = count_ + 1;",
        f"    total_ = total_ + value * {s.scale};",
        f"    if (total_ > {s.limit}) {{",
        f"        total_ = total_ % {s.limit};",
        "    }",
        "    return total_;",
        "}",
        "",
        f"void {c}::fill(int64_t many)",
        "{",
        "    for (int64_t i = 1; i <= many; ++i) {",
        f"        weights_.push_back(i * {s.step} + count_);",
        "    }",
        "}",
        "",
        f"int64_t {c}::sum() const",
        "{",
        "    int64_t result = 0;",
        "    for (int64_t weight : weights_) {",
        f"        result = (result * 3 + weight) % {MODULUS};",
        "    }",
        "    return result;",
        "}",
        "",
        f"int64_t {c}::largest() const",
        "{",
        "    int64_t found = 0;",
        "    for (size_t i = 0; i < weights_.size(); ++i) {",
        "        if (weights_[i] > found) {",
        "            found = weights_[i];",
        "        }",
        "    }",
        "    return found;",
        "}",
        "",
        f"int64_t {c}::rename(const std::string& text)",
        "{",
        f"    name_ = text + \"-{s.index}\";",
        "    return static_cast<int64_t>(name_.size());",
        "}",
        "",
        f"bool {c}::grow(double by)",
        "{",
        "    ratio_ = ratio_ * by + 0.5;",
        f"    return ratio_ > {s.scale}.0;",
        "}",
        "",
    ]
    if s.first >= 0:
        # Statements of their own: C++ doesn't say which operand of `+` runs first.
        lines += [
            f"int64_t {c}::combine(Item{s.first}& first, Item{s.second}& second)",
            "{",
            f"    first.fill({s.step % 5 + 2});",
            f"    int64_t mixed = first.add({s.scale});",
            "    mixed += second.add(count_);",
            "    mixed += first.sum();",
            f"    if (second.grow(1.5)) {{ return add(mixed) % {MODULUS}; }}",
            f"    return add(mixed + second.largest()) % {MODULUS};",
            "}",
            "",
        ]
    return lines


def cppGroups(shapes, declare, survey=False):
    lines, names = [], []
    for start in range(0, len(shapes), CLASSES_PER_GROUP):
        group = shapes[start:start + CLASSES_PER_GROUP]
        name = f"run{group[0].index}"
        names.append(name)
        if declare:
            lines.append(f"int64_t {name}();")
            continue
        lines += [f"int64_t {name}()", "{", "    int64_t total = 0;"]
        for s in group:
            lines += [f"    Item{s.index} a{s.index};", f"    a{s.index}.fill({s.step % 7 + 1});",
                      f"    total = total * 7 + a{s.index}.sum();", f"    total = (total + a{s.index}.rename(\"n\")) % {MODULUS};"]
            if s.first >= 0:
                lines += [f"    Item{s.first} b{s.index};", f"    Item{s.second} c{s.index};",
                          f"    total = (total + a{s.index}.combine(b{s.index}, c{s.index})) % {MODULUS};"]
            if survey:
                lines.append(f"    total = (total + a{s.index}.survey()) % {MODULUS};")
        lines += ["    return total;", "}", ""]
    return lines, names


def cppMain(names):
    lines = ["int main()", "{", "    int64_t total = 0;"]
    lines += [f"    total = (total * 31 + {name}()) % {MODULUS};" for name in names]
    return lines + ["    return static_cast<int>(total);", "}", ""]


def cppUnit(shapes):
    header = ["#pragma once", ""] + CPP_INCLUDES + [""]
    source = ['#include "unit.h"', ""]
    for shape in shapes:
        header += cppDeclaration(shape)
        source += cppDefinition(shape)
    groups, names = cppGroups(shapes, declare=False)
    return header, source + groups + cppMain(names)


# ---------------------------------------------------------------------------
# generics: one container, filled in with 50 element types


GENERIC_TYPES = 50


def bobGeneric():
    lines = ["program generics, 1.0.0", "{"]
    for i in range(GENERIC_TYPES):
        lines.append(f"    record Value{i} {{ key: int64; extra{i}: int64; }}")
    lines += [
        "", "    generic [T: type] {", "        class Ring {",
        "            private { slots: array of: T; first: int64 := 0; }",
        "            msg count -> int64 { return slots count - first; }",
        "            msg isEmpty -> bool { return self count = 0; }",
        "            msg push: (value: T) { slots add: value; }",
        "            msg at: (index: int64) -> T { return slots at: first + index; }",
        "            msg pop -> T {", "                value := slots at: first;", "                first := first + 1;",
        "                if first > 16 { self pack; }", "                return value;", "            }",
        "            msg pack {", "                kept: array of: T;",
        "                for i in first to: slots count - 1 { kept add: (slots at: i); }",
        "                slots := kept;", "                first := 0;", "            }",
        "            msg reversed -> array of: T {", "                result: array of: T;", "                i := slots count - 1;",
        "                while i >= first {", "                    result add: (slots at: i);", "                    i := i - 1;",
        "                }", "                return result;", "            }",
        "            msg swap: (a: int64) with: (b: int64) {", "                held := slots at: first + a;",
        "                slots at: first + a put: (slots at: first + b);", "                slots at: first + b put: held;",
        "            }", "        }", "    }", "",
    ]
    for i in range(GENERIC_TYPES):
        lines += [
            f"    msg use{i} -> int64 {{", f"        ring: Ring of: Value{i};",
            f"        for i in 1 to: {20 + i} {{ ring push: (Value{i} key: i extra{i}: {i}); }}",
            "        ring swap: 0 with: 3;", "        total: int64 := 0;",
            "        for i in 1 to: 18 { value := ring pop; total := total * 3 + value.key; }",
            f"        for value in ring reversed {{ total := (total + value.key + value.extra{i}) % {MODULUS}; }}",
            "        return total + ring count;", "    }",
        ]
    return lines + bobMain([f"self use{i}" for i in range(GENERIC_TYPES)]) + ["}", ""]


def cppGeneric():
    lines = CPP_INCLUDES + [""]
    for i in range(GENERIC_TYPES):
        lines.append(f"struct Value{i} {{ int64_t key; int64_t extra{i}; }};")
    lines += """
template <typename T>
class Ring {
public:
    int64_t count() const { return static_cast<int64_t>(slots_.size()) - first_; }
    bool isEmpty() const { return count() == 0; }
    void push(const T& value) { slots_.push_back(value); }
    T at(int64_t index) const { return slots_[first_ + index]; }
    T pop()
    {
        T value = slots_[first_];
        first_ = first_ + 1;
        if (first_ > 16) { pack(); }
        return value;
    }
    void pack()
    {
        std::vector<T> kept;
        for (int64_t i = first_; i < static_cast<int64_t>(slots_.size()); ++i) { kept.push_back(slots_[i]); }
        slots_ = std::move(kept);
        first_ = 0;
    }
    std::vector<T> reversed() const
    {
        std::vector<T> result;
        int64_t i = static_cast<int64_t>(slots_.size()) - 1;
        while (i >= first_) {
            result.push_back(slots_[i]);
            i = i - 1;
        }
        return result;
    }
    void swap(int64_t a, int64_t b)
    {
        T held = slots_[first_ + a];
        slots_[first_ + a] = slots_[first_ + b];
        slots_[first_ + b] = held;
    }

private:
    std::vector<T> slots_;
    int64_t first_ = 0;
};
""".split("\n")
    for i in range(GENERIC_TYPES):
        lines += [
            f"int64_t use{i}()", "{", f"    Ring<Value{i}> ring;",
            f"    for (int64_t i = 1; i <= {20 + i}; ++i) {{ ring.push(Value{i}{{i, {i}}}); }}",
            "    ring.swap(0, 3);", "    int64_t total = 0;",
            "    for (int64_t i = 1; i <= 18; ++i) { auto value = ring.pop(); total = total * 3 + value.key; }",
            f"    for (const auto& value : ring.reversed()) {{ total = (total + value.key + value.extra{i}) % {MODULUS}; }}",
            "    return total + ring.count();", "}", "",
        ]
    return lines + cppMain([f"use{i}" for i in range(GENERIC_TYPES)])


# ---------------------------------------------------------------------------
# modules: bob modules with imports, C++ headers with sources


@dataclass
class ModuleTree:
    bobApp: Path
    cppSources: list
    # The module most others import, whose files the incremental builds change.
    bobShared: Path
    cppSharedSource: Path
    cppSharedHeader: Path
    modules: int
    bobLines: int
    cppLines: int
    importers: int


def writeLines(path, lines):
    path.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    return len(lines) - 1


def moduleShapes(classes, chained):
    """Each class sends to a class of its own module or of one earlier module, and to one of module 0.

    A module imports two others, so many can be built at once. Chained, it imports only the one before it.
    """
    rng = random.Random(SEED + 1)
    shapes = makeShapes(classes)
    for module in range(1, (classes + CLASSES_PER_MODULE - 1) // CLASSES_PER_MODULE):
        start = module * CLASSES_PER_MODULE
        other = (module - 1 if chained else rng.randrange(0, module)) * CLASSES_PER_MODULE
        for s in shapes[start:start + CLASSES_PER_MODULE]:
            own = s.index > start and rng.random() < 0.7
            s.first = rng.randrange(start, s.index) if own else rng.randrange(other, other + CLASSES_PER_MODULE)
            second = other if chained else 0
            s.second = rng.randrange(second, second + CLASSES_PER_MODULE)
    return shapes


def writeModules(directory, classes, chained=False):
    shapes = moduleShapes(classes, chained)
    bob, cpp = directory / "bob", directory / "cpp"
    bob.mkdir(parents=True, exist_ok=True)
    cpp.mkdir(parents=True, exist_ok=True)
    chunks = [shapes[i:i + CLASSES_PER_MODULE] for i in range(0, len(shapes), CLASSES_PER_MODULE)]
    bobLines = cppLines = 0
    sources, calls, runs, headers = [], [], [], []
    importers = 0
    for number, chunk in enumerate(chunks):
        used = sorted({s // CLASSES_PER_MODULE for shape in chunk for s in (shape.first, shape.second) if s >= 0} - {number})
        importers += 0 in used
        name = f"part{number}"
        lines = [f"module {name}, 1.0.0"] + [f"import part{other}, 1.0;" for other in used] + ["{", "    interface {"]
        for shape in chunk:
            lines += bobClass(shape, "        ")
        groups, names = bobGroups(chunk, "        ")
        lines += groups + ["    }", "}", ""]
        bobLines += writeLines(bob / f"{name}.bob", lines)
        calls += [f"(part{number} {run})" for run in names]

        header = ["#pragma once", ""] + CPP_INCLUDES + [""] + [f'#include "part{other}.h"' for other in used] + [""]
        source = [f'#include "{name}.h"', ""]
        for shape in chunk:
            header += cppDeclaration(shape)
            source += cppDefinition(shape)
        header += cppGroups(chunk, declare=True)[0] + [""]
        source += cppGroups(chunk, declare=False)[0]
        cppLines += writeLines(cpp / f"{name}.h", header) + writeLines(cpp / f"{name}.cpp", source)
        sources.append(cpp / f"{name}.cpp")
        headers.append(f'#include "{name}.h"')
        runs += names
    app = ["program app, 1.0.0"] + [f"import part{i}, 1.0;" for i in range(len(chunks))] + ["{"] + bobMain(calls) + ["}", ""]
    bobLines += writeLines(bob / "app.bob", app)
    cppLines += writeLines(cpp / "app.cpp", headers + [""] + cppMain(runs))
    sources.append(cpp / "app.cpp")
    return ModuleTree(bob / "app.bob", sources, bob / "part0.bob", cpp / "part0.cpp", cpp / "part0.h", len(chunks) + 1, bobLines, cppLines,
                      importers + 1)


# ---------------------------------------------------------------------------
# files: the same classes in the files real projects have, with generics, and with the headers real code includes

LINES_PER_FILE_CLASS = 69
# What a Windows project's common header has in it.
COMMON_INCLUDES = [f"#include <{name}>" for name in ("algorithm", "cstdint", "functional", "memory", "string", "unordered_map", "vector")] + [
    "#define NOMINMAX", "#define WIN32_LEAN_AND_MEAN", "#include <windows.h>"]


@dataclass
class FileTree:
    """One layout of the program: its sources, and the files that have the class which the incremental builds change."""

    main: Path
    sources: list
    bodyFile: Path
    interfaceFile: Path
    lines: int
    # Makes the precompiled common.h, which the sources include first; or None.
    precompiled: Path = None


BOB_KIT = """module kit, 1.0.0
{
    interface {
        @[extern: "C"] msg SetLastError: (code: uint32);
        @[extern: "C"] msg GetLastError -> uint32;

        generic [T: type] {
            class Ring {
                private { slots: array of: T; first: int64 := 0; }
                msg count -> int64 { return slots count - first; }
                msg push: (value: T) { slots add: value; }
                msg pop -> T {
                    value := slots at: first;
                    first := first + 1;
                    if first > 16 { self pack; }
                    return value;
                }
                msg pack {
                    kept: array of: T;
                    for i in first to: slots count - 1 { kept add: (slots at: i); }
                    slots := kept;
                    first := 0;
                }
            }
            extends array of: T {
                msg chosen: (test: block { T -> bool }) -> array of: T {
                    result: array of: T;
                    for item in self {
                        if test run: item { result add: item; }
                    }
                    return result;
                }
            }
        }
    }
}
"""

CPP_KIT = """#pragma once

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

template <typename T>
class Ring {
public:
    int64_t count() const { return static_cast<int64_t>(slots_.size()) - first_; }
    void push(const T& value) { slots_.push_back(value); }
    T pop()
    {
        T value = slots_[first_];
        first_ = first_ + 1;
        if (first_ > 16) { pack(); }
        return value;
    }
    void pack()
    {
        std::vector<T> kept;
        for (int64_t i = first_; i < static_cast<int64_t>(slots_.size()); ++i) { kept.push_back(slots_[i]); }
        slots_ = std::move(kept);
        first_ = 0;
    }

private:
    std::vector<T> slots_;
    int64_t first_ = 0;
};

template <typename T>
std::vector<T> chosen(const std::vector<T>& items, const std::function<bool(const T&)>& test)
{
    std::vector<T> result;
    for (const T& item : items) {
        if (test(item)) { result.push_back(item); }
    }
    return result;
}
"""


def hasEntry(shape):
    return shape.index % 4 != 2


def bobSurvey(shape, indent):
    """One of four uses of a container, a block or the system, by the class's number."""
    i, s = shape.index, shape
    body = [
        [f"waiting: Ring of: Entry{i};", f"for i in 1 to: {s.step % 9 + 20} {{ waiting push: (Entry{i} key: i weight: i * {s.step}); }}", "total: int64 := count;",
         f"while waiting count > 0 {{ entry := waiting pop; total := (total * 3 + entry.key + entry.weight) % {MODULUS}; }}", "return total;"],
        [f"entries: array of: Entry{i};", f"for i in 1 to: 12 {{ entries add: (Entry{i} key: i * 7 % 13 weight: i + count); }}", "entries sort: { [a, b] return a.key < b.key; };",
         "total: int64 := 0;", f"for entry in entries {{ total := (total * 3 + entry.key * entry.weight) % {MODULUS}; }}", "return total;"],
        ["places: hashtable keys: int64 values: int64;", f"for i in 1 to: 12 {{ places at: i * {s.scale} put: i + count; }}", "total: int64 := places count;",
         f"for i in 1 to: 12 {{ total := total * 3 + (places at: i * {s.scale} ifAbsent: {{ return 0; }}); }}", f"return total % {MODULUS};"],
        [f"entries: array of: Entry{i};", f"for i in 1 to: 12 {{ entries add: (Entry{i} key: i weight: i * {s.step}); }}", "least := count;",
         f"found := entries chosen: {{ [entry] return entry.weight > least + {s.scale}; }};", f"unsafe (kit SetLastError: {s.scale});",
         "return found count * 1000 + (unsafe (kit GetLastError)) asInt64;"],
    ][i % 4]
    return [indent + line for line in ["msg survey -> int64 {"] + ["    " + line for line in body] + ["}"]]


def cppSurvey(shape):
    i, s = shape.index, shape
    entry = [f"struct Entry{i} {{", "    int64_t key;", "    int64_t weight;", "};", ""] if hasEntry(s) else []
    body = [
        [f"Ring<Entry{i}> waiting;", f"for (int64_t i = 1; i <= {s.step % 9 + 20}; ++i) {{ waiting.push(Entry{i}{{i, i * {s.step}}}); }}", "int64_t total = count_;",
         "while (waiting.count() > 0) {", "    auto entry = waiting.pop();", f"    total = (total * 3 + entry.key + entry.weight) % {MODULUS};", "}", "return total;"],
        [f"std::vector<Entry{i}> entries;", f"for (int64_t i = 1; i <= 12; ++i) {{ entries.push_back(Entry{i}{{i * 7 % 13, i + count_}}); }}",
         "std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.key < b.key; });", "int64_t total = 0;",
         f"for (const auto& entry : entries) {{ total = (total * 3 + entry.key * entry.weight) % {MODULUS}; }}", "return total;"],
        ["std::unordered_map<int64_t, int64_t> places;", f"for (int64_t i = 1; i <= 12; ++i) {{ places[i * {s.scale}] = i + count_; }}",
         "int64_t total = static_cast<int64_t>(places.size());", "for (int64_t i = 1; i <= 12; ++i) {", f"    auto found = places.find(i * {s.scale});",
         "    total = total * 3 + (found != places.end() ? found->second : 0);", "}", f"return total % {MODULUS};"],
        [f"std::vector<Entry{i}> entries;", f"for (int64_t i = 1; i <= 12; ++i) {{ entries.push_back(Entry{i}{{i, i * {s.step}}}); }}", "int64_t least = count_;",
         f"auto found = chosen<Entry{i}>(entries, [least](const Entry{i}& entry) {{ return entry.weight > least + {s.scale}; }});", f"SetLastError({s.scale});",
         "return static_cast<int64_t>(found.size()) * 1000 + static_cast<int64_t>(GetLastError());"],
    ][i % 4]
    return entry + [f"int64_t Item{i}::survey() const", "{"] + ["    " + line for line in body] + ["}", ""]


def cppSurveyIncludes(shapes):
    """Only what those classes use."""
    kinds = {shape.index % 4 for shape in shapes}
    return (['#include "kit.h"'] if kinds & {0, 3} else []) + [line for kind, lines in (
        (1, ["#include <algorithm>"]), (2, ["#include <unordered_map>"]), (3, COMMON_INCLUDES[-3:])) if kind in kinds for line in lines]


def usedBy(shapes):
    own = {shape.index for shape in shapes}
    return sorted({used for shape in shapes for used in (shape.first, shape.second) if used >= 0} - own)


def inChunks(items, size):
    return [items[i:i + size] for i in range(0, len(items), size)]


def writeBobFiles(directory, shapes, classesPerFile):
    """`classesPerFile` classes to a module, and the messages that use them beside them, or in modules of their own."""
    directory.mkdir(parents=True, exist_ok=True)
    lines = writeLines(directory / "kit.bob", BOB_KIT.split("\n"))
    chunks = inChunks(shapes, classesPerFile)
    alone = classesPerFile < CLASSES_PER_GROUP
    names = [f"item{chunk[0].index}" if alone else f"part{number}" for number, chunk in enumerate(chunks)]
    runs = []

    def write(name, uses, private, interface):
        text = [f"module {name}, 1.0.0"] + [f"import {used}, 1.0;" for used in uses] + ["{"] + private + ["    interface {"] + interface + ["    }", "}", ""]
        return writeLines(directory / f"{name}.bob", text)

    for name, chunk in zip(names, chunks):
        records, classes = [], []
        for shape in chunk:
            if hasEntry(shape):
                records.append(f"    record Entry{shape.index} {{ key: int64; weight: int64; }}")
            one = bobClass(shape, "        ")
            classes += one[:-2] + bobSurvey(shape, "            ") + one[-2:]
        groups, called = ([], []) if alone else bobGroups(chunk, "        ", survey=True)
        runs += [f"({name} {run})" for run in called]
        lines += write(name, ["kit"] + sorted({names[used // classesPerFile] for used in usedBy(chunk)}), records, classes + groups)
    if alone:
        for number, group in enumerate(inChunks(shapes, CLASSES_PER_GROUP)):
            used = sorted({names[index // classesPerFile] for index in [shape.index for shape in group] + usedBy(group)})
            groups, called = bobGroups(group, "        ", survey=True)
            lines += write(f"runs{number}", used, [], groups)
            runs += [f"(runs{number} {run})" for run in called]
    imports = [f"import {name}, 1.0;" for name in dict.fromkeys(run[1:].split()[0] for run in runs)]
    lines += writeLines(directory / "app.bob", ["program app, 1.0.0"] + imports + ["{"] + bobMain(runs) + ["}", ""])
    changed = directory / f"{names[min(CLASSES_PER_GROUP, len(shapes)) - 1 if alone else 0]}.bob"
    return FileTree(directory / "app.bob", [], changed, changed, lines)


def writeCppFiles(directory, shapes, classesPerFile, headers):
    """A header and a source for every `classesPerFile` classes. `headers`: "used", "common" or "precompiled"."""
    directory.mkdir(parents=True, exist_ok=True)
    lines = writeLines(directory / "kit.h", CPP_KIT.split("\n"))
    first = []
    if headers != "used":
        first = ['#include "common.h"']
        lines += writeLines(directory / "common.h", ["#pragma once", ""] + COMMON_INCLUDES + [""])
    chunks = inChunks(shapes, classesPerFile)
    alone = classesPerFile < CLASSES_PER_GROUP
    names = [f"item{chunk[0].index}" for chunk in chunks]
    sources, runs = [], []

    def write(name, text):
        sources.append(directory / f"{name}.cpp")
        return writeLines(sources[-1], first + text)

    def include(indices):
        return [f'#include "{name}.h"' for name in dict.fromkeys(names[index // classesPerFile] for index in sorted(indices))]

    for name, chunk in zip(names, chunks):
        used = usedBy(chunk)
        header = ["#pragma once", ""] + CPP_INCLUDES + [""] + [f"class Item{index};" for index in used] + [""]
        source = [f'#include "{name}.h"'] + [line for line in include(used)] + cppSurveyIncludes(chunk) + [""]
        for shape in chunk:
            declared = cppDeclaration(shape)
            at = declared.index("private:") - 1
            header += declared[:at] + ["    int64_t survey() const;"] + declared[at:]
            source += cppDefinition(shape) + cppSurvey(shape)
        if not alone:
            groups, called = cppGroups(chunk, declare=False, survey=True)
            source += groups
            runs += called
        lines += writeLines(directory / f"{name}.h", header) + write(name, source)
    for number, group in enumerate(inChunks(shapes, CLASSES_PER_GROUP) if alone else []):
        groups, called = cppGroups(group, declare=False, survey=True)
        runs += called
        lines += write(f"runs{number}", include([shape.index for shape in group] + usedBy(group)) + [""] + groups)
    lines += write("app", ["#include <cstdint>", ""] + [f"int64_t {run}();" for run in runs] + [""] + cppMain(runs))
    if headers == "precompiled":
        writeLines(directory / "common.cpp", first + [""])
    changed = names[(min(CLASSES_PER_GROUP, len(shapes)) - 1) // classesPerFile]
    return FileTree(directory / "app.cpp", sources, directory / f"{changed}.cpp", directory / f"{changed}.h", lines,
                    directory / "common.cpp" if headers == "precompiled" else None)


def writeFiles(directory, lines):
    """The same program of about `lines` lines of bob in every layout: name -> FileTree, bob's first."""
    shapes = moduleShapes(max(1, round(lines / LINES_PER_FILE_CLASS)), False)
    return {
        "bob, 20 classes a module": writeBobFiles(directory / "bob20", shapes, 20),
        "bob, a module for each class": writeBobFiles(directory / "bob1", shapes, 1),
        "C++, 20 classes a file": writeCppFiles(directory / "cpp20", shapes, 20, "used"),
        "C++, a file for each class": writeCppFiles(directory / "cpp1", shapes, 1, "used"),
        "the same, a common header": writeCppFiles(directory / "cpp1common", shapes, 1, "common"),
        "the same, precompiled": writeCppFiles(directory / "cpp1precompiled", shapes, 1, "precompiled"),
    }


def changeBody(text, number):
    """The source with another statement in the last class's `add`, different for each number."""
    old = "count := count + 1;" if "count := count + 1;" in text else "count_ = count_ + 1;"
    at = text.rindex(old)
    return text[:at] + old.replace("+ 1", f"+ {number} - {number - 1}") + text[at + len(old):]


def changeInterface(text, number):
    """The bob source or C++ header with a new message (member function) in the last class."""
    isBob = "msg add: " in text
    at = text.rindex("msg add: " if isBob else "int64_t add(")
    start = text.rindex("\n", 0, at) + 1
    body = f"msg extra{number} -> int64 {{ return count + {number}; }}" if isBob else f"int64_t extra{number}() const {{ return count_ + {number}; }}"
    return text[:start] + text[start:at] + body + "\n" + text[start:]


def classesFor(lines):
    return max(1, round(lines / LINES_PER_CLASS))


def writeUnit(directory, lines):
    """One bob program of about `lines` lines, and the same as one header and one source. Answers both line counts."""
    directory.mkdir(parents=True, exist_ok=True)
    shapes = makeShapes(classesFor(lines))
    bob = writeLines(directory / "unit.bob", bobProgram(shapes))
    header, source = cppUnit(shapes)
    return bob, writeLines(directory / "unit.h", header) + writeLines(directory / "unit.cpp", source)


def writeGenerics(directory):
    directory.mkdir(parents=True, exist_ok=True)
    return writeLines(directory / "generics.bob", bobGeneric()), writeLines(directory / "generics.cpp", cppGeneric())
