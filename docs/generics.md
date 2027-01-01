# Generics in bob, C++, Swift and Rust

How bob's generics work, what the compiler and the linker do with them, and how that compares with C++ templates, Swift generics and Rust generics. To learn to write them, start with the book ([Does bob have generics?](bob.md#does-bob-have-generics)). The exact rules are in [semantics.md](semantics.md#generics-docsbob-proposal-genericsmd), and the decisions behind them (GN1 to GN13) in [bob-proposal-generics.md](bob-proposal-generics.md).

- [In short](#in-short)
- [How bob's generics look](#how-bobs-generics-look)
- [The same code in four languages](#the-same-code-in-four-languages)
- [Where each language makes the code](#where-each-language-makes-the-code)
- [When mistakes are found](#when-mistakes-are-found)
- [Inside the bob compiler](#inside-the-bob-compiler)
- [Modules and the linker](#modules-and-the-linker)
- [What it costs](#what-it-costs)
- [Pros and cons](#pros-and-cons)
- [Feature by feature](#feature-by-feature)
- [Sources](#sources)

## In short
bob takes one idea from each neighbour:

| | bob | C++ | Swift | Rust |
|---|---|---|---|---|
| **Code** | a copy for each set of types | a copy for each set of types | one shared body, plus copies where the optimizer can make them | a copy for each set of types |
| **What a type must offer** | a list of messages; having them is enough | nothing, or a concept; fitting it is enough | a protocol it declares | a trait somebody implements for it |
| **The generic body is checked** | once, on its own | in part; the rest at each instantiation | once, on its own | once, on its own |
| **Other modules get** | the source, in the `.bobi` | the source, in a header or a C++20 module | an entry point; the body only if it's exported for inlining | the body in the compiler's own form, in the crate |

So bob **runs like C++ and Rust**, **checks like Swift and Rust**, and **fits types like C++ concepts**: a type needn't declare anything.

## How bob's generics look
```bob
generic [T: type] {
    requires T { msg < (other: T) -> bool; }       # what a T must have

    class SortedList {                             # classes, records and enums …
        private { items: array of: T; }
        msg add: (value: T) {
            items add: value;
            items sort;
        }
        msg smallest -> T? {
            if items count = 0 { return nil; }
            return items at: 0;
        }
    }

    extends array of: T {                          # … and new messages for existing types
        msg largest -> T? {
            best: T? := nil;
            for each in self {
                if best = nil or best < each { best := each; }
            }
            return best;
        }
    }
}

scores: SortedList of: int32;                      # `of:` fills in the blank
scores add: 5;
top := [3, 8, 5] largest;                          # here the receiver does
```
- **`generic [ … ]`** names the *blanks*: types, or constants of a stated type (`size: int32`).
- **`requires`** lists the messages a blank must have. It can also ask for a class: `requires M: View { … }`.
- **A block holds** classes, records, enums and `extends`, and nothing else. A message on its own can't be generic; it belongs to a type.
- **Arguments can fill in blanks too:** in `jobs map: { [j] return j title; }`, the result's type comes from the block.

## The same code in four languages
The largest element of a list, or nothing for an empty one.

**bob**
```bob
generic [T: type] {
    requires T { msg < (other: T) -> bool; }
    extends array of: T { msg largest -> T? { … } }
}
top := numbers largest;
```
**C++20**
```cpp
template <std::totally_ordered T>
std::optional<T> largest(const std::vector<T>& items) { … }

auto top = largest(numbers);
```
**Swift**
```swift
extension Array where Element: Comparable {
    func largest() -> Element? { … }
}
let top = numbers.largest()
```
**Rust**
```rust
fn largest<T: PartialOrd + Copy>(items: &[T]) -> Option<T> { … }

let top = largest(&numbers);
```
They look alike, but ask different questions of a type:
- **bob and C++** ask *does it have this?* Any type with a fitting `<` will do, and nothing says so in advance.
- **Swift and Rust** ask *has somebody said so?* The type needs `extension Packet: Comparable`, or `impl PartialOrd for Packet`. That's more to write, but a match is never an accident.

If a bob type lacks a message, an ordinary `extends` can add it, for a type from another module or a built-in one too. Operators are the exception: only a class can have its own `<`, declared in its own unit. A record can't fill in `SortedList`; ask for a keyword message, such as `isBefore:`, or take a block. In Rust, the *orphan rule* allows an `impl` only if the trait or one of its types is defined in the same crate.

## Where each language makes the code
The main difference is **when** the blanks are filled in. The earlier it happens, the less the later stages need to know about generics.

**bob:** before the bodies are checked, by copying the syntax tree.
```mermaid
flowchart LR
    B1["Generic block"] --> B2["Checked once,<br/>with T as a blank"]
    B1 --> B3["Syntax tree copied<br/>for each set of types"]
    B3 --> B4["Ordinary classes:<br/>checked, placed, counted"]
    B4 --> B5["LLVM IR for each"]
```
**C++:** in the compiler's front end, when a use needs it.
```mermaid
flowchart LR
    C1["Template"] --> C2["What doesn't depend on T<br/>may be checked here"]
    C1 --> C3["Instantiated<br/>for each set of types"]
    C3 --> C4["The rest is checked now,<br/>once for each set"]
    C4 --> C5["Code for each"]
```
**Rust:** late, just before code generation. This is *monomorphization*.
```mermaid
flowchart LR
    R1["Generic function"] --> R2["Checked once,<br/>against its trait bounds"]
    R2 --> R3["Middle representation (MIR),<br/>still generic"]
    R3 --> R4["Monomorphized<br/>for each set of types"]
    R4 --> R5["LLVM IR for each"]
```
**Swift:** possibly never. The shared body works for every type, and copies are an optimization.
```mermaid
flowchart LR
    S1["Generic function"] --> S2["Checked once,<br/>against its protocols"]
    S2 --> S3["One body for every type;<br/>callers pass type metadata<br/>and witness tables"]
    S2 --> S4{"Optimizing, and the<br/>body is visible?"}
    S4 -->|yes| S5["A specialized copy as well"]
    S4 -->|no| S3
```

## When mistakes are found
```mermaid
flowchart TD
    M["The block's code uses something<br/>it never asked for"] --> M1["bob, Swift, Rust:<br/>error in the generic code,<br/>even if nothing uses it"]
    M --> M2["C++, with a concept or without:<br/>error at the first instantiation<br/>with a type that lacks it"]
    N["The type lacks something<br/>that was asked for"] --> N1["bob, Swift, Rust, and C++ with a concept:<br/>error at the use"]
    N --> N2["C++ without a concept:<br/>error inside the template"]
```
In bob the two errors look like this:
```text
error: 'T' can be any type, and not every type has '<'; if this class needs it, list it in 'requires T { … }' [sema.notRequired]
error: 'SortedList' needs '<', and 'Packet' doesn't have it [sema.genericRequirement]
```
A C++20 concept checks the *caller*. It doesn't check that the template's body stays within the concept: a body that adds two `std::totally_ordered` values compiles, and fails for the first type with no `+`.

**bob has one exception.** Some things depend on the type and no list can promise them: `@[noalloc]`, `@[stack]`, an array size of 0. They're found when the blank is filled in, and reported at your use with a note pointing into the block.

## Inside the bob compiler
```mermaid
flowchart TD
    SRC["Your unit: generic blocks and uses"] --> DECL["Collect declarations"]
    BOBI["Imported .bobi files:<br/>their generic blocks, as source"] --> DECL
    CORE["bob's core: sort, sort:"] --> DECL

    DECL --> CHECK["Check each block on its own<br/>checkBlocks: a separate analysis,<br/>T is TypeKind::blank"]
    CHECK -->|"error in the block"| E1["Reported in the block;<br/>its uses stay quiet"]
    CHECK -->|"type doesn't fit"| E2["sema.genericRequirement<br/>at the use"]

    DECL --> FILL["Fill in each use<br/>fillInGenerics"]
    FILL --> KEY{"Same types<br/>seen before?"}
    KEY -->|yes| SAME["Use that class"]
    KEY -->|no| COPY["Copy the syntax tree:<br/>new node ids, T is an alias"]
    COPY -->|"a copy may need more copies"| FILL

    COPY --> REST["The usual analysis: bodies,<br/>escape analysis, effects"]
    SAME --> REST
    REST --> SHARE{"Can other units<br/>make the same class?"}
    SHARE -->|yes| ODR["linkonce_odr, in a COMDAT"]
    SHARE -->|no| INT["internal to this object file"]
```
1. **Checking** (`analyzerRequirements.cpp`). The unit is analyzed a second time, with each block filled in with its own blanks, and the result is thrown away. It adds about 5% to compiling, and units without generic blocks skip it.
2. **Filling in** (`analyzerGenerics.cpp`). `Stack of: int32` copies the block's syntax tree. Every node gets a new id, because results are stored by id, and in the copy `T` is an alias of `int32`.
3. **One class for each set of types.** `Pair of: [int32, string]` and `Pair of: [V: string, K: int32]` are the same class, and an alias counts as what it stands for.
4. **Limits.** Copies that need each other more than 50 deep, or more than 1000 in a unit, are `sema.genericTooDeep`, so a type that contains ever larger versions of itself is an error and not an endless compile.
5. **From here on there's nothing generic.** Sends are resolved, objects placed on the stack and references counted as in a class written by hand. `scores add: 5` is a direct call that LLVM can inline.
6. **Extensions come later.** The first send of `largest` to an `array of: int32` makes that copy, while bodies are being checked (`analyzerGenericExtensions.cpp`).

**How errors find your line:** every source range in a copy carries the copy's number. An error in a copy is reported at the use that made it.

## Modules and the linker
A generic class can't be compiled ahead of time, since its module doesn't know the types. So the module's interface file carries the block's **source**, and each unit that fills it in compiles it.
```mermaid
flowchart TD
    subgraph MOD["Module stacks: generic class Stack"]
        SB["stacks.bobi<br/>has the block's source"]
        SL["stacks.lib<br/>no code for Stack"]
    end
    SB --> R["report.bob<br/>Stack of: int32"]
    SB --> A["app.bob<br/>Stack of: int32, string, uint32<br/>and Stack of: Secret, a private record"]
    R --> RO["report.lib<br/>Stack of: int32 (shared)"]
    A --> AO["app.obj<br/>int32, string, uint32 (shared)<br/>Secret (app's own)"]
    RO --> L["Linker"]
    AO --> L
    SL --> L
    L --> EXE["app.exe<br/>one copy of each"]
```
**Two kinds of copy:**

| | Shared | The unit's own |
|---|---|---|
| **When** | the block is exported, and so is every type that fills it in | the block or one of the types is private, or the type fits only through a private `extends` |
| **Symbol** | `bob.stacks.Stack of: int32.push:` | `bob.app.stacks.Stack of: Secret.push:` |
| **LLVM linkage** | `linkonce_odr`, in a COMDAT | `internal` |
| **In the linker** | duplicates are dropped by name | nothing to merge |

Windows and Linux object files need the COMDAT for that. A macOS object file has none, so for macOS `bobc` leaves the COMDATs out; the symbols are `linkonce_odr` all the same, and `ld64.lld` keeps one of each.

**What the linker does, in order:**
1. **Merges by name.** Every unit's `Stack of: int32` has the same symbols, and the linker keeps one of each. The class description is merged too, so it's one class in the whole program.
2. **Drops what nothing uses.** Shared messages that nobody sends disappear (`--gc-sections` on Linux, `-dead_strip` on macOS; `lld-link` does it by default, and with `-g` `bobc` asks for it with `/opt:ref`).
3. **Folds identical code** (Windows, without `-g`). `lld-link` gives shared functions with the same machine code one address. In the program above, `count` is one function for `int32`, `string` and `uint32`. With `-g`, `bobc` turns this off (`/opt:noicf`), so that each address has one name in the debugger. For Linux and macOS, `bobc` doesn't ask `ld.lld` or `ld64.lld` for it.

**Good to know:**
- **Use the same options everywhere,** as `bobc --make` does. Which unit's copy is kept isn't defined.
- **Changing a block's code recompiles importers.** Its text is part of the interface's fingerprint. Changing an ordinary message isn't: that rebuilds only its own module.
- **The messages of a generic `extends` aren't shared.** Each unit that sends `largest` has its own copy.
- **DLLs.** A bob DLL can export a generic block, but its interface can't mention a filled-in class, since each side would have its own. Filled-in records and enums are fine: they're only data.

**How the others do it:**

| | What crosses the module boundary | How duplicates are handled |
|---|---|---|
| **C++** | source, in headers | each translation unit emits its copies and the linker keeps one, as in bob. `extern template` avoids making them |
| **Rust** | the generic body, inside the crate | usually compiled in the crate that uses it. At opt-level 2 and 3, crates don't share copies with each other |
| **Swift** | an entry point to the shared body | nothing to merge for the shared body. With `@inlinable`, other modules can specialize it too |

This is where Swift does something bob can't: a library can ship a generic without its source, and replace it later without recompiling its users. The price is passing metadata at run time wherever the code isn't specialized.

## What it costs
**While running: nothing.** Filled-in code runs like code written by hand. The benchmark `genericArray`, which finds the largest of a million elements with a generic message, takes 81.3 ms; the same program with the two loops written out for `int64` and `real64` takes 81.1 (2026-12-29, median of 40 runs, timed from a script, which adds some start-up). Against C++, in [benchmarks.md](benchmarks.md#dispatch-blocks-errors-text-sorting-tasks-and-a-parser), bob's takes 63 ms. The same C++ template takes 53 ms with clang-cl, which shares bob's back end, and 195 with MSVC.

**In size:** each set of types adds its code, and `--explain-generics` measures it. For `app.bob` in the diagram above, at `-O2`:
```text
app.bob:9:16: 'Stack of: string' -> 215 bytes in 5 functions; the linker keeps one for all units
app.bob:13:14: 'Stack of: Secret' -> 208 bytes in 5 functions
app.bob:7:18: 'Stack of: int32' -> 169 bytes in 5 functions; the linker keeps one for all units
app.bob:11:14: 'Stack of: uint32' -> 169 bytes in 5 functions; the linker keeps one for all units
```
**In compile time:** each copy is analyzed and optimized again. A generic container used with 50 element types ([benchmarks.md](benchmarks.md#a-generic-container-with-50-element-types-compile-only-ms-594-lines-of-bob-703-of-c)):

| | bobc | clang-cl | MSVC |
|---|---:|---:|---:|
| `-O0` | 191 ms | 1,637 ms | 857 ms |
| `-O2` | 1,049 ms | 2,597 ms | 1,191 ms |

Part of that lead is C++'s standard headers, which bob has no equivalent of. The jump from `-O0` to `-O2` is LLVM optimizing each copy. Swift and Rust weren't measured.

## Pros and cons
**bob**

| Pros | Cons |
|---|---|
| No run-time cost, and copies can be inlined | Code grows with each set of types |
| A block is checked where it's written, and errors are short and at your line | The block's source ships with the module |
| Numbers, enums and strings fit without declaring anything, and so do records for anything but operators | A type can fit by accident: having a `<` doesn't mean it's a sensible order |
| The later stages, the debugger included, see ordinary classes | Each copy is analyzed again, in each unit that makes it |
| One class in the whole program, merged by the linker | Changing a block's code recompiles its importers |
| Small: no second language inside the language | No special versions for a type, no variable number of blanks, no generic protocol messages |

**The others, for comparison**

| | Pros | Cons |
|---|---|---|
| **C++** | the most powerful: specialization, variable numbers of parameters, values of many types, computing while compiling | bodies are checked at each instantiation, with long errors; headers compiled again in every file; easy to make too clever |
| **Swift** | works without the source and across binary libraries; one body can serve every type, so less code; protocols with associated types | slower where it isn't specialized; whether it's specialized depends on the optimizer and on what's visible |
| **Rust** | as fast as C++, with bodies checked once; traits with associated types and default methods; `dyn` when one body should serve all | compile time and size, as Rust's own guide says; the orphan rule; bounds can get long |

**When a copy for each type isn't what you want,** bob's answer is a protocol: `array of: Shape` holds objects of any class that implements `Shape`, with one copy of the code and a table lookup for each send. That's Rust's `dyn` and C++'s virtual functions. It works for objects, not for numbers or records.

## Feature by feature
| | bob | C++ | Swift | Rust |
|---|---|---|---|---|
| Generic classes or structs, and enums | yes | yes (no enums; `std::variant`) | yes | yes |
| Generic functions on their own | no, they belong to a type | yes | yes | yes |
| New messages on existing types | `extends array of: T` | no; free functions | `extension … where` | a trait and an `impl` |
| Constants as parameters | whole numbers, `bool`, plain enums | those and many more | `Int`, from Swift 6.2 | integers, `bool`, `char` |
| Arithmetic on them in types | yes: `[0 to: size - 1]` | yes | no | not in stable Rust |
| Require a base class | `requires M: View { … }` | `std::derived_from` | yes | no classes |
| Associated types | no | yes | yes | yes |
| Special version for one type | no, by decision | yes | overloads with narrower constraints | not in stable Rust |
| Variable number of parameters | no | yes | parameter packs | no; macros |
| Default parameters | not yet | yes | no | on types |
| Names a requirement for reuse | not yet | concepts | protocols | traits |
| Generic messages in an interface | not yet | no, for virtual functions | yes | yes, but not through `dyn` |
| One body for every type | no; use a protocol | no | yes | no; use `dyn` |
| Filled in at run time | no | no | yes | no |

"Not yet" and "by decision" are explained in [bob-proposal-generics.md](bob-proposal-generics.md#6-not-included) §6 and [design.md](design.md) §4.5.

## Sources
bob's side was checked against the compiler and its output. The other languages' was checked on 2026-12-29 against the pages below; what they don't cover, such as most of the feature table, is general knowledge of those languages.
- **C++:** cppreference on [templates](https://en.cppreference.com/w/cpp/language/templates), [class templates](https://en.cppreference.com/w/cpp/language/class_template) and [constraints](https://en.cppreference.com/w/cpp/language/constraints); GCC on [template instantiation](https://gcc.gnu.org/onlinedocs/gcc/Template-Instantiation.html); Microsoft on [/OPT:ICF](https://learn.microsoft.com/en-us/cpp/build/reference/opt-optimizations?view=msvc-170). What a concept does and doesn't check was tried with MSVC.
- **Swift:** [optimization tips](https://github.com/swiftlang/swift/blob/main/docs/OptimizationTips.rst), [SE-0193](https://github.com/swiftlang/swift-evolution/blob/main/proposals/0193-cross-module-inlining-and-specialization.md) on `@inlinable`, [SE-0452](https://github.com/swiftlang/swift-evolution/blob/main/proposals/0452-integer-generic-parameters.md) on integer parameters.
- **Rust:** the compiler guide on [monomorphization](https://rustc-dev-guide.rust-lang.org/backend/monomorph.html); the reference on [generics](https://doc.rust-lang.org/reference/items/generics.html), [implementations](https://doc.rust-lang.org/reference/items/implementations.html) and [trait objects](https://doc.rust-lang.org/reference/types/trait-object.html); Cargo on [profiles](https://doc.rust-lang.org/cargo/reference/profiles.html).
- **LLVM:** [linkage types and COMDATs](https://llvm.org/docs/LangRef.html).
