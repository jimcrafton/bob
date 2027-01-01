# The Book of Bob

A programmer's guide to bob. It explains the language as it is built today, one question at a time, with examples that compile and run. For the exact rules, follow the links: `grammar.md` says what parses, `semantics.md` says what each construct means and costs, and `design.md` says why.

Everything marked **not yet** is designed or proposed but not built. The last appendix collects them.

**Contents**
1. [Introduction](#part-1-introduction)
2. [Getting started](#part-2-getting-started), with a tour of bob
3. [Program structure](#part-3-program-structure)
4. [The basics](#part-4-the-basics)
5. [Blocks](#part-5-blocks)
6. [Errors and correctness](#part-6-errors-and-correctness)
7. [Types](#part-7-types)
8. [Objects and messages](#part-8-objects-and-messages)
9. [Memory](#part-9-memory)
10. [Text](#part-10-text)
11. [I/O and the runtime](#part-11-io-and-the-runtime)
12. [Concurrency](#part-12-concurrency)
13. [Compile time and reflection](#part-13-compile-time-and-reflection)
14. [Safety and `unsafe`](#part-14-safety-and-unsafe)
15. [Systems programming](#part-15-systems-programming)
16. [Debugging and tools](#part-16-debugging-and-tools)
- [Appendices](#appendices)

---

## Part 1: Introduction

### What is bob?
bob is a statically typed, compiled language whose syntax reads like Smalltalk-80: most of what you write is a message sent to something. `3 + 4`, `list add: x` and `window close` are all message sends. Control flow is the exception: `if`, `while`, `for` and `case` are part of the language, not messages, for reasons Part 4 explains. The difference from Smalltalk is what happens next. bob's compiler looks at every send and resolves it at compile time when it can, which is nearly always. Adding two integers becomes one machine instruction, a message that nobody overrides becomes a direct call, and only the rest is dispatched through a vtable, a protocol table, or (for reflection) a runtime lookup like Objective-C's `objc_msgSend`.

The compiler is written in C++20 and generates code with LLVM. Programs link against bob's own runtime. On Windows they use no C runtime; on Linux they link glibc and on macOS libSystem, only as the way into the OS.

### Where does bob come from?
- **Smalltalk-80** gives the syntax: unary, binary and keyword messages, blocks, and the idea that `true`, `3` and a window all receive messages.
- **Objective-C** gives the runtime dispatch model, `objc_msgSend` with a per-class method cache, which bob keeps for reflection.
- **Swift** gives the memory model: automatic reference counting (ARC) instead of a garbage collector, value types, optionals, extensions, and inferred types.
- **Borland Object Pascal** (Turbo Pascal and Delphi) gives the module system: units with an interface and an implementation, compiled separately. It's also the first place to look when a design question comes up. Pascal is where `:=`, `<>`, `shl`/`shr`, `and`/`or` as words, `case … of`, subranges and sets of enums come from.
- **scratch-lang**, an earlier experiment by the same author, gave the first grammar and the approach to a runtime without the C runtime.

### What is bob good for?
The design target is: *could you write an operating system kernel and its drivers in it?* So bob has exact C-compatible layouts, volatile memory access, I/O ports, interrupt handlers, a freestanding profile with no OS underneath, and no hidden allocations or dispatch where you can't see them. `tests/programs/boot` has a UEFI bootloader and a small kernel, both in bob, that boot under QEMU and take timer interrupts.

The same language is meant to be pleasant for ordinary programs: real strings, built-in arrays and dictionaries, classes and protocols, blocks, tasks, and a Win32 GUI example. The guiding rule is **Smalltalk elegance where possible, practicality always**. When the elegant form and the practical one disagree, the practical one wins.

### What is bob not trying to be?
- It isn't dynamically typed. Every variable has a static type, usually inferred. There is no `doesNotUnderstand:`-driven programming.
- It has no tracing garbage collector, and no image-based environment like Smalltalk's.
- Not everything is a heap object. An `int32` is 4 bytes in a register; it only *looks* like an object because you can send it messages.
- It isn't finished. It runs on Windows x64 and on macOS on Apple silicon (plus UEFI and freestanding x86-64, and partly Linux), and several features are still proposals.

### How fast is bob compared to C++?
On balance faster, but not everywhere. `docs/benchmarks.md` has 29 pairs of programs that do the same work in bob and C++, checked to give the same answer and timed as whole processes. Six of them, from both ends (bob's time divided by C++'s, so below 1 means bob is faster):

| Benchmark | C++ side | bob / C++ |
|---|---|---:|
| sort 1M integers with the built-in `sort` | `std::sort` | 0.48 |
| 1M integer keys in a hashtable | `std::unordered_map` | 0.60 |
| n-body simulation, scalar | the same loops | 0.95 |
| 20M `add:` to an array | `std::vector::push_back` | 1.06 |
| 100M sends through a protocol | virtual calls | 1.23 |
| `printString` of 20M integers | `std::to_chars` | 2.01 |

**The C++ compiler is MSVC (19.50 and 19.51, `/O2`),** and the choice matters. clang-cl shares bob's back end, LLVM, and has been tried on two of the pairs. On one, bob's lead stayed. On the other, a loop over an array, bob takes 0.32 of MSVC's time but 1.19 of clang-cl's.

bob pays for its checks (bounds, overflow, zeroed memory), and its compiler removes the ones it can prove can't fail. Where it's ahead, it's usually the allocator, the hash tables or the algorithm: `sort` partitions without branches, and `std::sort` doesn't. Where it's behind, there's a reason for each. `add:` is a call into the runtime that C++ inlines, a protocol's table has to be found first, and `printString` answers a string where `to_chars` fills a buffer of yours. [benchmarks.md](benchmarks.md) has every row, and explains the gaps.

---

## Part 2: Getting started

### What do I need installed, and how do I build bob?
bob builds on Windows x64 with Visual Studio's C++ tools, CMake and an LLVM installation; `building.md` lists the versions and how to point the build at your LLVM. From a Visual Studio developer prompt:
```text
cmake --preset x64-release
cmake --build --preset x64-release
```
It builds on macOS 14.4 or later on Apple silicon too, with Xcode's command line tools, CMake and Homebrew's LLVM (`building.md`, "macOS"). The presets there are `mac-release` and `mac-debug`.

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
| `bobToolingTests.exe` | the tests of the editor library alone, which `bobTests` has too |
| `bobBench.exe` | the bob vs C++ benchmarks |

`bobc` finds the runtime next to itself, and links with `lld-link`.

On macOS the tools have no `.exe`, the runtime is `libbobrt.a` (and `libbobrt.dylib` for bob libraries), and the linker is `ld64.lld`. The benchmarks are built on Windows only.

### What does "Hello, world" look like?
```bob
program hello, 1.0.0
{
    msg main: (args: array) -> int32 {
        Console printLine: "Hello, world";
        return 0;
    }
}
```
Save it as `hello.bob`, then:
```text
bobc hello.bob
hello.exe
```
This book shows the file names of Windows. On macOS and Linux a program has no extension (`hello`, run as `./hello`), a module's library is `libgeometry.a` where Windows has `geometry.lib`, and an object file is `.o`.

### Where is main?
A program is a `program` unit. A `msg` written directly in it is the program's own message, sent to the program itself (there's no object of it), and the entry point is the message `main:`:
- `msg main: (args: array) -> int32`, where `args` is an `array of: string` of the command-line arguments after the program name, already converted to UTF-8;
- or `msg main -> int32` when you don't need them.

What `main:` returns is the process's exit code, and `-> int32` is the result type (Part 8).

### How do I build a bob program?
```text
bobc prog.bob                  # → prog.exe, unoptimised
bobc -O2 prog.bob -o fast.exe  # optimised
bobc -c prog.bob               # just the object file
```
Building one that uses modules is in Part 3. `building.md` lists the options, and so does `bobc --help`.

### How do I run the tests?
`out\build\x64-release\bin\bobTests.exe` (on macOS `out/build/mac-release/bin/bobTests`) runs everything: unit tests, and every program in `tests/programs/run`, each compiled at `-O0` and at `-O2`. Each of those programs states what should happen in a header comment:
```bob
# expect-exit: 101
# expect-stderr: bob: runtime trap: integer overflow
```
To add one, drop a new `.bob` file in that folder. Inside, programs check what they expect with `check that: condition;` (Part 6). Every program must also finish without leaking memory.

### What does a real bob program look like?
Here's a short tour: a module that counts words, and a program that counts two files at once. First the module, `wordkit.bob`:
```bob
module wordkit, 1.0.0
{
    interface {
        enum CountError { unreadable; empty; }

        class WordCount {
            public { words: dictionary of: int64; }
            msg add: (text: string) {
                for line in text split: "\n" {
                    for word in line split: " " {
                        if word isEmpty isFalse {
                            words at: word put: (words at: word ifAbsent: { return 0; }) + 1;
                        }
                    }
                }
            }
            msg total -> int64 {
                n: int64 := 0;
                for word in words keys {
                    n := n + (words at: word ifAbsent: { return 0; });
                }
                return n;
            }
        }

        msg countFile: (path: string) -> int64 {
            text := File readText: path ifFailed { [e] fail CountError unreadable; };
            if text isEmpty {
                fail CountError empty;
            }
            counter: WordCount;
            counter add: text;
            return counter total;
        }
    }
}
```
Then the program, `tour.bob`:
```bob
program tour, 1.0.0
import wordkit;
{
    msg main: (args: array) -> int32 {
        File write: "the cat sat on the mat\n" to: "a.txt" ifFailed { [e] return 1; };
        total := Tasks run: { [group]
            a := group start: { return wordkit countFile: "a.txt" ifFailed { [e] 0 }; };
            b := group start: { return wordkit countFile: "missing.txt" ifFailed { [e] 0 }; };
            return a wait + b wait;
        };
        Console printLine: "\(total) words";
        return 0;
    }
}
```
```text
bobc wordkit.bob        # → wordkit.lib and wordkit.bobi
bobc tour.bob           # finds wordkit.bobi, links wordkit.lib
tour.exe                # 6 words
```
In about fifty lines, that shows most of what makes bob bob:
- **Messages:** `text split: "\n"` and `words at: word put: …` are keyword messages, and `word isEmpty isFalse` is two unary ones (Part 4).
- **Inference:** only fields, parameters and results have written types.
- **A module** with an `interface` section, compiled separately (Part 3).
- **A class** whose `words` dictionary is a value; `counter: WordCount;` makes a default object, which lives on the stack here because it never escapes (Part 9).
- **Failures instead of exceptions:** `countFile:` can fail with a `CountError`, and the compiler won't let the program call it without `ifFailed { }` (Part 6).
- **Structured concurrency:** the two counts run as tasks, and `Tasks run:` doesn't return until both have finished (Part 12).

### What platforms does bob run on?
- **Windows x64**: console and GUI programs, static libraries, DLLs.
- **UEFI** (`--profile=uefi`): an EFI application, tested under QEMU.
- **Freestanding x86-64** (`--profile=freestanding`): no OS at all; you supply memory and output (Part 15).
- **Linux x86-64** (`--target=linux`), in part: `bobc` on Windows makes programs for it, but `bobc` itself doesn't run on Linux yet. `porting.md` ("Linux port status") says what works.
- **macOS 14.4 or later on Apple silicon** (`--target=macos`): `bobc` runs there and makes console programs, static libraries, C libraries and bob libraries. What needs an x86-64 processor (ports, interrupt handlers, most of `Cpu`) or Windows (COM, the Win32 examples) isn't for it. `porting.md` ([macOS](porting.md#34-macos-arm64)) has the details.

`porting.md` also sketches Android, and small processors such as ARM Cortex-M and RISC-V. The compiler and runtime are layered so a port replaces one platform layer; none of those ports exists yet.

---

## Part 3: Program structure

### How is a program structured?
A source file holds one **unit**: a header naming it, its imports, and a body in braces.
```bob
program inventory, 1.2.0
import geometry, 1.4;
import textkit;
{
    record Item { id: int32; count: int32; }
    class Store { … }
    msg main: (args: array) -> int32 { … }
}
```
The body holds classes, records, enums, type declarations, constants, `extends` blocks and the unit's own messages, in any order. Declarations can refer to each other regardless of order.

There's one more piece of punctuation to know: `;` ends every statement and declaration, as in Pascal and C. Smalltalk's `.` is used for qualified names and field access instead (`geometry.Point`, `p.x`).

### What is a unit, and what does it have to do with Object Pascal?
There are three kinds of unit, named by the first word:

| Header | Builds | For |
|---|---|---|
| `program name, 1.0.0` | an executable | the application |
| `module name, 1.0.0` | a static library plus an interface file | reusable code |
| `lib name, 1.0.0` | the same as a module; `bobc --dll` builds either into a DLL | libraries meant to be shipped |

bob's modules work the way Turbo Pascal and Delphi's **units** did. Each one is compiled on its own. Its compiled form carries a description of what it exports, so a unit that imports it never reads its source, and nobody writes a header file by hand. As in Pascal, a module's body is split into two sections:
```bob
module geometry, 1.4.11
{
    interface {                     # what importers see
        record Point { x: int32; y: int32; }
        msg distanceSquared: (a: Point) to: (b: Point) -> int32 {
            dx := a.x - b.x;
            dy := a.y - b.y;
            return dx * dx + dy * dy;
        }
    }
    implementation {               # private to the module
        record Cache { hits: int32; }
    }
}
```
Anything outside an `interface { }` section is private. The interface can't depend on the implementation: an exported class can't have a field of a private type, because importers need to know its layout. A program has no sections, since nothing imports it.

### How do I build and use a module?
One rule covers both header lines: **`import` brings a module in; `use` only shortens names.** `import geometry;` loads a compiled module, and nothing else does. `use` never loads anything: it opens a namespace that's already there, from an import or from your own unit (see namespaces, below). Mix them up and the compiler points the other way: `use strings;` with no import asks "did you mean 'import strings'?", and `import geo;` naming one of your own namespaces says namespaces are opened with `use`.
```text
bobc geometry.bob                     # → geometry.lib and geometry.bobi
bobc app.bob                          # app imports geometry: finds geometry.bobi beside it
bobc app.bob --module-path=libs       # also searches libs\
bobc --make app.bob                   # or let bobc build the out-of-date modules first, in parallel
```
In the importing unit, `import geometry, 1.4;` makes the module's declarations available unqualified: `p := Point x: 1 y: 2;`. A module's own messages are sent to the module by name: `geometry distanceSquared: a to: b`. The program links `geometry.lib` automatically.

The version in an import is a minimum with the same major version: `1.4` accepts 1.4.0 and any later 1.x. Leaving it out accepts any version.

### What is an interface file, and when do importers have to recompile?
`geometry.bobi` is the module's interface, written by the compiler in ordinary bob syntax: the exported declarations without bodies, every inferred type written out, constants as literal values, and facts the compiler needs across the boundary (which messages keep their arguments, which can fail). It plays the role of Delphi's `.dcu`, except it's text you can read, and the code itself is in the `.lib`.

Each interface carries a fingerprint, and records the fingerprints of the interfaces it was compiled against. So:
- If you change only a module's implementation, its fingerprint doesn't change. Rebuild that module and relink; nothing else recompiles, unless its compile-time code runs that module.
- If its interface changes, importers built against the old one are stale, and `bobc` says which: `'shapes' was compiled against a different interface of 'geometry'`.
- With `bobc --make`, you don't track any of this: it recompiles exactly the stale modules, using the same fingerprints (`docs/building.md` "Make mode").

There are no initialization sections: a module never runs code when the program starts. Anything computed up front is a compile-time constant (Part 13).

### What if two modules export the same name?
Your own declarations shadow imported ones. If two imports both declare `Point`, using it unqualified is an error (`sema.ambiguousName`), and you write `geometry.Point`. Pascal silently let the last unit win; bob makes you choose.

### What are namespaces?
A namespace divides a unit's declarations into named groups, so a large module can have both a `net.Socket` and a `files.Socket`:
```bob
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
```bob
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
```bob
@[noalloc] msg checksum: (data: array of: uint8) -> uint32 { … }
@[constant] LIMIT := 100;
@[overflow: wrap] { hash := hash * 31 + b; }
```
They attach to units, declarations, statements, statement groups, and parenthesised expressions. When several apply, the innermost wins. Several go in one group, in a canonical order (`@[static, noalloc]`), which `bobc --lint` checks and `--lint=fix` applies.

The ones you'll meet first: `static` (a class-side message), `constant`, `protocol`, `overflow:`, `weak`, `reflect:`, `extern: "C"`, `async` and `shareable`. Appendix C lists them all.

---

## Part 4: The basics

### What does bob syntax look like if I've never seen Smalltalk?
There are three kinds of message, and once you can read them you can read bob:
```bob
count := items count;              # unary: a name after the receiver
total := price * 3 + tax;          # binary: an operator between two values
items at: 2 put: "pear";           # keyword: name: argument pairs
```
In C++ those would be `items.count()`, `price * 3 + tax` and `items.atPut(2, "pear")`. A keyword message's name is all its keywords together, so the last one is the message `at:put:`, one message with two arguments.

Some other differences from C-family languages:
- `:=` assigns and `=` compares. Not-equal is `<>`.
- `#` starts a comment to the end of the line; `#{ … }#` is a block comment.
- Logical and bitwise operations are words: `and`, `or`, `xor`, `shl`, `shr`. There's no `&&`, `||`, `&`, `|`, `<<` or `>>`. Negation is a unary message: `done isFalse`.
- Strings use double quotes and characters single quotes: `"text"`, `'x'`.
- Blocks, bob's closures, are written in braces: `{ [x] return x * 2; }`.

### How do I read `a foo: 1 bar: 2`?
Unary messages bind tightest, then binary, then keyword:
```bob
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
```bob
count := 0;                # declares count, inferred int32
total: int64;              # declares total, zero
ratio: real64 := 0.5;      # declares with a type and a value
count := count + 5;        # assigns
count incr;                # adds 1; `count decr` takes 1 away
```
Assigning to a name that doesn't exist yet declares it, with the type of the value. The type is then fixed: `count := "hi"` later is a type error. So a misspelt name can create a variable. These rules catch that:
- a variable that nothing reads is a warning: `cuont := 5;` gives "'cuont' is never read" (`sema.unusedLocal`);
- the right side can't use the variable it declares, so `cuont := cuont + 1;` is "undeclared identifier 'cuont'";
- a name can't be redeclared in the same scope;
- fields, parameters and results always have written types. Only locals are inferred.

A warning doesn't stop the build. `bobc --warnings-as-errors` does: it reports every warning as an error.

When you want what a message does but not what it answers, write `_ :=`. It isn't a variable, so there's nothing to read later:
```bob excerpt
_ := queue removeLast;     # take it off, and let it go
```
The warning leaves out objects that do something when they're destroyed, such as a `File` or one with a `destroy` message: a variable may be there only to keep them alive.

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
It doesn't become an object. `3 max: 7`, `x abs` and `n printString` are messages in the syntax, and the compiler turns each into the instruction or runtime call it stands for: `x + 1` is a single `add`. Nearly all of these messages are declared in bob, though (Part 8 shows where). The value stays 4 bytes in a register. You can even add your own messages to `int32` with an extension (Part 8), and those compile to direct calls.

### What implicit conversions are there?
Only lossless ones:
- an integer to a wider one of the same signedness (`int32` → `int64`);
- an unsigned integer to a strictly wider signed one (`uint8` → `int16`);
- `real32` → `real64`.

Everything else is explicit, with a message that checks it: `asInt32`, `asUInt8`, `asReal64` and so on. A conversion that doesn't fit traps (Part 6). The compiler says what to write:
```bob
y: int32 := x;     # x is an int64
```
```text
error: can't initialize a value of type 'int64' as 'int32'; convert it explicitly with 'asInt32' [sema.typeMismatch]
```
There's no implicit integer-to-real conversion either: `n asReal64 sqrt`.

### How do I write if, while and for when everything is a message?
Control flow is ordinary statements, not messages to blocks. The braces after an `if` or a `for` aren't a block, so `return` in them leaves your message, and `break` and `continue` work. In a block they can't (Part 5), which is one reason Smalltalk's message forms were awkward here. They also turned out to be compiler special cases in disguise.
```bob
if n > 50 and count = 10 {
    Console printLine: "big";
} else if n = 0 {
    Console printLine: "nothing";
} else {
    Console printLine: "small";
}

while i < 3 {
    i incr;
}

for i in 1 to: 10 {            # 1 to 10 inclusive
    total := total + i;
}

loop {                         # until a break
    i decr;
    if i = 0 {
        break;
    }
}
```
- **Braces are always required**, even around one statement. There are no one-line forms, so there's no dangling `else`.
- Conditions take no parentheses.
- `break` and `continue` apply to the innermost loop.
- `for` also walks arrays, sets, enums, subranges, string views (`for c in name codepoints { … }`) and your own classes that have a suitable `do:` (Part 8).

To choose a value, use `if` as an expression. Each arm is one expression, with no `;`, and `else` is required so there's always a value:
```bob
label := if count > 5 { "big" } else { "small" };
grade := if n >= 90 { "A" } else if n >= 80 { "B" } else { "C" };
total := 10 + (if bonus { 5 } else { 0 });      # parentheses when it's an operand
```
An arm may be `fail …` instead, to leave. If an arm needs statements, use the `if` statement and assign or `return` in each branch. `case` works the same way (next question).

Smalltalk's `ifTrue:`, `ifFalse:` and `ifTrue:ifFalse:` are gone, and so is `not`: a bool is negated with `isFalse` (`if done isFalse { … }`). Older code gets an error with a fix-it, and `bobc --fix` rewrites it (`c ifFalse: { … }` becomes `if c isFalse { … }`).

A few Smalltalk-style messages remain where they're useful:
```bob
5 timesRepeat: { v incr; };
1 to: 3 do: { [i] v := v + i; };
```
With literal blocks these compile to the same loops as the statements. The braces are blocks, though: `break` and `continue` can't leave them, and `return;` only ends one pass. When you need those, write a `for`.

### What is `case`, and why does it sometimes not need an `else`?
`case` is Pascal's: it picks one entry by value.
```bob
case n of {
    0: { return "none"; }
    (1 to: 9): { return "few"; }
} else {
    return "many";
}
```
Labels are integer literals or enum members, comma-separated lists of them, or parenthesised ranges, and they can't overlap. An integer can never be fully covered, so a `case` over one needs `else`. A `case` over an enum or a subrange can cover every value, and then `else` isn't needed:
```bob
enum Day { mon; tue; wed; thu; fri; sat; sun; }

msg kindOf: (d: Day) -> string {
    case d of {
        (Day mon to: Day fri): { return "workday"; }
        Day sat, Day sun: { return "weekend"; }
    }
}
```
If you later add a member to `Day`, this `case` stops compiling (`sema.caseNotExhaustive`, naming what's missing), which is the point of leaving `else` out. A `case` that covers everything and returns from every entry counts as returning, so the message above needs no `return` after it.

Where a value is expected, `case` is an expression, with one expression per entry, like an `if` expression:
```bob
msg kindOf: (d: Day) -> string {
    return case d of { (Day mon to: Day fri): { "workday" }  Day sat, Day sun: { "weekend" } };
}
label := case t of { Token number: { [n] "\(n)" }  Token open: { "(" } } else { "?" };
```
The same labels and the same coverage rule apply, and an entry of a payload enum can still take its payload (`[n]`).

### Why can't I assign to a parameter or a loop variable?
They're read-only, so a reader always knows a parameter holds what was passed, and a loop variable what the loop put there:
```text
error: 'n' is a parameter and can't be assigned [sema.assignToReadOnly]
```
Copy it into a local if you need to change it.

### What happens on integer overflow?
By default it **traps**: the program stops with a message and exit code 101.
```text
bob: runtime trap: integer overflow
```
When wrapping or saturating is what you want, say so, for a whole message, a statement group or one expression:
```bob
wrapped := @[overflow: wrap] (w + 10u8);          # 250 + 10 → 4
@[overflow: wrap] {
    hash := hash * 31 + b asUInt32;
}
level := volume satAdd: step;                       # saturates, whatever the mode
```
Division by zero always traps, as does a shift by a negative amount or by the width or more. Part 6 lists every trap. When constants alone show that an expression must trap, such as `n / 0` or `1 shl 40`, it's a compile error (`sema.alwaysTraps`). The compiler leaves out an overflow check it can prove can't fail, for example `k + 1` where `k` is a `0 to: 10` subrange.

### How do division, remainder and number conversions behave?
As in C, with the undefined cases made defined:
- **Integer `/` truncates toward zero**, and **`%` takes the sign of the dividend**: `-7 / 2` is `-3`, `-7 % 2` is `-1`, `7 % -2` is `1`. There's no floored `div`/`mod` pair. `%` is for integers only.
- **Division by zero** traps, for `/` and `%` alike, in every overflow mode.
- **The one overflowing division**, the most negative value divided by `-1`, follows the overflow mode: it traps by default, gives the most negative value under `@[overflow: wrap]` and the most positive under `saturate`. Its remainder is `0` in every mode.
- **Real to integer** (`x asInt32`, `asUInt8` …) truncates toward zero and traps (`conversion out of range`) if the result doesn't fit. A NaN never fits, so it traps too.
- **Integer to real** (`n asReal64`) never traps, and rounds to the nearest representable value when the integer is too big to be exact.
- **Reals** are IEEE 754: `1.0 / 0.0` is infinity, `=` on reals is IEEE equality (a NaN equals nothing, not even itself), and nothing about reals traps.

---

## Part 5: Blocks

### What is a block? Is it a lambda or a closure?
A block is a piece of code in braces that you can pass around and run later: a closure. It can take parameters, written in brackets at the start, and it answers a value with `return`:
```bob
square := { [i: int32] return i * i; };
n := square run: 5;                    # 25
greet := { Console printLine: "hi"; };
greet run;
add := { [a: int32, b: int32] return a + b; };
m := add run: [3, 4];                  # 7
```
You run a block by sending it `run` when it takes nothing, `run: x` when it takes one argument, and `run: [x, y]` when it takes several. The list is shaped like the parameter list, and each element goes to one parameter; no list is built. C function pointers run the same way.

### How do I write a block's type?
The word `block`, then in braces the parameter types, `->` and the result. Braces without the word are always code.

| Type | Means |
|---|---|
| `block { int32, int32 -> bool }` | two `int32`s in, a `bool` out |
| `block { int32 }` | an `int32` in, nothing out |
| `block { -> int32 }` | nothing in, an `int32` out |
| `block { }` | neither |

A shape can be named, and blocks match by shape, so any block of that shape is one:
```bob
type Transform := block { int32 -> int32 };
msg adder: (n: int32) -> Transform { return { [x] return x + n; }; }
```
A message parameter can be typed just `block`, and the compiler works out its shape from how the body uses it:
```bob
msg apply: (f: block) to: (v: int32) -> int32 { return f run: v; }
```
A block literal passed where a type is known gets its parameter types from it, so `self apply: { [x] return x * 10; } to: 4` needs no annotation.

### Can a block's parameters have names?
Yes, in its type. Label every parameter, and the labels become a way to run it:
```bob
type Area := block { width: int32, height: int32 -> int32 };
area: Area := { [w, h] return w * h; };
n := area width: 3 height: 4;          # 12, the same as 'area run: [3, 4]'
```
The labels belong to the type, so the literal's own names (`w`, `h`) are only names inside it. They work like a tuple's labels: a labelled block can go where an unlabelled one of the same shape is expected, but not the other way round, and `area run: [width: 3, height: 4]` must give the labels in order. Brackets in a block type still mean a tuple: `block { tuple [x: int32, y: int32] -> int32 }` takes one tuple.

### Can a block keep state of its own?
Yes: give it a context when you make it. The entries are variables only the block sees, set once, when the block is made:
```bob
msg counter -> block { -> int32 } {
    return { count incr; return count; } context: [count: 0];
}

c := self counter;
c run;                                 # 1
c run;                                 # 2
```
Each block `counter` makes has its own `count`, and it lasts as long as the block. The same form takes a snapshot: `{ return n; } context: [n: n]` keeps the `n` the block was made with, while a plain `{ return n; }` sees `n` as it is when it runs (next question). A block made in a loop gets a fresh context on each pass.

### How do blocks capture variables?
By reference. A block sees and changes the variables around it, and the change is visible outside:
```bob
count := 0;
bump := { count incr; };
bump run;
bump run;            # count is 2
```
To see what a block captures and how it holds each variable, ask it at compile time: `bump meta context` answers `[name: "count", held: "reference"]` here. `bump meta representation` says how it's compiled (`stackFunction` here, `heapClosure` once it escapes), and `bump meta escapes` and `escapeReason` say whether it outlives the message and why. `bobc --explain-dispatch` prints the same for every block, and Python has it as `unit.blocks`. These questions are about one block, so they need the literal or a variable given one once; a parameter could hold any block of its type, so it only answers `meta parameters` and `meta resultType`.

### Can I return or store a block? What does "escaping" mean in bob?
Yes. A block can be returned, stored in a field or a container, and passed on:
```bob
class Button {
    public { onPress: block { -> int32 }; }
    msg press -> int32 { return onPress run; }
}
clicks := 0;
b := Button onPress: { clicks incr; return clicks; };

ops: array of: Transform;
ops add: { [x] return x + 1; };
ops add: { [x] return x * 2; };
```
A block **escapes** when it outlives the message that made it: returned, stored, captured by another escaping block. You don't mark this; the compiler works it out across the whole program:
- A block that doesn't escape keeps its captured variables where they are, on the stack, and allocates nothing.
- A block that escapes becomes a reference-counted heap closure. A variable it can change moves into a small shared box, so the code around it and the block still see the same variable. Read-only captures (parameters, `self`) are copied.

`--explain-dispatch` says which each block became and why:
```text
blocks.bob:22:20: block -> compiled to function 'bob.blocks.adder:.block1', captures n (copied) -> heap closure (returned) [heapClosure]
```

### What does `return` do inside a block?
It leaves the block, the way it leaves a C++ lambda or a Swift closure. Every block is a function, so this holds for every block, even one the compiler inlines. That's how you exit early from a loop inside a block:

```bob
root := { [n: int32]
    for i in 0 to: n {
        if i * i >= n {
            return i;
        }
    }
    return n;
};
```

`return x;` gives the block's result, so it has to match the block's type; when the type is inferred, as here, the returns must agree. A block answers a value only through `return`. One that ends in a bare expression, like `{ [x] x * 2 }`, is an error, and the fix-it adds the `return`. A block with no result can still use `return;` to stop early. In a loop's block, `return;` ends that one pass, like `continue`:

```bob
xs do: { [x] if x < 0 { return; } total := total + x; };
```

Watch for one thing. If you write your own looping message, `tree each: { [n] if n = target { return n; } }` doesn't leave the message that wrote it. It only ends that one call of the block. The compiler catches this when the block has no result: the error says `return` leaves the block, not your message. To leave the message, use a statement: `for n in tree { … }` (when the class has a `do:`), or `if x <> nil { return … }` rather than `x ifNotNil: { [v] return … }`, which is an error for this reason.

Smalltalk's `^` is different. It returns from the method that *created* the block, even if the block runs much later, which means unwinding through whoever called it. bob never unwinds the stack, so it has no equivalent. `break`, `continue` and `fail` can't leave a block either; `break` and `continue` work in a loop inside one. Write a loop that needs them as a `for` statement, and `bobc --fix` rewrites `xs do: { [x] … break; … }` for you.

### Which messages compile to plain loops and branches?
With literal blocks, these never create a closure:
- `ifNil:`, `ifNotNil:` and their two-block forms
- `a to: b do: { [i] … }` and `n timesRepeat: { … }`
- `do:` on arrays, sets and string views
- `Tasks run:`, `use:` on locks, and `Clock nanosecondsToRun:`

Their blocks still mean what any block means: `return` leaves the block, and a block that gives the send's value says so with `return`, as in `n := queue use: { [q] return q count; };`. The `ifFailed { }` clause isn't a block, so a `return` in it leaves the message (Part 6).

---

## Part 6: Errors and correctness

### How does bob handle errors? Are there exceptions?
No exceptions, and nothing ever unwinds the stack. A message that can fail says so with `fail`, and the caller must handle it:
```bob
msg digit: (c: char) -> int32 {
    if c < '0' or c > '9' {
        fail c;                                  # this message fails with a char
    }
    return (c value - '0' value) asInt32;
}
```
There's no declaration: the compiler sees the `fail` and knows `digit:` can fail with a `char`. A send to it that doesn't handle the failure is a compile error, with the two ways to fix it:
```text
error: 'pop' can fail with 'StackError', and nothing handles it: add 'ifFailed { [e] … }' to the send, or an 'error { [e] … }' section to 'main:' (it can pass the failure on with 'fail e') [sema.unhandledFailure]
```
**Handle it at the send**, with a value to use instead, or by leaving:
```bob
n := self digit: c ifFailed { [bad] 0 };
v := self digit: c ifFailed { return -1; };
```
The clause is one value, or statements that leave: with `return`, with `fail`, or with `break` or `continue` in a loop. It isn't a block, so `return` leaves your message, not just the clause. When nothing uses the send's result, there's no value to supply, and the statements may simply carry on:
```bob
self save: text ifFailed { [e] Console error: "not saved: \(e)\n"; };
```
**Or handle every failure of a message in its `error` section**, which stands in for the rest of the body:
```bob
msg parse: (s: string) -> int32 {
    n := 0;
    for c in s codepoints {
        n := n * 10 + (self digit: c);
    }
    return n;
    error { [bad] Console error: "not a digit: \(bad)\n"; return -1; }
}
```
The section returns a result, or passes the failure on. A bare `fail;` passes on the failure being handled, so a message that only hands failures to its caller ends in `error { fail; }`.

When the sends in the body fail with different types, the section gets them all. `case` tells them apart, and `e` has the named type inside each entry:
```bob
msg start: (path: string) -> int32 {
    text := self load: path;              # can fail with a LoadError
    return self parse: text;              # can fail with a ParseError
    error { [e]
        case e of {
            ParseError: { return -1; }
            LoadError: { fail; }          # passed on; e is a LoadError here
        }
    }
}
```
The compiler checks that every type is covered (or that there's an `else`). To look at the value itself, write another `case` inside the entry.

What *leaves* a message always has one type, so its callers never have to sort them out. It can be an enum, a record, a string, an object and so on. An enum is the usual choice, since it allocates nothing. When the reason needs details, give its members payloads:
```bob
enum LoadError { missing; status: int32; text: string; }

msg load: (n: int32) -> int32 {
    if n = 0 { fail LoadError missing; }
    if n < 0 { fail LoadError status: n; }
    return n;
}
msg tryLoad: (n: int32) -> int32 {
    return self load: n;
    error { [e] case e of {
        LoadError missing: { return 0; }
        LoadError status: { [s] return s; }     # the detail it carried
        LoadError text: { return -1; }
    } }
}
```
`load:` fails with a `LoadError`, whichever member it is, and the `case` must cover them all or have an `else`. Under the hood a failing message returns a flag and the error through a hidden slot, so a failure costs about as much as a return.

`File` operations fail this way too (Part 11). Protocol messages that may fail declare it, `@[fails: SinkError] msg take: …`, because their implementations may not exist yet. Any other message may declare it too. Then the compiler checks that the body and any overrides fail only with that type, and callers handle it even before anything fails. That's worth doing on a library's public messages. An `@[async]` message's failure waits in its task until you `wait` (Part 12).

Because nothing unwinds, a failure never jumps over code, and kernels, drivers and C callbacks can use the same mechanism. The flip side is that bob frames can't be unwound by someone else's exceptions either (Part 15, C functions).

### What should a message fail with?
Start with a plain enum and move down this list only when you need to:

| The caller needs | Fail with | Example |
|---|---|---|
| the reason | an enum | `enum ParseError { empty; badDigit; }` |
| the reason and its details | an enum with payloads | `enum SyntaxError { unexpected: string; endOfFile; }` |
| a family of errors with shared fields and behaviour, handled as one or one by one | a class | `class TimeoutError inherits NetworkError { … }` |

- **Enums** are the default. `case` makes the caller cover every reason, and adding a member shows you every place that has to deal with it. A plain enum allocates nothing, so it works in `@[noalloc]` code. So does one with payloads, as long as none of them can hold a reference (a string, a container or an object).
- **A payload is one value.** Put several details in a record: `unclosed: Place;`. An enum with a record payload can't be printed with `\(e)`, though.
- **Classes** suit a family where most callers treat every member alike (`e describe`) and a few want one in particular. Each class has its own fields, and shared ones go in the base class. They cost an allocation for each failure, so `@[noalloc]` code can't use them.
- **Avoid a bare number or string** except in small programs. The caller can't check that it handled every case, and can only compare text.

Different subclasses reach the caller as their common base class. `case` tells them apart, so there's no need for a `code` or `kind` field to do it:
```bob
class NetworkError { public { host: string; } }
class TimeoutError inherits NetworkError { public { retryAfter: int32; } }
class RefusedError inherits NetworkError { }

msg delayFor: (port: int32) -> int32 {
    return self open: port;                       # fails with a TimeoutError or a RefusedError
    error { [e]
        case e of {
            TimeoutError: { return e retryAfter; }  # its own field
            NetworkError: { return -1; }            # any other
        }
    }
}
```
**An enum or a class?** If callers mostly ask *which* error it was, use an enum: it's cheaper, and every `case` names every reason. If they mostly pass it on, print it or retry whatever it was, use a class. The entry for the base class then takes subclasses you add later too, so callers keep working, but the compiler doesn't show you which ones might want an entry for the new class.

**Wrap errors where your module ends.** A message that uses files, a parser and a network can fail in all their ways, but its callers shouldn't have to know its parts. Give it an error type of its own, with the underlying error as the payload:
```bob
enum ConfigError { file: IoError; syntax: SyntaxError; }

@[fails: ConfigError] msg loadConfig: (path: string) -> int32 {
    return self parse: (File readText: path);
    error { [e]
        case e of {
            IoError: { fail ConfigError file: e; }
            SyntaxError: { fail ConfigError syntax: e; }
        }
    }
}
```
Callers see one type and nothing is lost: `ConfigError file: { [cause] … }` gives them the `IoError` back. Inside a module, where the parts are yours, just let the failure through with `error { fail; }`.

### What is an error-return trace?
At `-O0` (or with `--error-traces=on`), the runtime records where a failure started and each place it passed through. A handler can print it:
```bob
v := 0;
parser term: 0 ifFailed { [e]
    Console writeTrace;
    v := -1;
};
```
```text
bob: error trace, oldest first:
  traces.bob:9:24 in 'Lexer next:': fails
  traces.bob:17:20 in 'Parser term:': caught
  traces.bob:18:21 in 'Parser term:': passes it on
  traces.bob:25:9 in 'traces main:': caught
```
`Console trace` gives the same steps as an array. Traces cost nothing on the success path, and they're off at `-O1` and above unless you ask.

### What are contracts (pre and post)?
A message can state what must be true when it starts and when it returns:
```bob
class Stack {
    private { items: array of: int32; }
    msg push: (v: int32) -> int32 {
        pre { before := items count; check that: v >= 0; }
        items add: v;
        return items count asInt32;
        post { [result] check that: items count = before + 1 because: "push adds one item"; }
    }
}
```
- `pre { }` runs on entry and `post { [result] }` on every normal return. Locals declared in `pre` are visible in `post`, which is how you compare against the old state.
- A false check traps with the condition's text, or the `because:` text when there is one, and where it is:
  ```text
  bob: precondition failed in 'Stack push:': v >= 0 (stack.bob:6:42)
  ```
- They must not change anything, since they can be switched off: `@[contracts: off]` on a message, class or unit, or `bobc --contracts=off`.
- Contracts on a protocol message apply to every implementation. An override, or an implementation of a protocol's message, can't have a `pre` of its own (`sema.preOnOverride`): it would demand more of callers than the message it stands in for. Check in the body and fail instead.

A **guard** turns a precondition into a failure instead of a trap, for checks that callers are expected to handle. Guards are always on:
```bob
msg pop -> int32 {
    pre { check that: items isEmpty isFalse; error { fail StackError empty; } }
    return items removeLast;
}
```
The guard's `[e]` is a built-in `ContractFailure` record (`part`, `text`, `line`, `column`), so `error { fail; }` passes the failed check itself to the caller. It works across modules like any other error type.

`check that: cond because: "…"` also works in ordinary code, as an assertion. The switches that turn contracts off turn it off too.

### What is a trap, and what happens when one fires?
A trap is a bug the program can't continue past: overflow, a bad index, a failed check. It isn't a failure (`ifFailed { }` doesn't catch it). A hosted program prints the reason to stderr and exits with code 101:
```text
bob: runtime trap: index out of range
```
Appendix B lists every trap and its message. An ordinary trap says what went wrong but not where; only a failed contract or `check that:` names the place. On a freestanding system a trap goes to your `Platform` hooks (Part 15). The compiler removes checks it can prove can't fail, and `--explain-dispatch` shows what's left.

---

## Part 7: Types

### What's the difference between a record and a class?
A **record** is a value, like a C struct. It's laid out exactly as C would lay it out, copying it copies the data, and it holds only plain data (no objects, strings or containers):
```bob
record Point { x: int32; y: int32; }

p := Point x: 3 y: 4;        # made by naming its fields in order
q := p;                       # a copy
q.x := 10;                    # p.x is still 3
```
A **class** is a reference type with an identity, managed by reference counting (Part 9). It can inherit, have private members and send messages to `self`. Part 8 covers classes. A rule of thumb: if C would use a struct, use a record.

### What are enums?
```bob
enum Color { red; green; blue; }
enum PciClass : uint8 { storage := 0x01; network := 0x02; display := 0x03; }
```
Members are always qualified (`Color red`), so two enums can both have `red`. An enum is its own type with no conversion to or from integers; `c value` gives the stored number and `Color fromValue: n` gives a `Color?` back. You can loop over one (`for c in Color { … }`), ask `Color count`, and step with `c succ` and `c pred`. `c name` is the member's name as a string, without allocating.

### What are sets of enums?
A set of an enum is a bitmask, like Pascal's sets:
```bob
enum Perm { read; write; execute; }

perms: set of: Perm := [Perm read, Perm write];
perms add: Perm execute;
canWrite := perms includes: Perm write;
```
`+` is union, `-` difference and `*` intersection. It's stored in the smallest integer that holds every member's bit, and `perms value` gives the raw mask. Every member's value must be 0 to 63; for other enums, use `hashtable keys: Perm values: bool`.

### What are subranges, and when are they checked?
A subrange is an integer type with bounds (or an enum's members from one to another: `type Weekday := Day mon to: Day fri;`):
```bob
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
```bob
type PhysAddr := uint64;
type VirtAddr := uint64;
@[alias] type Handle := uint64;
```
`PhysAddr` is a **distinct** type: it has `uint64`'s storage and operators, but it only mixes with itself, so passing a `VirtAddr` where a `PhysAddr` belongs is a type error. Literals adopt it (`base + 0x1000` is still a `PhysAddr`), `p value` gives the `uint64`, and `PhysAddr fromValue: n` makes one. `@[alias]` makes just another name for the same type.

### What are optionals, and how do I deal with `nil`?
A value that might be absent has an optional type, written with `?`:
```bob
maybe: int32? := nil;
next: Link?;                   # nil to start with
```
A non-optional reference is never `nil`, and you can't send messages to an optional. To use the value, test it or unwrap it:
```bob
n := maybe ifNil: 7;           # the value, or 7 when it's nil
next ifNotNil: { [link] link visit; };
if next <> nil { … }
```
`maybe ifNil: 7` is like `??` in Swift or C#: the default is only worked out when `maybe` is nil, so `cache ifNil: self load` loads only on a miss.

Any type can be optional. A class optional is a pointer that may be null, and so is an optional pointer, handle or task; any other optional carries a flag next to the value.

### What is flow narrowing?
After a test proves an optional local or parameter isn't nil, the compiler lets you use it as the value:
```bob
msg sum: (list: Link?) -> int32 {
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
```bob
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
```bob
case t of {
    Token number: { [n] total := total + n; }     # n is a read-only copy of the payload
    Token word:   { [w] names add: w; }
    Token none, Token open, Token close: { }
}

if t is: Token open { depth incr; }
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
```bob
record Parts { low: uint32; high: int32; }
@[union] record Quad { parts: Parts; whole: int64; }     # Windows' LARGE_INTEGER

record Flags {
    @[bits: 3] ready: uint32;      # bits 0-2
    @[bits: 7] count: uint32;      # bits 3-9
}
```
Every field of a union starts at offset 0, so reading one reinterprets the bytes another wrote. Writing a field is safe; reading one needs `unsafe`. Bit-fields follow MSVC's layout on every system, so a record with them can't be passed to C on Linux or macOS. Writing one changes only its bits.

### Does bob have SIMD vectors?
Yes, four types of real lanes, written as values with ordinary operators instead of intrinsics:

| Type | Lanes | Size |
|---|---|---|
| `real64x2` | 2 × `real64` | 128 bits |
| `real64x4` | 4 × `real64` | 256 bits |
| `real32x4` | 4 × `real32` | 128 bits |
| `real32x8` | 8 × `real32` | 256 bits |

```bob
record Particle { position: real64x4; velocity: real64x4; }

a := real64x2 x: 1.0 y: 2.0;
b := real64x2 all: 3.0;
c := a + b * 2.0;                  # lane by lane: 7.0, 8.0
total := c sum;                    # 15.0
second := c at: 1;                 # 8.0; a lane index is checked
p.position := p.position + p.velocity * dt;
```
- **Making one:** `all:` fills every lane; `x:y:` and `x:y:z:w:` name them; `low:high:` joins two 128-bit halves into a 256-bit vector. A vector variable starts at zero.
- **Lanes:** `x`, `y`, `z`, `w` and `at:` read them. A literal index past the end is a compile error, and a computed one is checked. There's no `at:put:`: build a new vector.
- **Arithmetic:** `+ - * /` work lane by lane, with a vector of the same type or a scalar that goes to every lane (`v * 2.0`). Also `negated`, `abs`, `sqrt`, `min:`, `max:`, `sum`, `reciprocalSqrtEstimate`, `low`/`high`, and conversions between types with the same number of lanes (`asReal64x4`).
- **`--cpu=`** picks the instruction set for the whole program: `baseline` (SSE2, the default), `v2` (SSE4.2), `v3` (AVX2, FMA), `v4` (AVX-512) or `native`. A `real64x4` is one AVX instruction with `--cpu=v3` and two SSE instructions without it. A program built for `v3` won't run on a CPU without AVX2. These levels are x86-64's: for macOS, which is arm64, `--cpu=` takes only `baseline`, or `native` on a Mac.
- **Not yet:** integer vectors, comparisons and masks, shuffles, printing, vectors in C signatures, and choosing the instruction set at run time.

In the n-body benchmark written with `real64x2`, the vector loop compiles to the same instructions MSVC gives the C++ version's SSE intrinsics. The whole program takes 7% longer than that version.

### How do I answer several values? What are tuples?
A tuple is a fixed group of values. You write its type as `tuple` and brackets, with or without names. The value is just the brackets.
```bob
msg divide: (a: int32) by: (b: int32) -> tuple [quotient: int32, remainder: int32] {
    return [quotient: a / b, remainder: a % b];
}

r := self divide: 17 by: 5;
Console printLine: r.quotient printString;     # 3
[q, rest] := self divide: 17 by: 5;           # take it apart
[quotient: q2, remainder: _] := self divide: 9 by: 2;   # names checked in order, _ skips
[a, b] := [b, a];                             # swap
for [key, value] in pairs { … }
```
- **Named or not.** `[count: 3, name: "x"]` is always a tuple. `[3, "x"]` is a tuple where one is expected (a declared type, an argument, a result); elsewhere it's an array, so `t := [3, "x"]` is an error that tells you to declare the type or name the elements.
- **Access** is by name: `r.quotient`, and `r.quotient := 4` changes it. On a send, parenthesise: `(self divide: 17 by: 5).quotient`. An unnamed tuple has no `.0`: take it apart instead.
- **Names are part of the type**, and they're checked in the order they were declared, never matched up. A named tuple converts to the unnamed one with the same element types, not back, except that a literal takes its names from where it's going.
- **Values:** a tuple is copied like a record. `=`, `printString` (`[quotient: 3, remainder: 2]`) and hashing work when every element allows them, so tuples can be set elements and dictionary keys. Elements may be objects or strings; they're retained and released as usual.
- **Not for C:** a C signature can't take or return a tuple. Declare a record.

`return a, b;` is an error pointing you to `return [a, b];` with `-> tuple [A, B]`.

### What are the built-in containers? Are they values or references?
| Type | Literal and declaration | Notes |
|---|---|---|
| `array` | `[1, 2, 3]`, `a: array of: int32;` | 0-based, bounds-checked |
| fixed array | `array of: Body by: [0 to: 4]` | stored inline; indexed by its range, so no bounds check |
| `dictionary` | `d: dictionary;` | string keys |
| `hashtable` | `h: hashtable keys: int64 values: string;` | integer, enum, `char`, `bool` and string keys, and payload enums and tuples that `=` can compare |
| `set` | `s: set of: string := ["a"];` | an enum set is a bitmask |

Element types are inferred from a literal or from the first thing stored, so `d: dictionary;` followed by `d at: "one" put: 1;` makes it a dictionary of `int32`. Message parameters spell the type out: `(nums: array of: int32)`.
```bob
a := [1, 2, 3];
a add: 4;
d: dictionary;
d at: "one" put: 1;
n := d at: "two" ifAbsent: { return 0; };     # at: alone answers an int32?
for x in a { … }
a swap: 0 with: 3;                            # exchanges two elements
a sort;                                       # the smallest first
a sort: { [x, y] return x > y; };             # the block says whether x goes before y
```
`sort` needs elements with a `<`: numbers, strings, or objects of a class that declares one. For anything else, say what the order is: `jobs sort: { [x, y] return x rank < y rank; };`. Both change the array they're sent to, and elements that compare equal may change places. Fixed arrays and slices have them too. The block shouldn't use the array that's being sorted: its variable is empty until the sort ends.

**Dictionaries, hashtables and sets have no fixed order.** `for x in s`, `keys`, `values` and `keysDo:` may give the same elements in another order the next time the program runs, on purpose (Part 14). When the order matters, sort first: `names := d keys; names sort;`. An enum set is the exception: it goes by the enum's order. To repeat a run exactly, for example to look into a bug, set the environment variable `BOB_HASH_SEED` to a number.

**Containers are values**, like strings: assigning one gives the other variable its own logical copy.

### What is copy-on-write, and when does a copy actually happen?
Copying a container doesn't copy its elements. The two variables share one buffer until one of them changes it; that one copies first:
```bob
a := [1, 2, 3];
b := a;            # shares a's buffer: nothing copied
b add: 4;          # b copies, then adds; a is still [1, 2, 3]
```
So passing an array to a message, or returning one, never copies it, and a change is never seen through another variable. An empty container allocates nothing.

A fixed array is different: it's stored inline, like a record, so assigning one copies its elements. A record inside one changes in place, and so does a fixed array inside one:
```bob
bodies: array of: Body by: [0 to: 4];
(bodies at: 2).mass := 5.0;
grid: array of: [array of: int32 by: [0 to: 2]] by: [0 to: 1];
(grid at: 1) at: 2 put: 7;
```
Two fixed-array types written the same way are the same type. A large one passed to a message, or answered from one, travels by pointer to a copy, so even a 64 KB array is fine. It still lives on the stack, though, so keep one of a megabyte or so in an object field or a heap `array`.

A fixed array's elements exist from the start, each with its type's default: `0`, `""`, an empty container, a zeroed record. An object has no such default, so a fixed array of objects needs a value, or elements that can be `nil`:
```bob
cars: array of: Car by: [0 to: 3];                     # error: sema.missingInitializer
maybe: array of: Car? by: [0 to: 3];                   # four nils, to fill in later
pair: array of: Car by: [0 to: 1] := [first, second];  # or give every element
```
The same goes for protocols, `Class` and tasks (a fixed array can't hold plain blocks at all), and for tuples: `t: tuple [Car, int32];` needs a value, `t: tuple [Car?, int32];` doesn't. A plain `Task`, `TaskPool` or `Semaphore` variable has no default either. bob doesn't make the objects for you, because that would hide the allocations. A class field of such a type must be given when constructing, and a private one needs an initializer.

### How do constants work?
```bob
@[constant] LIMIT := 10;
@[constant] PRIMES := [2, 3, 5, 7, 11];
@[constant] ORIGIN := Point x: 0 y: 0;
@[constant] mask: uint64 := 0xFF;
```
A constant is computed while compiling (it can call your own messages; Part 13) and embedded in the program. An array constant exists once in read-only memory, however many places use it. A constant written as a bare literal (`LIMIT := 10`) has no fixed type: each use takes the type it needs, as the literal itself would. This is what lets a generated binding's `WM_PAINT := 15` compare with a `uint32` and pass as a `uint8`.

There are no variables that all threads share. A unit-level declaration is either `@[constant]` or `@[threadLocal]`, which gives each thread its own (Part 12).

---

## Part 8: Objects and messages

> **Provisional.** This part is the one most likely to change. `proposals-classes.md` has what's still proposed. What follows is what's built today.

### Does bob support OO programming?
Yes: classes with fields and messages, single inheritance, protocols (interfaces), extensions, and polymorphism. What bob adds is that you can see, and usually avoid, the cost of each send.

### What are messages? Are they Smalltalk's or Objective-C's messages?
Syntactically they're Smalltalk's: a receiver, a selector (the message's name, `at:put:`) and arguments. Semantically they're closer to methods in a statically typed language. The compiler checks every send against the receiver's static type, so sending something a value doesn't understand is a compile error, never a runtime surprise, and then it picks the cheapest way to deliver it. A run-time lookup by the selector's text remains for the one case that needs it: reflection (`perform:`, Part 13). The runtime also has `bob_msgSend`, built the way Objective-C's `objc_msgSend` is, but compiled code doesn't call it today.

### How do I declare a class? What are public and private sections?
```bob
class Rect implements Shape {
    public { w: real64; h: real64; }
    private { label: string; }
    msg init { label := "rect"; }
    msg area -> real64 { return w * h; }
    @[override] msg describe -> string { return label + " " + (self sides) printString; }
    private {
        msg sides -> int32 { return 4; }
    }
}
```
- Fields go in `public { }`, `readable { }` or `private { }` sections, each written `name: Type`, with an optional initial value (`count: int32 := 1;`).
- Messages are declared with `msg`. The selector comes first, then `-> Type` if there's a result. Each part is a keyword followed by its parameter in parentheses, spelled like a local: `msg at: (i: int64) put: (value: int32)` has the selector `at:put:` and uses `i` and `value` in its body. Outside the parentheses is always the selector. When the parameter's name is the keyword itself, write just the type: `msg moveBy: (dx: int32) dy: (int32)` is the message `moveBy:dy:`, with parameters `dx` and `dy`. The `)` ends the type, so a type message needs no brackets there: `(values: array of: int32)`.
- Messages are public unless they're in a `private { }` section.
- Inside the class, fields are plain names (`w * h`). Outside, a public field is reached through a generated accessor, `r w` and `r w := 5`, which compiles to a plain load or store. Private fields can't be reached from outside at all. Code of the class can also use `other.w` on another instance; a subclass uses the accessor, `other w`.
- `@[static] msg …` is a class-side message, sent to the class itself (`Point origin`), with no instance. In it, `self` is the class. Subclasses inherit it.

### How do I let others read a field but not change it?
Put it in a `readable { }` section:
```bob
class Queue {
    readable { count: int64; items: array of: string; }
    msg put: (item: string) { items add: item; count incr; }
}

q: Queue;
q put: "a";
n := q count;        # fine
q count := 0;        # sema.readOnlyField
q items add: "b";    # sema.notAssignable
```
Only the class changes it, and a subclass on its own `self`: the same rule as for private fields. Its constructor can still set it (`Queue count: 3`), so a class with only readable fields and no messages that change them is fixed once it's made. If the field holds an object, that object can still be changed; only the field is protected.

### How do I leave a message to the subclasses?
Declare it without a body:
```bob
class Shape {
    public { name: string := "shape"; }
    msg area -> real64;                              # each subclass defines it
    msg twice -> real64 { return self area * 2.0; }
}
class Circle inherits Shape {
    public { radius: real64 := 1.0; }
    msg area -> real64 { return 3.14159 * radius * radius; }
}
class Tile inherits Shape { public { area: real64; } }    # a public field defines it too

s: Shape;            # sema.abstractClass: 'area' has no body
t: Shape := Circle radius: 2.0;
```
`Shape` is now abstract: you can use it as a type, but only construct its subclasses. A subclass that doesn't define `area` is abstract as well. Defining `area` takes no `@[override]`, because there's nothing to replace. A body with only `pre` and `post` counts as no body, and every subclass's version then runs that contract. In a `case`, an abstract class needs no entry once its subclasses have theirs.

Use a protocol when classes only share what they can be asked. Use an abstract class when they also share fields and code.

### How do I change a field from outside? What's a setter?
`r w := 5` sends `r` the **setter** `w:=`. For a public field the compiler generates it, a plain store. `r` is evaluated once, so `r w := r w + 1` reads the field and writes it back.

A setter is a message like any other, so you can write your own, declared the way it's sent:
```bob
class Counter {
    public { count: int64; }
    msg count := (n: int64) {
        pre { check that: n >= 0; }
        count := n;                 # inside the class, the field itself
    }
}
class Temperature {
    public { celsius: int64; }
    msg fahrenheit -> int64 { return celsius * 9 / 5 + 32; }
    msg fahrenheit := (f: int64) { celsius := (f - 32) * 5 / 9; }
}
```
- A setter takes one parameter and answers nothing. Yours replaces the generated one.
- A subclass can override the getter or setter of an inherited public field, like any message: `@[override] msg name -> string { … }`. `super name` then reads the field itself. (Not for an `@[atomic]` field.)
- A setter with no field behind it, like `fahrenheit`, is a **computed property**.
- A protocol can require one (`msg frame := (r: Rect);`). A public field of that type satisfies it, and so does a getter's requirement (`msg frame -> Rect;`).
- `p count: 5`, without the `=`, would be an ordinary keyword message. Where there's a setter `count`, the compiler says so, and `bobc --fix file.bob` rewrites it.

### What does a message with no result answer?
The instance it operates on. If a message doesn't declare a result, the value of the send is the object you sent it to:
```bob
class Counter {
    public { n: int32; }
    msg bump { n incr; }
    @[static] msg hello { Console printLine: "hello"; }
}

c: Counter;
d := c bump;              # d is c
((c bump) bump) bump;     # so sends can be chained
cls := Counter hello;     # class-side: the instance is the class, as in `cls := Counter`
ys := xs add: 3;          # built-in messages too: the array after the change
```
- The value has the receiver's type where you wrote the send, so a `Circle` stays a `Circle` even when the message comes from `Shape`.
- Used as a statement, `c bump;` costs nothing extra.
- Containers are values, so `ys` is independent of `xs` from then on. That's also why `(xs add: 1) add: 2` is an error: the second `add:` would change a copy.
- Running a block that has no result answers the block.
- Some sends have no instance, so using their value is an error: the program's own messages (`self report`), `Console printLine:`, and C functions with no result.

### How do I create an object?
There's no `new`. There are two ways:
```bob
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
```bob
class Animal {
    public { name: string; }
    msg sound -> string { return "..."; }
    msg speak -> string { return name + " says " + self sound; }
}
class Dog inherits Animal {
    @[override] msg sound -> string { return "woof"; }
}
class Puppy inherits Dog {
    @[override] msg sound -> string { return super sound + "!"; }
}

a: Animal := Puppy name: "Rex";
Console printLine: a speak;          # Rex says woof!
```
A subclass inherits fields and messages and may override messages, keeping their exact signature. `super sound` calls the superclass's implementation directly.

**`@[override]` is required** on a message that replaces an inherited one, and an error on one that doesn't:
- Leave it out and you get `sema.missingOverride`; `bobc --fix file.bob` adds it. So a new message in `Animal` can't silently take over one that `Dog` already had.
- Misspell the message (`@[override] msg suond`) and you get `sema.nothingToOverride`.
- It goes on replacements of a superclass's message (class-side ones too), of a public field's getter or setter, and of a protocol's default.
- It doesn't go on a message a protocol only *requires*, where a misspelt one is an error anyway, nor on `init`, `destroy` and `copy`.

Class-side messages are inherited too, and `self` in them is the class you sent the message to:
```bob
class Animal {
    public { name: string; }
    @[static] msg named: (n: string) -> Self { return self name: n; }
}
class Dog inherits Animal { msg bark { Console printLine: name + ": woof"; } }

d := Dog named: "Rex";    # a Dog, built by Animal's message
d bark;
```
- `Self` as the result means "the class it was sent to". With `-> Animal`, `d` would be an `Animal` to the compiler, and `d bark` an error.
- If `Dog` had a field that must be given, which `named:` doesn't, `Dog named:` would be a compile error naming the field.
- A class-side message with the same types as the inherited one overrides it, and says `@[static, override]`. With other types it's a new message in its place, without the mark, so each class can have its own `owning: (handle: …)`. That's an error only if inherited code sends it to `self`.

A class is a value too. `Class of: Animal` holds `Animal` or any class below it, and understands what they do:
```bob
kind: Class of: Animal := Dog;     # often a field or a parameter
pet := kind named: "Rex";          # a Dog, typed Animal
same := pet class;                 # Class of: Animal; holds Dog
kind name;                         # "Dog": what any Class understands works as well
```
- `cls hello`, `(obj class) hello` and `Dog hello` do the same when the class is `Dog`.
- The compiler checks a send against every class the value can hold. If some subclass can't be built by `named:`, `kind named: "x"` is an error that names it.
- A plain `Class` is any class at all. It understands only the reflection messages (Part 13).

Every class also gets a generated `copy`: a new object of the same class with the same field values (objects inside are shared, not copied), with `init` run again.

### What are private messages, and who is allowed to send them?
"Private" means the same for messages and fields. The code of the class that declares one (its extensions in the same unit included) can use it on any instance of the class:
```bob
class Account {
    private { cents: int64; msg key -> int64 { return cents; } }
    msg isRicherThan: (other: Account) -> bool { return self key > other key; }
}
```
A subclass can use it only on its own `self`; anyone else can't use it at all (`sema.privateMessage`, `sema.privateField`). A `@[shareable]` class is stricter: only `self`, because another task may be using the other object. A subclass can override a private message, and it's dispatched like any other. Reflection never sees private messages.

### What is a protocol? How is it different from a Java interface or a Swift protocol?
A protocol is a class marked `@[protocol]`: a set of messages a class promises to understand.
```bob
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

Compared to Java interfaces, protocols are closer to Java 8's interfaces with default methods. As in Swift, a type conforms only by saying so: with `implements`, on the class or on an extension of it. Unlike Swift, only classes can conform (not records, enums or numbers), the conformance must be in the class's own unit, and there are no associated types. Protocols also carry contracts and declared failures (Part 6). They're the usual extension point between modules; the other is an `@[open]` class (below).

### How do I ask an object whether it understands a protocol, or is a certain class?
Send it `supports:`. Inside the test, the object can be used as that type as well as its own:
```bob
msg greet: (a: Animal) {
    if a supports: Barker {
        a bark;                                  # from Barker
        Console printLine: a name;               # still an Animal
    }
}
```
It works with a class too (`if a supports: Dog { … }`), and it's the only way down from a general type to a specific one: there's no cast that could be wrong. The narrowing follows the same rules as a nil test, so copy a field to a local first. When combining it with other conditions, put it in parentheses: `if a <> nil and (a supports: Dog)`.

To handle several classes, use `case`. Each entry names a class or a protocol, the more specific one first, and the object has that type inside the entry:
```bob
case shape of {
    Circle: { return shape radius * 2; }
    Square: { return shape side; }
    Shape: { return 0; }                         # any other shape
}
```
When the object isn't in a variable, name it in the entry: `case (shapes at: 0) of { Circle: { [c] … } … }`. The `case` must cover every class or have an `else`. A plain `Shape` can exist too, so that means a `Shape:` entry or an `else`, and either one also takes subclasses you add later: the compiler doesn't point at such a `case` when the family grows, as it does for an enum.

The compiler knows every class in the hierarchy, so a test that is always true or never true is an error. Before reaching for `supports:`, see whether the message belongs on the base class: then no test is needed.

### What are extensions? Can I add messages to `int32` or `string`?
Yes. `extends T { … }` adds messages to an existing type:
```bob
extends int32 {
    msg squared -> int32 { return self * self; }
}
extends string {
    msg shout -> string { return self + "!"; }
}
record Size { w: int32; h: int32; }
extends Size {
    msg area -> int32 { return w * h; }
    @[static] msg square: (side: int32) -> Size { return Size w: side h: side; }
}
```
`5 squared` is then a direct call. You can extend a record, an enum, a distinct type, a primitive, `string`, or a class from an imported module. Arrays and the other containers are extended in a `generic` block (below). For a class in the same unit, an extension simply adds to the class (it can also add a conformance: `extends Point implements Describable`).

An extension can't replace something the type already understands (`sema.extensionClash`). That's deliberate: adding a message to `string` can never change what existing code means. Inside a value type's extension, `self` is a copy, so its fields can be read but not assigned (`sema.assignToReadOnly`); answer a new value instead. To change the receiver, say so (next question). An extension can't declare a binary operator either (`sema.cannotExtend`), unless it extends a class of its own unit.

### Where are the messages of `int32` itself defined?
In bob. The messages of the numbers, `bool` and `char` are declared in a bob source compiled into `bobc`, called the core. You don't import it. This is part of what it says about `int32`:
```bob
extends int32 {
    @[intrinsic: "int.add"] msg + (other: int32) -> int32;

    msg min: (other: int32) -> int32 {
        if self < other {
            return self;
        }
        return other;
    }

    @[intrinsic: "int.incr", mutating] msg incr;
    @[intrinsic: "number.convert"] msg asInt64 -> int64;
}
```
`min:` is ordinary bob. `@[intrinsic: …]` names the compiler's own code for a message that has no body: `+` is one `add` instruction, not a call. Only the core can use that attribute (`sema.coreOnly`), and only the core can declare operators for a value type.

To read it, use go-to-definition on `+` or `min:` in an editor that supports it, or open `src/core/scalar.bob`. `src/core/containers.bob` beside it has `sort` and `sort:`.

The core is also a good model for your own types. Declare a distinct type, then say in one `extends` what it understands:
```bob
type Celsius := real64;

extends Celsius {
    @[static] msg freezing -> Celsius { return Celsius fromValue: 0.0; }
    msg asFahrenheit -> real64 { return self value * 1.8 + 32.0; }
    msg isBelow: (limit: Celsius) -> bool { return self < limit; }
    msg clampedFrom: (low: Celsius) to: (high: Celsius) -> Celsius { return (self max: low) min: high; }
    @[mutating] msg warmBy: (degrees: real64) { self := self + (Celsius fromValue: degrees); }
}
```
A `Celsius` already understands `real64`'s own messages, and they answer a `Celsius`: `max:` and `min:` above come from the core. So your `extends` only adds what's particular to the type.

### Is there a `++` or `+=`?
Messages do that: `incr` and `decr` change a number in place, by 1 or by an amount.
```bob
i incr;                # i := i + 1
total incr: 5;         # total := total + 5
box count decr;        # through an accessor too
last := i incr;        # answers the new value
```
They overflow just as `+` and `-` do, and compile to the same code. A subrange traps at its bounds. An enum moves to its next or previous member (`light incr`), without an amount. On an `@[atomic]` integer it's one atomic step. The receiver must be something that can change, so `5 incr` and `(xs at: 0) incr` on an array are errors.

### How do I write a message that changes a number or record?
Mark it `@[mutating]`. Then `self` is the variable the message was sent to, not a copy:
```bob
extends Size {
    @[mutating] msg growBy: (n: int32) { w := w + n; h := h + n; }
    @[mutating] msg clear { self := Size w: 0 h: 0; }
}
```
```bob
s := Size w: 2 h: 3;
s growBy: 1;           # s is 3 by 4
t := s growBy: 1;      # t is the new s, 4 by 5
```
The receiver has to be something that can change: a variable, a field, or an element of a fixed array. `(Size w: 1 h: 1) growBy: 1` and `size growBy: 1` on a parameter are errors (`sema.notAssignable`).

An object's accessors work too: `box size growBy: 1` changes the `size` of `box`, and `bag items add: 3` adds to its `items`. With a public field, the field changes in place. With a getter and setter you wrote, bob runs the getter, changes the value and runs the setter; for a container that copies it each time, so don't do it in a long loop. A getter with no setter is an error, and so is changing a `@[shareable]` object this way from outside: give its class a message that does it.

A value can have setters as well. They always change the value they're sent to, so they need no attribute:
```bob
extends Size {
    msg width -> int32 { return w; }
    msg width := (n: int32) { w := n; }
}
```
`s width := 5` then sets it.

This is Swift's `mutating` and C++'s non-`const` member function. Classes don't need it: any message can change its object.

### Can I define operators like `+` and `<` for my own types?
On a class, yes: a binary message is declared like a keyword message with an operator for its selector.
```bob
class Money {
    public { cents: int64; }
    msg + (other: Money) -> Money { return Money cents: cents + other cents; }
    msg < (other: Money) -> bool { return cents < other cents; }
}

total := (Money cents: 150) + (Money cents: 275);
```
It keeps the operator's precedence, so `a + b * c` still multiplies first. Two exceptions:
- **`=` and `<>` can't be redefined** (`sema.reservedSelector`), and nor can `and`, `or`, `xor`, `shl` and `shr`. On objects they always compare identity. Give a class a keyword message such as `sameAs:` for value equality (next question).
- **Records and the other value types can't have operators of their own**, because they'd need an extension, and only an extension of a class in its own unit can declare one. A record has no `=` at all yet.

### How do equality and hashing work for my own types?
| Type | `=` | Can be a hashtable key or set element |
|---|---|---|
| integers, `bool`, `char`, enums, `string` | by value | yes |
| reals | by value (IEEE) | no |
| enums with payloads | same member, equal payloads (when every payload can be compared) | yes |
| objects | identity, always | no |
| records | not yet | no |
| optionals | only against `nil` | no |

To compare objects by value, give the class a keyword message. A subclass that adds fields first asks whether the other object is its kind too, and then can use that object's fields:
```bob
class Point {
    public { x: int32; y: int32; }
    msg sameAs: (other: Point) -> bool { return x = other.x and y = other.y; }
}
class Pixel inherits Point {
    public { colour: uint32; }
    @[override] msg sameAs: (other: Point) -> bool {
        return (other supports: Pixel) and colour = other.colour and (super sameAs: other);
    }
}
```
Watch the other direction: a plain `Point` compared with a `Pixel` at the same place answers `true`, while the `Pixel` answers `false`. If both must agree, have `Point` compare the classes first: `self class = other class and …`.

Tuples compare element by element, and can be keys when every element can be compared.

What can be a key also answers `hash`, a `uint64`: `name hash`, `42 hash`, `(Token word: "x") hash`. Equal values have equal hashes. Use it for structures of your own, and **don't save it**: the number differs from one run to the next (Part 14). That goes for a constant too: `@[constant] H := "x" hash;` is worked out by the compiler, and isn't what `"x" hash` answers in the program.

There's no way yet to give your own type its own `=` or hash for the containers to use. A class can have a message named `hash`, but it's an ordinary one, and no table sends it. To key a table by a record or object, key it by something that identifies it: a string, an id field, or an enum with payloads (Part 7) holding the fields that matter.

### Can I iterate over my own collection with `for … in`?
Yes: give the class a `do:` that takes a block with one parameter answering `bool`, and stop as soon as the block answers `false`:
```bob
class Playlist {
    private { songs: array of: string; }
    msg add: (song: string) { songs add: song; }
    msg do: (action: block { string -> bool }) {
        for song in songs {
            if (action run: song) isFalse {
                return;
            }
        }
    }
}

for s in list {
    if s = "" {
        break;
    }
    Console printLine: s;
}
```
The loop runs as `list do: { [s] … }`, and its body keeps its loop meaning. Reaching the end or `continue` makes the block answer `true`, and `break` makes it answer `false`. A `return` leaves the message the loop is in, not the block. The loop variable gets its type from the block's parameter, so declare the block type in full: a plain `block` isn't enough here. A `do:` that runs the block again after it answered `false`, or after the loop has ended, traps. The body can't `fail` yet: set a variable, `break`, and fail after the loop.

You can still send `do:` with a block of your own (`list do: { [s] Console printLine: s; return true; };`). Unlike the built-in `do:`, yours isn't inlined. The block is a real closure, but one that doesn't escape lives on the stack and allocates nothing.

### Does bob have generics?
Yes. You write a class once in a `generic` block, with a name standing in for a type, and fill in the type where you use the class:
```bob
generic [T: type] {
    class Stack {
        private { items: array of: T; }
        msg push: (value: T) { items add: value; }
        msg pop -> T? { if items count = 0 { return nil; } return items removeLast; }
        msg count -> int64 { return items count; }
    }
}

numbers: Stack of: int32;
numbers push: 3;
last := numbers pop ifNil: 0;
```
`generic [T: type]` names the blank, and `of:` fills it in. The class inside is ordinary bob: it can have a `do:` for `for … in`, take blocks (`numbers countWhere: { [n] return n > 10; }`), implement protocols, and hold itself (`next: Node?;`). There, its bare name means "with the same types".

A blank needs a name of its own. It can't be called after a type (`int32`, or a class of yours), and in its block no field, message, parameter or variable can have its name.

`Stack of: int32` and `Stack of: string` are two unrelated classes, as if you had written both by hand. The compiler makes them from the block, so sends to them are resolved like any others, and nothing generic is left at run time.

With several blanks, give a list in order, or name them all:
```bob
generic [K: type, V: type] {
    class Pair { public { key: K; value: V; } }
}

entry: Pair of: [string, int32] := …;
same: Pair of: [V: int32, K: string] := entry;      # the same type
```
The brackets are always that list, one item for each blank. To fill a blank with a tuple, say so: `moves: Stack of: tuple [x: int32, y: int32];`.

A type can have a shorter name: `@[alias] type Names := Stack of: string;`.

To make an object, or send to the class itself, put the type in parentheses, or use its alias:
```bob
first := (Pair of: [string, int32]) key: "a" value: 1;
second := Entry key: "a" value: 1;      # with @[alias] type Entry := Pair of: [string, int32];
```
Without the parentheses it's an error, and `bobc --fix` adds them. bob's own types work the same way: `(set of: Perm) fromValue: 5`.

You often don't need a generic class at all:
- **The built-in containers** are generic already, and their element types are inferred.
- **Optionals** (`T?`) and **failures** (`ifFailed { }`) cover what `Optional<T>` and `Result<T, E>` do.
- **Protocols** let one collection hold objects of different classes. A `Stack of: int32` holds only `int32`.

### How do I say what a type must be able to do?
List the messages in `requires`:
```bob
generic [T: type] {
    requires T { msg < (other: T) -> bool; }

    class SortedList {
        private { items: array of: T; }
        msg add: (value: T) { … if value < before { … } … }
    }
}
```
A type fits if it has those messages. It doesn't declare anything, so numbers and strings fit as well as your classes, and an `extends` can add what's missing. Operators are the exception: only a class can have its own `<`, declared in its own unit, so a record never fits a block that asks for one. A field counts too, a class's public one or a record's: `requires T { msg start -> int32; }` takes `record Run { start: int32; length: int32; }`, and the block reads it with `value start`. When it doesn't fit, the error is where you used it:
```text
error: 'SortedList' needs '<', and 'Packet' doesn't have it [sema.genericRequirement]
        list: SortedList of: Packet;
              ^~~~~~~~~~~~~~~~~~~~~
```
The block itself is checked once, on its own, even if nothing uses it. Its code may send a `T` only what `requires` lists. It can also store, pass and return a `T`, and use `T?` and containers of `T`. Anything else is an error in the block:
```text
error: 'T' can be any type, and not every type has '<'; if this class needs it, list it in 'requires T { … }' [sema.notRequired]
```
So you don't get C++'s errors from deep inside a template. A few things depend on the type and are only found when it's filled in, such as `@[noalloc]`. Those errors are at your use too, with a note in the block.

A blank can also ask for a class, with the messages it needs besides:
```bob
generic [M: type] {
    requires M: View { msg text -> string; }

    class Rows {
        private { items: array of: M; }
        msg add: (item: M) { items add: item; item draw; layout place: item; }     # what a View does, and it goes where a View goes
        msg first -> string { return (items at: 0) text; }                         # what's listed
    }
}
```
`Rows of: Label` works if `Label` inherits `View` and has `text`, and `rows` gives back a `Label`, not just a `View`. If you'd list no messages, you don't need a blank: take a `View`. The class has to be an ordinary one for now, not a protocol, a record or a generic class.

Things to know:
- `x: T;` without a value is an error, since not every type has a default. Use `x: T? := nil;`.
- A `T` can be a hashtable key or a set element if `requires` lists both `=` and `hash`:
  ```bob
  generic [K: type, V: type] {
      requires K { msg = (other: K) -> bool; msg hash -> uint64; }

      class Cache {
          private { known: hashtable keys: K values: V; }
          msg at: (key: K) put: (value: V) { known at: key put: value; }
          msg at: (key: K) -> V? { return known at: key; }
      }
  }
  ```
  Then only what can be a key fills it in: `Cache of: [string, int32]` works, and a class or a record is an error where you write it, even one with a `hash` of its own.
- If only one message needs something, let it take a block instead: `msg sort: (before: block { T, T -> bool })`. Then the class still works for every type.

### Can a blank be a number?
Yes. Write its type instead of `type`:
```bob
generic [T: type, size: int32] {
    class RingBuffer {
        private { slots: array of: T? by: [0 to: size - 1]; head: int64; used: int64; }
        msg push: (value: T) -> bool {
            if used = size { return false; }
            slots at: (head + used) % size put: value;
            used := used + 1;
            return true;
        }
    }
}

ring: RingBuffer of: [int32, 64];
```
In the block, `size` is a constant. It can be a whole number, a `bool` or an enum, and what you fill in must be a constant too: `64`, `SIZE` or `SIZE * 2`. Here the slots are stored inside the object, so the buffer needs no memory of its own.

### Can a record or an enum be generic?
Yes, in the same kind of block:
```bob
generic [T: type] {
    record Span { from: T; to: T; }
    enum Found { at: T; nothing; }

    extends Span of: T {
        msg swapped -> Span of: T { return Span from: to to: from; }
    }
}

@[alias] type Days := Span of: int32;
…
week := Days from: 1 to: 7;
back := week swapped;                # a Span of: int32
log: array of: [Span of: int32];
```
Filled in, `Span of: int32` is an ordinary record: a plain value, copied when it's passed.
- **Say which one when you make values.** Outside the block `Span from: 1 to: 7` doesn't say what `T` is. Write `(Span of: int32) from: 1 to: 7`, or name the one you mean with `@[alias]` at unit level, as `Days` does. For an enum it's `(Found of: int32) at: 5`. Inside its own block, `Span` alone is enough.
- **A record still holds only plain data.** `Span of: string` is an error where you write it. An enum can carry a string or an object, so `Found of: string` is fine.
- `T` in a record or as an enum's payload needs no `requires`; only code that sends to it does.

### How do I add a message to every array?
Put an `extends` in a generic block. The array you send to fills in the blank:
```bob
generic [T: type] {
    requires T { msg rank -> int32; }
    extends array of: T {
        msg highest -> T? {
            best: T? := nil;
            top: int32 := 0;
            for each in self {
                if best = nil or each rank > top { best := each; top := each rank; }
            }
            return best;
        }
    }
}

first := jobs highest;
```
An argument can fill in another blank. That's how you write `map:`:
```bob
generic [T: type, R: type] {
    extends array of: T {
        msg map: (change: block { T -> R }) -> array of: R {
            result: array of: R;
            for each in self { result add: (change run: each); }
            return result;
        }
    }
}

titles := jobs map: { [job] return job title; };     # R is string, from the block
```
bob looks only at the receiver and the arguments, never at how you use the answer. An argument that doesn't say (`nil` or `[]`) is an error.

You can extend arrays, dictionaries, sets and hashtables (a blank in them that is a key needs `=` and `hash` in `requires`), and generic classes, records and enums this way. As with any extension, you can't replace a message the type already has. A message can't stand alone in a generic block: it belongs to a class or an `extends`.

### Can a module export a generic class?
Yes. Put the block in its `interface` section, and importers fill it in:
```bob
module lists, 1.0.0
{
    interface {
        generic [T: type] {
            class Stack { … }
        }
    }
}
```
```bob
import lists;
…
words: Stack of: string;       # or lists.Stack of: string
```
- **The source goes with it.** The code is compiled where it's used, so the `.bobi` file holds the whole block, comments too, and anyone with the module can read it. Changing the block's code recompiles importers, unlike changing an ordinary message.
- **It can use only what importers can see.** Names in the block mean what they mean in its module, and using something private is an error when you compile the module.
- **`Stack of: string` is one class** in the whole program, however many modules use it. The linker keeps one copy.
- **No inheriting.** A generic class exported by a module can't inherit a class or be inherited from. It can implement protocols. Within one unit, `class Scores inherits Stack of: int32` works.
- **Records and enums** in the block are exported too. A constant in the `interface` section can't hold one yet; answer it from a message.
- **DLLs.** A bob DLL can export the block, but its interface can't mention a filled-in class. Filled-in records and enums are fine.

### What do generics cost, and what can't they do?
At run time, nothing: a filled-in class runs like one written by hand. Each different set of types adds its own code to the program and its own time to compiling. `bobc --explain-generics` says how much:
```text
prog.bob:12:16: 'Stack of: string' -> 768 bytes in 7 functions
prog.bob:9:14: 'Stack of: int32' -> 512 bytes in 7 functions
prog.bob:20:14: 'array of: Job>>map:' (T: Job, R: string) -> 256 bytes in 1 function
prog.bob:31:12: 'Node of: int32' -> no code of its own (inlined where it's used, or never sent)
```
Build with `-O2` to see what a finished program has.

They're smaller than C++ templates on purpose. A block can't ask what `T` is, and can't have a special version for one type. A running program can use only the classes that were compiled in.

**Not yet:** protocols that require a generic message; default blanks; naming a `requires` list to use it again. `semantics.md` § Generics has the exact rules. [generics.md](generics.md) shows what the compiler and linker do, and compares bob's generics with C++'s, Swift's and Rust's.

### When is a message send resolved at compile time, and when at run time?
Every send is checked at compile time. Then the compiler picks one of these, per send:

| Tier | When | Becomes |
|---|---|---|
| 0, intrinsic | a primitive (`x + 1`), a field accessor, a built-in with an inlined form (`to:do:`, `do:` with a literal block) | inline instructions |
| 1, static | a record, a class-side message, an extension, `super`, or a message nobody below the receiver's class overrides | a direct call |
| 1v, vtable | a message overridden somewhere below the receiver's static class; for `self` in a class-side message, one a subclass overrides | one load from the class's vtable, an indirect call |
| 2, protocol | the receiver's static type is a protocol | a load from the class's table for that protocol, an indirect call |
| 3, dynamic | `perform:` through reflection | a run-time lookup by the selector's text, checked against the message's signature, then an indirect call |

Code you write without reflection never reaches tier 3. In the `Animal` example, `self sound` in `speak` is tier 1v (overridden below `Animal`), `super sound` is tier 1, and `a speak` is tier 1 (`speak` has one implementation).

### What is a closed class hierarchy, and why would I want one?
In bob, a concrete class can only be subclassed **inside its own module**, unless it's marked `@[open]` (next question). Another module can use it, extend it with new messages, or implement its protocols, but it can't inherit from it (`sema.closedClass`).

The reason is the table above. For a send to `s area` with `s: Shape` to become a direct call, the compiler has to know every class that could be behind `s`. If any module compiled later could subclass `Shape` and override `area`, it never could. With closed hierarchies, the module that declares a class always knows all its subclasses, so it can make direct calls where there's one implementation and fixed vtables where there are several, and write those facts into its interface for importers. It also avoids C++'s fragile base classes, since nobody outside can depend on a vtable layout.

The cost: you can't subclass a library's concrete class unless its author marked it `@[open]`. Otherwise you use a protocol plus composition, as Go and Rust do. Inheritance is for reuse inside a module; protocols are the usual extension point between modules.

### How do I let other modules subclass my class?
Mark the class `@[open]`, and each message they may override:
```bob
module ui, 1.0.0
{
    interface {
        @[open] class View {
            public { title: string := ""; }
            @[open] msg draw: (depth: int32) -> int32 { pre { check that: depth > 0; } return depth; }
            msg show -> int32 { return self draw: 1; }
        }
    }
}
```
```bob
import ui;
class Dial inherits View {
    @[override] msg draw: (depth: int32) -> int32 { return (super draw: depth) + 10; }
}
```
`Dial title: "speed"` is a `View` like any other: `show` runs `Dial`'s `draw:`, after checking the contract `ui` wrote. A subclass in another module gets the same `init` and `destroy` chain, and may use `View`'s private fields and messages on `self`, as one in the module can.

Overriding anything else, such as `show`, is `sema.closedMessage`. Each open message is a promise the module has to keep, and it costs a little:
- sends to it go through the vtable;
- it can only fail with what its `@[fails:]` declares, and so can its overrides;
- objects and blocks passed to it go on the heap, because an override nobody has seen might keep them.

A message without a body in an open class is open without saying so, and so is an override of an open message. `@[open]` is for a class in a module's `interface` section, and not for a protocol or a class in a `generic` block (`sema.invalidOpen`).

### How do I see how the compiler dispatched each send?
`bobc --explain-dispatch prog.bob` prints a line for every send, block and allocation, saying how it was compiled and why:
```text
objects.bob:27:61: 'sound' -> tier 1v, vtable slot 0 of 'Animal' (overridden below it)
objects.bob:35:44: 'sound' -> tier 1, direct call to 'Dog>>sound' (super)
objects.bob:50:32: 'area' -> tier 2, itable 'Shape' slot 0 (receiver is a protocol)
objects.bob:63:13: 'Puppy' object 'a' -> stack (it doesn't outlive this frame; no reference counting)
objects.bob:68:37: 'squared' -> tier 1, direct call to the extension message 'int32>>squared'
```
It's how to check that a hot loop does what you think, and the reason the design insists every cost be visible.

---

## Part 9: Memory

### How does bob manage memory? Is there a garbage collector?
No garbage collector. Objects are freed the moment the last reference to them goes away, by **automatic reference counting** (ARC), as in Swift. Values (numbers, records, fixed arrays) live where they're declared. Strings and containers are values that share their storage by reference counting (Part 7). Memory is freed deterministically, at a point you can predict. The built-in `File` uses that to close itself when its last reference goes, and your own classes can do the same with a `destroy` (below).

### What is ARC, and what does it cost?
Each object has a reference count in its header. The compiler inserts the increments (retain) and decrements (release):
- variables and fields own a reference; parameters and `self` borrow one, so passing an object costs nothing;
- a message's result is owned by the caller;
- assigning releases the old value and retains the new one;
- a local is released when the braces that declare it end, however they're left.

The counts are atomic, so objects can be shared between tasks safely. A count can't overflow: an object whose count reaches 2^31 stops being counted and is never freed. The cost is the retain and release calls where references are copied. Much of that never happens, because of the next answer.

### When does an object live on the stack instead of the heap?
When the compiler can prove it doesn't outlive the message that creates it. It isn't returned, stored in a field or container, captured by an escaping block, or passed to a message that keeps it. The analysis covers the whole program, including recursion and modules (their interfaces record what each message keeps). Such an object goes in the stack frame, with **no reference counting at all**: no retains, no releases, no free.
```text
objects.bob:65:13: 'Owner' object 'o' -> stack (it doesn't outlive this frame; no reference counting)
```
Objects up to 4 KB qualify. `@[stack] x := C f: …;` makes it a requirement: if the object escapes, it's a compile error at the place it escapes, with the reason. `@[heap]` forces the heap. `obj isOnStack` asks at run time. One case always uses the heap: an object built through `self` or a class value (`self name: n`, `kind named: "Rex"`) when the class has subclasses, because its size isn't known there.

### What are weak and unowned references? How do I break a reference cycle?
Reference counting can't free a cycle: a parent that holds its children, each holding the parent, keeps every count above zero. Mark one direction as not owning:
```bob
class Node {
    public { name: string; children: array of: Node; }
    private { @[weak] parent: Node?; }
    …
}
```
- **`@[weak]`** doesn't keep the object alive, and reads as `nil` once it's gone, so its type must be optional.
- **`@[unowned]`** doesn't keep it alive either, but keeps its non-optional type. Reading it after the object is gone traps. Use it when the other object always outlives this one.

Both go on a field or a variable declaration: `@[weak] me := self;` lets a stored block refer to its owner without a cycle.

A block that uses `self` or its fields, and that `self` holds, is the cycle people make most, so it's a warning (`sema.blockHoldsSelf`):
```bob
onPress := { clicks := clicks + 1; };    # the button holds the block, and the block the button
```
`bobc --fix` rewrites it when the block answers nothing:
```bob
@[weak] me := self;
onPress := {
    owner := me;
    if owner = nil { return; }
    owner clicks := owner clicks + 1;
};
```
It's also found when the block goes into a container of `self`, or to a message that stores it in an object `self` holds, in another module too. `semantics.md` "Blocks that hold `self`" has the rules.

In a generic block they work on a blank too: a `class Listener` with `@[weak] target: M?;` can be filled in with any class, and with anything else it's an error where you fill it in.

### What is the leak report?
When a hosted program ends with objects still allocated, the runtime says so on stderr:
```text
bob: leak: 2 object(s), 96 bytes still allocated at exit
```
In bob that almost always means a reference cycle you need to break with `@[weak]`. The test suite requires every program to finish without one.

### What is the tracked allocator?
bob's runtime has its own allocator, not the C runtime's `malloc`. It gives each thread its own heap with no locking, sorts blocks into size classes, returns empty memory to the OS, and counts what's live for the leak report. **Every block is zeroed** before it's handed out. That's a deliberate safety measure, and it's why a new object or container never holds stale data. On a freestanding system the same allocator takes its pages from your `Platform` hooks (Part 15).

### Can I use raw pointers? What are slices?
Yes, inside `unsafe` code:
```bob
unsafe {
    p: pointer to: uint32 := counter address;
    p contents := 5;
    q := p advancedBy: 1;
}
```
- `pointer to: T` points at one `T` and is never null; `[pointer to: T]?` may be. `volatilePointer to: T` makes every access a volatile load or store, for memory-mapped hardware.
- A pointer can only point at plain data (numbers, records, fixed arrays), never at an object, string or container. So nothing reached through a pointer needs reference counting, and a pointer can't keep an object alive behind ARC's back.
- Making a pointer (`address`, `asPointer`) and using one (`contents`, `p.x`, `advancedBy:`) need an unsafe region. Holding, passing and comparing them don't.
- A pointer to a local can't outlive its frame: returning it or storing it is a compile error (`sema.pointerEscapes`).

A **slice**, `slice of: T`, is a pointer plus a count: a bounds-checked view of memory it doesn't own. Making one (`p slice: n`) is unsafe; using one is not. It's the way to pass a large buffer without copying it. It understands `count`, `isEmpty`, `at:`, `at:put:`, `swap:with:`, `sort` and `sort:`, and `for … in` goes over it.

### How do I control alignment?
`@[align: n]` raises alignment, on a record, a record field or a variable; `@[packed]` removes padding from a record:
```bob
@[align: 64] record CacheLine { counter: int64; }
@[packed] record Header { tag: uint8; length: uint32; }
@[align: 4096] page: array of: uint8 by: [0 to: 4095];
```
Layouts follow C's rules, and `T meta size` and `T meta alignment` tell you the result. Heap storage is only 16-byte aligned, so a type that needs more can't be a class field or a container element (`sema.alignTooLarge`).

### What is `@[noalloc]`?
A message marked `@[noalloc]` is checked, through everything it calls, to never allocate, retain or release a heap object (phase 16). Interrupt handlers and `Platform` hooks get the same check without the attribute. Part 15 has the details and an example.

### How do I clean up resources other than memory?
Two ways, depending on whether the resource has an owner.

**A class that owns it gets a `destroy`.** It runs when the object goes away: when its last reference goes, or, for an object on the stack, when its variable's scope ends. It runs before the fields are released, so they're all still there:
```bob
class Socket {
    private { handle: int64; }
    msg destroy { Net close: handle; }
}
```
Every path cleans up, failures included, and nothing is written where the object is used. In a class hierarchy each class's own `destroy` runs, subclass first. You can't send `destroy`, and it can't fail out or keep `self`. A class with a `destroy` has no automatic `copy`, since two copies would both release the one resource: write a `copy` that makes a real duplicate if you need one. `File` closes its handle this way.

**Anything else gets a `defer`.** It runs when the enclosing block is left, by any route (falling off the end, `return`, `fail`, `break`, `continue`), in reverse order:
```bob
base := self pages: count;
defer ifFailed { [e] self free: base; }      # only if this block is left by a failure
file := self open: path;
defer { file close; }                        # always
…
return base;                                 # success: the pages are handed over
```
The body sees variables as they are when the block is left. So if you checked `x <> nil` before the `defer` and assign `x` after it, the body has to check again.

`defer ifFailed` runs only when the block is left by a failure; `[e]` is the error. Use `defer` for what has no owning class: raw pages, borrowed handles, C memory, and actions that aren't resources at all (restoring a setting, re-enabling interrupts). A defer's body can't leave its block itself.

Variables are released, and stack objects destroyed, when the block that declares them ends, after its defers: `{ f := Socket …; … }` closes the socket at the `}`.

---

## Part 10: Text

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
```bob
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
Because every language that has one picks one answer: bytes in Rust and Go, UTF-16 units in Java, C# and JavaScript, code points in Python, graphemes in Swift. Code that assumed another breaks on the first emoji or accented letter. `s length` is an error that tells you the choices:
```text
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
```bob
raw := s toUtf8;                             # array of: uint8
back := string fromUtf8: raw;                # string?, nil if not valid UTF-8
fixed := string fromUtf8Lossy: raw;          # each bad byte becomes U+FFFD
```
For C strings there are `string fromCString:` and `fromUtf16:` (Part 15). Since a `string` is always valid UTF-8, code that takes one never has to check it again.

### How do I format numbers into strings?
`x printString` works on numbers, `bool`, `char`, enums (the member's name) and strings, and interpolation uses it. Reals print up to 15 significant digits. **Not yet:** format specifiers (width, precision, hex).

### How do I turn a string into a number?
There's no built-in parser yet, so write one as an extension; it's short, and its failures are checked like any other:
```bob
enum ParseError { empty; notADigit; tooBig; }

extends string {
    msg asInteger -> int64 {
        if self isEmpty {
            fail ParseError empty;
        }
        n: int64 := 0;
        for c in self codepoints {
            if c < '0' or c > '9' {
                fail ParseError notADigit;
            }
            if n > 922337203685477579 {
                fail ParseError tooBig;
            }
            n := n * 10 + (c value - '0' value) asInt64;
        }
        return n;
    }
}

port := (args at: 0) asInteger ifFailed { [e] 8080 };
```
The `tooBig` test keeps `n * 10 + 9` inside `int64`, so the arithmetic can't trap. Parsing reals, signs and other bases is the same pattern, with more cases.

---

## Part 11: I/O and the runtime

### How do I print to the console and read input?
```bob
Console printLine: "n = \(n)";       # stdout, with a newline
Console print: "no newline";
Console error: "to stderr\n";
line := Console readLine;            # string?, nil at the end of input
```
Output is UTF-8. A Windows console's input is converted from UTF-16, and invalid bytes become U+FFFD.

### What does a program get from its environment?
- **Arguments:** `main: (args: array)` gets the command-line arguments after the program's name. On Windows they're split by the Windows rules and converted to UTF-8. On Linux and macOS they're as the system passes them, with bytes that aren't UTF-8 replaced by U+FFFD.
- **Exit code:** what `main:` returns. A trap exits with 101.
- **Standard input:** text only, a line at a time with `Console readLine`. There's no binary stdin yet; to read bytes, read a file.
- **Environment variables:** none yet. A C import of `GetEnvironmentVariableW`, or of C's `getenv` on macOS, works in the meantime (Part 15).
- **Stack overflow** always ends the program: deep enough recursion, or a local value near the size of the stack. On Linux and macOS it's a trap, `stack overflow`. On Windows it isn't one yet: Windows ends the process with `0xC00000FD` and no bob message. There the first thread and task threads have 1 MB, unless `ThreadOptions stackSize:` says otherwise.

### How do I read from and write to disk?
`File` operations can fail, and they fail the ordinary way (Part 6) with an `IoError`: `notFound`, `accessDenied`, `alreadyExists`, `invalidUtf8`, `closed` or `other`. So each one is handled at the send or in an `error` section:
```bob
File write: "first line\n" to: path ifFailed { [e] return 1; };
log := File open: path mode: FileMode append ifFailed { [e] return 2; };
log write: "second line\n" ifFailed { };
log close;
text := File readText: path ifFailed { [e] return 3; };

msg lengthOf: (path: string) -> int64 {
    text := File readText: path;
    return text codepoints count;
    error { [e] return if e = IoError notFound { 0 } else { -1 }; }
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
```bob
start := Clock nanoseconds;              # monotonic, for measuring
now := Clock wallNanoseconds;            # since 1970-01-01 UTC
spent := Clock nanosecondsToRun: { self work; };
```
A `Duration` is a distinct `int64` of nanoseconds, made by naming a unit: `5 milliseconds`, `2 seconds`, `500 microseconds`. Being distinct, it doesn't mix with plain numbers, so `t wait: 5` is an error that asks for a unit. `d asNanoseconds` gets the number back.

### What is in the bob runtime, and why doesn't it use the C runtime?
The runtime (`src/runtime`) is bob's own: reference counting, the allocator, strings and Unicode, containers, the dispatch and reflection tables, tasks and locks, console, files and clock, traps and the leak report. It's written in C++ without exceptions, RTTI or the standard library, and on Windows it links with no C runtime at all. A Windows program imports only `kernel32`, and only the functions listed in one reviewable file, `kernel32.def`. On Linux the runtime calls glibc, and on macOS libSystem, as the way into the OS; those functions are listed too, in `libc.map` and `libSystem.tbd`.

There are three reasons. Programs are small and start fast (an empty program runs in about 2 ms). Every dependency on the OS is in one thin platform layer, which is what makes freestanding programs and ports possible. And the same core runs inside the compiler, so compile-time code behaves exactly as it will at run time.

---

## Part 12: Concurrency

### Does bob support threads?
Yes, through **tasks**: a block started on a pool of threads, whose result you collect later. bob doesn't hand you raw threads; it hands you tasks plus a few safe ways to share data, and checks at compile time that nothing unsafe crosses between them.

### What is a `Task`? What do `start` and `wait` do?
```bob
t := { return self sumTo: 1000; } start;    # Task of: int64, already running
total := t wait;                             # blocks until it's done
```
`start` runs the block on the default pool (one worker per processor) and answers a `Task of: R`, where `R` is the block's result. `wait` blocks until it's done and answers the result. A task is a value: keep it in a variable, a field or an array of tasks, and wait on it as often as you like. `startOnNewThread` gives a long or blocking task a thread of its own.

When a block starts, it **copies** what it captures. It can't assign a captured variable (`sema.startedBlockAssigns`), and later changes by the starting code don't reach it, so a task never shares a mutable variable with its parent by accident.

### Why is there no `async`/`await`?
Because it splits a language in two: an `async` function can only be awaited from another `async` function, so it spreads through a codebase (this is called function colouring). In bob, `wait` is an ordinary send that blocks the task calling it. When a pool worker blocks in `wait`, the pool starts another worker, so blocking doesn't starve it. Any message can start tasks and wait on them, and nothing changes in its callers.

### How do timeouts work?
```bob
maybe := t wait: 500 milliseconds;                    # int64?, nil if not done yet
total := t wait: 2 seconds ifTimedOut: { return 0; };  # or a stand-in value
done := t isDone;                                     # never blocks
```
A timeout stops the waiting, not the task.

### What is structured concurrency (`Tasks run:`)?
`Tasks run:` starts a group of tasks and doesn't let the code continue until all of them have finished:
```bob
total := Tasks run: { [group]
    a := group start: { return self sumTo: 100; };
    b := group start: { return self sumTo: 200; };
    return a wait + b wait;
};
```
Every way out of the block waits first: its end, a `return`, or a failure inside it that goes on to the message's `error` section or its caller. So a task started in a group can't be left running by accident. The group parameter is only usable directly inside its block. `Tasks run: { … } on: pool` starts them on a particular pool.

### What does `@[async]` on a message do?
Sending an `@[async]` message starts its body as a task and answers the `Task` at once. The send is marked `async`, so you can see where a task starts:
```bob
@[async] msg slowSquare: (n: int64) -> int64 { return n * n; }

sq := async self slowSquare: 12;                    # Task of: int64
v := sq wait: 2 seconds ifTimedOut: { return 0; };
w := (async self slowSquare: 3) wait;
```
Leaving the mark off is a compile error, and so is putting it on a send that isn't `@[async]`; both come with a fix-it (`bobc --fix`). Nothing else changes: the message sending it needs no mark, and waiting is an ordinary send. To run some other work on another thread, start a block: `{ … } start`.

It's allowed on program messages, class-side messages and value-type extensions, and on instance messages of `@[shareable]` classes, where `self` is safe to share. The arguments are copied when the task starts.

**An `@[async]` message can fail.** The task keeps the failure, and waiting for it is what fails:
```bob
@[async] msg load: (path: string) -> Config { … fail ConfigError missing; … }

t := async self load: "app.cfg";                    # Task of: Config fails: ConfigError
c := t wait ifFailed { [e] Config defaults };
d := t wait: 2 seconds ifFailed { nil };          # Config?: nil if it failed or is still running
```
- `wait`, `wait:` and `wait:ifTimedOut:` fail with the message's error, and you handle them like any failing send: `ifFailed { }`, or the message's `error` section. `isDone` doesn't fail.
- Every wait gets the error, so waiting twice is fine.
- The type is written `Task of: R fails: E` (`Task fails: E` with no result) for a field or a parameter. It doesn't mix with a plain `Task of: R`, so the failure can't be lost by storing the task.
- Starting one and throwing the task away, `async self load: p;` as a statement, is a compile error (`sema.droppedFailure`), since nothing could see the failure. A task you keep but never wait on drops its error, as in C++, Swift and Delphi.
- The error crosses threads, so it must be shareable, like the result.
- Swift is the closest relative: `Task<Success, Failure>` and `try await task.value`. bob infers the failure, where Swift has you write `throws` or, since Swift 6, `throws(E)`.

### What is a `@[shareable]` class? Is it an actor?
It's close to one. A shareable object can be used from many tasks, and its messages run **one at a time**:
```bob
@[shareable] class Account {
    public { balance: int64; }
    msg deposit: (n: int64) { balance := balance + n; }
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
```text
error: … its field 'cache' can't be shared: … [sema.notShareable]
```
There are no variables all threads share, so nothing else can reach two tasks at once. Code inside `unsafe` is outside the check.

### What about mutexes and condition variables?
They're fields, so data and its lock can't be separated:
```bob
class Stats {
    public { @[atomic] hits: int64; }
    private { @[mutex] words: dictionary of: int64; }
    msg hit -> int64 { return hits add: 1; }
    msg note: (w: string) {
        words use: { [t] t at: w put: (t at: w ifAbsent: { return 0; }) + 1; };
    }
}
```
- **`@[atomic]`** holds an integer, `bool`, enum or pointer. Every read and write is atomic. Updates go through `incr`, `decr`, `add:`, `subtract:`, `exchange:` and `compare:swap:`. Writing `hits := hits + 1` is an error, because it's two steps.
- **`@[mutex]`** holds any shareable value, and can only be reached inside `use: { [v] … }`, which holds the lock while the block runs and unlocks on every way out. You can't forget to lock it, or keep a reference past the unlock.
- **`waitUntil: { [v] return condition; } then: { [v] … }`** on a mutex field is the condition variable: it waits, without holding the lock, until the condition is true, then runs the second block with the lock held.
- **`Semaphore count: n`** limits how many tasks do something at once: `gate use: { … }`, or `acquire` and `release`.
- **`@[spinLock]`** is for freestanding kernels: it turns interrupts off while held, so an interrupt handler can share data with ordinary code (Part 15).

A class whose every field is `@[atomic]` or `@[mutex]` is shareable without `@[shareable]`, and its messages run concurrently.

### What are task pools, and when do I need `startOnNewThread`?
The default pool suits computation. For blocking work (disk, network) or to limit how many tasks run at once, make a pool:
```bob
io := TaskPool threads: 4;
t := io start: { return self fetch: url; };
```
A pool with one thread runs its tasks one at a time, in order. Unlike the default pool, its workers aren't replaced when they block, so the limit holds. `startOnNewThread` is for a long-running task that shouldn't hold a pool worker at all.

### How do I name a thread, or give it a priority, a bigger stack or a COM apartment?
Pass `ThreadOptions`, with only the fields you need:
```bob
audio := { self renderLoop; } startOnNewThread: (ThreadOptions name: "audio" priority: ThreadPriority realtime);
```
| Field | Example |
|---|---|
| `name` | `"audio"`, for debuggers and profilers |
| `stackSize` | `1048576` (bytes) |
| `priority` | `ThreadPriority idle`, `low`, `normal`, `high` or `realtime` |
| `processors` | `[0, 1]`: run only on these. On macOS only all of them are taken: Apple's arm64 can't keep a thread on some |
| `apartment` | `ComApartment sta` or `mta`: COM is set up before the block runs and closed after its last object is gone. Only on Windows: elsewhere it's an error outside `if Target os = TargetOs windows { … }` |

Inside `Tasks run:`, write `group start: { … } onNewThread: options`. An `sta` thread must run its own message loop. Bad options trap, and so does a thread that the system can't create.

### A C function wants the thread's handle. How do I get it?
```bob
audio := { self renderLoop; } startOnNewThread;
unsafe (self setPriorityBoost: audio nativeHandle disabled: 1);
```
The task keeps the handle open for as long as you hold the task. `Thread current nativeHandle` is the running thread's, open until that thread ends. When the C side keeps the handle longer, use `audio duplicateNativeHandle`: it answers a `NativeThread`, which closes its handle when you let it go. Tasks on a pool have no thread of their own, so asking one for a handle traps.

### How do I know which thread my code runs on?
`Thread current` answers a `ThreadId`, a value you can compare, store and print:
```bob
home := Thread current;
…
check that: Thread current = home because: "windows belong to the thread that made them";
```
No two threads get the same id, not even one after the other. That's all it does: there's no `Thread` class to start or stop threads with, because tasks do that. The name `Thread` is taken, so a class of your own needs another.

### Can each thread have a variable of its own?
Yes, at unit level:
```bob
@[threadLocal] scratch: array of: uint8;
```
Every thread that uses `scratch` gets its own, made on first use and released when the thread ends. It's for buffers worth reusing and for counters, where passing one along would be a nuisance.

- **A pool's worker keeps its value for the next task that runs there**, so clear it before you rely on it. State that belongs to one task goes in a variable of the task.
- **It holds only what tasks can share**: numbers, strings, containers and records of those, and `@[shareable]` objects, but no plain objects or blocks.
- **Other units can't see it.** Export a message instead.
- `@[noalloc]` code can't use one.

### How do I keep some work on one thread, such as a UI thread?
Give that thread a name, an *executor*, and say what runs on it:
```bob
@[executor] ui;
@[threadLocal] lines: array of: string;

@[runsOn: ui, async] msg show: (line: string) { lines add: line; }

msg main -> int32 {
    ui run: {
        {
            defer { ui stop; }
            async self show: self load;
        } start;
        ui runUntilStopped;
    };
    return 0;
}
msg load -> string { return "loaded on a worker"; }
```
`ui run: { … }` makes the running thread `ui` until the block ends. `runUntilStopped` does what other threads send, in order, until someone sends `ui stop`. The `defer` makes sure of that, however the worker leaves its block.

- **A `@[runsOn: ui]` message can't run anywhere else.** A plain send needs code that is known to be on `ui`, or it's a compile error. If the message is `@[async]` too, any thread can send it with `async`, and it waits for `ui`.
- **With a loop of your own**, such as a Win32 message loop, write `ui run: { … } wakeWith: { … }`. bob runs the second block, on the sender's thread, when there's something to do. Post your loop a message there, and send `ui runPending` when it arrives.
- **Sending work to `ui` when nobody runs it traps**, since it would never be done.

Most often a whole class belongs to the thread:
```bob
@[runsOn: ui] class Label {
    public { title: string; }
    @[async] msg rename: (t: string) { title := t; }
}
```
- **On `ui`, use it like any object.** There are no locks and no turns.
- **Any other thread can hold a `Label` and pass it on, but not touch it.** It can only send `async label rename: "done"`. Making one, reading `label title` or sending a plain message there is a compile error.
- **`destroy` runs on `ui` too**, even when another thread lets go of the last reference.
- **Subclasses belong to `ui` as well.** A class can't be `@[shareable]` and `@[runsOn:]` at once.
- **When C calls you back**, as in a window procedure, the compiler can't know which thread it is. Write `ui assume: { label paint; };`, which checks and traps if you're wrong.

`examples/win32/worker.bob` is a whole program: a window that a worker thread updates.

### How can I deadlock, and how do I avoid it?
Waiting on your own queue (`(async self later) wait` inside a shareable object, or for a task queued for the executor you're on) is a compile error where the compiler can see it. Most other self-deadlocks trap instead of hanging: re-entering a shareable object or a mutex you already hold, waiting on a one-thread pool for a task queued behind you on it, and waiting with no other task running to wake you. Appendix B lists the trap messages.

What can still deadlock is two objects or locks taken in opposite orders by two tasks, or tasks on a small `TaskPool` waiting for tasks queued behind them. The usual rules apply: take locks in a fixed order, keep `use:` blocks short, and don't wait on tasks queued on your own pool.

---

## Part 13: Compile time and reflection

### Can I run code at compile time?
Yes, and it's ordinary bob. The compiler compiles it with the same code generator and runs it in a JIT inside the compiler, against the same runtime:
```bob
msg squaresUpTo: (n: int32) -> array of: int32 {
    out: array of: int32;
    for i in 0 to: n {
        out add: i * i;
    }
    return out;
}

@[constant] SQUARES := tables squaresUpTo: 15;     # computed once, while compiling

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
| `x meta typeName` | `"array of: int32"`, `"block { int32 -> bool }"` … |
| `T meta count` | members of an enum, elements of a fixed array, fields of a record |
| `Color meta members` | `array of: Color` |
| `T meta fields` | `array of: FieldMeta` (`name`, `typeName`, `offset`, `size`) |
```bob
for f in Header meta fields {
    Console printLine: "\(f name) at \(f offset), \(f size) bytes";
}
```
**Not yet:** generating code from `meta` (unrolling a loop over fields into code, or making new messages or classes) and `compiler readFile:`.

### Does bob have run-time reflection? What are the security levels?
Yes, gated by four levels, each adding to the one before:

| Level | What the binary contains | What you can do |
|---|---|---|
| `none` | only what dispatch needs | `obj class`, compare classes |
| `identity` | class names, superclasses, selectors | `name`, `superclass`, `isKindOf:`, `respondsTo:` |
| `introspect` (default) | public fields and messages with types and offsets, protocols | `fields`, `messages`, `protocols`, read public fields |
| `invoke` | the means to call messages by name | `perform:`, write fields, `new`, `Class named:` |

What a level doesn't need isn't in the binary at all, which matters for size and for attack surface. Set it per class (`@[reflect: invoke] class Rect`), per unit, or cap a whole build (`bobc --reflect-max=none` for firmware). Private members never appear at any level.
```bob
c := box class;
c name;                                    # "Rect"
c qualifiedName;                           # "shapes.Rect"
c respondsTo: "area";                      # true
for m in c messages { … }                  # selector, argument types, result type
w: int32 := c get: "w" of: box;            # the result type comes from context
```

### What is a `Reflector`, and why do I need one to call `perform:`?
Reading through reflection is harmless; acting through it (`perform:`, `set:of:to:`, `new`, `Class named:`) can do anything. Those four, and `Library load:` and `Library loadImage:` (Part 15), only compile in a program whose `main:` declares a `Reflector` parameter:
```bob
msg main: (args: array) reflector: (r: Reflector) -> int32 {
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

## Part 14: Safety and `unsafe`

### What does safe bob code guarantee?
Code outside `unsafe` can't corrupt memory, except by overflowing the stack of a freestanding program (below). The rules behind that are each covered somewhere in this book. Collected:
- **No null.** A reference, pointer or handle is never nil unless its type is optional, and an optional must be tested or unwrapped before use (Part 7). A pointer the program makes from a number is checked: `asPointer` traps on zero or misalignment.
- **No uninitialised memory.** Every variable starts with a value; new objects and every heap block are zeroed (Part 9). A type with no zero value (an object, a block, a pointer) must be given one.
- **Bounds.** Arrays, slices, strings' `bytes at:` and vector lanes are checked. A fixed array indexed by its own range needs no check.
- **Arithmetic.** Overflow, division by zero, bad shifts and conversions that don't fit trap (Part 4). Writes into a subrange are checked.
- **Lifetimes.** Reference counting frees an object only when nothing refers to it, `@[unowned]` traps if read too late, and a pointer to a local can't outlive its frame (`sema.pointerEscapes`). A pointer can only point at plain data, so nothing reached through one is reference counted.
- **No data races.** Everything that crosses between tasks must be shareable, a started block copies what it captures, and there are no variables all threads share (Part 12).

A violation is a trap (exit code 101 when hosted), never a silent corruption. Traps aren't failures: nothing catches them.

### Can someone slow my program down by choosing its keys?
Not in the usual way. A table is fast because its keys spread over its slots. If the hash of a key were public, someone who sends your program its keys (the fields of a request, the names in a file) could pick thousands that all land in one slot, and each lookup would walk past all of them. So bob makes its hashes with a **seed**, a random number that each run of a program picks as it starts. Dictionaries, hashtables, sets and `hash` all use it. That's why tables have no fixed order.

- **`BOB_HASH_SEED=7`** in the environment gives the seed, so that a run can be repeated exactly. It takes a whole number from 0 to 18446744073709551615. With anything else the program says so on standard error and picks its own. Don't set it where others choose the keys.
- **Compile-time code and freestanding programs have a fixed seed.** The compiler's, so that building twice gives the same program. A freestanding program has nowhere to get a random number from, so don't let strangers choose its keys.

### Can someone make my program load their DLL?
Not by leaving one where the program happens to run. Windows, asked for `plugin.dll`, also looks in the current directory and in every directory of `PATH`. Start a program from a downloads folder, and a file there with the right name would run as part of it. So `Library load: "plugin.dll"` looks only beside the program and in Windows' system directory, for the DLL and for the ones it needs, and fails with `IoError notFound` otherwise.

With a path you decide: `Library load: "C:\\tools\\plugin.dll"`. Prefer a full path. A relative one still depends on the current directory and `PATH`, and so do the DLLs needed by one you load by path. A loaded DLL can do anything the program can, so load only what you trust.

That's Windows. On macOS a bare name is looked for in the same two kinds of place: beside the program, then in the system's folders (`/usr/lib` and `/System/Library/Frameworks`). A relative path there starts from the current directory.

### What does `unsafe` unlock?
`unsafe` is a keyword written just before what it marks: a message (`unsafe msg …`, after any attributes: `@[noalloc] unsafe msg …`), a statement group (`unsafe { … }`) or a parenthesised expression (`unsafe ( … )`). Blocks written inside it count too, C function pointer blocks included. Anywhere else `unsafe` is an ordinary name. There's no unsafe module. (The older spelling `@[unsafe]` is an error now; `bobc --fix` rewrites it.) Inside it, and only there, you can:
- make a pointer (`address`, `asPointer`) and use one (`contents`, `contents :=`, `p.x`, `advancedBy:`);
- make a slice from a pointer (`slice:`); using a slice is safe;
- read a field of a `@[union]` record (writing one is safe);
- call a C function or a `cFunction` pointer, and ask a task for its thread's `nativeHandle`;
- forge a handle from a number (`HWND fromValue: n`), make a `cFunction` from an address (`Op fromValue: n`), or turn C text back into a `string` (`string fromCString:`, `fromUtf16:`);
- use I/O ports and the privileged `Cpu` instructions (`cli`, `hlt`, control registers, MSRs …). User-mode ones such as `cpuid:` and `timestamp` need no `unsafe`.

Unsafe code is also outside the check that only shareable values cross between tasks. Holding, passing and comparing pointers is safe; only making and dereferencing them isn't. Each use is `sema.unsafeRequired` until it's in an unsafe region, so a code reviewer can find every one with a search.

### What can unsafe code break?
The compiler can't check what unsafe code does, and these are the ways it can break what the safe parts rely on:
- **Writing through a pointer or a union** can put a value in memory that its type doesn't allow: a subrange out of range, an enum that isn't a member. The compiler trusts those types, and removes checks it has proven unnecessary from them, so later code can index past an array or skip a trap it would have taken.
- **Reading a union** reinterprets bytes another field wrote. That gives meaningless bits, but can't break memory safety on its own: a union holds only plain data, so there's no reference count or trusted pointer in it.
- **A forged pointer or handle**, or a wrong C declaration, can point anywhere.
- **Storing nil through a pointer** to an optional local defeats flow narrowing, so the compiler never narrows a local whose address has been taken.
- **A foreign exception** (C++, SEH or `longjmp`) unwinding through bob frames skips their cleanup: references leak, and `@[mutex]` locks and shareable objects' turns stay held. C and C++ code must catch its own exceptions (Part 15).

Two limits outside `unsafe` to know about: a stack overflow (deep recursion, or a value near the stack's size in a local) ends the program, on Linux and macOS as a trap and on Windows with `0xC00000FD`. It can't write over other memory first, however large the function's locals. In a freestanding program nothing guards the stack unless your kernel does, so deep recursion writes over whatever is below it. And contract conditions must not change anything, because they can be switched off.

---

## Part 15: Systems programming

This part is about the edges of a program: C, COM and DLLs on Windows, then programs with no OS underneath, then the hardware.

### How do I call C functions? How do I pass a C function pointer?
Declare the C function as a message without a body:
```bob
@[links: "user32"] program io, 1.0.0
{
    @[extern: "C"] msg GetSystemMetrics: (index: int32) -> int32;
    …
    width := unsafe (self GetSystemMetrics: 0);
}
```
- The first keyword is the C name; `@[symbol: "X"]` gives another.
- Calls need an unsafe region: bob can't check what C does.
- Parameters must be C types: numbers, `bool`, enums, records, pointers, C function pointers and opaque handles. A `string` argument is converted to a NUL-terminated copy for the call (UTF-16 with `@[extern: "C", strings: utf16]`).
- That copy is gone after the call. When C keeps the text, as a record's field does, write it into a buffer of your own: `"BobHello" utf16Into: nameBuffer;`, with `nameBuffer: array of: uint16 by: [0 to: 63];`. It adds the NUL, and traps if the text doesn't fit.
- `@[links: "user32"]` names the import libraries to link. `bobc app.bob user32.def` makes one from a `.def` file. On macOS `@[links: "z"]` is `libz.tbd`, `libz.dylib` or `libz.a`, and there are no `.def` files. For Linux `@[links:]` isn't built yet: pass the library's `.a` file to `bobc`.
- With a body, the same declaration exports a bob message to C under that name.
- **C and C++ code must not throw through bob.** bob never unwinds, so its frames have no landing pads. A C++ exception, a Windows SEH exception or a `longjmp` that passes up through them skips their cleanup: references leak, and a `@[mutex]` lock or a shareable object's turn stays held. Catch exceptions on the C side before returning to bob, as you would for C. COM is fine: it returns HRESULTs.

A C function pointer is `cFunction { int32 -> int32 }`. A block literal can be one if it captures nothing; the compiler wraps it in a C-ABI thunk. C may call it, or an `@[extern: "C"]` export, on a thread of its own: bob gives that thread its own heap and `@[threadLocal]` values the first time. This is how the Win32 example writes its window procedure in bob.

Opaque handles, `type HWND := opaque;`, are one-word values C hands out and bob only passes back. Each is its own type, so passing an `HDC` where an `HWND` belongs is a type error.

### How do I import a C header?
`bobimport` reads C headers with libclang and writes a bob module of just what you ask for (`bobimport.md`):
```text
module win32, 1.0.0
header windows.h
define UNICODE
library user32
function CreateWindowExW
function DefWindowProcW
constant WM_*
```
`bobimport win32.bobimport` writes `win32.bob` (records, constants, typed handles, one class per DLL) and a `.def` file per DLL. `bobc win32.bob` compiles it, and any program that imports `win32` links what it needs.

### How do I use COM, Direct2D and other Windows APIs?
For COM, use Microsoft's Win32 metadata instead of headers. Headers don't say which parameter hands an object back, which may be nil, or what an interface's GUID is; the metadata does. A manifest names the metadata file instead of a header:
```text
module direct2d, 1.0.0
metadata Windows.Win32.winmd
library d2d1
    function D2D1CreateFactory makes ID2D1Factory
type ID2D1HwndRenderTarget
type ID2D1SolidColorBrush
```
What bobimport makes of it (`bobimport.md`):
- **Handles with bases.** `type HBRUSH := opaque inherits HGDIOBJ;` An `HBRUSH` converts to an `HGDIOBJ`, never back. A COM interface's bare pointer is such a handle, `ID2D1Factory`, and `extends HGDIOBJ { … }` gives messages to every handle below it.
- **Handles that free themselves.** With `function CreateFontW owned` in the manifest, `Gdi32 createFontW: …` answers an `OwnedHFONT`. Its `destroy` calls `DeleteObject`, `raw` is the `HFONT`, and it fails when Windows gives no handle.
- **One `unsafe msg` per COM method.** When a method returns an `HRESULT` and hands an object back through its last parameter, the message answers the object. Any method that returns an `HRESULT` **fails with it** when it's an error. Other methods answer what C does.
- **A class that owns the object.** Each interface gets one, without the `I`: `D2D1Factory` for `ID2D1Factory`. Its `destroy` calls `Release`, so bob's reference counting does COM's too. `D2D1Factory owning: handle` takes over a pointer C handed you, and `ID2D1Factory borrowedFrom: x` gives C the pointer back.
- **A message per factory function.** `makes` in the manifest says what a C function creates, and `D2d1 makeD2D1Factory: …` answers it as an owned object, or fails with the `HRESULT`.
- **A thread check.** Many COM objects may only be used on one thread, `Release` included. Using one on another thread traps, unless the manifest says `anyThread` for it. To hand one to another task, pass an `AgileReference to: x`, and the task gets its own object with `FileOpenDialog resolving: shared`.

```bob
factory := D2d1 makeD2D1Factory: D2D1_FACTORY_TYPE_SINGLE_THREADED factoryOptions: nil;
target := factory createHwndRenderTarget: properties hwndRenderTargetProperties: windowProperties;
ink := target createSolidColorBrush: (D2D1_COLOR_F r: 0.1 g: 0.2 b: 0.5 a: 1.0) brushProperties: nil;
target beginDraw;
target drawRectangle: frame brush: ink strokeWidth: 3.0 strokeStyle: nil;
return target endDraw: nil tag2: nil;

error { [e] return e; }             # any failing COM call lands here with its HRESULT
```
`factory`, `target` and `ink` are released on both paths.

`examples/direct2d/text.bob` is the whole program: a window with Direct2D drawing and DirectWrite text. **Not yet:** COM through headers, and implementing a COM interface in bob.

### How do I write a Windows GUI program or use a DLL?
`examples/win32/hello.bob` opens a window, paints text and runs a message loop, built from a generated `win32` module and compiled with `bobc --subsystem=windows hello.bob`. `examples/win32/worker.bob` does the same with a worker thread that keeps the window up to date.

bob builds two kinds of DLL:
- **`bobc --dll mathlib.bob`**: a DLL with C exports, plus an import library and a generated C header with the types laid out as bob lays them out. For use from C or C++.
- **`bobc --dll=bob api.bob`**: a DLL for other bob code, with full objects, strings, protocols and blocks across the boundary. It shares one runtime (`bobrt.dll`) with the program. A program can import it like a module, or load it at run time as a plugin:
  ```bob
  msg main: (args: array) reflector: (r: Reflector) -> int32 {
      plugin := Library load: "doubler.dll" ifFailed { [e] return 1; };
      for c in plugin classesImplementing: Plugin {
          p: Plugin := c new;
          …
      }
  }
  ```
  A bare name like `"doubler.dll"` means a DLL beside the program (or one of Windows' own). For any other place, give the path (Part 14 says why).

  On macOS both make `libapi.dylib` instead, with no import library, and the plugin above is `"libdoubler.dylib"`. There too a bare name is looked for only beside the program and in the system's folders, so give the full path of a library that's anywhere else.

  Loading acts through reflection, so `main:` takes the `Reflector` (Part 13), and the plugin's classes are `@[reflect: invoke]`. A freestanding kernel can load the same DLL file too (below). A static module that both the DLL and the program import is linked into each, but its classes still count as one: `=`, `isKindOf:` and `Class named:` match the two copies by name and interface.

### What happens when I ship a new version of a bob DLL?
Programs built with an earlier version load the new one without being built again. Either they work with it, or they don't start.
- **Safe changes:** new code inside messages, new classes, overrides in the DLL's own classes, and new messages in classes that aren't `@[open]`. An old program uses a new override right away, even in classes of its own that inherit from the DLL's.
- **Changes that stop old programs from loading:** other fields in a class an old program inherits, constructs with fields, or reads fields of; and other messages in an `@[open]` class it inherits or a protocol it implements. The DLL exports a symbol named after each class's layout, and a program needs the ones it was built with. So Windows reports a missing entry point, instead of the program running on wrong offsets.
- **Changes only you can prevent:** a record with another field, a message with another parameter type, a new failure. Nothing checks these when the program loads.

`bobc` reports all of the breaking ones when it builds the DLL:
```text
ui.bob:1:8: warning: programs built with 'ui' 1.2.0 may not work with this one: 'View' lays out its fields otherwise (new: 'h'); make it version 2.0.0, or build them again [sema.breakingChange]
```
It compares with the `.bobi` the build replaces, so it warns once. Before a release, compare with the version you shipped, where it's an error:
```text
bobc --dll=bob --compare-interface=released/ui.bobi ui.bob
```
A new major version may change anything, and so may a `0.x` version unless you compare explicitly. At its next build, whatever was compiled against another interface is `sema.staleModule`, which names what to recompile.

### What is a freestanding program?
A program with no OS underneath. `bobc --profile=freestanding --entry=kernelStart kernel.bob` builds one, and `--profile=uefi` builds an EFI application. Most of the language still works (ARC, strings, containers, classes, dispatch), and the program supplies what the OS would through four optional hooks:
```bob
extends Platform {
    unsafe msg allocatePages: (count: uint64) -> [pointer to: uint8]? { … }
    msg freePages: (pages: pointer to: uint8) count: (uint64) { … }
    msg write: (bytes: slice of: uint8) stream: (int32) { … }
    msg halt: (reason: int32) { … }
}
```
The runtime's allocator asks `allocatePages:` for memory, console output and trap reports go to `write:stream:`, and a trap ends in `halt:`. Leave out `allocatePages:` and any allocation traps. Code that never allocates pulls in no heap at all, and a freestanding program that doesn't allocate is under 1 KB. The compiler checks that the hooks, and everything they call, never allocate or reference count, since the runtime calls them from inside its allocator. There are no threads and no `File` in a freestanding program.

### Can a kernel load bob DLLs?
Yes. A kernel has no file system, so it gets the DLL file into memory some other way (the test kernel's boot loader reads it from disk) and hands the bytes to `Library loadImage:`:
```bob
bytes: pointer to: uint8 := module.base asPointer;
library := Library loadImage: (bytes slice: module.size asInt64) ifFailed { [e] return 7; };
for c in library classesImplementing: Plugin {
    plugin: Plugin := c new;
    …
}
```
The DLL is an ordinary `bobc --dll=bob` file, the same file a Windows program loads with `Library load:`. The kernel's runtime maps it, relocates it, and fills in its imports from the runtime functions the kernel carries, so the kernel and its DLLs share one heap and one class registry. A DLL may import another bob DLL that was loaded before it. The DLL's console output goes to the kernel's `write:` hook.

### How do I use I/O ports, processor instructions and assembly?
Ports are typed values, and instructions are messages to `Cpu`:
```bob
record Uart { data: port of: uint8; lineStatus: port of: uint8; }

com1 := unsafe (self uartAt: 0x3F8);
unsafe {
    com1.data contents := 65;               # out
    status := com1.lineStatus contents;     # in
    Cpu disableInterrupts;
    Cpu loadIdt: base limit: 4095;
}
vendor := Cpu cpuid: 0;                     # user-mode instructions need no unsafe
t0 := Cpu timestamp;
```
`Cpu` covers `cli`/`sti`/`hlt`/`pause`, `rdtsc`, the control registers, MSRs, `invlpg`, `lgdt`/`lidt` and `cpuid`. Each compiles to exactly one instruction that the optimiser won't drop, merge or move memory accesses across. There's no free-form inline assembly; for anything else, assemble a `.obj` with `ml64` and pass it to `bobc` (`bobc kernel.bob switch.obj`), then declare its functions with `@[extern: "C"]`.

### How do I write code for several systems?
Ask `Target`, which describes what the program is being built for:
```bob
separator := if Target os = TargetOs windows { "\\" } else { "/" };

case Target os of {
    TargetOs windows: { return "APPDATA"; }
    TargetOs linux: { return "XDG_CONFIG_HOME"; }
    TargetOs macos: { return "HOME"; }
    TargetOs none: { return ""; }              # freestanding and UEFI programs
}
```
- **Which system and processor:** `os`, `architecture`, `profile`, and `isUnix` and `isApple` for the families.
- **Sizes:** `pointerSize`, `cacheLineSize`, `vectorSize`, and C's `cLongSize` and `wideCharSize`.
- **Processor features:** `hasAvx2`, `hasNeon` and others answer whether this build may use them, as `--cpu=` says. To ask about the machine the program is running on, use `Cpu cpuid:`.

Every answer is a constant, so it costs nothing, and works in types and compile-time code too. Compile-time code gets the answers for the program, not for the machine that builds it.

A `case` with no `else` has to cover every system. When a later `bobc` supports another one, the compiler shows you each `case` that needs a decision.

**The other side has no code**, even at `-O0`, so each side can call what only its system has:
```bob
if Target os = TargetOs windows { ticks := unsafe (self GetTickCount64); }
else { ticks := unsafe (self monotonicTicks); }
```
It's still checked: a misspelt name or a wrong type there is an error on every system. This works for conditions the compiler can decide by itself: `Target`, whole numbers, `true` and `false`, enum members and constants made of them, with comparisons, arithmetic, `and`, `or` and `isFalse`. `bobc --explain-dispatch` marks each side it left out, with the reason. The rules are in `semantics.md`, "Conditions decided when compiling".

When a whole module differs, give each system its own version, in a folder named `platform`:
```text
app.bob                          # import clipboard;
platform/windows/clipboard.bob
platform/linux/clipboard.bob
platform/unix/paths.bob          # Linux and macOS share one
```
`import clipboard` takes the most specific one: `platform/<os>/<architecture>/`, then `<os>`, `apple`, `unix` or `<architecture>`, then the plain folder. The other versions aren't opened at all. If only another system has the module, the error says so: "there's no 'clipboard' for linux; found it for windows". `bobc --make -v` shows which file was taken. Freestanding programs use `platform/none/`.

A build for Windows can't see that the Linux `clipboard` lacks a message. To find out without a Linux machine:
```text
bobc --check-targets=windows,linux app.bob
```
It checks the program and its modules for each system, builds nothing, and compares the versions of each module: what a program can write with one, it must be able to write with the others. What may differ, such as a constant's value or a class's private fields, is in `semantics.md`, "Checking for several systems".

The full list of messages is in `semantics.md`, "`Target`".

### How do I write an interrupt handler?
Mark a message `@[interrupt]`, and bind it to the object it serves:
```bob
class Timer {
    private {
        @[atomic] ticks: uint64 := 0;
        @[spinLock] last: Ticks;
    }
    @[interrupt] unsafe msg fire: (frame: pointer to: InterruptFrame) {
        ticks incr;
        last use: { [t] t.count incr; };
        self report;                            # deferred: runs later, outside the interrupt
        Apic endOfInterrupt;
    }
    @[deferred] msg report { … }               # may allocate and print
}

Idt at: idt vector: 32 handler: (timer interruptEntry: "fire");
```
`timer interruptEntry: "fire"` binds the object and answers the address of a stub that saves registers, calls the handler with `self` and the CPU's frame, and returns with `iretq`. Fault vectors that push an error code take a second parameter, `errorCode: (uint64)`.

A handler is always `@[noalloc]` (next question), so the compiler checks it, and everything it calls, for allocation and reference counting. It also checks that nothing touches a plain field the interrupted code may be halfway through changing. It may use `self`, `@[atomic]` fields and `@[spinLock]` fields. Work that needs more is queued with a `@[deferred]` message, which allocates nothing to queue and runs later from `Interrupts runDeferred`, with interrupts on.

### How do I write code that never allocates?
Mark it `@[noalloc]`: a message, a whole class, or the unit (`@[noalloc] module drivers, 1.0.0`, with `@[allocates]` to opt one out). The compiler proves that running it never allocates and never retains or releases a heap object. If it can't, it says why, through every call on the way:
```text
error: 'Uart handle:' is @[noalloc] but may allocate: handle: → store: changes the size of a container, which may reallocate it
```
- **What's fine:** arithmetic, records, enums, fixed arrays, pointers, slices and ports; stack objects and stack blocks; string literals; reading fields and locals; calling other messages that are clean.
- **What isn't:** making strings, growing containers, heap objects and closures, storing references into fields, reading `@[weak]` references, calling code the compiler can't see (C imports and other modules' messages need `@[noalloc]` on their declarations).
- **Blocks pass through.** `msg each: (f: block { int32 })` can be `@[noalloc]` and still run `f`. The caller decides: a literal that doesn't allocate keeps the call clean, while ordinary code may pass one that does.
- **Stored callbacks** need a type that says so: `@[noalloc] type ByteHandler := block { uint8 };`. A field of that type can be called from noalloc code, and only a block that doesn't allocate can be stored in it.
- Protocols and base classes can require it: an implementation or override of a `@[noalloc]` message is checked as `@[noalloc]`. Interrupt handlers and `Platform` hooks always are.

There's a bonus. A message that's clean, declared or not, holds its references without counting them, so its code has no retains or releases at all. `bobc --explain-effects` lists every message: `may allocate: …` with the reason, or `noalloc (inferred), borrows its references`.

### Where does bob run, and where is it going?
- **Today:** Windows x64, as console and GUI programs, static libraries, C DLLs and bob DLLs; freestanding x64 kernels; and UEFI applications. Linux programs, made on Windows. On macOS (Apple silicon), programs, static libraries, C libraries and bob libraries.
- **A small OS, as a sketch:** `tests/programs/boot` holds a UEFI boot loader and a kernel, both in bob (`boot.md`). The loader reads the kernel and two bob DLLs from disk, relocates the kernel, leaves the firmware and jumps to it. The kernel loads a plugin from a DLL, builds its interrupt table, handles timer interrupts in bob and reports over the serial port. The test suite boots it under QEMU. There's no C in it, and no assembly beyond what the compiler generates.
- **Porting:** the runtime has a portable core, a platform layer (memory, output, threads, files, clock, entry point) behind one header, and a little assembly per CPU. The compiler assumes Windows x64 in a known list of places. macOS is built and Linux in part; `porting.md` describes both, and sketches Android.
- **Microcontrollers:** not yet, but the freestanding profile is the model. `porting.md` §5 rates the targets: ARM Cortex-M (Arduino Uno R4, STM32) and RISC-V (ESP32-C3) fit well; Xtensa ESP32s need Espressif's LLVM; 8-bit AVR could take only a subset with no heap objects.

---

## Part 16: Debugging and tools

### Can I use a debugger?
Yes. On Windows, `bobc -g prog.bob` writes `prog.pdb` beside the program, and WinDbg, `cdb` or codetools then stop at bob lines, step, and show the stack with bob's names (`Shape>>areaOf:scale:`), parameters, locals and fields. Values show in bob's terms: strings as text, containers with their elements, optionals as the value or `nil`, and an object as its own class even when the variable is a base class. The debugger evaluates C++ expressions (`self->size.w`), not bob ones. `gdb` and `lldb` do the same on Linux, and `lldb` on macOS ([debugging.md](debugging.md#on-linux-and-macos)). `debugging.md` has the commands and the limits.

What bob gives you without one:
- **Traps** say what went wrong (`bob: runtime trap: index out of range`) and exit with 101. They don't say where: build with `-g` and put a breakpoint on `bobRuntimeTrap` (its caller is the line that trapped), or put a `check that:` or a contract near the suspect, which print their condition and their place when they fail.
- **Error traces.** At `-O0`, or with `--error-traces=on`, `Console writeTrace` in an `error { }` section or an `ifFailed { }` clause prints where the failure started and every send it passed through (Part 6).
- **The leak report.** A hosted program that ends with objects still allocated prints `bob: leak: N object(s), M bytes still allocated at exit`, usually the sign of a reference cycle (Part 9).
- **`--explain-dispatch`** prints how every send, block and object was compiled: direct call, vtable, protocol table, stack or heap (Part 8).
- **`--explain-effects`** prints, for every message, whether it may allocate and the path to the first thing that does, or that it never does (declared or inferred).
- **`--explain-generics`** prints how much code each filled-in generic class and extension adds (Part 8).
- **`--time-phases`** prints how long each phase of the compile took: parsing, bob's own core, analysis, code generation, LLVM and the link. With `--make` that is the program itself, not the modules built for it.
- **`obj isOnStack`** answers whether escape analysis put an object on the stack, without making it escape.
- **The dumps:** `--dump-tokens`, `--dump-ast` (or `=json`), and `--dump-llvm` for the generated IR. `-v` prints the link command.

### How do I read bob's diagnostics and error codes?
Each diagnostic has a location, a message, the source line with a marker, and a code in brackets:
```text
errs.bob:5:13: error: 'n' is a parameter and can't be assigned [sema.assignToReadOnly]
                n := n * 2;
                ^
```
The code's prefix says which stage found it: `lex.` (characters), `parse.` (grammar), `sema.` (meaning and types), `compiletime.` (code run while compiling) and `lint.` (style). Messages try to say what to write instead, and errors from an old spelling show the new one (`parse.oldResultType`). Appendix B lists the common codes.

### Is there a linter?
`bobc --lint prog.bob` reports style findings as warnings and keeps compiling; `bobc --lint=fix prog.bob` rewrites the file. The rules are about one canonical spelling: one attribute group in a fixed order (`@[static, noalloc]`), and no parentheses around a whole `if` or `while` condition. Everything else is kept byte for byte, comments and line endings included.

### How do I write a tool against bob's own libraries?
The compiler's front end is three libraries with no LLVM dependency: `bobSyntax` (a lossless, error-tolerant parser), `bobSemantic` (the analyzer and its model of types, names and sends) and `bobTooling` (open documents: problems, outline, semantic tokens, definition, hover, completion, references and rename, for editors). Formatters, linters, editors and documentation generators built on them understand bob exactly as the compiler does. `tooling.md` describes them and how the compiler is put together; `bobc --dump-ast=json` gives the syntax tree to tools in other languages.

### Can my editor check bob code while I type?
Yes, if it can talk to `bobc --serve`. That runs the front end as a server: requests come in on stdin and answers go out on stdout, one JSON object per line. It reports problems as the text changes, and answers outline, semantic colouring, definition, hover, completion, references and rename. The protocol is bob's own, not the Language Server Protocol; `serve.md` describes it. For tools that only run builds, `bobc --diagnostics=json` writes errors and warnings as JSON lines with exact ranges and fixes.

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
| message | `msg sel: (a: T) b: (U) -> R { … }`; `msg size -> int32;` is a required (protocol) message |
| send | `r unary`, `a + b`, `r key: x other: y` |
| block | `{ [a, b: T] statements }`, with `return e;` for its value; run with `b run`, `b run: x`, `b run: [x, y]` |
| block type | `block { T, U -> R }`, or labelled, `block { a: T, b: U -> R }` |
| tuple type | `tuple [T, U]`, or named, `tuple [a: T, b: U]`; its value is `[x, y]` or `[a: x, b: y]` |
| control | `if c { } else if d { } else { }`, `while c { }`, `for x in e { }`, `loop { }`, `case x of { lbl: { } } else { }` |
| generic block | `generic [T: type, size: int32] { requires T { msg rank -> int32; } class C { … } record R { … } enum E { … } extends array of: T { … } }`, filled in with `C of: [string, 4]`; `requires M: View { msg text -> string; }` asks for a class too |
| conditional value | `x := if c { a } else { b };`, `x := case y of { lbl: { a } } else { b };` |
| failure | `fail e;`, `fail;` (pass it on), `error { [e] … }`, `send ifFailed { [e] … }` |
| contract | `pre { check that: c; }`, `post { [r] … }` |
| attribute | `@[name, name: value]` before what it applies to |
| comment | `# …`, `#{ … }#` |

Reserved words: `return fail defer self super nil true false and or xor shl shr if else while for in loop break continue case`. Words such as `class`, `msg`, `type` and `of` are only special in their positions, so they can still name things.

### B. Diagnostic code reference
There are about 300 codes. `semantics.md` gives the exact rule for the `sema.` and `compiletime.` ones, next to the feature each belongs to; `tooling.md` lists the `lex.`, `parse.` and `lint.` ones. The ones you'll meet most:

| Code | Means |
|---|---|
| `parse.expectedBraces` | a control statement's body needs `{ }` |
| `parse.blockInCondition` | parenthesise a block literal inside an `if`/`while` condition |
| `parse.oldResultType` | `[T]` results are now written `-> T` |
| `sema.undeclared` | no such name (also when `x := x + 1` declares `x`) |
| `sema.typeMismatch` | wrong type; the message says which conversion to write |
| `sema.unknownMessage` | the receiver doesn't understand the selector; often lists what it does |
| `sema.assignToReadOnly` | a parameter, loop variable or `self` copy can't be assigned |
| `sema.notAssignable` | a message that changes its receiver, sent to something that can't change (a parameter, a constant, an answer) |
| `sema.missingReturn` | a path doesn't return a value |
| `sema.missingBlockValue` | a block that must give a value reaches its end without `return` |
| `sema.jumpLeavesBlock`, `sema.failInBlock` | `break`, `continue` or `fail` in a block, which can't leave it |
| `sema.returnInNilBlock` | a `return` that would only end an `ifNil:` or `ifNotNil:` block; write `if x <> nil { … }` |
| `sema.noInstance` | the value of a send that has no instance to answer |
| `sema.caseNotExhaustive` | `case` misses values or classes; names up to five |
| `sema.literalOutOfRange` | a literal doesn't fit its type |
| `sema.alwaysTraps` | an expression of constants that can only trap, such as `n / 0` or `1 shl 40` |
| `sema.unusedLocal` | a warning: nothing reads this variable; it may be a typo, or write `_ := …` |
| `sema.blockHoldsSelf` | a warning: `self` holds this block and the block holds `self`, so neither is ever freed; give the block a `@[weak]` variable (`bobc --fix`) |
| `sema.optionalReceiver` | unwrap an optional before sending to it |
| `sema.cannotInferElement`, `sema.cannotInferBlock` | write the element or block type |
| `sema.genericArguments` | what fills in a generic type's blanks is missing, wrong or can't be worked out, or a type in an expression has no parentheses (`bobc --fix` adds them) |
| `sema.invalidBlankName` | a generic block's blank has a type's name, or something in the block has the blank's |
| `sema.genericRequirement` | the type lacks a message that the generic block `requires`, or isn't the class it asks for |
| `sema.notRequired` | a generic block's code uses something of `T` that `requires` doesn't list |
| `sema.privateMessage`, `sema.privateField` | private to the class |
| `sema.readOnlyField` | a `readable { }` field, or one of a `@[shareable]` object, changed from outside |
| `sema.abstractClass` | the class has a message without a body, so only its subclasses can be constructed |
| `sema.missingConstructorArgument`, `sema.uninitializedReference` | a required field wasn't given |
| `sema.missingInitializer` | the type has no default, such as a `Task`, `TaskPool` or `Semaphore`, or a fixed array or tuple of objects; give a value, or make it (or its parts) optional |
| `sema.closedClass`, `sema.closedMessage` | a class can only inherit another module's class that's `@[open]`, and only override its `@[open]` messages |
| `sema.unhandledFailure`, `sema.cannotFail` | a failing send needs a handler, or one was put on a send that can't fail |
| `sema.droppedFailure` | a statement starts a failing task and throws it away, so its failure could never be handled |
| `sema.missingOverride`, `sema.nothingToOverride` | a message that replaces an inherited one, or a protocol's default, says `@[override]`, and only such a message does; `bobc --fix` adds it |
| `sema.alwaysSupports`, `sema.neverSupports` | a `supports:` test whose answer is already known |
| `sema.supportsNeedsParentheses` | `and` or `or` beside `supports:`; write `(x supports: Dog) and …` (`bobc --fix`) |
| `sema.asyncUnmarked`, `sema.asyncMark` | a send of an `@[async]` message is written `async x foo`, and only such a send is; `bobc --fix` adds or removes the mark |
| `parse.oldFailureHandler` | the old `ifFailed: { … }`; the handler is written `ifFailed { … }`, without the colon (`bobc --fix`) |
| `sema.unsafeRequired` | the operation needs an `unsafe` region |
| `parse.unsafeAttribute` | the old `@[unsafe]` spelling; `bobc --fix` moves it to the keyword |
| `parse.unitExtends`, `parse.unitMessageStatic` | the old `extends <unit> { … }` wrapper and `@[static]` on a unit's own messages; `bobc --fix` removes both |
| `sema.pointerEscapes`, `sema.stackEscape` | a pointer or `@[stack]` object outlives its frame |
| `sema.notShareable` | a value crossing between tasks can't be shared; says which part |
| `sema.reflectorRequired` | acting through reflection needs `main:`'s `Reflector` |
| `sema.staleModule` | a module was compiled against another interface; recompile it |
| `sema.breakingChange` | a new version of a bob DLL has a change that programs built with the old one can't cope with; give it a new major version |
| `sema.otherTarget` | a module was compiled for the other system; compile it with this program's `--target=` |
| `sema.notOnTarget` | the target doesn't have it: ports, interrupts and most of `Cpu` are for x86-64, `ThreadOptions apartment:` is for Windows; put it in an `if` or `case` on `Target`, or a platform folder |
| `sema.otherCompiler` | a warning: a module was built by another `bobc`; recompile it or get a new copy |
| `sema.ambiguousImport` | a module is in a system's platform folder and in a processor's, and neither is more specific; put the one to use in `platform/<os>/<architecture>/` |
| `sema.versionsDiffer` | `--check-targets=`: two systems' versions of a module don't offer the same; add what's missing, or write the types the same way |
| `sema.importCycle`, `sema.badImport` | `--check-targets=`: modules import each other in a circle; an import finds a file that declares another name or isn't a module |
| `sema.versionsNotCompared` | a warning of `--check-targets=`: a version of the module has no source to compare |
| `sema.ambiguousName` | two imports or opened namespaces declare the name; qualify it, or choose it in a `use … { }` list |
| `sema.unknownNamespace` | a `use` path names no namespace (a module is brought in with `import`) |
| `compiletime.otherTarget` | compile-time code needs an imported module that was compiled for another system than `bobc` runs on |
| `compiletime.failed` | compile-time code trapped or ran too long |

**Runtime traps.** A trap prints `bob: runtime trap: <message>` and exits with code 101 (Part 6). The messages:

| Message | When |
|---|---|
| `integer overflow` | `+ - *`, `negated`, `abs`, `shl` or the one overflowing division, under the default overflow mode |
| `division by zero` | `/` or `%` by zero |
| `conversion out of range` | an `asX` conversion whose value doesn't fit, or a NaN |
| `shift amount out of range` | a negative shift, or one of the width or more |
| `value out of range` | a write into a subrange that doesn't fit, or a bad `ThreadOptions` value |
| `no next or previous member` | `succ` or `incr` past an enum's last member, `pred` or `decr` before its first |
| `index out of range` | an array, slice, `bytes at:` or vector lane index |
| `key not found` | `at:` on a missing hashtable key |
| `invalid UTF-8` | text that has to be valid isn't |
| `out of memory` | the allocator has nothing left |
| `message not understood` | a reflective send the object doesn't implement |
| `unowned reference to a destroyed object` | reading an `@[unowned]` after its object went |
| `copied an object whose class has a 'destroy'` | `copy` through a base class, of an object whose class has a `destroy` |
| `reflection mismatch` | a reflective send with the wrong argument types |
| `invalid pointer (null or misaligned)` | `asPointer` on zero or a misaligned address, or calling a nil C function pointer |
| `a contract failed` | a `pre`, `post` or `check that:` that is false (printed with the check and its place) |
| `a message re-entered a @[shareable] object` | a shareable object's message sent back into the same object |
| `took a lock the thread already holds` | re-entering a `@[mutex]` or `@[spinLock]` |
| `waited for a task queued behind the waiting message` | `wait` inside a shareable object on its own queued work |
| `waited for a task queued behind the waiting task on a one-thread pool` | a one-thread pool waiting on itself |
| `waited with no other task running to wake it` | `waitUntil:` or `acquire` that can never return |
| `copied a @[shareable] object whose field a copy would share` | copying a shareable object would share a field it guards |
| `bound a second object to an interrupt handler` | `interruptEntry:` on a handler that's already bound |
| `a message sent through perform: failed` | a reflective send that failed with nothing to handle it |
| `a 'do:' ran a for loop's body after the loop stopped` | a class's own `do:`, driving a `for`, that kept going after its block answered `false`, or ran it after the loop |
| `a string passed to C contains a NUL` | a `string` argument to C with a NUL byte in it |
| `a string doesn't fit the buffer it's written into` | `utf16Into:` with too small a buffer |
| `couldn't start a thread` | `startOnNewThread` when the system can't create the thread, or COM can't be set up on it (a bad option is `value out of range`) |
| `no native thread handle` | asking for the handle of a task that has no thread of its own, such as one on a pool |
| `a @[threadLocal] variable needs itself to be made, or is made again each time its thread releases it` | a `@[threadLocal]` whose first value uses itself, or whose release makes it again |
| `work for an executor that isn't running` | an `async` send, or a kept block's plain send, to a `@[runsOn: ui]` message while no thread is in `ui run:`; `ui assume:` on another thread |
| `an executor was run twice at the same time` | `ui run:` while another one hasn't ended |
| `changed an array while it was being sorted` | the block of a `sort:` put something into the array it's sorting |
| `stack overflow` | recursion too deep, or locals too large for the thread's stack; on Linux and macOS only (Windows ends the process with `0xC00000FD`) |
| `called a C function that only the final program links in` | compile-time code calling such a function |
| `unreachable code reached` | a compiler bug, or memory changed by unsafe code |

### C. Attribute reference
In canonical order (the order `--lint=fix` writes them):

| Attribute | On | Effect | Part |
|---|---|---|---|
| `open` | class, message | other modules may inherit the class, or override the message | 8 |
| `static` | message | class-side | 8 |
| `override` | message | replaces an inherited message or a protocol's default; required there | 8 |
| `compiletime` | message, expression, block | runs while compiling | 13 |
| `constant` | unit-level declaration | a compile-time constant | 7 |
| `threadLocal` | unit-level declaration | a variable each thread has its own copy of | 12 |
| `executor` | unit-level declaration | a name for the thread that does some work | 12 |
| `mutating` | message of a value's extension | changes the variable or field it's sent to | 8 |
| `async` | message | sending starts a task | 12 |
| `runsOn: ui` | message, class | runs only on that executor's thread; only it uses the class's objects | 12 |
| `interrupt`, `interrupt: n` | message | an interrupt handler | 15 |
| `deferred` | message | queued from an interrupt, run later | 15 |
| `protocol` | class | a protocol | 8 |
| `shareable` | class | usable from many tasks, one message at a time | 12 |
| `extensionsInside` | `@[shareable]` class | messages added with `extends` take the object's turn too, and can use its fields | 12 |
| `alias` | type | another name, not a distinct type | 7 |
| `extern: "C"` | message | import or export a C function | 15 |
| `symbol: "X"` | extern message | another C symbol name | 15 |
| `strings: utf16` | extern message | pass strings as UTF-16 | 15 |
| `variadic: n` | extern import | a C variadic function | 15 |
| `links: "a, b"` | unit | import libraries to link | 15 |
| `weak`, `unowned` | field, variable | a reference that doesn't own | 9 |
| `atomic`, `mutex`, `spinLock` | class field | shared-data fields | 12, 15 |
| `stack`, `heap` | object declaration | require or forbid stack placement | 9 |
| `union` | record | C union | 7 |
| `packed` | record | no padding | 9 |
| `align: n` | record, field, variable | raise alignment | 9 |
| `bits: n` | record field | a bit-field | 7 |
| `fails: T` | message | declares its failure type; required on a protocol message that can fail, optional elsewhere | 6 |
| `reflect: level` | class, unit | reflection level | 13 |
| `noalloc`, `allocates` | message, class, unit, block type (`noalloc` only) | proven never to allocate; `allocates` opts out | 15 |
| `overflow: trap \| wrap \| saturate` | unit, message, group, expression | arithmetic overflow mode | 4 |
| `contracts: on \| off` | unit, class, message | plain `pre`/`post` checks | 6 |

`unsafe` isn't an attribute: it's a keyword before `msg`, `{` or `(` (Part 14).

`keeps`, `holds`, `initialized`, `default`, `abstract`, `private`, `lines`, `abiFails`, `contract`, `contractFrame`, `receiver`, `unbuildable`, `subclassed`, `unsendable`, `interface`, `depends`, `built`, `layouts`, `runs`, `source`, `reflector` and `dll` are written by the compiler into interface files; you don't write them. `intrinsic` is for bob's own core (`sema.coreOnly`).

### D. bob for Smalltalk programmers
- **Static types.** Every variable has one, inferred for locals. Sends are checked at compile time; there's no `doesNotUnderstand:`.
- **Primitives are machine values**, not objects. `3 + 4` is an `add` instruction.
- **Precedence**: unary, binary, keyword, as in Smalltalk, but binary operators have arithmetic precedence: `2 + 3 * 4` is 14.
- **Statements end with `;`**, not `.`; `.` is field access and qualification. There are no cascades.
- **Control flow is statements**: `if`, `while`, `for`, `loop`, `case`; `if` and `case` are also expressions where a value is wanted. Smalltalk's `ifTrue:ifFalse:` and friends are gone.
- **Blocks** write their parameters in brackets, `{ [a, b] … }`, not `[:a :b | … ]`, and use `{ }`, since `[ ]` makes arrays.
- **`return`, not `^`.** In a block it returns from that block, like a lambda, and it's the only way a block answers a value: there's no last-expression rule. Everywhere else, the bodies of `if`, `for` and `case` included, it returns from the message. There are no non-local returns.
- **Running a block** is `run`, `run: x` or `run: [x, y]`, not `value` and `value:value:`. Negation is `isFalse`, not `not`.
- **No `new`.** Objects are made by constructor messages built from their public fields, or by declaring a variable.
- **No image, no metaclass hierarchy you can program.** Class-side messages are `@[static]`; they're inherited, and a class is a value (`Class of: Animal`). Reflection exists but is gated by levels.
- **Memory is reference counted**, not garbage collected: break cycles with `@[weak]`.
- **Not equal is `<>`**, not `~=`. There's no `==` or `~~`: `=` on objects already compares identity, and a class can't redefine it. To compare values, declare a message of your own, such as `sameAs:`.

### E. bob for C and C++ programmers
- `:=` assigns and `=` compares; `<>` is `!=`. Logical and bitwise operators are words (`and`, `or`, `xor`, `shl`, `shr`), and negation is a message, `done isFalse`.
- `obj.method(a, b)` is `obj method: a with: b`: the arguments are named by the message's keywords.
- Records are structs, with C layout. Classes are reference-counted objects, like `std::shared_ptr` without the syntax, and often on the stack when they don't escape.
- No null: a reference is never nil unless its type is optional (`T?`), and you must test it before use.
- No implicit narrowing or sign conversions: `x asInt32` checks and traps if it doesn't fit. Overflow traps by default.
- Arrays are bounds-checked and are values with copy-on-write; passing one never copies it.
- `string` is UTF-8 and has no `length`: choose `bytes`, `codepoints` or `graphemes`.
- No exceptions: failing messages are checked at compile time, like `std::expected` that you can't ignore.
- No headers and no preprocessor: modules export an interface, generated by the compiler.
- Pointers, C calls and casts exist, inside `unsafe`. Layout is controllable (`@[packed]`, `@[align:]`, `@[union]`, `@[bits:]`).
- Templates are `generic` blocks (Part 8): `Stack of: int32` is `Stack<int32>`. A block is checked on its own against what it `requires`, like a concept that the body has to respect too. There's no specialization, no SFINAE and no `if constexpr` on a type.

### F. bob for Swift and Objective-C programmers
- **From Swift:** ARC, `weak` and `unowned`, optionals with `?`, enums with payloads, extensions, protocols with default implementations, value-type strings and collections with copy-on-write, inferred local types, string interpolation with `\( )`, and `->` for results. bob infers what Swift annotates: closures escape or don't by analysis (no `@escaping`). Swift's optimizer also puts some objects on the stack; bob does it at every level, tells you (`--explain-dispatch`), and lets you require it (`@[stack]`).
- **Unlike Swift:** generics are written in `generic` blocks and ask for messages (`requires`), not protocols, and are always specialized; no associated types, no `async`/`await` (tasks and `wait` instead), no throwing initializers (construction that can fail is a `@[static]` message), and `@[open]` is on the class and on each message, as in Swift, with everything else closed to its module.
- **From Objective-C:** the keyword message syntax, a `bob_msgSend` with a per-class method cache (in the runtime; reflection's `perform:` looks messages up by name), class objects you can ask for (`obj class`, `Class named:`), and categories (bob's `extends`).
- **Unlike Objective-C:** sends to `nil` aren't allowed (optionals must be unwrapped), method swizzling and adding methods at run time don't exist, and nearly every send is resolved at compile time.

### G. What's not built yet
As of 2027-01-01, after phase 30, generics, sorting, the macOS port, `Target` and platform folders, and steps 0 to 3 of the Linux port. This list goes out of date with every phase: `project-tracker.xlsx` and the "not yet" lines in `semantics.md` are the record, and `proposals.md` and `proposals-classes.md` hold the plans.
- **Language:** `int128`; opening a namespace for one message or block; distinct record and class types; intervals as values (`k := 1 to: 3`); format specifiers in interpolation; `=` on records; `fail` inside a `for … in` over your own class, and walking two collections in step; blocks that fail; mutable globals (by design, maybe never).
- **Classes (proposed, Part 8):** user-defined `=` and hashing; forwarding a protocol to a field; class-side messages in protocols.
- **Generics:** what Part 8 lists under "What do generics cost, and what can't they do?"; inheriting a class of another module's generic block.
- **Memory:** aligned container elements above 8 bytes.
- **Errors:** catching foreign (C++ or SEH) exceptions at the C-to-bob edge.
- **Library:** parsing numbers from strings, environment variables, binary stdin.
- **Compile time:** generating code from `meta` (splicing, synthesising messages or classes), `compiler readFile:`, calling into a bob DLL.
- **Vectors:** integer vectors, comparisons and masks, shuffles, `at:put:`, printing, vectors in C signatures, run-time CPU dispatch.
- **Ranges:** proving divisors non-zero, dynamic array indexes, ranges learned from `if` conditions.
- **Tools:** DWARF for freestanding and UEFI programs, so no source debugging of those; bob expressions in a debugger; trap locations.
- **Systems:** `@[threadLocal]` in freestanding programs; COM through headers and COM interfaces written in bob; user-mode entry (`swapgs`), IST stacks; page protection for DLLs a kernel loads.
- **Platforms:** the rest of the Linux port (`@[links:]`, shared libraries and `Library load:`, `bobc` itself); a `stack overflow` trap on Windows; Android, ARM and RISC-V microcontrollers (sketched in `porting.md`).
