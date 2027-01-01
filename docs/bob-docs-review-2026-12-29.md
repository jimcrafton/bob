# Documentation review, 2026-12-29

> **Applied 2026-12-29 (`a5e7afd`),** the commit that added this file: the corrections went into `bob.md`, `generics.md`, `features.md`, `implementation.md`, `benchmarks.md`, `building.md` and `debugging.md`, and `tests/docTests.cpp` was added, which compiles or parses the documents' bob examples and checks their links, the index in `docs/README.md`, the diagnostic codes and `bobc`'s options. Checked 2027-01-01: C1 to C6, C8, B1, B2, B4 to B7, B13 to B15 and the LLVM version read as this review asks. The gap behind B10 is closed in the compiler since: `sema.unusedLocal` (P33-01, 2026-12-30). The text below is as written.

A check of the documents that explain bob, at `d5c72a8`: `README.md`, `docs/README.md`, `features.md`, `bob.md`, `generics.md`, `implementation.md`, `benchmarks.md`, `building.md`, `debugging.md`, `boot.md`, `porting.md` and `python.md`, with the language comparisons in `design.md` and `semantics.md`. Dated `bob-*` and `proposals*` files were left out: they're history.

**Verdict.** The documents are in good shape. Every link and anchor works, and the numbers, versions, options and error codes I checked match the source. `generics.md` is the best of the comparisons, with one real gap: its running example, `<`, is the one kind of message a record can't have. The Book of Bob has the most errors. Four of its comparisons with other languages are wrong, and a few passages describe bob before `@[open]` and before the December benchmarks.

Line numbers are for `d5c72a8`.

## 1. Comparisons that are wrong
| # | Where | It says | In fact | Change to |
|---|---|---|---|---|
| C1 | `bob.md` 2755 | "Not equal is `<>` (as in Smalltalk)" | Smalltalk writes `~=` (and `~~` for "not the same object"). `<>` is Pascal's, as line 39 of the same book says | "Not equal is `<>`, not `~=`. There's no `==` or `~~`: `=` on objects already compares identity, and a class can't redefine it." The last part matters to Smalltalkers, who expect to override `=` |
| C2 | `bob.md` 1303 | "Compared to Swift, they're explicit: a class conforms by saying `implements` …" | Swift's conformances are just as explicit. The real differences are elsewhere | "As in Swift, a type conforms only by saying so. Unlike Swift, only classes can conform (not records, enums or numbers), the conformance must be in the class's own unit, and there are no associated types." |
| C3 | `bob.md` 1303 | Protocols are "the only way to extend a class hierarchy across modules (below)" | Out of date since phase 28: `@[open]` classes can be inherited from other modules | "They're the usual extension point between modules; the other is an `@[open]` class (below)." |
| C4 | `bob.md`, "Why is there no plain `length`?" | "every language that has one picks one of those three answers" | Java, C# and JavaScript pick a fourth, UTF-16 code units. Rust and Go count bytes, Python code points, Swift graphemes | "Because every language that has one picks one answer: bytes in Rust and Go, UTF-16 units in Java, C# and JavaScript, code points in Python, graphemes in Swift. Code that assumed another breaks …" |
| C5 | `generics.md` 101 | "If a bob type lacks a message, an ordinary `extends` can add it, for a type from another module or a built-in one too" | Not for `<`, which every example on the page uses. An extension of a record, an enum, a number or another module's class can't declare an operator (`sema.cannotExtend`). A record has no other way to get one, so it can never fill in `SortedList` | Add: "Operators are the exception: only a class can have its own `<`, declared in its own unit. A record can't fill in `SortedList`; ask for a keyword message, such as `isBefore:`, or take a block." |
| C6 | `generics.md` 262 | "Numbers, records and built-in types fit without declaring anything" | True for keyword and unary messages and for fields, false for `<` on records | "Numbers, enums and strings fit without declaring anything, and so do records for anything but operators" |
| C7 | `bob.md` 2771 | "bob infers what Swift annotates: … and stack placement of objects is automatic" | Swift doesn't annotate stack placement. Its optimizer also promotes class instances that don't escape. bob's differences are that it works at `-O0`, covers the whole program, and can be reported (`--explain-dispatch`) or required (`@[stack]`) | Keep `@escaping` as the example of "infers what Swift annotates". Then: "Swift's optimizer also puts some objects on the stack; bob does it at every level, tells you, and lets you require it." |
| C8 | `bob.md` 36 | Smalltalk-80 gives "… blocks, `:=`, and the idea …" | Smalltalk-80 was written with a left arrow. `:=` came to Smalltalk later; Pascal always had it | Move `:=` to the Pascal line |

Two that are right but could mislead:
- **`bob.md` 2077,** "bob infers the failure instead of `throws`, and checks the exact type". Swift 6 has typed throws, `throws(E)`, so checking the exact type is no longer a difference. Inferring it is.
- **`bob.md` 1102,** "Objective-C's `objc_msgSend` is still there". It's bob's own `bob_msgSend`, built the same way.

## 2. Claims about bob that are wrong
| # | Where | It says | In fact |
|---|---|---|---|
| B1 | `bob.md` 232 | First example of Part 3: `record Item { name: string; count: int32; }` | Doesn't compile: `sema.referenceInRecord`. Make it a class, or use `id: int32` |
| B2 | `features.md` 88 | Lists "inline assembly" as built | There is none, by decision (`design.md`; `bob.md` 2487 says so too). The heading at `bob.md` 2472 also suggests it. Say "assembled `.obj` files" |
| B3 | `features.md` 108 | "Not built: `=`, `<` and hashing defined by your own types, for the containers to use" | A class's own `<` works and `sort` uses it. Only `=` and hashing are missing, and all operators on records |
| B4 | `features.md` 53 | The leak report "lists what was never freed" | It prints a count and a size, nothing about which objects |
| B5 | `implementation.md` 82 | "Results without a declared type are inferred here" | A message's result is never inferred: `sema.unexpectedReturnValue`. Only a block's is |
| B6 | `implementation.md` 160 | "Everything in bob is a message send" | `if`, `while`, `for`, `case` and assignment aren't, as the book explains. The tier 0 row below it also lists `if` and loops |
| B7 | `implementation.md` 204 | "The tree never changes after parsing" | The analyzer sets `ForStmt::lowered` (`analyzer.cpp` 3839) and `FailStmt::lowered`. Say "with two exceptions", or fix the code (I3 in the full review) |
| B8 | `bob.md` 1346 | "An extension can't declare a binary operator either" | It can for a class of the same unit. The next section's reason ("because extensions can't declare them") needs the same limit |
| B9 | `bob.md` 1720–1722 | "you can't subclass a library's concrete base class" | Unless it's `@[open]`. The first paragraph says so, the conclusion doesn't |
| B10 | `bob.md` 388 | "A few rules keep typos from creating variables" | They catch one kind. `cuont := 5;` and `cuont := count + 1;` both compile silently. Say that plainly (L1 in the full review) |
| B11 | `bob.md`, Part 14 | "Code outside `unsafe` can't corrupt memory" | Not in a freestanding program: nothing guards the stack, so deep recursion writes over whatever is below it. The "two limits" paragraph mentions only Windows |
| B12 | `bob.md`, end of Appendix C | List of attributes the compiler writes | `runs` is missing |
| B13 | `debugging.md` 132 | "`Shape new` goes through generated code" | `Shape new` is an error; write `Shape name: …` |
| B14 | `docs/README.md` 93 | "The repository's `CLAUDE.md` has the project's conventions" | The file isn't in the repository. Commit it, or drop the sentence |
| B15 | `benchmarks.md` 58 | "a record in an array can't be changed in place" | It can in a fixed array, which this is: `(bodies at: 2).mass := 5.0` compiles. The benchmark could use it |

## 3. Out of date or inconsistent
**The book's speed table (`bob.md` 53–74).** It says "every row, each with its latest measurement", and neither is true any more.

| Row | Book | `benchmarks.md`, 2026-12-29 |
|---|---:|---:|
| empty | 0.91 | 0.93 |
| `add:` | 1.03 | 1.06 |
| `at:` vs `[]` / `at()` | 1.05 / 0.77 | 1.04 / 0.74 |
| hashtable | 0.61 | 0.60 |
| dictionary | 1.12 | 0.85, or 0.91 in the later run |
| `s := s + "ab"` | 1.00 | 1.01 |
| string's bytes | 0.75 | 0.78 |
| string `=` | 1.80 | 1.78, then **1.21** after P12-53 |
| string concatenation | 0.84 | 0.88 |
| file | 0.92 | 0.94 |
| small objects / large / 8 tasks | 0.75 / 0.40 / 0.86 | 0.71 / 0.37 / 0.91 |
| n-body / with vectors | 0.96 / 1.05 | 0.95 / 1.07 |

- **15 newer benchmarks are missing,** and they include bob's worst rows: `printInts` 2.01 and `printReals` 1.68 against `to_chars`, `blockCalls` 1.31 against a template, `dispatchProtocol` 1.23. Leaving them out flatters bob. The best are missing too: `sort` 0.48, `jsonParse` 0.27.
- **"Not measured yet: … closures and dynamic sends"** is half out of date: blocks are measured now.
- **Say which compiler.** The table is against MSVC. Where clang-cl was tried on the same C++, the answer changed once: `genericArray` is 0.32 against MSVC but 1.19 against clang-cl, which shares bob's back end. A sentence is enough; a clang-cl column in `benchmarks.md` would settle it.
- **Better: show five or six rows, good and bad, and link to `benchmarks.md`.** A copy of the whole table will go stale again.

**Others:**
- **No C runtime.** `README.md` 3, `features.md` 79, `implementation.md` 242 and `bob.md` 33 say it without a limit. Linux programs link glibc, as a way into the OS. Add "on Windows", or one clause about Linux.
- **LLVM's version.** `README.md` says 22.1 or later, `docs/README.md` says 23.1.2. Newcomers should be told one thing: 23.1.2. `implementation.md` 237 calls 22.1 "the oldest accepted", but nothing in CMake checks, and `building.md` records a test with 22.1.7 only. "The oldest tried" is accurate.
- **`generics.md` 237, "While running: nothing".** Probably true, but the numbers given don't show it: they compare with C++ (63 ms against 53 with the same back end). The figure that would is the same loop written by hand for `int64` in bob.
- **`bob.md` 1006,** "compiles to the same instructions as the C++ version". `benchmarks.md` claims that for the vector loop only, and bob is 7% behind.
- **`benchmarks.md`, "Where the remaining gaps come from",** is from November. "One uniqueness check per mutation" isn't so since P12-60, and `stringCompare` has moved from 1.78 to 1.21. Date the section or refresh it.
- **History in a guide.** `bob.md` 124, 550 and 1118 explain how things were written "before phase 19". Nobody new needs it, and `bobc --fix` tells the rest.
- **`bob.md`, "What platforms does bob run on?":** a blank line splits the list before Linux.

## 4. Comparisons that hold
"Source" means I looked it up today. "Knowledge" means it matches what I know, without a source checked.

| Claim | Basis |
|---|---|
| Swift: integer parameters are `Int` only, from 6.2, without arithmetic | SE-0452 |
| Rust: crates don't share generic code at opt-level 2 and 3 | Cargo's page on profiles |
| Pascal: the last unit in `uses` wins, silently | Free Pascal and Delphi documentation |
| Smalltalk: unary, then binary, then keyword; binary operators strictly left to right | Lecture notes, University of Bern |
| Swift: a shared body, with specialized copies when the optimizer can see it | Swift's optimization tips |
| C++: a concept checks the caller and not the body; `extern template`; one copy kept by the linker | Knowledge; the page says the first was tried with MSVC |
| Rust: orphan rule, no stable specialization, no arithmetic on const parameters, `dyn` limits, defaults on types only | Knowledge |
| Swift: parameter packs, base-class requirements, no default type parameters, `open` on class and member | Knowledge |
| Java 8 default methods; Go and Rust have no implementation inheritance | Knowledge |
| Objective-C: per-class method cache; sends to `nil` allowed; categories; swizzling | Knowledge |
| Pascal: `case`, subranges, sets with `+ - *`; Borland's `shl` and `shr`; `.dcu` | Knowledge |
| Smalltalk's `^` leaves the method that made the block | Knowledge |
| C++, Swift, Delphi: a failure in a task nobody waits for is lost | Knowledge |
| Exit code 101 is what Rust uses for panics | Knowledge |

**"The compiler resolves nearly all of them at compile time" (`README.md`) is fair.** I counted the sends in the test programs, benchmarks and examples: of 12,671, 98% become inline code or a direct call. Leaving out the inline ones, 94% of 4,050 are direct, 5% go through a vtable or protocol table, and 15 sends are dynamic.

## 5. How it was checked
- **Built** the front end from `d5c72a8` with clang 18, using `building.md`'s Linux commands. They work as written.
- **Programs:** all 201 in `tests/programs/run` pass the analyzer. 37 of the book's examples pass as they stand. The others are fragments that need names from the text around them, or have parts left out; I read those, and tried the ones that looked doubtful. Each wrong claim about the language in sections 1 and 2 was tried as a small program.
- **By script:** links, anchors, file names, error codes, options and attributes in all the documents, against the source. Also the counts in `porting.md` (201 programs, 20 not on Linux yet), 304 error codes, 52 size classes, and the versions of GoogleTest and pybind11.
- **Not checked:** anything that needs Windows. No benchmark was run again, and no output of `bobc`, WinDbg or QEMU was compared. `tooling.md`, `serve.md` and `bobimport.md` were read in part, and of `design.md` and `semantics.md` only the passages that mention other languages.

## 6. Order of work
1. Section 1 and B1 to B5: readers will repeat or copy these.
2. The speed table, and "no C runtime".
3. The rest of sections 2 and 3.
