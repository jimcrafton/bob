"""LLVM IR for each line of bob, against clang's for the same classes, by what the instructions are for
(docs/benchmarks.md "IR for each line"). Both are the IR at -O0, as the front ends hand it to LLVM.

    python tools/bench/irBench.py                       the tables, for 10,000 lines; a few seconds
    python tools/bench/irBench.py --size=1000 --show=rename    also each instruction of Item1's `rename`, with its kind

Needs a release build of bob and Visual Studio's headers. Generated files go to out/compileBench.
"""

import argparse
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.dont_write_bytecode = True

import compileBench  # noqa: E402
import generateSources as sources  # noqa: E402

OWN = "`new`, `copy`, fields, destroying"
OBJECTS = "stack objects: making and destroying"
UNWIND = "cleaning up after an exception"
COUNTS = "retain and release"
OVERFLOW = "overflow checks"
BOUNDS = "bounds checks"
OTHER_CHECKS = "other checks"
TRAPS = "traps"
LENGTHS = "array lengths: nil test and load"
VARIABLES = "variables and parameters"
FIELDS = "fields, elements, strings"
CALLS = "calls and returns"
MATHS = "arithmetic and comparisons"
CONTROL = "branches and phis"
LIBRARY = "library templates"
OTHER = "other"
KINDS = [VARIABLES, FIELDS, CALLS, MATHS, CONTROL, OVERFLOW, TRAPS, BOUNDS, OTHER_CHECKS, LENGTHS, OBJECTS, COUNTS, OWN, UNWIND, LIBRARY, OTHER]

# bobRuntimeTrap's argument (src/runtime): what each trap block is for.
TRAP_KINDS = {"1": OVERFLOW, "8": BOUNDS}

MATH_WORDS = {"add", "sub", "mul", "sdiv", "udiv", "srem", "urem", "shl", "lshr", "ashr", "and", "or", "xor", "fadd", "fsub", "fmul", "fdiv", "frem",
              "fneg", "icmp", "fcmp", "select", "trunc", "zext", "sext", "fptosi", "fptoui", "sitofp", "uitofp", "fpext", "fptrunc", "ptrtoint",
              "inttoptr", "bitcast", "addrspacecast", "freeze"}
CONTROL_WORDS = {"br", "switch", "phi", "unreachable", "indirectbr"}
VALUE = re.compile(r'%(?:"[^"]*"|[-\w$.]+)')
SYMBOL = re.compile(r'@("[^"]*"|[-\w$.?]+)')


class Instruction:
    def __init__(self, text, block):
        self.text = text
        self.block = block
        name, body = re.fullmatch(r'(?:(%(?:"[^"]*"|[-\w$.]+)) = )?(.*)', text, re.S).groups()
        self.name = name
        self.word = re.sub(r"^(tail |musttail |notail )", "", body).split(" ", 1)[0]
        self.uses = [use for use in VALUE.findall(body)]
        called = SYMBOL.search(body) if self.word in ("call", "invoke") else None
        self.callee = called[1].strip('"') if called else ""
        self.kind = None


def functionsOf(text):
    """Each function's name and instructions."""
    for match in re.finditer(r'^define [^\n]*?@("[^"]*"|[-\w$.?]+)\([^\n]*\{\n(.*?)^\}', text, re.M | re.S):
        instructions, block = [], "entry"
        for line in match[2].split("\n"):
            label = re.match(r'("[^"]*"|[-\w$.]+):', line)
            if label:
                block = "%" + label[1]
            elif re.match(r"  \S", line):
                instructions.append(Instruction(line.strip(), block))
            elif line.strip() and instructions:
                instructions[-1].text += " " + line.strip()   # an invoke's or a switch's further lines
        yield match[1].strip('"'), instructions


def pointerOf(instruction):
    """What a load reads or a store writes."""
    pointers = re.findall(r'ptr (%(?:"[^"]*"|[-\w$.]+)|@\S+|null)', instruction.text)
    return pointers[-1].rstrip(",") if pointers else ""


def classify(name, instructions, isBob):
    """Sets each instruction's kind: what it's there for, not what it does."""
    own = re.search(r"\.Item\d+\.(new|copy|fields|inits|destroy)$", name) if isBob else re.match(r"\?\?[01]Item\d+@@", name)
    if own or not (isBob or re.match(r"\?\w+@(Item\d+)?@|main$", name)):
        for each in instructions:
            each.kind = OWN if own else LIBRARY
        return

    users = defaultdict(list)
    blocks = defaultdict(list)
    for each in instructions:
        blocks[each.block].append(each)
        for use in each.uses:
            users[use].append(each)
    slots = {each.name for each in instructions if each.word == "alloca"}
    objects = {each.name for each in instructions if each.word == "alloca" and
               (re.search(r'\.(stack|built)\d*$', each.name) if isBob else re.search(r'alloca %"?(class|struct)\.', each.text))}
    # A variable that points at its stack object: C++ has none.
    objects |= {pointerOf(each) for each in instructions if each.word == "store" and pointerOf(each) in slots and re.match(r"store ptr %\S+\.stack\d*,", each.text)}
    checks = {}
    for label, block in blocks.items():
        trap = next((re.search(r"bobRuntimeTrap\(i32 (\d+)\)", each.text) for each in block if each.callee == "bobRuntimeTrap"), None)
        if trap:
            checks[label] = TRAP_KINDS.get(trap[1], OTHER_CHECKS)
            for each in block:
                each.kind = TRAPS
        elif any(each.word == "cleanuppad" for each in block):
            for each in block:
                each.kind = UNWIND
        elif re.match(r"%(scope\.destroy|stack\.release)\d*$", label):
            for each in block:
                each.kind = OBJECTS
        elif re.match(r"%count\.load\d*$", label):
            for each in block:
                each.kind = LENGTHS
    checked = {each.name for each in instructions if ".with.overflow" in each.callee}
    lengths = {label for label in blocks if re.match(r"%count\.load\d*$", label)}

    for each in instructions:
        if each.kind:
            continue
        targets = re.findall(r'label (%(?:"[^"]*"|[-\w$.]+))', each.text) if each.word == "br" else []
        check = next((checks[target] for target in targets if target in checks), None)
        if check:
            each.kind = check
        elif lengths.intersection(targets) or (each.word == "phi" and lengths.intersection(each.uses)):
            each.kind = LENGTHS
        elif each.word == "extractvalue" and each.uses and each.uses[0] in checked:
            each.kind = OVERFLOW
        elif each.callee in ("bobRetain", "bobRelease"):
            each.kind = COUNTS
        elif each.word == "alloca":
            each.kind = OBJECTS if each.name in objects else VARIABLES
        elif each.word == "load":
            slot = pointerOf(each)
            each.kind = (OBJECTS if slot.endswith(".built") else VARIABLES) if slot in slots else FIELDS
        elif each.word == "store":
            slot = pointerOf(each)
            each.kind = OBJECTS if slot in objects or objects.intersection(each.uses) else VARIABLES if slot in slots else FIELDS
        elif each.word == "getelementptr":
            each.kind = OBJECTS if objects.intersection(each.uses) and re.search(r"\.stack\d*, i64 (8|12)$", each.text) else FIELDS
        elif each.word in ("extractvalue", "insertvalue"):
            each.kind = FIELDS
        elif each.word in ("call", "invoke"):
            made = re.search(r"\.Item\d+\.(fields|inits|destroy)$|^llvm\.memset", each.callee) if isBob else re.match(r"\?\?[01]", each.callee)
            each.kind = OBJECTS if made and (not isBob or objects.intersection(each.uses)) else MATHS if each.callee.startswith("llvm.") else CALLS
        elif each.word == "ret":
            each.kind = CALLS
        elif each.word in CONTROL_WORDS:
            each.kind = CONTROL
        elif each.word in MATH_WORDS:
            each.kind = MATHS
        else:
            each.kind = OTHER

    # What only a check, a retain or an object's test uses is there for it.
    movable = {OVERFLOW: {"icmp"}, BOUNDS: {"icmp"}, OTHER_CHECKS: {"icmp", "and", "or"}, LENGTHS: {"icmp"},
               COUNTS: {"icmp", "select", "extractvalue", "load", "getelementptr"}}
    for each in reversed(instructions):
        kinds = {user.kind for user in users[each.name]} if each.name else set()
        if len(kinds) == 1 and each.word in movable.get(next(iter(kinds)), ()) and pointerOf(each) not in slots:
            each.kind = next(iter(kinds))
    stored = {pointerOf(each) for each in instructions if each.kind == OBJECTS and each.word == "store"}
    for each in instructions:
        if each.word == "getelementptr" and each.name in stored:
            each.kind = OBJECTS
        elif each.word == "br" and any(define.kind == OBJECTS for define in blocks[each.block] if define.word == "load" and define.name in each.uses):
            each.kind = OBJECTS


def memberOf(name):
    """`Item7`'s `add:` and `?add@Item7@@…` are both `add`; the generated functions go together."""
    if match := re.search(r"\.Item\d+\.(new|copy|fields|inits|destroy)$|^\?\?[01]Item\d+@@", name):
        return OWN
    if match := re.search(r"\.Item\d+\.(\w+)|^\?(\w+)@Item\d+@@", name):
        return match[1] or match[2]
    if re.search(r"^bob\.unit\.run\d+$|^\?run\d+@@", name):
        return "`run…`, which makes the objects"
    return "main" if name in ("bobMain", "bob.unit.main:", "main") else LIBRARY


def savingsOf(instructions):
    """What bob's IR has more than once, or needs only in some functions. The patterns are the code generator's block and value names."""
    found = Counter()
    defines = {each.name: each for each in instructions if each.name}
    reasons = [each.text for each in instructions if each.callee == "bobRuntimeTrap"]
    found["one trap block for each reason in a function"] = 2 * (len(reasons) - len(set(reasons)))
    labels = Counter(re.sub(r"\d+$", "", label) for label in {each.block for each in instructions})
    objects = labels["%stack.release"]
    found["no flag for an object that is always built"] = 7 * objects     # alloca, false, true, load, br, false, br
    found["no second destroy at the function's end"] = 4 * objects        # load, br, call, br
    made = [each for each in instructions if each.kind == OBJECTS]
    found["an object's header as one constant"] = 2 * sum(each.callee.startswith("llvm.memset") for each in made)
    found["fields and `init` in one call"] = sum(each.callee.endswith(".inits") for each in made)
    found["no pointer variable beside a stack object"] = 2 * sum(each.text.startswith("store ptr null") for each in made)   # with its alloca
    found["array lengths without the nil test"] = 4 * labels["%count.load"]
    counts = [each for each in instructions if each.kind == COUNTS]
    found["the runtime tells small strings apart"] = sum(each.word in ("extractvalue", "icmp", "select") for each in counts)
    pairs = defaultdict(Counter)
    for each in counts:
        if each.callee:
            value = each.uses[0] if each.uses else ""
            while value in defines and defines[value].word in ("select", "extractvalue"):
                value = defines[value].uses[-1 if defines[value].word == "select" else 0]
            pairs[(each.block, value)][each.callee] += 1
    found["no retain that the same block releases"] = sum(2 * min(calls["bobRetain"], calls["bobRelease"]) for calls in pairs.values())
    found["`self` loaded once"] = max(0, sum(bool(re.match(r"%self\d+ = load ptr, ptr %self\d+,", each.text)) for each in instructions) - 1)
    return found


# ---------------------------------------------------------------------------
# Constants


class Layout:
    """Sizes of LLVM types, as x86-64 has them."""

    def __init__(self, text):
        self.named = dict(re.findall(r"^(%\S+) = type (.*)$", text, re.M))

    def size(self, text):
        size, _, rest = self.read(text.strip())
        return size, rest

    def read(self, text):
        """The size, the alignment and what follows the type."""
        if match := re.match(r"i(\d+)", text):
            size = max(1, (int(match[1]) + 7) // 8)
            return size, min(size, 16), text[match.end():]
        for word, size in (("ptr", 8), ("double", 8), ("float", 4)):
            if text.startswith(word):
                return size, size, text[len(word):]
        if match := re.match(r"\[(\d+) x ", text):
            size, align, rest = self.read(text[match.end():])
            return size * int(match[1]), align, rest.lstrip()[1:]
        if match := re.match(r"%\"[^\"]*\"|%[-\w$.]+", text):
            size, align, _ = self.read(self.named[match[0]])
            return size, align, text[match.end():]
        if match := re.match(r"<?\{", text):
            packed = text[0] == "<"
            offset, most, text = 0, 1, text[match.end():].lstrip()
            while not text.startswith("}"):
                size, align, text = self.read(text)
                align = 1 if packed else align
                offset = (offset + align - 1) // align * align + size
                most = max(most, align)
                text = text.lstrip(" ,")
            return (offset + most - 1) // most * most, most, text[2 if packed else 1:]
        raise compileBench.Failed(f"no size for the type {text[:60]!r}")


CONSTANTS = [
    ("reflection: messages, fields, argument lists", r"^meta\."),
    ("class objects", r"^class\."),
    ("message tables", r"^(methods|itable|vtable|itables|protocols)\."),
    ("selectors", r"^bob\.sel\."),
    ("C++ run-time type information and vtables", r"^\?\?_[R7]"),
    ("strings of the program and names for reflection", r"^bob\.string|^\?\?_C@"),
]


def constantsOf(text):
    layout = Layout(text)
    sizes = Counter()
    for match in re.finditer(r'^@("[^"]*"|[-\w$.?]+) = ([^\n]*?)\b(?:constant|global) ([^\n]*)$', text, re.M):
        if "external" in match[2] or "available_externally" in match[2]:
            continue
        name = match[1].strip('"')
        kind = next((kind for kind, pattern in CONSTANTS if re.search(pattern, name)), "other")
        sizes[kind] += layout.size(match[3])[0]
    return sizes


# ---------------------------------------------------------------------------


def irOf(bench, size):
    folder = bench.work / f"unit{size}"
    bobLines, cppLines = sources.writeUnit(folder, size)
    bob = bench.run([bench.bobc, "-O0", "--dump-llvm", folder / "unit.bob"]).output
    out = folder / "clang.ll"
    flags = [flag for flag in compileBench.CPP_FLAGS if flag != "/c"]
    bench.run([bench.clang, *flags, "/Od", "/clang:-S", "/clang:-emit-llvm", folder / "unit.cpp", f"/clang:-o{out}"])
    return bob, out.read_text(encoding="utf-8"), bobLines, cppLines


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bin", default=compileBench.ROOT / "out/build/x64-release/bin", help="folder with bobc.exe")
    parser.add_argument("--llvm", help="the LLVM that has clang-cl (default: the one bob was built with)")
    parser.add_argument("--work", default=compileBench.ROOT / "out/compileBench", help="where generated files go")
    parser.add_argument("--size", type=int, default=10000, help="lines of bob")
    parser.add_argument("--show", help="print a message of Item1 with each instruction's kind")
    options = parser.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")
    try:
        bench = compileBench.Bench(options)
        bobText, clangText, bobLines, cppLines = irOf(bench, options.size)
        report(options, bobText, clangText, bobLines, cppLines)
    except (compileBench.Failed, OSError) as error:
        print(f"irBench: {error}", file=sys.stderr)
        return 1
    return 0


def report(options, bobText, clangText, bobLines, cppLines):
    kinds, members, functions, savings = {}, {}, {}, Counter()
    for compiler, text in (("bob", bobText), ("clang", clangText)):
        kinds[compiler], members[compiler], functions[compiler] = Counter(), Counter(), Counter()
        for name, instructions in functionsOf(text):
            classify(name, instructions, compiler == "bob")
            kinds[compiler].update(each.kind for each in instructions)
            if compiler == "bob":
                savings.update(savingsOf(instructions))
            members[compiler][memberOf(name)] += len(instructions)
            functions[compiler][memberOf(name)] += 1
            if options.show and re.search(rf"\.Item1\.{options.show}\b|^\?{options.show}@Item1@", name):
                print(f"{compiler}: {name}")
                for each in instructions:
                    print(f"    {each.kind:42} {each.text[:110]}")
        written = len(re.findall(r"^  (?!\s)(?!\]|to label|catch|cleanup$|filter)\S", "\n".join(re.findall(r"^define .*?^\}", text, re.M | re.S)), re.M))
        if written != sum(kinds[compiler].values()):
            raise compileBench.Failed(f"{compiler}: counted {sum(kinds[compiler].values())} instructions of {written}")

    totals = {compiler: sum(found.values()) for compiler, found in kinds.items()}
    more = totals["bob"] - totals["clang"]
    print(f"{bobLines:,} lines of bob, {cppLines:,} of C++\n")
    rows = [[kind, f"{kinds['bob'][kind]:,}", f"{kinds['clang'][kind]:,}", f"{kinds['bob'][kind] / bobLines:.2f}", f"{kinds['clang'][kind] / bobLines:.2f}",
             f"{100 * (kinds['bob'][kind] - kinds['clang'][kind]) / more:+.0f}%"] for kind in KINDS if kinds["bob"][kind] or kinds["clang"][kind]]
    rows.append(["**all**", f"{totals['bob']:,}", f"{totals['clang']:,}", f"{totals['bob'] / bobLines:.2f}", f"{totals['clang'] / bobLines:.2f}", "100%"])
    print(compileBench.table(["instructions for", "bob", "clang", "bob, each bob line", "clang, each bob line", "of the difference"], rows))

    rows = []
    for member in sorted(set(members["bob"]) | set(members["clang"]), key=lambda each: members["clang"][each] - members["bob"][each]):
        bob, clang = members["bob"][member], members["clang"][member]
        count = max(1, functions["bob"][member] if member != OWN else functions["bob"]["add"])
        rows.append([member, f"{bob:,}", f"{clang:,}", f"{bob / count:.0f}", f"{clang / count:.0f}", f"{bob / clang:.2f}x" if clang else ""])
    print(compileBench.table(["function", "bob", "clang", "bob, each", "clang, each", "bob / clang"], rows))

    rows = [[what, f"{count:,}", f"{100 * count / totals['bob']:.1f}%"] for what, count in savings.most_common()]
    left = totals["bob"] - sum(savings.values())
    rows.append(["**all**", f"{sum(savings.values()):,}", f"{100 - 100 * left / totals['bob']:.1f}%"])
    print(compileBench.table(["bob's instructions that could go", "instructions", "of bob's"], rows))
    print(f"Without them bob would have {left / totals['clang']:.2f}x clang's instructions, instead of {totals['bob'] / totals['clang']:.2f}x.\n")

    sizes = {"bob": constantsOf(bobText), "clang": constantsOf(clangText)}
    names = [kind for kind, _ in CONSTANTS] + ["other"]
    rows = [[kind, f"{sizes['bob'][kind] / 1024:.1f}", f"{sizes['clang'][kind] / 1024:.1f}"] for kind in names if sizes["bob"][kind] or sizes["clang"][kind]]
    rows.append(["**all**", *(f"{sum(sizes[compiler].values()) / 1024:.1f}" for compiler in ("bob", "clang"))])
    print(compileBench.table(["constants and tables (KB)", "bob", "clang"], rows))


if __name__ == "__main__":
    sys.exit(main())
