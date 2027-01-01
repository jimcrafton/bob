# Review: The Book of Bob (`docs/bob.md`) against the code

> **2027-01-01.** A later review of the book is `bob-book-review-2026-12-26.md`. The verdict's "compile the book's examples as tests" is built: `tests/docTests.cpp` (2026-12-29, `a5e7afd`). The text below is as written.

Reviewed 2026-12-09 against `main` at `4531dab` ("phase 13 part 3 done"). The book was last changed at `2b558be` (phase gap 4), so it is three commits behind. I checked claims against `src/`, `docs/semantics.md`, `tests/programs` and `docs/benchmarks.md`. Nothing was compiled: the toolchain is Windows/LLVM and wasn't available.

## Verdict

The book is accurate where it covers things. Selectors, flags, diagnostics, attribute order and runtime names in it all exist in the source. Its Q&A voice works well, and it is honest about costs. Its weaknesses are the ones a senior systems programmer would hit first:
- it is already out of date (payload enums);
- it overreaches in two places (RAII, the benchmark table);
- it leaves out the questions such a reader asks before anything else: generics, the safety model, debugging, resource cleanup, numeric semantics, equality and hashing.

The best single change is to compile the book's examples as tests, so the book can't drift again.

---

## 1. Out of date (fix now)

**Payload enums are built (phase 13).** Part 5 ("Tagged unions … are not yet built"), Appendix F ("no enums with payloads yet") and Appendix G all say otherwise. What's built (semantics.md, "Payload enums"):
- `enum Token { number: int64; word: Span; open; }`, constructed as `Token number: 42` and `Token open`;
- `case t of { Token number: { [n] … } Token open: { … } }`, exhaustive without `else`;
- `t is: Token open`, and per-member queries `t number → int64?`;
- managed payloads (strings, objects), plus their layout, C-header form and shareability rules.

Still missing, and the book should say so: `=`, `printString` and `name` on them; using them as compile-time constants; using them as error types. The last one matters because Part 10 recommends enums as error types.

**`Library load:` needs a `Reflector`.** semantics.md says loading a plugin "acts through reflection, so main needs its `Reflector` (`sema.reflectorRequired`)". Neither DLL example in Part 14 shows this, so a reader who copies them gets an error.

**`docs/bob-outline.md`** still lists tagged unions and error handling as proposals. Delete it, or keep it in sync with the book.

## 2. Inaccurate or overreaching

- **RAII (Part 8):** "an object that holds a file closes it when it's dropped, as C++ RAII would." Only the built-in `File` does that. `destroy` is generated code that releases reference fields, and `File` is special-cased inside it. Users can't write a `deinit` (there is no `"deinit"` anywhere in `src/semantic`). Reword this until the agreed `deinit` proposal lands.
- **"Everything you write is a message send" (Part 1)** contradicts Part 4, which says control flow is statements. Say "most of what you write", or explain why control flow is the exception.
- **The benchmark table (Part 1) is selective.** It shows the wins and leaves out `stringCompare` 1.80×, `stringConcat` 1.66×, `dictionary` 1.28× and `stringBytes` 1.21×. "Close, and sometimes faster" is fair, but an experienced reader will check, and the omission costs trust. Show every row, or give the range and link the rest.
- **`c qualifiedName  # "meta.Rect"` (Part 13):** the example's unit happens to be called `meta`, which is also the compile-time query word. Rename the unit.
- **Part 14 order:**
  - "Can a kernel load bob DLLs?" comes before bob DLLs are explained (two answers later).
  - That later answer points to "(Part 14)" while already inside Part 14.
- **Part 2 hard-codes `D:/code/LLVM-23.1.2`.** That's fine for building.md, but in a book it dates fast.

## 3. Missing topics (expand)

In priority order for the target reader:

1. **Generics.** There are none. The book only says so in passing, in appendices E and F. Give it its own answer:
   - built-in containers are generic and inferred;
   - `block` parameters get their shape from use;
   - protocols are the abstraction tool;
   - you can't write your own `Stack of: T`.

   This is the first thing a Rust, C++ or Swift programmer will look for.
2. **The safety model, in one place.** `@[unsafe]` currently shows up in Parts 5, 8 and 14. A systems book needs one chapter covering:
   - what safe code guarantees (no null, no uninitialised reads, bounds and overflow checks, data-race freedom);
   - exactly what `unsafe` unlocks;
   - what becomes undefined. semantics.md already names cases: reading a union, writing raw bytes through a pointer or union that breaks subrange invariants (and with them proven-range check removal), and foreign exceptions skipping cleanup.
3. **Debugging.** `bobc` emits no debug info (no `DIBuilder` in `src/`). Say so plainly, and list what you do have: traps with locations, error-return traces, the leak report, `--explain-dispatch`, `--dump-llvm`, `isOnStack`.
4. **Resource cleanup.** "How do I close a handle or free a DMA buffer when an object dies?" Today the answer is "explicitly". Point to the `deinit` proposal.
5. **Equality, hashing and ordering for your own types.**
   - `=` on objects is identity (only Appendix D mentions it).
   - Can you define `=` for a class or record?
   - Hashtable keys are limited to integers, enums, `char`, `bool` and strings, so a record can't be a key.
6. **Defining operators.** The grammar accepts `msg + other:Point` in extensions, but the book never shows it. Also say that a value-type extension can't change `self`. Containers' `add:` does change its receiver, but it is compiler-special (`@[mutating]` is only proposed).
7. **Iterating your own types.** `for … in` works only on built-ins. Say what to do instead, such as a `do:` message taking a block.
8. **Numeric semantics:**
   - how integer `/` and `%` round, and the sign of a remainder;
   - real→int conversion (rounding, NaN, out of range);
   - `@[atomic]` is sequentially consistent (semantics.md line 1064; the book doesn't say).

   None of this is in the book, and some isn't in semantics.md either.
9. **SIMD vectors and `--cpu`** (P12-23, built). The benchmark table cites `real64x2`, but there's no section on it. Cover `real64x2/x4`, `real32x4/x8`, lane access, `sum`, `--cpu=v3`/`native`, and the not-yet list.
10. **COM and the Win32 metadata** (P12-19, built):
    - bobimport `metadata` manifests;
    - handles with `inherits` bases, and `extends` on handles;
    - COM wrappers that fail with an `HRESULT`;
    - COM objects aren't ARC'd, so you call `release` yourself;
    - `examples/direct2d`.

    The book covers only header import.
11. **Class-side messages aren't inherited** (`Dog named:` doesn't find `Animal`'s). There's also no `@[override]`, so a misspelt override quietly declares a new message. Both will surprise Smalltalk and Delphi programmers, and both are agreed or proposed changes. Mention them in Part 6.
12. **DLL versioning.** Importers bake in "one implementation, call it directly", so adding an override to an exported class silently breaks DLLs that were already built against it. Anyone shipping `--dll=bob` libraries needs to know.
13. **The program environment.**
    - There are no environment variables and no binary stdin.
    - What happens on stack overflow isn't documented anywhere.
    - Turning a string into a number: the book's own error-handling example hand-rolls `digit:`, and I couldn't find a built-in.
14. **A short tour.** A two-page worked program near the start (a word counter, say) that uses a module, a class, a failing send and `Tasks run:`. A FAQ is a good reference but a poor way to learn the language for the first time.

## 4. Shrink or move

- **Part 2:** cut the toolchain table and the Debug-LLVM explanation down to "see building.md" plus the two `cmake` lines.
- **Part 14:** keep freestanding programs, C interop, ports, interrupts and DLLs. The bootloader walkthrough, porting guide and Arduino/ESP32 assessment are roadmap material. Reduce them to one "Where bob runs and where it's going" section, or an appendix.
- **Part 15:** the compiler pipeline and the `bobSyntax`/`bobSemantic` internals belong in tooling.md. Keep diagnostics, lint, `--explain-dispatch` and Python.
- **Part 12:** the deadlock list is good but long. Keep the rules and move the trap catalogue to Appendix B.
- **Appendix G:** it will change every phase, so generate it from `project-tracker.xlsx` or semantics.md's "Not yet" lines rather than maintaining it by hand.

## 5. Structure

- **Forward references.** Readers meet `ifNil:`, `ifFailed:` and blocks in Parts 4, 5 and 11, before Parts 7 (Blocks) and 10 (Errors). Either move Blocks right after The basics and Errors right after Blocks, or add a half-page preview of both in Part 4.
- **Part 6 is the most likely to change.** Pending items: closed hierarchies and `@[open]`, `deinit`, class-side inheritance, mandatory `@[override]`, `@[final]`, `@[mutating]` and the bob-coded core. Mark it provisional the way Part 5 marks its "not yet" items.
- **Keep the book from drifting.** Extract every complete code block into `tests/programs/book/` and run them in `bobTests`. Partial snippets can be skipped or marked. The book went stale within a day of phase 13 landing; this stops it happening again.

## Suggested table of contents

1. Introduction
2. Getting started (short), plus **A tour of bob**
3. Program structure
4. The basics, plus **numeric semantics**
5. Blocks (moved up)
6. Errors and correctness (moved up)
7. Types, plus **payload enums**, **vectors**
8. Objects and messages, plus **operators**, **equality and hashing**, **iteration**, **generics (there are none)**, provisional notes
9. Memory, plus **resource cleanup**
10. Text, plus **parsing numbers**
11. I/O and the runtime, plus **the program environment**
12. Concurrency
13. Compile time and reflection
14. **Safety and `unsafe`** (new; collects the rules)
15. Systems programming (shorter), plus **COM**, **DLL versioning**
16. **Debugging and diagnostics** (new; takes the useful parts of Tools)
- Appendices: grammar, diagnostics (plus traps), attributes, bob for X programmers, roadmap (generated)
