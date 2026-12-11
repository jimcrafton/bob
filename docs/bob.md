# The Book of Bob

A programmer's guide to bob. It explains the language as it is built today, one question at a time, with examples that compile and run. For the exact rules, follow the links: `grammar.md` says what parses, `semantics.md` says what each construct means and costs, and `design.md` says why.

Everything marked **not yet** is designed or proposed but not built. The last appendix collects them.

**Contents**
1. [Introduction](#part-1-introduction)
2. [Getting started](#part-2-getting-started)
3. [Program structure](#part-3-program-structure)
4. [The basics](#part-4-the-basics)
5. [Types](#part-5-types)
6. [Objects and messages](#part-6-objects-and-messages)
7. [Blocks](#part-7-blocks)
8. [Memory](#part-8-memory)
9. [Text](#part-9-text)
10. [Errors and correctness](#part-10-errors-and-correctness)
11. [I/O and the runtime](#part-11-io-and-the-runtime)
12. [Concurrency](#part-12-concurrency)
13. [Compile time and reflection](#part-13-compile-time-and-reflection)
14. [Systems programming](#part-14-systems-programming)
15. [Tools](#part-15-tools)
- [Appendices](#appendices)

---

## Part 1: Introduction

### What is bob?
bob is a statically typed, compiled language whose syntax reads like Smalltalk-80: everything you write is a message sent to something. `3 + 4`, `list add: x` and `window close` are all message sends. The difference from Smalltalk is what happens next. bob's compiler looks at every send and resolves it at compile time when it can, which is nearly always. Adding two integers becomes one machine instruction, a message that nobody overrides becomes a direct call, and only the rest is dispatched through a vtable, a protocol table, or (for reflection) a runtime lookup like Objective-C's `objc_msgSend`.

The compiler is written in C++20 and generates code with LLVM. Programs link against bob's own runtime, not the C runtime.

### Where does bob come from?
- **Smalltalk-80** gives the syntax: unary, binary and keyword messages, blocks, `:=`, and the idea that `true`, `3` and a window all receive messages.
- **Objective-C** gives the runtime dispatch model, `objc_msgSend` with a per-class method cache, which bob keeps for reflection.
- **Swift** gives the memory model: automatic reference counting (ARC) instead of a garbage collector, value types, optionals, extensions, and inferred types.
- **Borland Object Pascal** (Turbo Pascal and Delphi) gives the module system: units with an interface and an implementation, compiled separately. It's also the first place to look when a design question comes up. Pascal is where `<>`, `shl`/`shr`, `and`/`or` as words, `case … of`, subranges and sets of enums come from.
- **scratch-lang**, an earlier experiment by the same author, gave the first grammar and the approach to a runtime without the C runtime.

### What is bob good for?
The design target is: *could you write an operating system kernel and its drivers in it?* So bob has exact C-compatible layouts, volatile memory access, I/O ports, interrupt handlers, a freestanding profile with no OS underneath, and no hidden allocations or dispatch where you can't see them. `tests/programs/boot` has a UEFI bootloader and a small kernel, both in bob, that boot under QEMU and take timer interrupts.

The same language is meant to be pleasant for ordinary programs: real strings, built-in arrays and dictionaries, classes and protocols, blocks, tasks, and a Win32 GUI example. The guiding rule is **Smalltalk elegance where possible, practicality always**. When the elegant form and the practical one disagree, the practical one wins.

### What is bob not trying to be?
- It isn't dynamically typed. Every variable has a static type, usually inferred. There is no `doesNotUnderstand:`-driven programming.
- It has no tracing garbage collector, and no image-based environment like Smalltalk's.
- Not everything is a heap object. An `int32` is 4 bytes in a register; it only *looks* like an object because you can send it messages.
- It isn't finished. It runs on Windows x64 (plus UEFI and freestanding x86-64), and several features are still proposals.

### How fast is bob compared to C++?
Close, and sometimes faster. `docs/benchmarks.md` has pairs of programs that do the same work in bob and C++ (MSVC `/O2`), checked to give the same answer. A few results (bob time divided by C++ time; below 1 means bob is faster):

| Benchmark | bob / C++ |
|---|---|
| 20M `add:` to an array vs `std::vector::push_back` | 1.12 |
| 1M integer keys in a hashtable vs `std::unordered_map` | 0.61 |
| `s := s + "ab"` ×50,000 vs `s += "ab"` | 1.00 |
| 5M small objects in an array vs `unique_ptr` | 0.62 |
| n-body simulation, scalar vs C++ scalar | 0.96 |
| n-body with `real64x2` vectors vs C++ SSE intrinsics | 1.05 |

bob pays for its checks (bounds, overflow, zeroed memory), and its compiler removes the ones it can prove can't fail. Where it's ahead, it's usually the allocator or the hash tables.

---

## Part 2: Getting started

### What do I need installed?
bob builds on Windows x64 (details in `building.md`):

| Tool | For |
|---|---|
| Visual Studio 2026 (MSVC and MASM) | building the compiler, runtime and tests |
| CMake 3.30 or later, Ninja | the build (both come with Visual Studio) |
| LLVM 22.1 or later, a Debug and a Release build | code generation; the presets use 23.1.2 |
| `lld-link` | linking bob programs (from an LLVM install) |

The CMake presets point at `D:/code/LLVM-23.1.2` (Release) and `D:/code/LLVM-23.1.2_debug` (Debug). To use another location, set `BOB_LLVM_ROOT` in a `CMakeUserPresets.json`. A Debug build of bob has to link a Debug LLVM, because MSVC's debug and release runtimes can't be mixed, and LLVM doesn't ship a Debug build, so that one is built from source. GoogleTest is downloaded by CMake.

### How do I build bob?
From a Visual Studio developer prompt:
```
cmake --preset x64-release
cmake --build --preset x64-release
```
Visual Studio can also open the folder directly and use the presets.

### What does the build produce? What is `bobc`?
Everything lands in `out/build/<preset>/bin`. The parts you'll use:

| File | What it is |
|---|---|
| `bobc.exe` | the compiler: bob source in, `.exe`, `.lib`, `.dll` or `.efi` out |
| `bobrt.lib` | the runtime every Windows program links (imports only `kernel32`) |
| `bobrtFreestanding.lib` | the runtime for programs with no OS |
| `bobrt.dll` | the runtime shared by bob DLLs and the programs that use them |
| `bobimport.exe` | turns C headers into a bob module |
| `bobTests.exe` | the test suite |
| `bobBench.exe` | the bob vs C++ benchmarks |

`bobc` finds the runtime next to itself, and links with `lld-link`.

### What does "Hello, world" look like?
```
program hello, 1.0.0
{
    extends hello {
        @[static] msg main: args:array -> int32 {
            Console printLine: "Hello, world";
            return 0;
        }
    }
}
```
Save it as `hello.bob`, then:
```
bobc hello.bob
hello.exe
```

### Where is main?
A program is a `program` unit. Its messages live in an `extends <program name> { … }` block, and the entry point is the class-side message `main:`:
- `@[static] msg main: args:array -> int32`, where `args` is an `array of: string` of the command-line arguments after the program name, already converted to UTF-8;
- or `@[static] msg main -> int32` when you don't need them.

What `main:` returns is the process's exit code. `@[static]` marks a class-side message (there's no object to send it to; it's sent to the program itself), and `-> int32` is the result type. Part 6 covers both.

### How do I build a bob program?
```
bobc prog.bob                  # → prog.exe, unoptimised
bobc -O2 prog.bob -o fast.exe  # optimised
bobc -c prog.bob               # just the object file
```
Building one that uses modules is in Part 3, and `building.md` lists every option.

### How do I run the tests?
`out\build\x64-release\bin\bobTests.exe` runs everything: unit tests, and every program in `tests/programs/run`, each compiled at `-O0` and at `-O2`. Each of those programs states what should happen in a header comment:
```
# expect-exit: 101
# expect-stderr: bob: runtime trap: integer overflow
```
To add one, drop a new `.bob` file in that folder. Inside, programs check what they expect with `check that: condition;` (Part 10). Every program must also finish without leaking memory.

### What platforms does bob run on?
- **Windows x64**: console and GUI programs, static libraries, DLLs.
- **UEFI** (`--profile=uefi`): an EFI application, tested under QEMU.
- **Freestanding x86-64** (`--profile=freestanding`): no OS at all; you supply memory and output (Part 14).

`porting.md` sketches Linux, macOS, Android, and small processors such as ARM Cortex-M and RISC-V. The compiler and runtime are layered so a port replaces one platform layer, but none of those ports exists yet.

---

## Part 3: Program structure

### How is a program structured?
A source file holds one **unit**: a header naming it, its imports, and a body in braces.
```
program inventory, 1.2.0
import geometry, 1.4;
import textkit;
{
    record Item { name: string; count: int32; }
    class Store { … }
    extends inventory {
        @[static] msg main: args:array -> int32 { … }
    }
}
```
The body holds classes, records, enums, type declarations, constants and `extends` blocks, in any order. Declarations can refer to each other regardless of order.

There's one more piece of punctuation to know: `;` ends every statement and declaration, as in Pascal and C. Smalltalk's `.` is used for qualified names and field access instead (`geometry.Point`, `p.x`).

### What is a unit, and what does it have to do with Object Pascal?
There are three kinds of unit, named by the first word:

| Header | Builds | For |
|---|---|---|
| `program name, 1.0.0` | an executable | the application |
| `module name, 1.0.0` | a static library plus an interface file | reusable code |
| `lib name, 1.0.0` | the same as a module; also what `bobc --dll` builds into a DLL | libraries meant to be shipped |

bob's modules work the way Turbo Pascal and Delphi's **units** did. Each one is compiled on its own. Its compiled form carries a description of what it exports, so a unit that imports it never reads its source, and nobody writes a header file by hand. As in Pascal, a module's body is split into two sections:
```
module geometry, 1.4.11
{
    interface {                     # what importers see
        record Point { x: int32; y: int32; }
        extends geometry {
            @[static] msg distanceSquared: a:Point to: b:Point -> int32 {
                dx := a.x - b.x;
                dy := a.y - b.y;
                return dx * dx + dy * dy;
            }
        }
    }
    implementation {               # private to the module
        record Cache { hits: int32; }
    }
}
```
Anything outside an `interface { }` section is private. The interface can't depend on the implementation: an exported class can't have a field of a private type, because importers need to know its layout. A program has no sections, since nothing imports it.

### How do I build and use a module?
```
bobc geometry.bob                     # → geometry.lib and geometry.bobi
bobc app.bob                          # app imports geometry: finds geometry.bobi beside it
bobc app.bob --module-path=libs       # also searches libs\
```
In the importing unit, `import geometry, 1.4;` makes the module's declarations available unqualified: `p := Point x: 1 y: 2;`. A module's own messages are sent to the module by name: `geometry distanceSquared: a to: b`. The program links `geometry.lib` automatically.

The version in an import is a minimum with the same major version: `1.4` accepts 1.4.0 and any later 1.x. Leaving it out accepts any version.

### What is an interface file, and when do importers have to recompile?
`geometry.bobi` is the module's interface, written by the compiler in ordinary bob syntax: the exported declarations without bodies, every inferred type written out, constants as literal values, and facts the compiler needs across the boundary (which messages keep their arguments, which can fail). It plays the role of Delphi's `.dcu`, except it's text you can read, and the code itself is in the `.lib`.

Each interface carries a fingerprint, and records the fingerprints of the interfaces it was compiled against. So:
- If you change only a module's implementation, its fingerprint doesn't change. Rebuild that module and relink; nothing else recompiles.
- If its interface changes, importers built against the old one are stale, and `bobc` says which: `'shapes' was compiled against a different interface of 'geometry'`.

There are no initialization sections: a module never runs code when the program starts. Anything computed up front is a compile-time constant (Part 13).

### What if two modules export the same name?
Your own declarations shadow imported ones. If two imports both declare `Point`, using it unqualified is an error (`sema.ambiguousName`), and you write `geometry.Point`. Pascal silently let the last unit win; bob makes you choose.

### What are namespaces?
A namespace divides a unit's declarations into named groups, so a large module can have both a `net.Socket` and a `files.Socket`:
```
module io, 1.0.0
{
    interface {
        namespace net {
            class Socket { … }
            namespace http {
                class Request { … }      # sees net's names: Socket, unqualified
            }
        }
        namespace files {
            class Socket { … }
        }
    }
}
```
As in C++, names in a namespace are **qualified by default** outside it: `net.Socket` inside `io`, `io.net.Socket` from another unit. To use them unqualified, open them with `use` lines after the imports, much like C++'s `using` or Python's `from … import`:
```
program app, 1.0.0
import io, 1.0;
use io.net;                         # all of net:          Socket
use io.net.http { Request };        # only these names:    Request
use f := io.files;                  # an alias:            f.Socket
{ … }
```
- Code inside a namespace sees its own names, then those of the namespaces around it, then the unit's top level.
- A namespace can be reopened later in the unit (`namespace net { … }` again, or `namespace net.http { … }` by its path), for example once in `interface` and once in `implementation`.
- A namespace belongs to its unit: two modules never share one.
- If two opened namespaces both have a `Socket`, using it unqualified is an error that shows both qualified spellings. Naming the one you want in a `use … { Socket }` list settles it.
- A module's own top-level names stay unqualified after `import`, as before, and a dotted module name qualifies too: `kernel.mm.Page`.
- Reflection's `qualifiedName` includes the path: `"io.net.Socket"`.

### What are attributes (`@[...]`), and which ones will I use most?
An attribute is a note to the compiler, written before what it applies to:
```
@[static] msg main: args:array -> int32 { … }
@[constant] LIMIT := 100;
@[overflow: wrap] { hash := hash * 31 + b; }
```
They attach to units, declarations, statements, statement groups, and parenthesised expressions. When several apply, the innermost wins. Several go in one group, in a canonical order (`@[static, unsafe]`), which `bobc --lint` checks and `--lint=fix` applies.

The ones you'll meet first: `static` (a class-side message), `constant`, `protocol`, `unsafe`, `overflow:`, `weak`, `reflect:`, `extern: "C"`, `async` and `shareable`. Appendix C lists them all.

---

## Part 4: The basics

### What does bob syntax look like if I've never seen Smalltalk?
There are three kinds of message, and once you can read them you can read bob:
```
count := items count;              # unary: a name after the receiver
total := price * 3 + tax;          # binary: an operator between two values
items at: 2 put: "pear";           # keyword: name: argument pairs
```
In C++ those would be `items.count()`, `price * 3 + tax` and `items.atPut(2, "pear")`. A keyword message's name is all its keywords together, so the last one is the message `at:put:`, one message with two arguments.

Some other differences from C-family languages:
- `:=` assigns and `=` compares. Not-equal is `<>`.
- `#` starts a comment to the end of the line; `#{ … }#` is a block comment.
- Logical and bitwise operations are words: `and`, `or`, `xor`, `shl`, `shr`. There's no `&&`, `||`, `&`, `|`, `<<` or `>>`. `not` is a unary message: `done not`.
- Strings use double quotes and characters single quotes: `"text"`, `'x'`.
- Blocks, bob's closures, are written in braces: `{ [x] x * 2 }`.

### How do I read `a foo: 1 bar: 2`?
Unary messages bind tightest, then binary, then keyword:
```
x := a foo: b size + 1 bar: c;
```
reads as `a foo: ((b size) + 1) bar: c`, one send of `foo:bar:` to `a`. One consequence surprises people: `4 + 5 printString` sends `printString` to `5`. Write `(4 + 5) printString`.

Binary operators use ordinary precedence, not Smalltalk's strict left to right, so `2 + 3 * 4` is 14:

| Precedence (high to low) | Operators |
|---|---|
| 5 | `*` `/` `%` `shl` `shr` |
| 4 | `+` `-` |
| 3 | `=` `<>` `<` `<=` `>` `>=` |
| 2 | `and` |
| 1 | `or` `xor` |

`and` and `or` sit below comparisons, so `x > 0 and y > 0` needs no parentheses. A mask test does: `(flags and 0xFF) = 0`. Leave those parentheses out and you get a type error (an integer `and` a bool), not C's silent bug.

Every send has a receiver. Inside a message you send to yourself with `self`: `self check: x`.

### How do I declare variables? What does `:=` mean?
```
count := 0;                # declares count, inferred int32
total: int64;              # declares total, zero
ratio: real64 := 0.5;      # declares with a type and a value
count := count + 1;        # assigns
```
Assigning to a name that doesn't exist yet declares it, with the type of the value. The type is then fixed: `count := "hi"` later is a type error. A few rules keep typos from creating variables:
- the right side can't use the variable it declares, so `cuont := cuont + 1;` is "undeclared `cuont`";
- a name can't be redeclared in the same scope;
- fields, parameters and results always have written types. Only locals are inferred.

Every variable starts with a value: numbers at zero, strings empty, enums at their first member. There's no way to read uninitialised memory.

### What are the primitive types?
| Type | What |
|---|---|
| `bool` | `true`, `false` |
| `int8 int16 int32 int64` | signed integers |
| `uint8 uint16 uint32 uint64` | unsigned; `byte` is `uint8` |
| `intptr`, `uintptr` | pointer-sized (64-bit) |
| `real32 real64` | IEEE floating point |
| `char` | a Unicode scalar value (`'é'`), stored in 32 bits |

A literal takes its type from where it's used: in `x + 1` the `1` is whatever `x` is, and passed to a `uint8` parameter it's a `uint8`. With nothing to go by, integers are `int32` and reals `real64`. A suffix forces a type: `10u8`, `5i64`, `2.0r32`. Integers may be written `1_000_000`, `0x7F` or `0b1010`.

### How can an `int32` receive a message?
It doesn't become an object. `3 max: 7`, `x abs` and `n printString` are messages in the syntax, and the compiler turns each into the instruction or runtime call it stands for: `x + 1` is a single `add`. The value stays 4 bytes in a register. You can even add your own messages to `int32` with an extension (Part 6), and those compile to direct calls.

### What implicit conversions are there?
Only lossless ones:
- an integer to a wider one of the same signedness (`int32` → `int64`);
- an unsigned integer to a strictly wider signed one (`uint8` → `int16`);
- `real32` → `real64`.

Everything else is explicit, with a message that checks it: `asInt32`, `asUInt8`, `asReal64` and so on. A conversion that doesn't fit traps (Part 10). The compiler says what to write:
```
y: int32 := x;     # x is an int64
```
```
error: can't initialize a value of type 'int64' as 'int32'; convert it explicitly with 'asInt32' [sema.typeMismatch]
```
There's no implicit integer-to-real conversion either: `n asReal64 sqrt`.

### How do I write if, while and for when everything is a message?
Control flow is ordinary statements, not messages to blocks. Smalltalk's message forms turned out to be compiler special cases in disguise, and they made `return`, `break` and `continue` awkward.
```
if n > 50 and count = 10 {
    Console printLine: "big";
} else if n = 0 {
    Console printLine: "nothing";
} else {
    Console printLine: "small";
}

while i < 3 {
    i := i + 1;
}

for i in 1 to: 10 {            # 1 to 10 inclusive
    total := total + i;
}

loop {                         # until a break
    i := i - 1;
    if i = 0 {
        break;
    }
}
```
- **Braces are always required**, even around one statement. There are no one-line forms, so there's no dangling `else`.
- Conditions take no parentheses.
- `break` and `continue` apply to the innermost loop.
- `for` also walks arrays, sets, enums, subranges and string views (`for c in name codepoints { … }`).

The Smalltalk-style messages still exist where they're useful, mainly to produce a value:
```
label := (count > 5) ifTrue: { "big" } ifFalse: { "small" };
5 timesRepeat: { v := v + 1; };
1 to: 3 do: { [i] v := v + i; };
```
With literal blocks these compile to the same branches and loops as the statements.

### What is `case`, and why does it sometimes not need an `else`?
`case` is Pascal's: it picks one entry by value.
```
case n of {
    0: { return "none"; }
    (1 to: 9): { return "few"; }
} else {
    return "many";
}
```
Labels are constants, comma-separated lists of them, or parenthesised ranges, and they can't overlap. An integer can never be fully covered, so a `case` over one needs `else`. A `case` over an enum or a subrange can cover every value, and then `else` isn't needed:
```
enum Day { mon; tue; wed; thu; fri; sat; sun; }

msg kindOf: d:Day -> string {
    case d of {
        (Day mon to: Day fri): { return "workday"; }
        Day sat, Day sun: { return "weekend"; }
    }
}
```
If you later add a member to `Day`, this `case` stops compiling (`sema.caseNotExhaustive`, naming what's missing), which is the point of leaving `else` out. A `case` that covers everything and returns from every entry counts as returning, so the message above needs no `return` after it.

### Why can't I assign to a parameter or a loop variable?
They're read-only, so a reader always knows a parameter holds what was passed, and a loop variable what the loop put there:
```
error: 'n' is a parameter and can't be assigned [sema.assignToReadOnly]
```
Copy it into a local if you need to change it.

### What happens on integer overflow?
By default it **traps**: the program stops with a message and exit code 101.
```
bob: runtime trap: integer overflow
```
When wrapping or saturating is what you want, say so, for a whole message, a statement group or one expression:
```
wrapped := @[overflow: wrap] (w + 10u8);          # 250 + 10 → 4
@[overflow: wrap] {
    hash := hash * 31 + b asUInt32;
}
level := volume satAdd: step;                       # saturates, whatever the mode
```
Division by zero always traps, as does a shift by a negative amount or by the width or more. Part 10 lists every trap. The compiler leaves out an overflow check it can prove can't fail, for example `k + 1` where `k` is a `0 to: 10` subrange.

---

## Part 5: Types

### What's the difference between a record and a class?
A **record** is a value, like a C struct. It's laid out exactly as C would lay it out, copying it copies the data, and it holds only plain data (no objects, strings or containers):
```
record Point { x: int32; y: int32; }

p := Point x: 3 y: 4;        # made by naming its fields in order
q := p;                       # a copy
q.x := 10;                    # p.x is still 3
```
A **class** is a reference type with an identity, managed by reference counting (Part 8). It can inherit, have private members and send messages to `self`. Part 6 covers classes. A rule of thumb: if C would use a struct, use a record.

### What are enums?
```
enum Color { red; green; blue; }
enum PciClass : uint8 { storage := 0x01; network := 0x02; display := 0x03; }
```
Members are always qualified (`Color red`), so two enums can both have `red`. An enum is its own type with no conversion to or from integers; `c value` gives the stored number and `Color fromValue: n` gives a `Color?` back. You can loop over one (`for c in Color { … }`), ask `Color count`, and step with `c succ` and `c pred`. `c name` is the member's name as a string, without allocating.

### What are sets of enums?
A set of an enum is a bitmask, like Pascal's sets:
```
enum Perm { read; write; execute; }

perms: set of: Perm := [Perm read, Perm write];
perms add: Perm execute;
canWrite := perms includes: Perm write;
```
`+` is union, `-` difference and `*` intersection. It's stored in the smallest integer that holds every member's bit, and `perms value` gives the raw mask.

### What are subranges, and when are they checked?
A subrange is an integer type with bounds:
```
type Percent := 0 to: 100;
pct: Percent := 40;
pct := pct + 50;            # checked: a value above 100 traps
```
- **Out is free**: a `Percent` is used as its base type. `pct + 50` is ordinary integer arithmetic.
- **In is checked**: a literal out of range is a compile error, and any other value is checked at run time.
- Storage is the smallest integer that fits (here a `uint8`), unless you write one (`type Port : uint16 := 1 to: 65535;`).
- A subrange variable starts at its low bound.

Subranges also index fixed arrays without bounds checks (below), and they tell the compiler ranges it can use to drop other checks.

### What are named types, and how do they differ from an alias?
```
type PhysAddr := uint64;
type VirtAddr := uint64;
@[alias] type Handle := uint64;
```
`PhysAddr` is a **distinct** type: it has `uint64`'s storage and operators, but it only mixes with itself, so passing a `VirtAddr` where a `PhysAddr` belongs is a type error. Literals adopt it (`base + 0x1000` is still a `PhysAddr`), `p value` gives the `uint64`, and `PhysAddr fromValue: n` makes one. `@[alias]` makes just another name for the same type.

### What are optionals, and how do I deal with `nil`?
A value that might be absent has an optional type, written with `?`:
```
maybe: int32? := nil;
next: Link?;                   # nil to start with
```
A non-optional reference is never `nil`, and you can't send messages to an optional. To use the value, test it or unwrap it:
```
n := maybe ifNil: { 7 } ifNotNil: { [v] v };
next ifNotNil: { [link] link visit; };
if next <> nil { … }
```
Any type can be optional. A class optional is a pointer that may be null; any other optional carries a flag next to the value.

### What is flow narrowing?
After a test proves an optional local or parameter isn't nil, the compiler lets you use it as the value:
```
msg sum: list:Link? -> int32 {
    total := 0;
    cursor := list;
    while cursor <> nil {
        total := total + cursor value;     # cursor is a Link here
        cursor := cursor next;             # a Link? again until the next test
    }
    return total;
}
```
`if x = nil { return 0; }` narrows `x` for the rest of the message, and `and`/`or` carry what their left side proved. Fields are never narrowed, because a send could change them, and neither are `@[weak]` variables. `semantics.md` "Flow narrowing" has the full rules.

### What are tagged unions? What are C-style unions and bit-fields for?
**Tagged unions** are enums whose members carry a payload, as in Swift or Rust. Each member carries at most one value; put several in a record.
```
enum Token {
    none;              # declare the "nothing yet" member first: it's the default
    number: int64;
    word: string;
    open;
    close;
}

t := Token number: 42;      # the literal adopts the payload type
u := Token open;
```
A `Token` is a value, like a record. It holds a tag and room for its largest payload; there's no allocation and no class hierarchy. Here's how you get the payload back out:
```
case t of {
    Token number: { [n] total := total + n; }     # n is a read-only copy of the payload
    Token word:   { [w] names add: w; }
    Token none, Token open, Token close: { }
}

if t is: Token open { depth := depth + 1; }
(t word) ifNotNil: { [w] Console printLine: w; }  # each payload member is a query: t word is a string?
```
`case` must cover every member or have an `else`, so adding a member makes every incomplete `case` stop compiling. An entry with several labels can bind only if they all carry the same type.

What a payload enum can do:
- **Payloads** can be anything a local can hold: numbers, strings, records, containers, optionals, objects, blocks and other payload enums. Strings, containers and objects are reference counted as usual. Copying a `Token` retains whatever the live member holds, and dropping it releases it.
- **`=` and `<>`** compare the member and then the payload. They work when every payload can be compared: numbers, `bool`, `char`, enums, strings, optionals of those, objects (by identity) and other such payload enums. There's no `<`.
- **`printString` and interpolation** give the source form: `"\(t)"` is `Token number: 42`, and a string payload prints as `Token word: "hi"`. `t name` is just the member's name (`"number"`).
- **Keys:** if `=` can compare it, it can be a hashtable key, a set element or the argument of `includes:`.
- **Constants:** `@[constant] START := Token word: "begin";` works when every payload is a compile-time value (no objects or blocks).
- **Not ordinal:** members carry no numbers, so there's no `value`, `succ`, `for t in Token` or `set of:` bitmask. `Token count` and `name` still work.
- **No recursion by value:** `enum Expr { num: int64; neg: Expr; }` is rejected (`sema.recursiveEnum`), because the value would have to contain itself. Hold the inner expression in a class or a container instead, as you would in C or Rust.
- **Defaults:** a payload enum without an initializer is its first member with a zero payload. If that payload is an object or a block, which has no zero value, there is no default, so a local needs an initializer and a class field becomes a required constructor argument.

**C-style unions** and **bit-fields** exist to match C layouts, mostly for hardware and C APIs:
```
record Parts { low: uint32; high: int32; }
@[union] record Quad { parts: Parts; whole: int64; }     # Windows' LARGE_INTEGER

record Flags {
    @[bits: 3] ready: uint32;      # bits 0-2
    @[bits: 7] count: uint32;      # bits 3-9
}
```
Every field of a union starts at offset 0, so reading one reinterprets the bytes another wrote. Writing a field is safe; reading one needs `@[unsafe]`. Bit-fields follow MSVC's layout, and writing one changes only its bits.

### What are the built-in containers? Are they values or references?
| Type | Literal and declaration | Notes |
|---|---|---|
| `array` | `[1, 2, 3]`, `a: array of: int32;` | 0-based, bounds-checked |
| fixed array | `array of: Body by: [0 to: 4]` | stored inline; indexed by its range, so no bounds check |
| `dictionary` | `d: dictionary;` | string keys |
| `hashtable` | `h: hashtable keys: int64 values: string;` | integer, enum, `char`, `bool` or string keys |
| `set` | `s: set of: string := ["a"];` | an enum set is a bitmask |

Element types are inferred from a literal or from the first thing stored, so `d: dictionary;` followed by `d at: "one" put: 1;` makes it a dictionary of `int32`. Message parameters spell the type out: `nums:[array of: int32]`.
```
a := [1, 2, 3];
a add: 4;
d: dictionary;
d at: "one" put: 1;
n := d at: "two" ifAbsent: { 0 };     # at: alone answers an int32?
for x in a { … }
```
**Containers are values**, like strings: assigning one gives the other variable its own logical copy.

### What is copy-on-write, and when does a copy actually happen?
Copying a container doesn't copy its elements. The two variables share one buffer until one of them changes it; that one copies first:
```
a := [1, 2, 3];
b := a;            # shares a's buffer: nothing copied
b add: 4;          # b copies, then adds; a is still [1, 2, 3]
```
So passing an array to a message, or returning one, never copies it, and a change is never seen through another variable. An empty container allocates nothing.

A fixed array is different: it's stored inline, like a record, so assigning one copies its elements. A record inside one changes in place, and so does a fixed array inside one:
```
bodies: array of: Body by: [0 to: 4];
(bodies at: 2).mass := 5.0;
grid: array of: [array of: int32 by: [0 to: 2]] by: [0 to: 1];
(grid at: 1) at: 2 put: 7;
```
Two fixed-array types written the same way are the same type. A large one passed to a message, or answered from one, travels by pointer to a copy, so even a 64 KB array is fine. It still lives on the stack, though, so keep one of a megabyte or so in an object field or a heap `array`.

### How do constants work?
```
@[constant] LIMIT := 10;
@[constant] PRIMES := [2, 3, 5, 7, 11];
@[constant] ORIGIN := Point x: 0 y: 0;
@[constant] mask: uint64 := 0xFF;
```
A constant is computed while compiling (it can call your own messages; Part 13) and embedded in the program. An array constant exists once in read-only memory, however many places use it. A constant written as a bare literal (`LIMIT := 10`) has no fixed type: each use takes the type it needs, as the literal itself would. This is what lets a generated binding's `WM_PAINT := 15` compare with a `uint32` and pass as a `uint8`.

There are no mutable global variables. A unit-level declaration without `@[constant]` is an error.

---

## Part 6: Objects and messages

### Does bob support OO programming?
Yes: classes with fields and messages, single inheritance, protocols (interfaces), extensions, and polymorphism. What bob adds is that you can see, and usually avoid, the cost of each send.

### What are messages? Are they Smalltalk's or Objective-C's messages?
Syntactically they're Smalltalk's: a receiver, a selector (the message's name, `at:put:`) and arguments. Semantically they're closer to methods in a statically typed language. The compiler checks every send against the receiver's static type, so sending something a value doesn't understand is a compile error, never a runtime surprise, and then it picks the cheapest way to deliver it. Objective-C's `objc_msgSend` is still there for the one case that needs it, reflection (`perform:`, Part 13).

### How do I declare a class? What are public and private sections?
```
class Rect implements Shape {
    public { w: real64; h: real64; }
    private { label: string; }
    msg init { label := "rect"; }
    msg area -> real64 { return w * h; }
    msg describe -> string { return label + " " + (self sides) printString; }
    private {
        msg sides -> int32 { return 4; }
    }
}
```
- Fields go in `public { }` or `private { }` sections, each written `name: Type`, with an optional initial value (`count: int32 := 1;`).
- Messages are declared with `msg`. The selector comes first, then `-> Type` if there's a result. Parameters are written `name:Type`: `msg moveBy: dx:int32 dy:int32` is the message `moveBy:dy:`. A later parameter can give itself a different name from its keyword: `msg at: i:int64 put: value:int32` has the selector `at:put:` and uses `i` and `value` in its body.
- Messages are public unless they're in a `private { }` section.
- Inside the class, fields are plain names (`w * h`). Outside, a public field is reached through a generated accessor, `r w` and `r w: 5`, which compiles to a plain load or store. Private fields can't be reached from outside at all.
- `@[static] msg …` is a class-side message, sent to the class itself (`Point origin`), with no instance.

### How do I create an object?
There's no `new`. There are two ways:
```
c := Circle radius: 2.0;        # a constructor message: name public fields, in order
r: Rect;                        # declaring a variable makes a default object
```
Every class gets a **constructor message** made from its public fields, including inherited ones. Pass any of them, in declaration order; the rest get their initial values. Private fields can't be passed; set those in `init`. If you declare a `@[static]` message with the same selector, yours is used instead.

Construction happens in this order:
1. Allocate a zeroed object.
2. Store the fields that were passed.
3. Run the other fields' initializers, superclass fields first. A field without one gets its type's default: zero, the first enum member, an empty string or container, nil for an optional, or a default-constructed object for a class field.
4. Run each class's `init`, superclass first.

Construction that can fail, or that returns an existing object, is just a `@[static]` message you write. `x := Point new` is an error that says to use one of the forms above.

### What are required fields, and what does `init` do?
A class field is **required** when the compiler can't make a default for it: its type is a protocol, its class has required fields itself, or it would contain itself (`next: Node`). A constructor must pass every required field, and `x: C;` is an error that shows the constructor to write. Use an optional (`next: Node?`) when there may be nothing to point at.

`msg init { … }` takes no arguments and returns nothing. It runs automatically after the fields are set, and it can set private fields. You never send it yourself.

### How does inheritance work? What does `super` do?
```
class Animal {
    public { name: string; }
    msg sound -> string { return "..."; }
    msg speak -> string { return name + " says " + self sound; }
}
class Dog inherits Animal {
    msg sound -> string { return "woof"; }
}
class Puppy inherits Dog {
    msg sound -> string { return super sound + "!"; }
}

a: Animal := Puppy name: "Rex";
Console printLine: a speak;          # Rex says woof!
```
A subclass inherits fields and messages and may override messages, keeping their exact signature. `super sound` calls the superclass's implementation directly. Every class also gets a generated `copy`: a new object of the same class with the same field values (objects inside are shared, not copied), with `init` run again.

### What are private messages, and who is allowed to send them?
A message in a `private { }` section can only be sent to `self` or `super`, from the class's own code, its subclasses or its extensions in the same unit. Sending one to any other object, even another instance of the same class, is `sema.privateMessage`. A subclass can override a private message, and it's dispatched like any other. Reflection never sees private messages.

### What is a protocol? How is it different from a Java interface or a Swift protocol?
A protocol is a class marked `@[protocol]`: a set of messages a class promises to understand.
```
@[protocol] class Shape {
    msg area -> real64;                                              # required
    msg describe -> string { return "a shape of area \(self area)"; } # default
}
class Circle implements Shape {
    public { radius: real64 := 1.0; }
    msg area -> real64 { return 3.14159 * radius * radius; }
}
```
A message with no body is required; one with a body is a default the class adopts unless it defines its own. A protocol has no fields, can't be instantiated, and can refine another (`@[protocol] class Solid inherits Shape`).

Compared to Java interfaces, protocols are closer to Java 8's interfaces with default methods. Compared to Swift, they're explicit: a class conforms by saying `implements`, or by an extension adding the conformance in the same unit. Protocols also carry contracts and declared failures (Part 10). And they're the only way to extend a class hierarchy across modules (below).

### What are extensions? Can I add messages to `int32` or `string`?
Yes. `extends T { … }` adds messages to an existing type:
```
extends int32 {
    msg squared -> int32 { return self * self; }
}
extends string {
    msg shout -> string { return self + "!"; }
}
record Size { w: int32; h: int32; }
extends Size {
    msg area -> int32 { return w * h; }
    @[static] msg square: side:int32 -> Size { return Size w: side h: side; }
}
```
`5 squared` is then a direct call. You can extend a record, an enum, a distinct type, a primitive, `string`, or a class from an imported module. For a class in the same unit, an extension simply adds to the class (it can also add a conformance: `extends Point implements Describable`).

An extension can't replace something the type already understands (`sema.extensionClash`). That's deliberate: adding a message to `string` can never change what existing code means. Inside a value type's extension, `self` is a copy, so its fields can be read but not assigned.

### When is a message send resolved at compile time, and when at run time?
Every send is checked at compile time. Then the compiler picks one of these, per send:

| Tier | When | Becomes |
|---|---|---|
| 0, intrinsic | a primitive (`x + 1`), a field accessor, a built-in with an inlined form (`ifTrue:`, `do:` with a literal block) | inline instructions |
| 1, static | a record, a class-side message, an extension, `super`, or a message nobody below the receiver's class overrides | a direct call |
| 1v, vtable | a message overridden somewhere below the receiver's static class | one load from the class's vtable, an indirect call |
| 2, protocol | the receiver's static type is a protocol | a load from the class's table for that protocol, an indirect call |
| 3, dynamic | `perform:` through reflection | `bob_msgSend`, a hashed method-cache lookup |

Code you write without reflection never reaches tier 3. In the `Animal` example, `self sound` in `speak` is tier 1v (overridden below `Animal`), `super sound` is tier 1, and `a speak` is tier 1 (`speak` has one implementation).

### What is a closed class hierarchy, and why would I want one?
In bob, a concrete class can only be subclassed **inside its own module**. Another module can use it, extend it with new messages, or implement its protocols, but it can't inherit from it (`sema.closedClass`).

The reason is the table above. For a send to `s area` with `s: Shape` to become a direct call, the compiler has to know every class that could be behind `s`. If any module compiled later could subclass `Shape` and override `area`, it never could. With closed hierarchies, the module that declares a class always knows all its subclasses, so it can make direct calls where there's one implementation and fixed vtables where there are several, and write those facts into its interface for importers. It also avoids C++'s fragile base classes, since nobody outside can depend on a vtable layout.

The cost: you can't subclass a library's concrete base class. You use a protocol plus composition instead, as Go and Rust do. Inheritance is for reuse inside a module; protocols are the extension point between modules.

### How do I see how the compiler dispatched each send?
`bobc --explain-dispatch prog.bob` prints a line for every send, block and allocation, saying how it was compiled and why:
```
objects.bob:27:61: 'sound' -> tier 1v, vtable slot 0 of 'Animal' (overridden below it)
objects.bob:35:44: 'sound' -> tier 1, direct call to 'Dog>>sound' (super)
objects.bob:50:32: 'area' -> tier 2, itable 'Shape' slot 0 (receiver is a protocol)
objects.bob:63:13: 'Puppy' object 'a' -> stack (it doesn't outlive this frame; no reference counting)
objects.bob:68:37: 'squared' -> tier 1, direct call to the extension message 'int32>>squared'
```
It's how to check that a hot loop does what you think, and the reason the design insists every cost be visible.

---

## Part 7: Blocks

### What is a block? Is it a lambda or a closure?
A block is a piece of code in braces that you can pass around and run later: a closure. It can take parameters, written in brackets at the start, and its value is its last expression:
```
square := { [i: int32] i * i };
n := square value: 5;                  # 25
greet := { Console printLine: "hi"; };
greet value;
```
You run a block by sending it `value`, `value:`, `value:value:` and so on, one `value:` per parameter.

### How do I write a block's type?
In braces, the parameter types, then `->` and the result:

| Type | Means |
|---|---|
| `{ int32, int32 -> bool }` | two `int32`s in, a `bool` out |
| `{ int32 }` | an `int32` in, nothing out |
| `{ -> int32 }` | nothing in, an `int32` out |
| `{ }` | neither |

A shape can be named, and blocks match by shape, so any block of that shape is one:
```
type Transform := { int32 -> int32 };
msg adder: n:int32 -> Transform { return { [x] x + n }; }
```
A message parameter can be typed just `block`, and the compiler works out its shape from how the body uses it:
```
msg apply: f:block to: v:int32 -> int32 { return f value: v; }
```
A block literal passed where a type is known gets its parameter types from it, so `self apply: { [x] x * 10 } to: 4` needs no annotation.

### How do blocks capture variables?
By reference. A block sees and changes the variables around it, and the change is visible outside:
```
count := 0;
bump := { count := count + 1; };
bump value;
bump value;          # count is 2
```

### Can I return or store a block? What does "escaping" mean in bob?
Yes. A block can be returned, stored in a field or a container, and passed on:
```
class Button {
    public { onPress: { -> int32 }; }
    msg press -> int32 { return onPress value; }
}
clicks := 0;
b := Button onPress: { clicks := clicks + 1; clicks };

ops: array of: Transform;
ops add: { [x] x + 1 };
ops add: { [x] x * 2 };
```
A block **escapes** when it outlives the message that made it: returned, stored, captured by another escaping block. You don't mark this; the compiler works it out across the whole program:
- A block that doesn't escape keeps its captured variables where they are, on the stack, and allocates nothing.
- A block that escapes becomes a reference-counted heap closure. A variable it can change moves into a small shared box, so the code around it and the block still see the same variable. Read-only captures (parameters, `self`) are copied.

`--explain-dispatch` says which each block became and why:
```
blocks.bob:22:20: block -> compiled to function 'bob.blocks.adder:.block1', captures n (copied) -> heap closure (returned)
```

### What does `return` do inside a block?
It depends on whether the block is inlined.
- **In an inlined block** (`ifTrue:`, `to:do:`, `timesRepeat:` and the others listed below), `return` leaves the message, because the block is the message's own code.
- **In any other block**, `return` leaves the block, the way it leaves a C++ lambda or a Swift closure. That's how you exit early from a loop inside a block:

```
root := { [n: int32]
    for i in 0 to: n {
        if i * i >= n {
            return i;
        }
    }
    n
};
```

`return x;` gives the block's result, so it has to match the block's type. When the type is inferred, as here, the returns and the last expression must agree. A block with no result can still use `return;` to stop early.

Watch for one thing. If you write your own looping message, `tree each: { [n] if n = target { return n; } }` doesn't leave the message that wrote it. It only ends that one call of the block. The compiler catches this when the block has no result: the error says `return` leaves the block, not your message.

Smalltalk's `^` is different. It returns from the method that *created* the block, even if the block runs much later, which means unwinding through whoever called it. bob never unwinds the stack, so it has no equivalent. `break` and `continue` can't leave a block either, but they work in a loop inside one.

### Which messages compile to plain loops and branches?
With literal blocks, these never create a closure:
- `ifTrue:`, `ifFalse:`, `ifTrue:ifFalse:`, `ifFalse:ifTrue:`
- `ifNil:`, `ifNotNil:` and their two-block forms
- `a to: b do: { [i] … }` and `n timesRepeat: { … }`
- `do:` on arrays, sets and string views
- `ifFailed:`, `Tasks run:`, `use:` on locks, and `Clock nanosecondsToRun:`

Inside them `return`, `break` and `continue` work as in the surrounding code.

---

## Part 8: Memory

### How does bob manage memory? Is there a garbage collector?
No garbage collector. Objects are freed the moment the last reference to them goes away, by **automatic reference counting** (ARC), as in Swift. Values (numbers, records, fixed arrays) live where they're declared. Strings and containers are values that share their storage by reference counting (Part 5). Memory is freed deterministically, so an object that holds a file closes it when it's dropped, as C++ RAII would.

### What is ARC, and what does it cost?
Each object has a reference count in its header. The compiler inserts the increments (retain) and decrements (release):
- variables and fields own a reference; parameters and `self` borrow one, so passing an object costs nothing;
- a message's result is owned by the caller;
- assigning releases the old value and retains the new one;
- leaving a message releases its locals.

The counts are atomic, so objects can be shared between tasks safely. The cost is the retain and release calls where references are copied. Much of that never happens, because of the next answer.

### When does an object live on the stack instead of the heap?
When the compiler can prove it doesn't outlive the message that creates it. It isn't returned, stored in a field or container, captured by an escaping block, or passed to a message that keeps it. The analysis covers the whole program, including recursion and modules (their interfaces record what each message keeps). Such an object goes in the stack frame, with **no reference counting at all**: no retains, no releases, no free.
```
objects.bob:65:13: 'Owner' object 'o' -> stack (it doesn't outlive this frame; no reference counting)
```
Objects up to 4 KB qualify. `@[stack] x := C f: …;` makes it a requirement: if the object escapes, it's a compile error at the place it escapes, with the reason. `@[heap]` forces the heap. `obj isOnStack` asks at run time.

### What are weak and unowned references? How do I break a reference cycle?
Reference counting can't free a cycle: a parent that holds its children, each holding the parent, keeps every count above zero. Mark one direction as not owning:
```
class Node {
    public { name: string; children: array of: Node; }
    private { @[weak] parent: Node?; }
    …
}
```
- **`@[weak]`** doesn't keep the object alive, and reads as `nil` once it's gone, so its type must be optional.
- **`@[unowned]`** doesn't keep it alive either, but keeps its non-optional type. Reading it after the object is gone traps. Use it when the other object always outlives this one.

Both go on a field or a variable declaration: `@[weak] me := self;` lets a stored block refer to its owner without a cycle.

### What is the leak report?
When a hosted program ends with objects still allocated, the runtime says so on stderr:
```
bob: leak: 2 object(s), 96 bytes still allocated at exit
```
In bob that almost always means a reference cycle you need to break with `@[weak]`. The test suite requires every program to finish without one.

### What is the tracked allocator?
bob's runtime has its own allocator, not the C runtime's `malloc`. It gives each thread its own heap with no locking, sorts blocks into size classes, returns empty memory to the OS, and counts what's live for the leak report. **Every block is zeroed** before it's handed out. That's a deliberate safety measure, and it's why a new object or container never holds stale data. On a freestanding system the same allocator takes its pages from your `Platform` hooks (Part 14).

### Can I use raw pointers? What are slices?
Yes, inside `@[unsafe]` code:
```
@[unsafe] {
    p: pointer to: uint32 := counter address;
    p contents: 5;
    q := p advancedBy: 1;
}
```
- `pointer to: T` points at one `T` and is never null; `[pointer to: T]?` may be. `volatilePointer to: T` makes every access a volatile load or store, for memory-mapped hardware.
- A pointer can only point at plain data (numbers, records, fixed arrays), never at an object, string or container. So nothing reached through a pointer needs reference counting, and a pointer can't keep an object alive behind ARC's back.
- Making a pointer (`address`, `asPointer`) and using one (`contents`, `p.x`, `advancedBy:`) need an unsafe region. Holding, passing and comparing them don't.
- A pointer to a local can't outlive its frame: returning it or storing it is a compile error (`sema.pointerEscapes`).

A **slice**, `slice of: T`, is a pointer plus a count: a bounds-checked view of memory it doesn't own. Making one (`p slice: n`) is unsafe; using one is not. It's the way to pass a large buffer without copying it.

### How do I control alignment?
`@[align: n]` raises alignment, on a record, a record field or a variable; `@[packed]` removes padding from a record:
```
@[align: 64] record CacheLine { counter: int64; }
@[packed] record Header { tag: uint8; length: uint32; }
@[align: 4096] page: array of: uint8 by: [0 to: 4095];
```
Layouts follow C's rules, and `T meta size` and `T meta alignment` tell you the result. Heap storage is only 16-byte aligned, so a type that needs more can't be a class field or a container element (`sema.alignTooLarge`).

### What is `@[noalloc]`?
**Not yet built.** It's a proposal (`proposals.md` §1): a message marked `@[noalloc]` would be checked, through everything it calls, to never allocate, retain or release. Today the same check already runs, inferred, on interrupt handlers and `Platform` hooks (Part 14).

---

## Part 9: Text

### Does bob support Unicode?
Fully. A `string` is always valid UTF-8, a `char` is one Unicode scalar value, and the runtime segments text into grapheme clusters by Unicode 16.0's rules, passing all of Unicode's own conformance tests.

### How is a string stored?
A `string` is a value, 16 bytes:
- **Up to 15 bytes** are stored inside those 16 bytes. Nothing is allocated or reference counted.
- **Longer strings** point to a reference-counted buffer. Copying shares it, and since no holder ever sees a string change, sharing is safe.
- Literals live in read-only memory and cost nothing to copy or drop.

Strings aren't NUL-terminated and may contain zero bytes. Building one with `+` or interpolation allocates at most once for the whole expression, and `s := s + more` in a loop grows the buffer in place, so it's linear, like C++'s `+=`.

### What's the difference between byte, code point and grapheme views?
"How long is this string?" has three answers, and bob makes you pick:
```
s := "naïve 👍🏽";
s bytes count          # 15: UTF-8 bytes
s codepoints count     # 8: Unicode scalar values (chars)
s graphemes count      # 7: what a reader sees as characters
```

| View | Elements | Indexing |
|---|---|---|
| `s bytes` | `uint8` | `s bytes at: n`, bounds-checked |
| `s codepoints` | `char` | iterate only |
| `s graphemes` | `string`, one cluster each | iterate only |

Each view is the same string, so asking for one copies nothing. Iterate with `for g in s graphemes { … }` or `do:`.

### Why is there no plain `length`?
Because every language that has one picks one of those three answers, and code that assumed another breaks on the first emoji or accented letter. `s length` is an error that tells you the choices:
```
error: a string has no single 'length'; ask a view: 's bytes count', 's codepoints count' or 's graphemes count' [sema.unknownMessage]
```
The same goes for `size`, `count` and integer `at:` on a string.

### What can I do with strings?
- `+` joins two strings: `"n = " + n printString`.
- Interpolation: `"total = \(total), next \(n + 1)"`. Anything `printString` understands can go in `\( )`: numbers, `bool`, `char`, enums, strings.
- `=`, `<` and the other comparisons compare bytes, which for UTF-8 is code point order.
- `startsWith:`, `endsWith:`, `includesSubstring:`, `isEmpty`.
- `"a,b,,c" split: ","` gives `["a", "b", "", "c"]`, and `"|" join: parts` puts them back.

### How do I turn bytes into a string and back?
Only through explicit, checked messages; nothing converts implicitly:
```
raw := s toUtf8;                             # array of: uint8
back := string fromUtf8: raw;                # string?, nil if not valid UTF-8
fixed := string fromUtf8Lossy: raw;          # each bad byte becomes U+FFFD
```
For C strings there are `string fromCString:` and `fromUtf16:` (Part 14). Since a `string` is always valid UTF-8, code that takes one never has to check it again.

### How do I format numbers into strings?
`x printString` works on numbers, `bool`, `char`, enums (the member's name) and strings, and interpolation uses it. Reals print up to 15 significant digits. **Not yet:** format specifiers (width, precision, hex).

---

## Part 10: Errors and correctness

### How does bob handle errors? Are there exceptions?
No exceptions, and nothing ever unwinds the stack. A message that can fail says so with `fail`, and the caller must handle it:
```
msg digit: c:char -> int32 {
    if c < '0' or c > '9' {
        fail c;                                  # this message fails with a char
    }
    return (c value - '0' value) asInt32;
}
```
There's no declaration: the compiler sees the `fail` and knows `digit:` can fail with a `char`. A send to it that doesn't handle the failure is a compile error, with the two ways to fix it:
```
error: 'pop' can fail with 'StackError', and nothing handles it: add 'ifFailed: { [e] … }' to the send, or an 'error { [e] … }' section to 'main:' (it can pass the failure on with 'fail e') [sema.unhandledFailure]
```
**Handle it at the send**, with a value to use instead, or by leaving:
```
n := self digit: c ifFailed: { [bad] 0 };
v := self digit: c ifFailed: { return -1; };
```
**Or handle every failure of a message in its `error` section**, which stands in for the rest of the body:
```
msg parse: s:string -> int32 {
    n := 0;
    for c in s codepoints {
        n := n * 10 + (self digit: c);
    }
    return n;
    error { [bad] Console error: "not a digit: \(bad)\n"; return -1; }
}
```
The section returns a result, or passes the failure on with `fail e`. A message fails with one type: an enum, a record, a string, an object and so on. An enum is the usual choice, since it allocates nothing. Under the hood a failing message returns a flag and the error through a hidden slot, so a failure costs about as much as a return.

`File` operations fail this way too (Part 11). Protocol messages that may fail declare it, `@[fails: SinkError] msg take: …`, because their implementations may not exist yet. An `@[async]` message's failure waits in its task until you `wait` (Part 12).

Because nothing unwinds, a failure never jumps over code, and kernels, drivers and C callbacks can use the same mechanism. The flip side is that bob frames can't be unwound by someone else's exceptions either (Part 14, C functions).

### What is an error-return trace?
At `-O0` (or with `--error-traces=on`), the runtime records where a failure started and each place it passed through. A handler can print it:
```
v := parser term: 0 ifFailed: { [e]
    Console writeTrace;
    -1
};
```
```
bob: error trace, oldest first:
  traces.bob:9:24 in 'Lexer next:': fails
  traces.bob:17:20 in 'Parser term:': caught
  traces.bob:18:25 in 'Parser term:': passes it on
  traces.bob:25:18 in 'traces main:': caught
```
`Console trace` gives the same steps as an array. Traces cost nothing on the success path, and they're off at `-O1` and above unless you ask.

### What are contracts (pre and post)?
A message can state what must be true when it starts and when it returns:
```
class Stack {
    private { items: array of: int32; }
    msg push: v:int32 -> int32 {
        pre { before := items count; check that: v >= 0; }
        items add: v;
        return items count asInt32;
        post { [result] check that: items count = before + 1 because: "push adds one item"; }
    }
}
```
- `pre { }` runs on entry and `post { [result] }` on every normal return. Locals declared in `pre` are visible in `post`, which is how you compare against the old state.
- A false check traps with the condition's text and where it is:
  ```
  bob: precondition failed in 'Stack push:': v >= 0 (stack.bob:6:42)
  ```
- They must not change anything, since they can be switched off: `@[contracts: off]` on a message, class or unit, or `bobc --contracts=off`.
- Contracts on a protocol message apply to every implementation.

A **guard** turns a precondition into a failure instead of a trap, for checks that callers are expected to handle. Guards are always on:
```
msg pop -> int32 {
    pre { check that: items isEmpty not; error { fail StackError empty; } }
    return items removeLast;
}
```
The guard's `[e]` is a built-in `ContractFailure` record (`part`, `text`, `line`, `column`), so `error { [e] fail e; }` passes the failed check itself to the caller. It works across modules like any other error type.

`check that: cond because: "…"` also works in ordinary code, as an assertion.

### What is a trap, and what happens when one fires?
A trap is a bug the program can't continue past: overflow, a bad index, a failed check. It isn't a failure (`ifFailed:` doesn't catch it). A hosted program prints the reason to stderr and exits with code 101:
```
bob: runtime trap: index out of range
```
The traps are: integer overflow, division by zero, a conversion or subrange value out of range, a shift amount out of range, an index out of range, no next or previous enum member, an invalid pointer, a failed contract or check, reading a destroyed unowned reference, and misuse of locks and tasks (Part 12). On a freestanding system a trap goes to your `Platform` hooks (Part 14). The compiler removes checks it can prove can't fail, and `--explain-dispatch` shows what's left.

---

## Part 11: I/O and the runtime

### How do I print to the console and read input?
```
Console printLine: "n = \(n)";       # stdout, with a newline
Console print: "no newline";
Console error: "to stderr\n";
line := Console readLine;            # string?, nil at the end of input
```
Output is UTF-8. A Windows console's input is converted from UTF-16, and invalid bytes become U+FFFD.

### How do I read from and write to disk?
`File` operations can fail, and they fail the ordinary way (Part 10) with an `IoError`: `notFound`, `accessDenied`, `alreadyExists`, `invalidUtf8`, `closed` or `other`. So each one is handled at the send or in an `error` section:
```
File write: "first line\n" to: path ifFailed: { [e] return 1; };
log := File open: path mode: FileMode append ifFailed: { [e] return 2; };
log write: "second line\n" ifFailed: { };
log close;
text := File readText: path ifFailed: { [e] return 3; };

msg lengthOf: path:string -> int64 {
    text := File readText: path;
    return text codepoints count;
    error { [e] return (e = IoError notFound) ifTrue: { 0 } ifFalse: { -1 }; }
}
```

| Send | Answers |
|---|---|
| `File readText: path` | the whole file as a `string`; fails with `invalidUtf8` if it isn't text |
| `File readBytes: path` | the whole file as an `array of: uint8` |
| `File write: bytes to: path` | creates or truncates |
| `File open: path mode: m` | a `File`; modes `read`, `write`, `append`, `readWrite` |
| `f readInto: buffer` | bytes read into a fixed `uint8` array or a slice, 0 at the end |
| `f write: bytes`, `f seek: offset`, `f size` | |
| `f isOpen`, `f close` | can't fail |

"Bytes" is a `string`, a `uint8` array, a fixed array or a slice. A `File` is an object, and it closes itself when the last reference goes, so you rarely need `close`.

### How do I get the time, or measure how long something took? What is a `Duration`?
```
start := Clock nanoseconds;              # monotonic, for measuring
now := Clock wallNanoseconds;            # since 1970-01-01 UTC
spent := Clock nanosecondsToRun: { self work; };
```
A `Duration` is a distinct `int64` of nanoseconds, made by naming a unit: `5 milliseconds`, `2 seconds`, `500 microseconds`. Being distinct, it doesn't mix with plain numbers, so `t wait: 5` is an error that asks for a unit. `d asNanoseconds` gets the number back.

### What is in the bob runtime, and why doesn't it use the C runtime?
The runtime (`src/runtime`) is bob's own: reference counting, the allocator, strings and Unicode, containers, the dispatch and reflection tables, tasks and locks, console, files and clock, traps and the leak report. It's written in C++ without exceptions, RTTI or the standard library, and links with no C runtime at all. A Windows program imports only `kernel32`, and only the functions listed in one reviewable file, `kernel32.def`.

There are three reasons. Programs are small and start fast (an empty program runs in about 2 ms). Every dependency on the OS is in one thin platform layer, which is what makes freestanding programs and ports possible. And the same core runs inside the compiler, so compile-time code behaves exactly as it will at run time.

---

## Part 12: Concurrency

### Does bob support threads?
Yes, through **tasks**: a block started on a pool of threads, whose result you collect later. bob doesn't hand you raw threads; it hands you tasks plus a few safe ways to share data, and checks at compile time that nothing unsafe crosses between them.

### What is a `Task`? What do `start` and `wait` do?
```
t := { self sumTo: 1000 } start;            # Task of: int64, already running
total := t wait;                             # blocks until it's done
```
`start` runs the block on the default pool (one worker per processor) and answers a `Task of: R`, where `R` is the block's result. `wait` blocks until it's done and answers the result. A task is a value: keep it in a variable, a field or an array of tasks, and wait on it as often as you like. `startOnNewThread` gives a long or blocking task a thread of its own.

When a block starts, it **copies** what it captures. It can't assign a captured variable (`sema.startedBlockAssigns`), and later changes by the starting code don't reach it, so a task never shares a mutable variable with its parent by accident.

### Why is there no `async`/`await`?
Because it splits a language in two: an `async` function can only be awaited from another `async` function, so it spreads through a codebase (this is called function colouring). In bob, `wait` is an ordinary send that blocks the task calling it. When a pool worker blocks in `wait`, the pool starts another worker, so blocking doesn't starve it. Any message can start tasks and wait on them, and nothing changes in its callers.

### How do timeouts work?
```
maybe := t wait: 500 milliseconds;                    # int64?, nil if not done yet
total := t wait: 2 seconds ifTimedOut: { 0 };         # or a stand-in value
done := t isDone;                                     # never blocks
```
A timeout stops the waiting, not the task.

### What is structured concurrency (`Tasks run:`)?
`Tasks run:` starts a group of tasks and doesn't let the code continue until all of them have finished:
```
total := Tasks run: { [group]
    a := group start: { self sumTo: 100 };
    b := group start: { self sumTo: 200 };
    a wait + b wait
};
```
Every way out of the block waits first: its end, a `return` from the message, `break` or `continue`. So a task started in a group can't be left running by accident. The group parameter is only usable directly inside its block. `Tasks run: { … } on: pool` starts them on a particular pool.

### What does `@[async]` on a message do?
Sending an `@[async]` message starts its body as a task and answers the `Task` at once:
```
@[static, async] msg slowSquare: n:int64 -> int64 { return n * n; }

sq := self slowSquare: 12;                          # Task of: int64
v := sq wait: 2 seconds ifTimedOut: { 0 };
```
It's allowed on program messages, class-side messages and value-type extensions, and on instance messages of `@[shareable]` classes, where `self` is safe to share. The arguments are copied when the task starts.

**An `@[async]` message can fail.** The task keeps the failure, and waiting for it is what fails:
```
@[static, async] msg load: path:string -> Config { … fail ConfigError missing; … }

t := self load: "app.cfg";                          # Task of: Config fails: ConfigError
c := t wait ifFailed: { [e] Config defaults };
d := t wait: 2 seconds ifFailed: { nil };          # Config?: nil if it failed or is still running
```
- `wait`, `wait:` and `wait:ifTimedOut:` fail with the message's error, and you handle them like any failing send: `ifFailed:`, or the message's `error` section. `isDone` doesn't fail.
- Every wait gets the error, so waiting twice is fine.
- The type is written `Task of: R fails: E` (`Task fails: E` with no result) for a field or a parameter. It doesn't mix with a plain `Task of: R`, so the failure can't be lost by storing the task.
- Starting one and throwing the task away, `self load: p;` as a statement, is a compile error (`sema.droppedFailure`), since nothing could see the failure. A task you keep but never wait on drops its error, as in C++, Swift and Delphi.
- The error crosses threads, so it must be shareable, like the result.
- Swift is the closest relative: `Task<Success, Failure>` and `try await task.value`. bob infers the failure instead of `throws`, and checks the exact type.

### What is a `@[shareable]` class? Is it an actor?
It's close to one. A shareable object can be used from many tasks, and its messages run **one at a time**:
```
@[shareable] class Account {
    public { balance: int64; }
    msg deposit: n:int64 { balance := balance + n; }
}

acct := Account balance: 0;
Tasks run: { [group]
    for i in 1 to: 8 {
        group start: { acct deposit: 10; };
    }
};
```
A send from outside waits for the object's turn and then runs on the caller's own thread. Unlike most actor systems, a plain send is synchronous and answers a result; an `@[async]` message queues the work and answers a `Task`. Inside, sends to `self` and plain field access take no turn. A send that comes back into an object from the thread already inside it (A → B → A) would deadlock, so it traps (`shareableReentry`) and names both messages.

### How does bob prevent data races? What counts as "shareable"?
Everything that crosses between tasks is checked at compile time: what a started block captures and answers, the arguments and results of `@[async]` messages, and the public interface of shareable classes. Each must be **shareable**:
- numbers, `bool`, `char`, enums, strings, containers, records and optionals of these (they're values: each task gets its own);
- `Task`, `TaskPool` and `Semaphore`;
- `@[shareable]` objects, and objects whose every field is `@[atomic]` or `@[mutex]`.

Ordinary objects, blocks and pointers aren't. The error says which part of a value isn't, and why:
```
error: … its field 'cache' can't be shared: … [sema.notShareable]
```
There are no mutable globals, so nothing else can reach two tasks at once. Code inside `@[unsafe]` is outside the check.

### What about mutexes and condition variables?
They're fields, so data and its lock can't be separated:
```
class Stats {
    public { @[atomic] hits: int64; }
    private { @[mutex] words: dictionary of: int64; }
    msg hit -> int64 { return hits add: 1; }
    msg note: w:string {
        words use: { [t] t at: w put: (t at: w ifAbsent: { 0 }) + 1; };
    }
}
```
- **`@[atomic]`** holds an integer, `bool`, enum or pointer. Every read and write is atomic. Updates go through `add:`, `subtract:`, `exchange:` and `compare:swap:`. Writing `hits := hits + 1` is an error, because it's two steps.
- **`@[mutex]`** holds any shareable value, and can only be reached inside `use: { [v] … }`, which holds the lock while the block runs and unlocks on every way out. You can't forget to lock it, or keep a reference past the unlock.
- **`waitUntil: { [v] condition } then: { [v] … }`** on a mutex field is the condition variable: it waits, without holding the lock, until the condition is true, then runs the second block with the lock held.
- **`Semaphore count: n`** limits how many tasks do something at once: `gate use: { … }`, or `acquire` and `release`.
- **`@[spinLock]`** is for freestanding kernels: it turns interrupts off while held, so an interrupt handler can share data with ordinary code (Part 14).

A class whose every field is `@[atomic]` or `@[mutex]` is shareable without `@[shareable]`, and its messages run concurrently.

### What are task pools, and when do I need `startOnNewThread`?
The default pool suits computation. For blocking work (disk, network) or to limit how many tasks run at once, make a pool:
```
io := TaskPool threads: 4;
t := io start: { self fetch: url };
```
A pool with one thread runs its tasks one at a time, in order. Unlike the default pool, its workers aren't replaced when they block, so the limit holds. `startOnNewThread` is for a long-running task that shouldn't hold a pool worker at all.

### How can I deadlock, and how do I avoid it?
Some deadlocks are caught at compile time, most of the rest trap at run time with both parties named, and a few can still happen:
- waiting on your own queue (`self later wait` inside a shareable object) is a compile error where it's visible, a trap otherwise;
- re-entering a shareable object, or a mutex you already hold, traps (`shareableReentry`, `lockReentry`);
- an untimed `wait` on a one-thread pool for a task queued on that same pool traps (`waitOnOwnPool`);
- `waitUntil:` or `acquire` with no other task running to change things traps (`waitAlone`).

What can still deadlock is two objects or locks taken in opposite orders by two tasks, or tasks on a small `TaskPool` waiting for tasks queued behind them. The usual rules apply: take locks in a fixed order, keep `use:` blocks short, and don't wait on tasks queued on your own pool.

---

## Part 13: Compile time and reflection

### Can I run code at compile time?
Yes, and it's ordinary bob. The compiler compiles it with the same code generator and runs it in a JIT inside the compiler, against the same runtime:
```
extends meta {
    @[static] msg squaresUpTo: n:int32 -> array of: int32 {
        out: array of: int32;
        for i in 0 to: n {
            out add: i * i;
        }
        return out;
    }
}

@[constant] SQUARES := meta squaresUpTo: 15;     # computed once, while compiling

@[compiletime] {
    if Header meta size <> 8 {
        compiler error: "Header must be 8 bytes";
    }
}
```
- A **constant** can be any expression, including your own messages; the result is embedded in the program.
- **`@[compiletime] (expr)`** inside a message computes `expr` while compiling: `built := @[compiletime] (Clock wallNanoseconds);`.
- **`@[compiletime] { … }`** runs and leaves nothing behind, for checks like layout asserts. `compiler error:`, `warning:` and `note:` report through the compiler.
- **`@[compiletime] msg`** exists only for compile-time code.

Compile-time code can't see the variables of the message it's written in (they don't exist yet), can't call C functions, and gets 20 seconds. A trap or timeout in it is a compile error naming the constant.

### What is `meta`?
`meta` asks the compiler about a value's or type's static type. It never evaluates its receiver, and works in ordinary code as well as compile-time code:

| Query | Answer |
|---|---|
| `x meta size`, `x meta alignment` | bytes, as laid out on the target |
| `x meta typeName` | `"array of: int32"`, `"{ int32 -> bool }"` … |
| `T meta count` | members of an enum, elements of a fixed array, fields of a record |
| `Color meta members` | `array of: Color` |
| `T meta fields` | `array of: FieldMeta` (`name`, `typeName`, `offset`, `size`) |
```
for f in Header meta fields {
    Console printLine: "\(f name) at \(f offset), \(f size) bytes";
}
```
**Not yet:** generating code from `meta` (unrolling a loop over fields into code, or making new messages or classes), `compiler target` and `compiler readFile:`.

### Does bob have run-time reflection? What are the security levels?
Yes, gated by four levels, each adding to the one before:

| Level | What the binary contains | What you can do |
|---|---|---|
| `none` | only what dispatch needs | `obj class`, compare classes |
| `identity` | class names, superclasses, selectors | `name`, `superclass`, `isKindOf:`, `respondsTo:` |
| `introspect` (default) | public fields and messages with types and offsets, protocols | `fields`, `messages`, `protocols`, read public fields |
| `invoke` | the means to call messages by name | `perform:`, write fields, `new`, `Class named:` |

What a level doesn't need isn't in the binary at all, which matters for size and for attack surface. Set it per class (`@[reflect: invoke] class Rect`), per unit, or cap a whole build (`bobc --reflect-max=none` for firmware). Private members never appear at any level.
```
c := box class;
c name                                     # "Rect"
c qualifiedName                            # "meta.Rect"
c respondsTo: "area"                       # true
for m in c messages { … }                  # selector, argument types, result type
w: int32 := c get: "w" of: box;            # the result type comes from context
```

### What is a `Reflector`, and why do I need one to call `perform:`?
Reading through reflection is harmless; acting through it (`perform:`, `set:of:to:`, `new`, `Class named:`) can do anything. Those four only compile in a program whose `main:` declares a `Reflector` parameter:
```
@[static] msg main: args:array reflector: r:Reflector -> int32 {
    c set: "w" of: box to: 5i32;
    n: int32 := c perform: "scale:" on: box with: 2i32;
    (Class named: "Rect") ifNotNil: { [k]
        made: Rect := k new;
    };
    return 0;
}
```
The parameter carries nothing at run time; declaring it is the permission. A module that uses these operations says so in its interface, so a program can see what a library would do before importing it. Argument and result types are checked against the message's signature, at compile time when the class and selector are literal, at run time (a trap) otherwise.

---

## Part 14: Systems programming

### Can I really write an operating system in bob?
A small one exists: `tests/programs/boot` holds a UEFI bootloader and a kernel, both in bob (`boot.md`). The loader reads the kernel from disk, relocates it, leaves the firmware and jumps to it. The kernel loads a plugin from a bob DLL, builds its own interrupt table, starts the APIC timer and handles real interrupts in bob, then reports over the serial port. The test suite boots it under QEMU. It's a sketch, not an OS, but every piece is the language's own: no C, and no assembly outside what the compiler generates.

### What is a freestanding program?
A program with no OS underneath. `bobc --profile=freestanding --entry=kernelStart kernel.bob` builds one, and `--profile=uefi` builds an EFI application. Most of the language still works (ARC, strings, containers, classes, dispatch), and the program supplies what the OS would through four optional hooks:
```
extends Platform {
    @[unsafe] msg allocatePages: count:uint64 -> [pointer to: uint8]? { … }
    msg freePages: pages:[pointer to: uint8] count:uint64 { … }
    msg write: bytes:[slice of: uint8] stream:int32 { … }
    msg halt: reason:int32 { … }
}
```
The runtime's allocator asks `allocatePages:` for memory, console output and trap reports go to `write:stream:`, and a trap ends in `halt:`. Leave out `allocatePages:` and any allocation traps. Code that never allocates pulls in no heap at all, and a freestanding program that doesn't allocate is under 1 KB. The compiler checks that the hooks, and everything they call, never allocate or reference count, since the runtime calls them from inside its allocator. There are no threads and no `File` in a freestanding program.

### Can a kernel load bob DLLs?
Yes. A kernel has no file system, so it gets the DLL file into memory some other way (the test kernel's boot loader reads it from disk) and hands the bytes to `Library loadImage:`:
```
bytes: pointer to: uint8 := module.base asPointer;
library := Library loadImage: (bytes slice: module.size asInt64) ifFailed: { [e] return 7; };
for c in library classesImplementing: Plugin {
    plugin: Plugin := c new;
    …
}
```
The DLL is an ordinary `bobc --dll=bob` file, the same file a Windows program loads with `Library load:`. The kernel's runtime maps it, relocates it, and fills in its imports from the runtime functions the kernel carries, so the kernel and its DLLs share one heap and one class registry. A DLL may import another bob DLL that was loaded before it. The DLL's console output goes to the kernel's `write:` hook.

### How do I call C functions? How do I pass a C function pointer?
Declare the C function as a message without a body:
```
@[links: "user32"] program io, 1.0.0
{
    extends io {
        @[extern: "C"] msg GetSystemMetrics: index:int32 -> int32;
        …
        width := @[unsafe] (self GetSystemMetrics: 0);
    }
}
```
- The first keyword is the C name; `@[symbol: "X"]` gives another.
- Calls need an unsafe region: bob can't check what C does.
- Parameters must be C types: numbers, `bool`, enums, records, pointers, C function pointers and opaque handles. A `string` argument is converted to a NUL-terminated copy for the call (UTF-16 with `@[extern: "C", strings: utf16]`).
- `@[links: "user32"]` names the import libraries to link. `bobc app.bob user32.def` makes one from a `.def` file.
- With a body, the same declaration exports a bob message to C under that name.
- **C and C++ code must not throw through bob.** bob never unwinds, so its frames have no landing pads. A C++ exception, a Windows SEH exception or a `longjmp` that passes up through them skips their cleanup: references leak, and a `@[mutex]` lock or a shareable object's turn stays held. Catch exceptions on the C side before returning to bob, as you would for C. COM is fine: it returns HRESULTs.

A C function pointer is `cFunction { int32 -> int32 }`. A block literal can be one if it captures nothing; the compiler wraps it in a C-ABI thunk. This is how the Win32 example writes its window procedure in bob.

Opaque handles, `type HWND := opaque;`, are one-word values C hands out and bob only passes back. Each is its own type, so passing an `HDC` where an `HWND` belongs is a type error.

### How do I import a C header?
`bobimport` reads C headers with libclang and writes a bob module of just what you ask for (`bobimport.md`):
```
module win32, 1.0.0
header windows.h
define UNICODE
library user32
function CreateWindowExW
function DefWindowProcW
constant WM_*
```
`bobimport win32.bobimport` writes `win32.bob` (records, constants, typed handles, one class per DLL) and a `.def` file per DLL. `bobc win32.bob` compiles it, and any program that imports `win32` links what it needs.

### How do I write a Windows GUI program or use a DLL?
`examples/win32/hello.bob` opens a window, paints text and runs a message loop, built from a generated `win32` module and compiled with `bobc --subsystem=windows hello.bob`.

bob builds two kinds of DLL:
- **`bobc --dll mathlib.bob`**: a DLL with C exports, plus an import library and a generated C header with the types laid out as bob lays them out. For use from C or C++.
- **`bobc --dll=bob api.bob`**: a DLL for other bob code, with full objects, strings, protocols and blocks across the boundary. It shares one runtime (`bobrt.dll`) with the program. A program can import it like a module, or load it at run time as a plugin:
  ```
  plugin := Library load: "doubler.dll" ifFailed: { [e] return 1; };
  for c in plugin classesImplementing: Plugin {
      p: Plugin := c new;
      …
  }
  ```
  A freestanding kernel can load the same DLL file too (Part 14). A static module that both the DLL and the program import is linked into each, but its classes still count as one: `=`, `isKindOf:` and `Class named:` match the two copies by name and interface.

### How do I use I/O ports, processor instructions and inline assembly?
Ports are typed values, and instructions are messages to `Cpu`:
```
record Uart { data: port of: uint8; lineStatus: port of: uint8; }

com1 := @[unsafe] (self uartAt: 0x3F8);
@[unsafe] {
    com1.data contents: 65;                 # out
    status := com1.lineStatus contents;     # in
    Cpu disableInterrupts;
    Cpu loadIdt: base limit: 4095;
}
vendor := Cpu cpuid: 0;                     # user-mode instructions need no unsafe
t0 := Cpu timestamp;
```
`Cpu` covers `cli`/`sti`/`hlt`/`pause`, `rdtsc`, the control registers, MSRs, `invlpg`, `lgdt`/`lidt` and `cpuid`. Each compiles to exactly one instruction that the optimiser won't drop, merge or move memory accesses across. There's no free-form inline assembly; for anything else, assemble a `.obj` with `ml64` and pass it to `bobc` (`bobc kernel.bob switch.obj`), then declare its functions with `@[extern: "C"]`.

### How do I write an interrupt handler?
Mark a message `@[interrupt]`, and bind it to the object it serves:
```
class Timer {
    private {
        @[atomic] ticks: uint64 := 0;
        @[spinLock] last: Ticks;
    }
    @[interrupt, unsafe] msg fire: frame:[pointer to: InterruptFrame] {
        ticks add: 1;
        last use: { [t] t.count := t.count + 1; };
        self report;                            # deferred: runs later, outside the interrupt
        Apic endOfInterrupt;
    }
    @[deferred] msg report { … }               # may allocate and print
}

Idt at: idt vector: 32 handler: (timer interruptEntry: "fire");
```
`timer interruptEntry: "fire"` binds the object and answers the address of a stub that saves registers, calls the handler with `self` and the CPU's frame, and returns with `iretq`. Fault vectors that push an error code take `errorCode:uint64` too.

The compiler checks the handler, and everything it calls, for what an interrupt can't safely do: allocate, reference count, dispatch through a vtable, or touch a plain field the interrupted code may be halfway through changing. It may use `self`, `@[atomic]` fields and `@[spinLock]` fields. Work that needs more is queued with a `@[deferred]` message, which allocates nothing to queue and runs later from `Interrupts runDeferred`, with interrupts on.

### How does the bob bootloader boot a bob kernel?
`boot.md` walks through it. In short: OVMF firmware starts `bootLoader.bob` (an EFI application), which reads `kernel.efi` from the boot disk, lays its sections out in memory, applies relocations, reserves the kernel's heap, takes the memory map, exits boot services and calls the kernel's entry with a `BootInfo` record. It also reads two bob DLLs for the kernel. The kernel (`--profile=freestanding`) serves its heap from that memory through its `Platform` hooks, loads the DLLs and runs their plugin, sets up interrupts, and runs.

### How do I port bob to a new platform or CPU?
`porting.md` is the guide. The runtime is layered: a portable core, a platform layer (memory, output, threads, files, clock, entry point) behind one header, and a little assembly per CPU and calling convention. A new OS implements the platform layer. The compiler side assumes Windows x64 in a known list of places (the target triple, the C ABI, COFF sections, the linker), which a new target has to change. Linux, macOS and Android are sketched there; none is built.

### Can bob run on small processors like Arduino or ESP32?
Not yet, but the freestanding profile is the model for it. `porting.md` §5 rates the targets: ARM Cortex-M boards (Arduino Uno R4, STM32) and RISC-V ESP32-C3 are good fits with in-tree LLVM backends; Xtensa ESP32s need Espressif's LLVM; 8-bit AVR Arduinos could take only a subset without heap objects. The work is target plumbing (32-bit pointers, ELF, linker scripts), a smaller allocator page size, and per-CPU interrupt and `Cpu` messages.

---

## Part 15: Tools

### How does the compiler work?
```
source → lexer → parser → syntax tree                       (bobSyntax, no LLVM)
       → analyzer: names, types, inference, dispatch,
         escape analysis, checks          ⇄ compile-time JIT   (bobSemantic, no LLVM)
       → LLVM IR → LLVM optimiser → object file              (bobCompiler)
       → lld-link with bobrt.lib → .exe / .lib / .dll / .efi
```
The analyzer decides everything: every expression's type, how each send is dispatched, where each object lives, which checks are needed. The code generator only carries out those decisions. That split is why the same model can serve the compiler, the Python bindings and other tools.

### How do I read bob's diagnostics and error codes?
Each diagnostic has a location, a message, the source line with a marker, and a code in brackets:
```
errs.bob:5:13: error: 'n' is a parameter and can't be assigned [sema.assignToReadOnly]
                n := n * 2;
                ^
```
The code's prefix says which stage found it: `lex.` (characters), `parse.` (grammar), `sema.` (meaning and types), `compiletime.` (code run while compiling) and `lint.` (style). Messages try to say what to write instead, and errors from an old spelling show the new one (`parse.oldResultType`). Appendix B lists the common codes.

### Is there a linter?
`bobc --lint prog.bob` reports style findings as warnings and keeps compiling; `bobc --lint=fix prog.bob` rewrites the file. The rules are about one canonical spelling: one attribute group in a fixed order (`@[static, unsafe]`), and no parentheses around a whole `if` or `while` condition. Everything else is kept byte for byte, comments and line endings included.

### How do I write a tool against bob's own libraries?
The front end is two libraries with no LLVM dependency (`tooling.md`):
- **`bobSyntax`**: the lexer, parser and syntax tree. It's lossless (tokens and trivia reproduce the source byte for byte), error-tolerant (always a complete tree), precise about positions, and walkable generically. `bobc --dump-ast=json` gives the same tree as JSON, for tools written in other languages.
- **`bobSemantic`**: the analyzer and its semantic model: the type of every expression, the variable behind every name, and how every send is implemented. `src/semantic/query.h` is a simpler API over one analyzed unit.

Formatters, linters, language servers and documentation generators are meant to be built on these, so they understand bob exactly as the compiler does.

### Can I drive the compiler from Python?
The `bob` Python module gives read-only access to the semantic model (`python.md`):
```python
import bob
unit = bob.analyze("tests/programs/run/locks.bob")
for cls in unit.classes:
    for message in cls.messages:
        for send in message.sends:
            print(send.line, send.selector, send.kind, send.dispatch)
```
It parses and analyzes but doesn't generate code. It's built when a Python 3.13 is placed in `3rdparty/python`.

---

## Appendices

### A. Grammar reference
`grammar.md` is the grammar exactly as the parser implements it: tokens, units, declarations, messages, statements, expressions, types and attributes. The essentials:

| Construct | Form |
|---|---|
| unit | `program name, 1.0.0` / `module` / `lib`, then `import x, 1.4;` and `use x.y;` lines, then `{ … }` |
| namespace | `namespace net { … }`, `namespace net.http { … }` |
| declaration | `x: T;`, `x: T := e;`, `x := e;` |
| message | `msg sel: a:T b:U -> R { … }`; `msg size -> int32;` is a required (protocol) message |
| send | `r unary`, `a + b`, `r key: x other: y` |
| block | `{ [a, b: T] statements }` |
| block type | `{ T, U -> R }` |
| control | `if c { } else if d { } else { }`, `while c { }`, `for x in e { }`, `loop { }`, `case x of { lbl: { } } else { }` |
| failure | `fail e;`, `error { [e] … }`, `send ifFailed: { [e] … }` |
| contract | `pre { check that: c; }`, `post { [r] … }` |
| attribute | `@[name, name: value]` before what it applies to |
| comment | `# …`, `#{ … }#` |

Reserved words: `return fail self super nil true false and or xor shl shr if else while for in loop break continue case`. Words such as `class`, `msg`, `type` and `of` are only special in their positions, so they can still name things.

### B. Diagnostic code reference
There are about 200 codes. `semantics.md` gives each one's exact rule, next to the feature it belongs to. The ones you'll meet most:

| Code | Means |
|---|---|
| `parse.expectedBraces` | a control statement's body needs `{ }` |
| `parse.blockInCondition` | parenthesise a block literal inside an `if`/`while` condition |
| `parse.oldResultType` | `[T]` results are now written `-> T` |
| `sema.undeclared` | no such name (also when `x := x + 1` declares `x`) |
| `sema.typeMismatch` | wrong type; the message says which conversion to write |
| `sema.unknownMessage` | the receiver doesn't understand the selector; often lists what it does |
| `sema.assignToReadOnly` | a parameter, loop variable or `self` copy can't be assigned |
| `sema.missingReturn` | a path doesn't return a value |
| `sema.caseNotExhaustive` | `case` misses values; names up to five |
| `sema.literalOutOfRange` | a literal doesn't fit its type |
| `sema.optionalReceiver` | unwrap an optional before sending to it |
| `sema.cannotInferElement`, `sema.cannotInferBlock` | write the element or block type |
| `sema.privateMessage`, `sema.privateField` | private to the class |
| `sema.missingConstructorArgument`, `sema.uninitializedReference` | a required field wasn't given |
| `sema.closedClass` | a class can't inherit another module's concrete class |
| `sema.unhandledFailure`, `sema.cannotFail` | a failing send needs a handler, or one was put on a send that can't fail |
| `sema.droppedFailure` | a statement starts a failing task and throws it away, so its failure could never be handled |
| `sema.unsafeRequired` | the operation needs an `@[unsafe]` region |
| `sema.pointerEscapes`, `sema.stackEscape` | a pointer or `@[stack]` object outlives its frame |
| `sema.notShareable` | a value crossing between tasks can't be shared; says which part |
| `sema.reflectorRequired` | acting through reflection needs `main:`'s `Reflector` |
| `sema.staleModule` | a module was compiled against another interface; recompile it |
| `sema.ambiguousName` | two imports or opened namespaces declare the name; qualify it, or choose it in a `use … { }` list |
| `sema.unknownNamespace` | a `use` path names no namespace |
| `compiletime.failed` | compile-time code trapped or ran too long |

### C. Attribute reference
In canonical order (the order `--lint=fix` writes them):

| Attribute | On | Effect | Part |
|---|---|---|---|
| `static` | message | class-side | 6 |
| `compiletime` | message, expression, block | runs while compiling | 13 |
| `constant` | unit-level declaration | a compile-time constant | 5 |
| `async` | message | sending starts a task | 12 |
| `interrupt`, `interrupt: n` | message | an interrupt handler | 14 |
| `deferred` | message | queued from an interrupt, run later | 14 |
| `protocol` | class | a protocol | 6 |
| `shareable` | class | usable from many tasks, one message at a time | 12 |
| `alias` | type | another name, not a distinct type | 5 |
| `extern: "C"` | message | import or export a C function | 14 |
| `symbol: "X"` | extern message | another C symbol name | 14 |
| `strings: utf16` | extern message | pass strings as UTF-16 | 14 |
| `variadic: n` | extern import | a C variadic function | 14 |
| `links: "a, b"` | unit | import libraries to link | 14 |
| `weak`, `unowned` | field, variable | a reference that doesn't own | 8 |
| `atomic`, `mutex`, `spinLock` | class field | shared-data fields | 12, 14 |
| `stack`, `heap` | object declaration | require or forbid stack placement | 8 |
| `union` | record | C union | 5 |
| `packed` | record | no padding | 8 |
| `align: n` | record, field, variable | raise alignment | 8 |
| `bits: n` | record field | a bit-field | 5 |
| `fails: T` | protocol message | declares its failure type | 10 |
| `reflect: level` | class, unit | reflection level | 13 |
| `overflow: trap \| wrap \| saturate` | unit, message, group, expression | arithmetic overflow mode | 4 |
| `contracts: on \| off` | unit, class, message | plain `pre`/`post` checks | 10 |
| `unsafe` | message, block, statement, expression | allows pointers, C calls, privileged instructions | 8, 14 |

`keeps`, `initialized`, `default`, `abiFails`, `contract`, `contractFrame` and `interface` are written by the compiler into interface files; you don't write them.

### D. bob for Smalltalk programmers
- **Static types.** Every variable has one, inferred for locals. Sends are checked at compile time; there's no `doesNotUnderstand:`.
- **Primitives are machine values**, not objects. `3 + 4` is an `add` instruction.
- **Precedence**: unary, binary, keyword, as in Smalltalk, but binary operators have arithmetic precedence: `2 + 3 * 4` is 14.
- **Statements end with `;`**, not `.`; `.` is field access and qualification. There are no cascades.
- **Control flow is statements**: `if`, `while`, `for`, `loop`, `case`. `ifTrue:ifFalse:` and friends remain for values, inlined.
- **Blocks** write their parameters in brackets, `{ [a, b] … }`, not `[:a :b | … ]`, and use `{ }`, since `[ ]` makes arrays.
- **`return`, not `^`.** In a message body or an inlined block it returns from the message. In any other block it returns from that block, like a lambda. There are no non-local returns.
- **No `new`.** Objects are made by constructor messages built from their public fields, or by declaring a variable.
- **No image, no metaclass hierarchy you can program.** Class-side messages are `@[static]`. Reflection exists but is gated by levels.
- **Memory is reference counted**, not garbage collected: break cycles with `@[weak]`.
- **Not equal is `<>`** (as in Smalltalk), and `==` doesn't exist; `=` on objects compares identity.

### E. bob for C and C++ programmers
- `:=` assigns and `=` compares; `<>` is `!=`. Logical and bitwise operators are words (`and`, `or`, `xor`, `shl`, `shr`), and `not` is a message.
- `obj.method(a, b)` is `obj method: a with: b`: the arguments are named by the message's keywords.
- Records are structs, with C layout. Classes are reference-counted objects, like `std::shared_ptr` without the syntax, and often on the stack when they don't escape.
- No null: a reference is never nil unless its type is optional (`T?`), and you must test it before use.
- No implicit narrowing or sign conversions: `x asInt32` checks and traps if it doesn't fit. Overflow traps by default.
- Arrays are bounds-checked and are values with copy-on-write; passing one never copies it.
- `string` is UTF-8 and has no `length`: choose `bytes`, `codepoints` or `graphemes`.
- No exceptions: failing messages are checked at compile time, like `std::expected` that you can't ignore.
- No headers and no preprocessor: modules export an interface, generated by the compiler.
- Pointers, C calls and casts exist, inside `@[unsafe]`. Layout is controllable (`@[packed]`, `@[align:]`, `@[union]`, `@[bits:]`).
- No templates. Containers are generic and inferred; block parameters are inferred from use.

### F. bob for Swift and Objective-C programmers
- **From Swift:** ARC, `weak` and `unowned`, optionals with `?`, extensions, protocols with default implementations, value-type strings and collections with copy-on-write, inferred local types, string interpolation with `\( )`, and `->` for results. bob infers what Swift annotates: closures escape or don't by analysis (no `@escaping`), and stack placement of objects is automatic.
- **Unlike Swift:** no generics or associated types, no enums with payloads yet, no `async`/`await` (tasks and `wait` instead), no throwing initializers (construction that can fail is a `@[static]` message), and classes are closed to their module (Swift's `public` without `open`, always).
- **From Objective-C:** the keyword message syntax, a `bob_msgSend` with a per-class method cache (used for reflection), class objects you can ask for (`obj class`, `Class named:`), and categories (bob's `extends`).
- **Unlike Objective-C:** sends to `nil` aren't allowed (optionals must be unwrapped), method swizzling and adding methods at run time don't exist, and nearly every send is resolved at compile time.

### G. What's not built yet
Collected from the "not yet" notes and `proposals.md`:
- **Language:** tagged unions (enums with payloads); tuples as values; `int128`; opening a namespace for one message or block; distinct record and class types; intervals as values (`k := 1 to: 3`); format specifiers in interpolation; mutable globals (by design, maybe never).
- **Memory:** `@[noalloc]` as an attribute you write; aligned container elements above 8 bytes.
- **Errors:** catching foreign (C++ or SEH) exceptions at the C-to-bob edge.
- **Compile time:** generating code from `meta` (splicing, synthesising messages or classes), `compiler target`, `compiler readFile:`, calling into a bob DLL.
- **Vectors:** integer vectors, comparisons and masks, shuffles, `at:put:`, printing, vectors in C signatures, run-time CPU dispatch.
- **Ranges:** proving divisors non-zero, dynamic array indexes, ranges learned from `if` conditions.
- **Systems:** user-mode entry (`swapgs`), IST stacks; page protection for DLLs a kernel loads.
- **Platforms:** Linux, macOS, Android, ARM and RISC-V microcontrollers (sketched in `porting.md`).
