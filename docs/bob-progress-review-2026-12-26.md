# bob progress review, 2026-12-26 (528197d → 4678a92)

> **Follow-up, 2026-12-27 (`89dc276`).**
> - **§1 is fixed** (P25-04). All the bad cases below are now refused, and tests were added. **Don't use `bob-defer-narrowing-fix.patch`:** it's obsolete and doesn't apply.
> - **§2 is fixed** (P12-43, P12-44): interfaces record which compiler built them, and bob DLLs stay DLLs.
> - **§4:** the `generics` branch now has steps 1–5. `block { … }` types still aren't built.
> - **Phase 27 is complete** (`07908ec`). Abstract messages did what the book says in 17 small test programs run through the analyzer.
> - **New bug, older than phase 27: fixed arrays and tuples of objects start as nil** (below).
>
> **2026-12-28 (`98059ad`):** that bug is fixed (P11-22, `sema.missingInitializer`), generics are on `main`, and `block { … }` types are built.

## 0. Bug found 2026-12-27: object slots that start as nil
Safe code, accepted with no error at `07908ec`:
```
class Car { public { n: int64; } msg hi -> int64 { return n; } }

xs: array of: Car by: [0 to: 3];
(xs at: 0) hi;                       # the slot is nil, though its type is Car, not Car?

r: [Car, int32];
[c, n] := r;
c hi;                                # the same
```
- **Cause.** With no initial value, codegen fills both with `defaultValue`, which is a null pointer for a class. The analyzer refuses elements with no default for blocks, pointers and `Class`, but not for objects. Payload enums already get this right ("carries a 'Car', which has none").
- **Also affected:** a class field of such a type, arrays of arrays, protocols as the element, and abstract classes. Not records, which can't hold objects.
- **Suggested fix.** Without an initial value, a fixed array or tuple that holds an object, protocol or abstract class directly is an error, naming the optional form: `array of: Car? by: [0 to: 3]`, which already works. A class field of such a type must be given when constructing. The alternative, building an object for every slot, hides allocations and can't work for protocols, abstract classes or classes with required fields.
- **For generics:** the table in `bob-generics-branch-review-2026-12-27.md` §3 lists `array of: T by: [0 to: 3]` as failing only for blocks. It should fail for classes too.
- **How checked:** the analyzer was run; the null value was read in `codegenValues.cpp` and `codeGenerator.cpp`, not run.

Covers the tooling library (P12-31 to P12-37), debug info and Natvis (P12-38 to P12-40), references and rename (P12-41, P12-42), the end of phase 22, all of phases 23 and 24, and the first step of 25. 32 commits, about 20,500 lines added.

**How it was checked.** bob's front end now builds without LLVM, so I built it on Linux (GCC compiles it as is, though its CMake files refuse anything but MSVC) and ran real programs through the analyzer: every program in `tests/programs/run` (no problems reported, as expected), the examples in the book, and about 60 small programs written to break phases 23–25. Code generation, the runtime, the debugger work and rename were not run. The tracker reports 753/753 tests, debug and release.

## Summary
- **One real bug: a hole in nil safety through `defer`.** It dates from phase 18, and `supports:` widened it. A tested fix is below.
- Phases 23, 24 and 25's first step held up. The errors are precise and usually say what to write instead.
- `--make` still doesn't notice a new compiler. Phase 24 changed the class layout, so this can now produce programs that crash.
- `block { … }` for block types, decided 2026-12-24 for "before phase 21", isn't built and isn't recorded in the repo.

## 1. Bug: `defer` keeps facts that are no longer true
Safe code, accepted with no error:
```
msg f: (a: Link?) {
    b := a;
    if b = nil { return; }
    defer { Console printLine: b value printString; }   # checked as if b can't be nil
    b := nil;                                           # but it is, when the defer runs
}
```
With `supports:` it's a wrong-type read:
```
if b supports: Dog {
    defer { Console printLine: b age printString; }     # reads Dog's field …
    b := Cat name: "x";                                 # … from a Cat
}
```
It also leaks the other way. What the body assigns counts as done straight away:
```
b: Link?;
defer { b := a; }
Console printLine: b value printString;                 # accepted; b is still nil
```
**Cause.** `checkDeferBody` checks the body with the facts that hold where the `defer` is written, and leaves its own facts behind. The body runs when the scope ends. `defer ifFailed` has the same problem, with or without `[e]`. Loops are safe, because a loop already drops facts about what it assigns. "Flow narrowing" in `semantics.md` doesn't mention `defer`.

**Fix (tested in the analyzer).** Three rules:
1. In the body, drop facts about locals that a later statement of the same scope assigns.
2. After the `defer`, go back to the facts from before it.
3. A local the body assigns is never narrowed again in that message, as for blocks.

All eight bad variants that got through before are then refused. A `defer` that uses a checked local nobody reassigns still compiles. No program in `run`, `boot`, `uefi`, `io` or `examples` changes. The patch (`bob-defer-narrowing-fix.patch`, about 45 lines in three files) was handed over in the chat. It still needs tests in `semanticTests.cpp`, a line in `semantics.md`, and your full test run.

## 2. `--make` and a new compiler
The 2026-12-23 review listed six gaps in deciding what is stale. I rechecked two in `staleReason`, by reading:

| Gap | Today | Why it matters now |
|---|---|---|
| A new compiler rebuilds nothing | **Still open.** The `built:` stamp holds options only | P24-01 added a field to `BobClass`, moving the vtable from offset 80 to 88. An old `.lib` linked with new code calls through the wrong slot |
| An edited bob DLL module is rebuilt as a static library | **Still open.** The `dll` check comes after "source changed" | Unchanged |

`frontEndId()` now exists, so part of the first fix is cheap: put it in the stamp. It covers the three front-end libraries and `abi.h`, but not `objectModel.h` or code generation, so hash those too. Until then, use `--build-all` after every `bobc` update.

## 3. What was built
**Tooling library.** All nine steps of the proposal are done, including the points from the last review: `BOB_INVARIANT` throws instead of aborting, there's a fuzz target, and `--serve` stays as the fallback. A search of the three libraries finds no `abort`, `assert` or `std::terminate`. Building it on Linux nearly unchanged is a good sign for the library boundary.

**Debug info.** `bobc -g` writes CodeView and a PDB for every kind of image, with Natvis embedded. `debugging.md` is honest about limits. Two for the IDE: a breakpoint on a `defer` line stays pending, because the line has several addresses; and freestanding images have a PDB that nothing has debugged.

**References and rename.** Rename applies the edits to a private copy, analyzes it, and refuses if any name changes meaning. That's the right design, and stronger than most editors.

**Phase 23, `@[mutating]` and `incr`.** Refusals are right for parameters, loop variables, constants, array elements, atomics, started blocks and chained changes. One cost to remember: `bag items add: 3` through a getter and setter you wrote yourself copies the container each time. The book and `semantics.md` both say so.

**Phase 24, classes.**
- **Inherited class-side messages, `-> Self` and `Class of:`** work together, and a class that can't be built that way is named in the error.
- **`@[override]`** catches both a missing mark and a misspelt message.
- **Private subclasses are now described in interfaces.** That fixed a real bug, where importers called the superclass's message directly.

**Phase 25, `supports:`.** Narrowing survives `and`, early exits, copies to a new variable and class errors in an `error` section, and ends on reassignment. The parenthesis error for `a supports: Dog and b` is a nice touch. Apart from `defer`, I found no way to get a wrong type out of it.

## 4. Decisions and records
- **`block { … }` types.** The parser rejects the new spelling, and `roadmap.md`, `design.md` and `proposals.md` don't mention the decision. The generics proposal is written in it. Every phase adds block types to convert, so I'd do it next, before P25-02.
- **`design.md` §4.5** still says "there are no user-defined generics" and plans type-returning messages. You've replaced both. Add a line pointing to the new decision now, not at the end of the generics work.
- **The `generics` branch** has no commits of its own and is two commits behind `main`. P24-04 and P25-01 both changed the analyzer heavily, so bring it up to date before starting.
- **`semantics.md`** opens with "as of phase 20".
- **P23-02's `incr`** is built into the compiler until P29-04, as planned.

**Closed since the earlier reviews:** D17–D19 confirmed; the D9 row; the phase 19 heading; `for (a, b)` in `semantics.md`; the "User iterators" backlog item; the `.old` file; `deinit` in the tracker; a Tooling section in the roadmap.

**Still open from them:**
- `FailStmt::lowered` and `ForStmt::lowered` are still written into the syntax tree.
- `bobimport.md` says `--contracts=off` removes the COM thread check, but not that it's meant to stay on.
- `semantics.md` says compile-time code loads the imported libraries, but doesn't warn that building a project therefore runs code from the modules it imports.

## 5. Suggested order
1. The `defer` fix, with tests.
2. The compiler id in the `--make` stamp, and the DLL check moved first.
3. `block { … }` types, on a short branch.
4. P25-02 and P25-03: `case` over classes.
5. Bring `generics` up to date and start its step 1.
