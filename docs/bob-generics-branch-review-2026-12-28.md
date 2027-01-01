# bob: generics branch review — 2026-12-28

Covers `generics` at `038c6f7`: steps 4–10 of `bob-proposal-generics.md`. Follows `bob-generics-branch-review-2026-12-27.md` (steps 1–3).

**How it was checked.** I read the rules in `semantics.md`, the tracker, the code generation changes and the conflicts with `main`. I did not read all of the new analyzer code line by line. I built the parser and analyzer on Linux and ran the repository's programs plus about 35 small ones written to break steps 4–9. Code generation, linking, leaks, the debugger and the tools (step 10) were not run here. The tracker reports `bobTests` 797 passed, 1 skipped, and `bobToolingTests` 123/123, debug and release.

> **Since then, the same day (`98059ad`):** the branch is merged, the documents are done (step 11), and the blank-name rules of §3.3 are built (GN9), as are generic records and enums, `--explain-generics` (§3.5) and `block { … }` types (§3.6). `requires T { msg incr; }` now says why it's refused. GN10–GN13 aren't built.
>
> **2027-01-01.** GN10 to GN13 were built later that day, as GN-16 to GN-19: record fields that meet requirements (GN13) and weak and unowned blanks (GN12) in `407feb5`, `requires` with a class (GN11) in `df9fb78`, blanks as hashtable keys and set elements with `hash` (GN10) in `f8c2dfb`.

## Summary
- **The feature is nearly complete.** Only step 11, the documents, is left.
- **I found no bugs of its own.** Nothing crashed, nothing wrong was accepted, and the errors are among the best in bob.
- **The merge is now the main risk.** The branch is 26 commits behind `main` and has never been merged with it. 23 files conflict, 14 of them in `src`. Yesterday it was three documents. **Merge before doing anything else.**

## 1. What was built
| Step | Result |
|---|---|
| 4 `requires`, body checked once | Uses the strict rule from the last review: a `T` may be stored, passed and returned, and anything else must be asked for |
| 5 Errors at the use | "'A of: Dog' can't be made: …", with a note at the place in the generic. One error per class |
| 6 Value parameters | `Ring of: [int32, SIZE]`. Array bounds now take constants and arithmetic |
| 7 Modules | The interface file carries the generic's source. Units share one class, merged by the linker |
| 8 `extends array of: T` | `dates largest` works, for arrays, dictionaries, hashtables and generic classes |
| 9 `map:` | The result type comes from the block |
| 10 Tools | Hover, completion, references and rename work inside generic blocks |

**Errors worth seeing** (all checked):
- "'largest' needs '<', and 'Point' doesn't have it"
- "'Slot' needs 'rank -> int64', and 'Point' answers 'int32'"
- "'Slot' needs 'rank', and the one 'Q' has can fail"
- "'wrap:' never stops needing more types: for 'array of: int32' it needs the one for 'array of: [array of: int32]', and so on"

Step 5 also fixed a real bug from step 2: in a filled-in class, an argument could be freed while still in use.

## 2. Merging with `main`
**The visible conflicts are mostly easy.** Most are "keep both sides": two new kinds of declaration, two new options, two new functions. Four need thought:

| Where | What to do |
|---|---|
| `analyzer.cpp`, inheriting from another module | Combine both conditions: a different home module (`homeOf`), and the class isn't `@[open]` |
| `analyzer.cpp`, `analyzerConstruction.cpp`, `analyzerExtensions.cpp`, attribute lists | Take `main`'s lists (`open`, `abstract`, `runsOn`, …) with the branch's `settings()` |
| `analyzerModules.cpp`, what an interface may mention | The branch moved this check elsewhere, and `main` added types to the old copy (thread options, native threads, thread priority, COM apartment). Carry those over, or exporting them breaks |
| `workspace.cpp` and `uses.cpp` | The branch reads two models (`model_->`), `main` one (`model_.`). Keep the branch's form and `main`'s new cases |

**What git won't flag:**
1. **`unitOverflow_` and `unitNoalloc_`.** The branch replaced these with `settings()`, so a generic keeps its own module's settings. `main` still uses them in 18 places, one of them in a new file (`analyzerThreadLocals.cpp`). Those that check code inside a generic must use `settings()`.
2. **`origin.module`.** `main` added about 30 uses. For a class made from an imported generic, the branch asks `homeOf(origin)` instead. Check each one, mainly in private access (P27), `@[open]` (P28) and `--compare-interface`.
3. **Interface comparison** (`--compare-interface`, P28-03) knows nothing of generic blocks. Changing an exported generic should count as a change.
4. **The core module** (P29) is now loaded by every analysis, and a unit with generics is analyzed twice. Measure the compile time again; it was about 5%.

Node ids are safe: `main`'s core module starts far above the ids of generic copies.

**Then test the combinations:** a generic class with `readable { }` fields, abstract messages, `@[runsOn:]`, `@[threadLocal]` next to generics, `requires` on the integer messages that now come from the core, and a `defer` in a generic body.

## 3. Still open
1. **Hash table keys.** `requires` can't ask for a type that can be a key, so `Cache of: [Key, Value]` can't be written. The error says so. It was left until the `Cache` example is built, which is about now. A user will expect `requires K { msg = …; msg hash -> uint64; }` to work, but `string` has no `hash`. **Needs a decision.**
2. **`type Dogs := Vector of: Dog;`** still needs `@[alias]`. **Needs a decision.**
3. **`generic [int32: type]` is a bug (user, 2026-12-28): it must be an error.** It's still accepted, and changes what `int32` means in the block.
   - Refuse every built-in type name as a blank, for type and value parameters: "'int32' is already a type; choose another name for the blank, such as 'T'". Report it at the name, once, and give no further errors for the block.
   - Refuse the names of the unit's own types too (`generic [Point: type]` beside `record Point`), for the same reason (user, 2026-12-28).
   - Refuse the names of classes declared in the block itself (`generic [Box: type] { class Box … }`).
   - **Refuse reusing a blank's name inside its block (user, 2026-12-28),** for type and value blanks: fields, message parameters, block parameters, variables and loop variables. Checked at `038c6f7`: block parameters, loop variables and assigned variables are already errors for a type blank. Fields and message parameters are accepted, and so are fields and parameters named like a value blank.
   - **Messages too, with no exception (user, 2026-12-28):** `msg size -> int32 { return size; }` is an error where `size` is a blank, and so is `msg size: (n: int32)`. The name would mean two things in one block. Use another name for the blank: `generic [T: type, capacity: int32]` with `msg size -> int32 { return capacity; }`. This covers messages listed in `requires`, and any part of a longer selector: declaring `at:size:` is an error too (user, 2026-12-28). **Sending** another type's message that has the word in it is allowed (`buffer at: 0 size: 4`), since the author of the block can't rename that.
   - Test each built-in kind: a number, `string`, `bool`, `char`, `array`, `Task`.
4. **A class in an exported generic can't be inherited,** and can't inherit. `@[open]`, now on `main`, may be the way to allow it. Fine to leave for now.
5. **Code size** still isn't recorded for one, two and five uses of `Vector`.
6. **`block { … }` types** aren't built on either branch. Generics add more of the old spelling each step.

## 5. The merge, checked (`14b74b3`, 2026-12-28)
`main` was merged into `generics` and `main` now points at the result, so both branches are the same commit. Step 11, the documents, came just before it.

**How it was checked.** I built the merged parser and analyzer on Linux and ran 186 programs from `tests/programs/run` and `bench` (all pass), the newui trial pieces (all still pass), and about 25 combinations of generics with `main`'s newer features. The full suites were not run here, and **the tracker records no test run after the merge**: its last figure (799 passed, 1 skipped) is from step 11, before it.

**The traps in §2 were all handled:**
| Trap | Result |
|---|---|
| `unitOverflow_`, `unitNoalloc_` | The remaining uses are for the unit itself, thread-locals included |
| Types an interface may mention | The thread and COM types were carried over |
| `origin.module` and privacy | A `readable` field of a filled-in class can't be written from outside |
| `@[open]` with generics | Refused with a clear message, with a test |
| `defer` in a generic body | Safe: the narrowing fix applies |
| Messages now in the core | `requires` finds `+`, `max:` and `abs` on numbers |
| Abstract messages, `supports:`, `case` over filled-in classes, thread-locals | Work |

The merge also added its own end-to-end test for these (`Modules.GenericsWithOpenClasses`). `--compare-interface` still doesn't look at generic blocks. Programs carry their own copies of a generic, so that matters less than §2 suggested.

**New, small:** `requires T { msg incr; }` says "'A' needs 'incr', and 'int32' doesn't have it", but it does: `v incr` works outside a generic. `incr` changes its receiver, and `requires` can't ask for such messages: `@[mutating]` there is `sema.invalidRequirement`. The error should say that. Whether `requires` should allow `@[mutating]` can wait for a real need.

**Not built yet:** the blank-name rules (§3.3) and GN10–GN13. `generic [int32: type]` is still accepted.

## 4. Suggested order
1. Merge `main` in, and run both test suites in debug and release.
2. Test the combinations in §2.
3. Refuse built-in names as blanks (§3.3), and decide §3.1 and §3.2.
4. Step 11: the documents. `bob.md` says in three places that bob has no generics, and `design.md` §4.5 does too.
5. Merge into `main` soon after. The feature is mature enough, and each day apart costs more.
6. Then `block { … }` types, on `main`.
