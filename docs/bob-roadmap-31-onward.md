# bob: one roadmap from phase 31 on

Written 2026-12-29 against bob `main` at `179cb87`. bob's roadmap ends at phase 30 (all done or decided). Three plans each
proposed their own "phases 31 onward", with different contents:
- `bob-full-review-2026-12-28.md` §5: steps 0–8 (safety, trust, decisions, specification, a mid-level IR).
- `bob-plan-core-layers.md`: the core layers (text, containers, console, tasks, hooks, `io`).
- `bob-newui-port-plan.md` §3.2: P31–P40, what the newui port needs from bob.

Plus three tracks with their own ids that run beside them: `bob-proposal-target-and-build-options.md` (TG-01–07),
`bob-proposal-linux-port.md` (LX-01–22) and `bob-proposal-debugging.md` (§7 steps 2–8).

This document merges them into **one numbering**. Every item from each plan has a place (§4 maps the old ids), so nothing
is lost when the roadmap is updated. The other plans keep their detail; this is the order and the index.

## 1. How the order was chosen
1. **The review's steps 0–4 first.** They're small to medium, they protect everything after them (CI, sanitizers, the
   escape-analysis backstop), and the review asks for them before the newui port and before anyone else's code is compiled.
2. **The value protocol before the containers.** `=`, `hash` and operators on records were asked for by the review (L6),
   the newui port (its P32) and the core (`=`/`hash` hooks for keys). One decision, built once, then the containers use it.
3. **The core layers next,** in their dependency order, with the newui port's text needs folded into `core.text`.
4. **Reflection and splicing after the containers.** Splicing needs the containers (`meta fields` arrays), and it gives
   derived `printOn:`/`=`/`hash` and `@[observable]`, so it goes before the newui port's reflection work.
5. **The remaining language decisions** (review step 5.2–5.6) after the core, before the port's first milestone.
6. **Then the newui port**, with a feature freeze through its first milestone (review step 8).
7. **Parallel tracks** (Target and Linux, debugging) touch different files and can run beside the main line.

Sizes: S a day or less, M a few days, L a week or more (at the pace of phases 23–30).

## 2. Main line

| Phase | Name | Content | Size | Needs | Source ids |
|---|---|---|---|---|---|
| **31** | Solid ground | Both suites recorded; CI: a Windows job and a Linux job (front-end libraries under ASan/UBSan, the `run` corpus through the analyzer, five minutes of fuzzing); `<utility>`, GCC/Clang for the tooling-only build; `EXPECTED_HASH` on downloads; README, licence | S | — | review 0; S9; I6, I8 |
| **32** | Finish what's decided | Constructing a generic class in an expression (`Box of: string v: "x"`, today `sema.genericArguments`); `semantics.md` header and `design.md` §4.5 brought up to date; check GN10–GN13 against the review's step-1 list (GN-16–19 built them) | S | 31 | review 1; L3 |
| **33** | Cheap fixes | `sema.unusedLocal` (L1); constant expressions that must trap reported (L4); reference counts saturate near 2^31 (S7); a per-process hash seed (S4); `Library load:` search order (S8); range checks in `--serve` (S10) | S | 31 | review 2 |
| **34** | Check what the compiler trusts | `--check-escapes` in CI; a debug heap (poison, quarantine, double-free traps); `runtime/core` and `pageHeap` under ASan/UBSan/TSan; the two `@[mutating]` cases as tests | M–L | 31 | review 3; S3, S6, I4, I5, L2 tests |
| **35** | The trust boundary | `docs/security.md`; compile-time code denied `File`, `unsafe` and `Library` by default, with `--compiletime-read=<dir>`; a hash of the `.lib` in the `.bobi` | M | 34 | review 4; S1 (1–2), S2 |
| **36** | The value protocol | Decide, then build: `=` and `hash` (equal values hash equally), `<`, arithmetic operators on records, `printString` through `printOn:` (the hook arrives in 38), `Enum fromName:` | M | 32 | review 5.1; L6, T3, T4; newui P32; core P33-03 |
| **37** | Core groundwork | A folder per layer, loaded by profile; `@[runtime:]`; `roles.bob`; measurement scripts; generic `extends` inside the core | S | 29 | core 31 |
| **38** | `core.streams`, `core.text` | Streams (`WriteStream`, `ReadStream`, `FixedStream`), `printOn:` everywhere, strings and views, `StringStream`, `ByteBuffer`, `LineReader`, interpolation into `write:` without allocating; **from the newui plan:** byte-range substring, search, mutable byte and UTF-16 buffers, UTF-16 ⇄ string outside C calls | L | 37 | core 32; streams §7 1–4; newui P33 |
| **39** | `core.containers` | Array, slice, dictionary, hashtable, set, optional, tuple through generic `extends`; mutators; the `do:` hook; keys through 36's `=`/`hash`; `sort` and `sort:` (the branchless port of `std::sort`, P12-64) | L | 36, 38 | core 33 |
| **40** | Reflection and splicing | Decide NB-8-1 first (dynamic values or splicing, from a prototype of each on `Button`). Recommended: splicing (a `@[compiletime]` loop over `meta fields` unrolled; the `compiler` object synthesising messages), plus a small run-time part a `.newui` loader needs (`set:of:fromValue:`, run-time-visible user attributes, the collection-property convention). Out of it: derived `printOn:`/`=`/`hash`, `@[observable]`, selectors as values with a cheap `respondsTo:`. Also: the default reflection level (metadata is 1 MB of a 7.6 MB program at `introspect`) | M–L | 39 | design §8.1, §8.3; newui P36, P39, P40; core "later: derived messages"; NB-8-1 |
| **41** | `core.console`, `core.time`, `core.machine`, `core.tasks` | `Console` (with `out`/`error` streams), `Duration`, `Clock`, `Cpu` and ports, `Task`, pools, locks, atomics as bob classes (the analyses stay in the compiler); **timers** | M | 38, 39 | core 34 |
| **42** | Literal and constant hooks | `fromIntegerLiteral:`, `fromUnsignedLiteral:`, `fromStringLiteral:` (`Guid`, `IPv4`), `checkConstant` | S–M | 37 | core 35 |
| **43** | Libraries: `io`, `test`, `json5` | `File` moves to `import io;` with a fix-it; `@[runtimeOnly]`; `FileWriter`/`FileReader`; `lib/test` (suites, fixtures, `expect:`, a runner, a leak check per test); `lib/json5` (reader and writer) | M | 38, 41 | core 36; streams (`io` part); newui P34, P35 |
| **44** | Remaining language decisions | One at a time, each `[Decided]` before code: exclusivity for `@[mutating]` (L2); failing allocation, a stack bound and iterative release for freestanding (L7); the self-capturing block warning (L8); the word-or-attribute rule and `T?` on an optional blank (L5, L3); side-effect-free contract conditions (L9) | M each | 31–35 | review 5.2–5.6 |
| **45** | One specification | `semantics.md` the only normative text, by topic; `design.md` as the decision log; each rule names its test; the tracker as a text file | M | — (any time after 44) | review 6; I7 |

**Then the newui port**, NB-3 onward (`bob-newui-port-plan.md`), with a **feature freeze through its first milestone**
(review step 8): bob changes only for what the port finds. NB-1 and NB-2 (the census) need nothing from bob and can start
any time; their counts are good input for the order of 36–43.

Phases the port asks for later, when it gets there:

| Phase | Name | When | Source |
|---|---|---|---|
| **46** | COM server classes (`@[com: IDropTarget] class …`) | before NB-9 | newui P37 |
| **47** | Destructible value records | only if NB-3 shows class wrappers cost too much | newui P38 |

**After the port's first milestone:**

| Phase | Name | Size | Source |
|---|---|---|---|
| **48** | A mid-level representation (retain, release, borrow, scope exit and failure edges; a verifier; the analyzer stops writing into the syntax tree; `Analyzer` split) | L | review 7; I1–I3 |
| **49** | `--harden` (Control Flow Guard, shadow stacks, stack cookies in `unsafe` messages) and the compile-time evaluator in a child process | M | review 8; S1 (3), S5 |

## 3. Parallel tracks
These touch other files and can run beside the main line, with their own ids kept.

**A. Targets and Linux**
| Ids | What | When |
|---|---|---|
| TG-01–05 | `Target`, decided conditions, platform module folders, build options, `--cpu=native` recorded properly | TG-01–03 any time; TG-04 before LX step 4 |
| LX-01, LX-02 | Linux step 0: runtime core compiles for Linux in CI | with phase 31 (its Linux CI job) |
| LX-03–22, TG-06–07 | Linux steps 1–7 | after phase 34 (the Linux plan asks for review steps 0–3 first) |

**B. Debugging** (`bob-proposal-debugging.md` §7)
| Step | What | When |
|---|---|---|
| 2 | `.bobmeta` and the `.bobdb` sidecar; a reader in codetools' `cppdebug` | any time; before the heap and task views |
| 3 | Error return traces in the debugger | with or after 2 |
| 4 | Power asserts (a failed `check` shows each part's value) and the flight recorder (`@[trace]`) | any time; small and independent |
| 5 | Heap queries, leaks and cycles | after 2 and phase 34's debug heap |
| 6 | The task table and deadlock detection | after 2 and phase 41 |
| 7 | bob expressions in the debugger | after 44's effects work |
| 8 | DWARF and the module table for QEMU | with LX-20 |

**C. Compiler speed** (from `benchmarks.md`, 2026-12-29): the remaining items (code generation's growth, 100,000 lines
in one unit at -O0, program size) run beside the main line. Each core phase measures its cost with
`tools/bench/compileBench.py`; when the core passes ~10 ms per unit, the core cache is built before the next core phase.

## 4. Where every old id went

**From the full review (§5):**
| Review | Here |
|---|---|
| Step 0 | 31 |
| Step 1 | 32 (most of it built by GN-16–19) |
| Step 2 | 33 |
| Step 3 | 34 |
| Step 4 | 35 |
| Step 5.1 | 36 |
| Steps 5.2–5.6 | 44 |
| Step 6 | 45 |
| Step 7 | 48 |
| Step 8 | the freeze before the port, then 49 |

**From the core plan (`bob-plan-core-layers.md`; its task ids P31-01… become P37-01… and so on):**
| Core plan | Here |
|---|---|
| 31 groundwork | 37 |
| 32 streams and text | 38 |
| 33 containers | 39 (its P33-03 `=`/`hash` rule comes from 36) |
| 34 console, time, machine, tasks | 41 |
| 35 hooks | 42 |
| 36 `io` | 43 |
| 37 and later (derived messages, control forms, rewrites into bob) | derived messages in 40; the rest stays "later" |

**From the newui port plan (§3.2):**
| newui | Here |
|---|---|
| P31 generic classes | done (generics, 2026-12-28) |
| P32 records `=`/hash, `fromName:` | 36 |
| P33 `core.text` additions | 38 |
| P34 `test` module | 43 |
| P35 JSON5 | 43 |
| P36 reflection or splicing | 40 |
| P37 COM servers | 46 |
| P38 destructible records | 47 |
| P39 selectors as values | 40 |
| P40 `@[observable]` | 40 |

## 5. Decisions needed, by phase
| Phase | Decisions | Where they're written up |
|---|---|---|
| 33 | `sema.unusedLocal` warning or error, what it exempts; whether the hash seed may change iteration order | review §5 prompt |
| 35 | What compile-time code keeps by default | review S1 |
| 36 | The value protocol (T3, T4 and L6 together) | review L6 |
| 37–43 | C2 (generics for containers), C3, C5, C6, C9–C13, S1–S5, N1–N4 | `bob-plan-core-layers.md` §2 |
| 40 | NB-8-1: dynamic values or splicing; the default reflection level | `bob-newui-port-plan.md` NB-8-1; design §8.1 |
| 44 | L2, L7, L8, L5 with L3, L9 | review §2 |
| TG | TD2–TD6 | `bob-proposal-target-and-build-options.md` |
| LX | LD2, LD4, LD5 (LD3, LD6 later) | `bob-proposal-linux-port.md` §5 |

## 6. Prompt: putting this into bob's roadmap
```
Read claude/bob-roadmap-31-onward.md (from the scratchlang project; its text follows) and the plans it merges, as far
as they're in docs/: bob-full-review-2026-12-28.md, bob-plan-core-layers.md, bob-newui-port-plan.md,
bob-proposal-target-and-build-options.md, bob-proposal-linux-port.md, bob-proposal-debugging.md.

1. Add phases 31-49 to docs/roadmap.md as §2 lists them, one row per task with ids P31-01 and so on, each citing its source
   id (review step/finding, core plan task, newui P-number). Add the parallel tracks (TG, LX, debugging steps, compiler
   speed) as their own sections with their existing ids. Add the same rows to the tracker.
2. Where a plan in docs/ uses its own phase numbers (the core plan's 31-36, the newui plan's P31-P40, the review's "phases
   31 onward"), add a line at its top pointing to the roadmap's numbers, and a table of old to new ids. Don't renumber
   inside their text.
3. Check each phase's "Needs" against what's built (GN-16-19, P12-46..64, the benchmarks) and tell me anything already
   done or no longer true.
Show me the result and wait for my go-ahead before building anything.

Don't commit or push; I do all commits.
```
