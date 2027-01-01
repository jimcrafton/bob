# bob: full review of the language, design and implementation — 2026-12-28 (`34500d7`)

> **In the roadmap since 2026-12-29.** §5's steps are phases of `docs/roadmap.md` now, in the order set by `bob-roadmap-31-onward.md`:
>
> | Here | Roadmap |
> |---|---|
> | Step 0 | Phase 31 |
> | Step 1 | Phase 32, mostly built (GN-14 to GN-19) |
> | Step 2 | Phase 33 |
> | Step 3 | Phase 34 |
> | Step 4 | Phase 35 |
> | Step 5.1, the value protocol | Phase 36 |
> | Step 5.2, exclusivity | P44-01 |
> | Step 5.3, allocation, stack, release | P44-02 |
> | Step 5.4, the block warning | P33-09 |
> | Step 5.5, words and attributes | P44-03 |
> | Step 5.6, contract conditions | P44-04 |
> | Step 6 | Phase 45 |
> | Step 7 | Phase 48 |
> | Step 8 | The feature freeze for the newui port, then phase 49 |
>
> **Status, checked against the code 2027-01-01.** Steps 0, 1 and 2 are built (phases 31 to 33), with `tools/check.py` on the developer's machine in place of CI, and so is step 5.4 (P33-09, `sema.blockHoldsSelf`). Steps 3 to 8 aren't: of phase 34 only P34-07 is built, which comes from `bob-security-review-2026-12-31.md`, not from this review. Findings closed: L1 (`sema.unusedLocal`), L3's construction in an expression (`(Box of: string) v: "x"`), L4 (`sema.alwaysTraps`), S4, S7, S8, S9, S10, I6 and I8.

A whole-project review, with the weight on language and design quality, then security, then a plan. It doesn't repeat the phase-by-phase reviews; where an item is already known from one, it says so.

**How it was checked.**
- Read: `design.md`, `semantics.md`, the book's safety, memory and concurrency parts, the roadmap, and the last three reviews.
- Read selectively: the runtime (`objects.cpp`, `arrays.cpp`, `tables.cpp`, `strings.cpp`, `pageHeap.cpp`, `win64Io.cpp`), the compile-time evaluator, the linker step, the interface writer, `server.cpp`.
- Built the parser, analyzer and tooling library on Linux with GCC, AddressSanitizer and UBSan. Ran all 179 programs in `tests/programs/run` through the analyzer (clean, no sanitizer reports), about 15 probe programs written for this review, and 8,000 randomly mutated programs through diagnostics, outline, hover, completion, definition and references.
- **Not run:** code generation, the runtime, linking, the debugger, bobimport, Python. bob builds only with MSVC and LLVM on Windows. Everything said about run-time behaviour comes from reading code or documents, and is marked "read" below. "Verified" means the analyzer accepted or refused it here.

## Verdict
- **The language design is good and unusually coherent.** The safety model, error handling, construction order and concurrency rules are better thought through than in most languages at this stage. Nothing in the core needs to be undone.
- **The weak points are at the edges of the safety story**, not in the middle: what the compiler trusts without checking (escape analysis, imported interfaces), what compile-time code may do, and what happens when memory or stack runs out in a kernel.
- **The main project risk is pace.** Thirty phases, generics, executors, COM and a tooling library in about five weeks means breadth is ahead of soak time. The documents and the checks around the compiler haven't kept up with the features.
- **Security: yes, some of it needs addressing, and two items soon.** Compiling a bob file runs its code with full access to the machine (§4 S1), and a module's interface is trusted for facts memory safety depends on (S2). Neither matters while you are the only author. Both matter the day someone compiles code they didn't write.

## 1. What the design gets right
Worth stating, because these are the things to protect when changing anything else.

| Area | Why it's good |
|---|---|
| Safe by default, `unsafe` as a keyword | The guarantee list in the book (Part 14) is precise, each item has a mechanism, and "what unsafe can break" is written down. Few languages document that |
| Construction | All field initializers run before any `init`, superclass first. So an override called from a base `init` sees initialized fields (verified). C++ and Java both get this wrong |
| Errors | Failures are typed values, must be handled or passed on (`sema.unhandledFailure`, verified), and traps are separate and fatal. `defer`, `destroy` and the error section fit together |
| Data-race freedom without annotations | A started block can't capture `self` or a mutable object, and a shareable class can't take a block (both verified, with errors that say what to do instead) |
| `async` marks the start, not the wait | Avoids function colouring. The reasoning in `design.md` §10.4 is sound |
| Optionals with flow narrowing | Fields, weak locals and address-taken locals are never narrowed. The rules err on the safe side |
| Diagnostics | 244 distinct codes, most with a suggested rewrite, and `bobc --fix` used to migrate the repository at each syntax change. This is what made changing the syntax five times affordable |
| Library layering | Parser, analyzer and tooling build without LLVM. It took four small edits to build them on Linux |
| Front-end robustness | 8,000 mutated inputs: no crash, no exception, no sanitizer report, worst case 0.18 s. The depth and size limits in `semantics.md` "Limits" do their job |

## 2. Language and design issues
Ordered by how much they matter. L1–L5 were verified with the analyzer; the rest are design gaps read from the documents.

### L1. A typo in an assignment declares a new variable, silently
```
count := 0;
for i in 1 to: 3 { cuont := count + 1; }     # accepted, no warning
unused := 7;                                 # accepted, no warning
```
`x := e` declares when `x` is unknown and assigns when it's known. That's a fine rule only if something catches the mistake, and nothing does: there's no warning for a local that is written and never read.
- **Recommend:** a warning, `sema.unusedLocal`, for a local never read after its last write (not for `_`, patterns' `_`, or parameters). It keeps the syntax and catches nearly every typo. A discarded message result (`self f;` where `f` answers a value) deserves the same treatment for failing-free sends that only compute.

### L2. No exclusivity rule for `@[mutating]`
```
extends Point { @[mutating] msg apply: (b: { }) { x := 1; b run; y := x; } }
p apply: { p := Point x: 5 y: 5; };          # accepted
s poke: { s := Shape dot; };                 # accepted; poke: is inside a `case self` binding
```
`self` is the caller's variable by address, and the block changes the same variable while the message runs. For plain records it's only surprising. For payload enums and fixed arrays holding strings, safety rests on every binding inside the message being a retained copy. `mutating.bob` tests the message assigning `self` itself, not an outside block doing it.
- **Recommend:** make it an error when a block passed to a mutating send assigns or changes the receiver's variable (Swift's rule, in its simplest form). Until then, add the two cases above to `run/mutating.bob` under the leak check.

### L3. Generics: the decided fixes aren't built, and two usability gaps remain
Known from today's reviews: blank names (`generic [int32: type]` is still accepted, verified), `block { … }` types (still a parse error, verified), a record's field meeting a requirement, weak blanks, and keys through `requires`. Two more:
- **A generic class can't be constructed in an expression.** `b := Box of: string v: "x"` is `sema.genericArguments`; an `@[alias]` is required first. Every user will hit this in the first ten minutes.
- **`T?` collapses when `T` is itself optional.** It's sound and documented, but `first -> T?` on a `Vector of: int32?` can't tell "empty" from "holds nil". Any generic container written without thinking about it has this trap. Consider refusing `T?` in a block unless `T` is known non-optional at the use, with the error at the use, as the other per-use errors already are.

### L4. Constant expressions that must trap aren't reported
All accepted with no diagnostic (verified): `1 shl 40`, `10 / 0`, `big: int32 := 2000000000 + 2000000000`, `300 asUInt8`. Each is a guaranteed trap at run time. `ranges.h` already computes what's needed, and an out-of-range fixed-array index is already a compile error, so this is an inconsistency more than a missing feature.

### L5. Which things are words and which are attributes follows no rule
There are nearly 60 attributes. Core concepts live there (`@[protocol] class`, `@[constant]`, `@[static]`, `@[mutating]`, `@[override]`, `@[async]`, `@[shareable]`, `@[weak]`), while `unsafe`, `generic`, `requires`, `readable` and the send-side `async` are words. `unsafe` already moved from one group to the other.
- **Recommend:** don't churn existing code. Write the rule down and apply it from now on: *what changes what a reader must understand at the use site is a word; what tunes layout, checking or code generation is an attribute.* By that rule `protocol`, `constant` and `mutating` are candidates to become words when a migration is next cheap.

### L6. Value semantics are incomplete: equality, hashing and operators
- `=` on objects is always identity and can't be declared. Records can't have operators. No type has a `hash` message.
- So a table can't be keyed by a user's value type, geometry can't write `a + b` on points, and a generic can't require "can be a key". The newui trial hit all three.
- T3 (keys) is decided and T4 (operators on records) is pending. **Recommend deciding them together** as one "value protocol" (`=`, `hash`, `<`, the arithmetic operators, `printString`), since the rule "equal values hash equally" spans all of them.

### L7. Running out of memory or stack is fatal, which the kernel goal can't live with
- **Memory:** every allocation failure is a trap (read, `objects.cpp`), and `Platform allocatePages:` answering nil becomes one. A kernel must be able to fail one request and carry on. `@[noalloc]` proves a path doesn't allocate, but there's no way to allocate and handle failure.
- **Stack:** hosted, an overflow ends the process (documented). Freestanding, nothing stops the stack running into whatever is below it, so "safe code can't corrupt memory" doesn't hold there. Releasing a long chain (`next: Node?`, a million links) recurses once per link (read, `bobRelease`), so safe code can overflow the stack without recursion in the source.
- **Recommend:** a failing form of allocation for the freestanding profile (`ifFailed` on construction and `add:`, or a `Platform` hook that can refuse); a stack bound check the freestanding runtime can use; and a worklist in `bobRelease` so release depth doesn't follow data shape.

### L8. Reference cycles are left to the programmer, and blocks make them easy
By the trial's count, 204 of newui's 275 handlers capture `this`. In bob each is a leak unless written with `@[weak] me := self`. The leak report finds them at exit, in debug.
- **Recommend:** a warning when a block that captures `self` strongly is stored in a field of `self` or passed to a parameter that keeps it on an object `self` owns. Escape analysis already knows "kept". This catches the common cycle at compile time.

### L9. Smaller
- **Contracts can have side effects** and can be switched off, so a program can behave differently with `--contracts=off`. The effects analysis could refuse a condition that assigns or sends a mutating message.
- **`p := Point` is the class, `p: Point;` is an object.** Diagnosed at the first use, but the error is about the message, not the mistake.
- **An inferred container takes its element type from the first store.** Action at a distance; a declared type is always clearer.
- **No cancellation for tasks, and `wait` blocks an OS thread.** Both are known and deferred.

## 3. Implementation
### Good
- Clean separation: syntax, semantic, tooling, compiler, runtime, each a library. No `abort` or `assert` in the front end.
- Tests are broad: about 800 by the tracker, 294 `.bob` programs, traps tested by exit code, leak checks, a libFuzzer target, QEMU boot tests.
- The runtime has no CRT dependency and a small surface: arrays grow only by `add:`, so there's no user-sized allocation to overflow (read).

### Issues
| # | Issue | Why it matters |
|---|---|---|
| I1 | **No mid-level representation.** Narrowing, escape analysis, effects, ownership and code generation all work on the syntax tree. `codeGenerator.cpp` is 3,700 lines, `analyzer.cpp` 6,300 | Every new feature (defer, failures, mutating, generics) has to be threaded through reference counting by hand. The step-5 bug, an argument freed while in use, is what that produces. `design.md` §6.1 already says optimization belongs on a mid-level IR |
| I2 | **One `Analyzer` class**, roughly 400 member functions across 30 files | Hidden coupling through shared state (`context_`, the `unit…_` fields the merge tripped on) |
| I3 | **The analyzer writes into the syntax tree** (`FailStmt::lowered`, `ForStmt::lowered`) | Open since the 12-23 review. Generics now clone trees, so this gets riskier |
| I4 | **Nothing cross-checks the analyses memory safety depends on.** A stack object is immortal, so a wrong escape answer gives no trap, only a dangling reference (read, `codeGenerator.cpp:964`) | See S3 |
| I5 | **The runtime is never run under a sanitizer.** It's hand-written C++ with a lock-free allocator and per-thread heaps | The parts most likely to have a memory or threading bug get the least mechanical checking |
| I6 | **No CI, MSVC only.** `analyzer.cpp` uses `std::exchange` without `<utility>` (found building with GCC). The tracker had no test run recorded after today's merge | A Linux job for the three front-end libraries is nearly free and brings ASan, UBSan and continuous fuzzing |
| I7 | **Documents lag and overlap.** `semantics.md` opens "as of phase 20"; `design.md` is half specification, half dated decision log with superseded text; the tracker is an `.xlsx` that can't be merged | With phases built by an assistant from the documents, a stale document becomes a wrong implementation |
| I8 | README is two lines, and there's no licence file | Matters when the repository is next made public |

## 4. Security
**Threat model, since none is written down.** Three questions: (a) can untrusted *input* make a correct bob program misbehave; (b) can untrusted *source or modules* harm the developer's machine or the built program; (c) once something does go wrong in `unsafe` or C code, how hard is exploitation. bob is strong on the language side of (a) and has done little yet on (b) and (c).

| # | Severity | Finding | Evidence |
|---|---|---|---|
| S1 | **High** | **Compiling runs unrestricted native code.** Compile-time code is JIT-compiled and run inside `bobc`. It can read and write any file (`@[constant] SECRET := File readText: …` and `@[compiletime] { File write: … }` are accepted), use `unsafe` pointers in the compiler's own process, and an imported module's `@[compiletime]` messages run from its `.lib`. Only C imports are refused; the only limit is 20 seconds | Verified in the analyzer; evaluator read |
| S2 | Medium | **A module's `.bobi` is trusted for facts safety depends on, and nothing ties it to its `.lib`.** Escape summaries (`@[keeps:]`), `@[noalloc]` and layouts are taken as written. The header has a fingerprint of the interface but no hash of the library. A stale or edited pair gives memory errors in safe code. `links:` also adds files to the importer's link | Read, `interfaceWriter.cpp`, `analyzerModules.cpp` |
| S3 | Medium | **Escape analysis has no backstop.** 1,400 lines decide which objects live on the stack, and a mistake is a silent dangling reference. My eight attempts to get a `@[stack]` object out were all refused, so I found no bug. The concern is that nothing would notice one | Verified (probes); read |
| S4 | Medium | **Hash tables are unseeded.** The string hash is a fixed, invertible function with linear probing, so input chosen by an attacker can make a dictionary quadratic | Read, `tables.cpp` |
| S5 | Low–medium | **No exploit mitigations.** No Control Flow Guard, no shadow stack, no stack cookies. Objects carry vtable pointers and blocks carry function pointers on the heap, so one bug in `unsafe` or in a C library is a short step from control of the program. ASLR and DEP should be on by lld-link's defaults; I didn't inspect an image | Read, `linker.cpp`; no such option in codegen |
| S6 | Low | **The heap doesn't detect misuse.** Free lists are stored in the freed blocks, with no check for a double free or a corrupted link. `design.md` §6.2 planned debug validation; it's marked not done | Read, `pageHeap.cpp` |
| S7 | Low | **A 32-bit reference count with no overflow check.** 2^32 references to one object (a 32 GB array of them, or retains leaked by foreign exceptions) wrap to zero and free it | Read, `bobRetain` |
| S8 | Low | **`Library load: "plugin.dll"`** passes the name to `LoadLibraryW` as is, so Windows' default search order applies, current directory included | Read, `win64Io.cpp` |
| S9 | Low | **Build inputs aren't pinned.** The Win32 metadata is downloaded from NuGet by version with no hash; the bundled Python is copied in untracked | Read, `CMakeLists.txt` |
| S10 | Low | **`--serve` converts JSON numbers to integers unchecked** (`line`, `column`, `version`); a huge or NaN value is undefined behaviour in C++ | Read, `server.cpp` |

**What's already right:** opening a file in an editor runs none of its code (the tooling library has no JIT); reflection that acts needs a `Reflector` passed to `main`, and `--reflect-max=none` strips names from firmware; every `unsafe` use can be found by searching for the word; there are no variables shared by all threads.

**What to do about S1,** since it's a design choice and not a bug:
1. By default compile-time code gets no `File`, no `unsafe` and no `Library`. Console output stays.
2. Reading files becomes an explicit grant, which the planned `compiler readFile:` needs anyway: `--compiletime-read=<dir>`.
3. Later, run the evaluator in a child process with reduced rights. That also contains a crash or a wild pointer in compile-time code, which today takes `bobc` down with it.

## 5. Plan
Sized roughly: S is a day or less, M a few days, L a week or more. Steps 0–3 come before the newui port; step 4 before anyone else's module is compiled.

### Step 0 — make the ground solid (S)
- Run both suites, debug and release, on `34500d7` and record it in the tracker.
- CI: a Windows job (build, tests) and a Linux job (the three front-end libraries with ASan and UBSan, the `run` corpus through the analyzer, five minutes of fuzzing). Add `<utility>` to `analyzer.cpp`; let the tooling-only build accept GCC and Clang.
- `EXPECTED_HASH` on the metadata download (S9). README, licence.
- **Done when:** a push that breaks the analyzer or leaks memory in it turns the build red without anyone running anything by hand.

### Step 1 — finish what's decided (M)
- Blank-name errors; `block { … }` types; a record's field meets a requirement; weak blanks; keys through `requires` with `hash` in `core.scalar`.
- Constructing a generic class in an expression (L3).
- `semantics.md` header and `design.md` §4.5 brought up to date.
- **Done when:** `Delegate`, `EditedRuns` and `Cache` from the trial compile unchanged and run under the leak check.

### Step 2 — cheap fixes with outsized value (S each)
- `sema.unusedLocal` (L1). Constant traps reported at compile time (L4).
- Reference count saturates to immortal near 2^31 (S7). A per-process seed for table hashes (S4); check which tests depend on iteration order first.
- `Library load:` restricted to the application directory and system directory for bare names (S8). Range checks in `--serve` (S10).
- **Done when:** each has a test, and the book's safety chapter mentions the seed and the load rule.

### Step 3 — check what the compiler trusts (M–L)
- `--check-escapes`: objects the analysis would put on the stack get real counts, and scope exit traps if anything still refers to one. Run the whole `run` corpus and the examples with it in CI (S3, I4).
- A debug heap: poison on free, a short quarantine, double-free and bad-pointer traps (S6). This is what makes the first item's failures visible.
- A host build of `runtime/core` and `pageHeap` under ASan, UBSan and TSan with its own tests: arrays, tables, strings, Unicode decoding, cross-thread frees, task queues (I5).
- The two `@[mutating]` cases from L2 as tests.
- **Done when:** a deliberately planted escape bug (a test-only switch that marks one kept parameter as not kept) is caught by the suite.

### Step 4 — the trust boundary (M)
- `docs/security.md`: the threat model above, what safe code guarantees and under which assumptions (stack, module trust, escape analysis), and what `bobc` does with the code it compiles.
- Compile-time code denied `File`, `unsafe` and `Library` by default, with the read grant (S1, parts 1–2).
- A hash of the `.lib` in the `.bobi` header, checked on import; `sema.staleModule` when they disagree (S2).
- **Done when:** a test module whose `@[compiletime]` message writes a file fails to compile for an importer, with an error that names the grant.

### Step 5 — language decisions, one at a time as usual (M each)
In this order, each recorded as `[Decided]` before it's built:
1. The value protocol: `=`, `hash`, operators on records (L6, T3, T4).
2. Exclusivity for `@[mutating]` (L2).
3. Allocation that can fail, and the stack bound, for freestanding; iterative release (L7).
4. The self-capturing block warning (L8).
5. The word-or-attribute rule (L5), and whether `T?` on an optional blank stays (L3).
6. Side-effect-free contract conditions (L9).

### Step 6 — one specification (M)
- `semantics.md` becomes the only normative text, organised by topic and not by phase. `design.md` becomes the decision log it already half is, with superseded text removed to an archive.
- Each rule in `semantics.md` names the test that pins it. The tracker moves from `.xlsx` to a text file so branches can merge it.
- **Done when:** a search for "phase" in `semantics.md` finds only history notes, and every `sema.*` code appears in it once.

### Step 7 — a mid-level representation (L, the one large investment)
- A small typed IR between the analyzer and LLVM: explicit retain, release, borrow, scope exit and failure edges.
- Move reference-count insertion and scope cleanup onto it first; code generation shrinks to translation. Then a verifier that checks every path balances its counts, run in debug builds of `bobc`.
- Stop writing into the syntax tree (I3); split `Analyzer` along the passes this creates (I2).
- **Done when:** the verifier runs on the whole corpus, and `--explain-dispatch` output is unchanged.
- Start it after the newui port's first milestone, not before: the port will show which ownership patterns matter.

### Step 8 — soak, then harden (M)
- **Feature freeze through the newui port's first milestone.** The port is the test the language hasn't had: a large program written by someone who isn't testing a feature.
- Then `--harden`: Control Flow Guard, shadow-stack compatibility, stack cookies in `unsafe` messages (S5), and the evaluator in a child process (S1, part 3).

## 6. What this review doesn't cover
- Whether generated code is correct: nothing was compiled or run.
- The runtime's tasks, executors and locks beyond reading their design; bobimport's parsers; the Python module; the debugger work.
- Performance.

## Appendix: probes
Verified with the analyzer at `34500d7`:
- **Refused, correctly:** a shareable class taking a block; a started block using `self`; a non-exhaustive `case`; `int32 + uint32`; a real literal as `int32`; a constant index past a fixed array; eight ways of leaking a `@[stack]` object (return, optional, tuple, block, field, `fail`, weak); an unhandled `File` failure.
- **Accepted, and shouldn't be or needs a rule:** the typo and unused local (L1); the receiver reassigned from a block during a mutating send (L2); `generic [int32: type]` (L3); four constant traps (L4); file reads, file writes and pointer writes in compile-time code (S1).
- **Accepted, correctly:** changing an array inside a `for` over it (the loop owns its own reference; read in `emitCollectionLoop`); an override called from a base `init`.

## Prompt: implementing this plan
Copy this document into the repository's `docs/` folder, then give the text below to the Claude working in the repository.

```
Read docs/bob-full-review-2026-12-28.md in full before doing anything. It is a review of bob
at commit 34500d7 with a plan in §5. Your job is to carry out that plan, in order, as new
phases of the roadmap.

Background you need
- The reviewer could build only the parser, analyzer and tooling library, on Linux. Nothing was
  compiled to a program or run. So findings marked "verified" were checked in the analyzer, and
  findings marked "read" come from reading code. Treat the "read" ones as claims to confirm:
  before fixing each, reproduce it here with a small program or a test, and if it doesn't
  reproduce, say so and skip it instead of changing code to match the review.
- The finding ids (L1–L9, I1–I8, S1–S10) are the review's. Cite them in tracker rows and
  commit messages so each change can be traced back.

How to work
1. Start by adding the plan to docs/roadmap.md and docs/project-tracker.xlsx as phases 31
   onward, one phase per step of §5, with a task id for each bullet. Show me that list and
   wait for my go-ahead before building anything.
2. Then work one task at a time, in the plan's order. For each task: write the failing test
   first, make the change, run both test suites in debug and release, update semantics.md
   (and bob.md where a user would notice), mark the tracker row, and commit. Keep to the
   repository's existing conventions for diagnostic codes, fix-its and test layout.
3. Each step in §5 ends with "Done when". Don't start the next step until that holds, and
   tell me when it does, with the test counts.
4. Stop and ask me, instead of choosing, whenever a task changes what bob programs mean or
   what they may write. That covers every item in step 5 (they are decisions to be taken with
   me one at a time, each with your recommendation, and recorded in design.md as [Decided]
   before any code), and also these, which the review raises but doesn't settle:
   - whether sema.unusedLocal (L1) is a warning or an error, and what it exempts;
   - whether seeding table hashes (S4) may change iteration order, and which tests rely on it;
   - what compile-time code keeps by default once File, unsafe and Library are denied (S1);
   - anything that would need a migration of existing .bob files.
5. A syntax or rule change that affects existing programs gets a migration diagnostic with a
   fix-it, and the repository is converted with bobc --fix, as in phase 19.

Scope
- Steps 0 to 4 are yours to build once I approve the task list.
- Step 5 is decisions first, then building, item by item.
- Step 6 (one specification) you can prepare as a proposed outline for me to approve before
  moving any text.
- Step 7 (the mid-level representation) and step 8 (hardening flags, the evaluator in a child
  process) are not to be started. For step 7, write a proposal document only, in the style of
  the other docs/bob-proposal-*.md files, when I ask for it.
- Don't add features the plan doesn't list. If you find a bug along the way that the review
  missed, note it in the tracker and tell me; fix it only if it blocks the task in hand.

When you report back, lead with what is done and what is waiting on me, then anything that
didn't reproduce or that you'd do differently from the review, with your reasons.
```
