# bob — roadmap from phase 14

Written 2026-12-10, after phase 13 (enums with payloads). This plan pulls together:
- `bob-review-examples-errors-resources.md` (cited as **ER §n**)
- `bob-syntax-review-4531dab.md` (**SR §n**)
- `proposals-classes.md` (**PC §n**)
- `bob-proposal-threads.md` (**TH §n**)
- `@[noalloc]` (`proposals.md` §1, **NA §n**) and tuples (design.md §3.6, §4.7)

Task IDs match `project-tracker.xlsx` (Tracker sheet). A phase marked **gate** can't start until its decisions (§3) are taken. Decisions are talked through one at a time in chat, with a recommendation, and recorded in `design.md` as `[Decided]` when the phase that builds them starts.

Phases 31–49 were added 2026-12-29 from `bob-roadmap-31-onward.md` (**R31 §n**), which merges three plans that each had their own numbers from 31 on, and maps the old numbers to these:
- `bob-full-review-2026-12-28.md` (**RV step n**; findings L1–L9, I1–I8, S1–S10)
- `bob-plan-core-layers.md` (**core Pnn-nn**, that plan's own task ids)
- `bob-newui-port-plan.md` §3.2 (**newui Pnn**, that plan's own phases)

The findings of `bob-security-review-2026-12-31.md` (**SEC #n**) were added 2026-12-31, as P34-07 to P34-09, P35-04, P35-05 and a part of P49-02.

**Status 2027-01-01:** phases 14–30 are built, and so are generics (tracker GN-01 to GN-19). Not built: P28-04, P29-02 and P30-03, each put off by decision. Phases 31 and 32 are done, with local checks (`tools/check.py`) and no hosted CI. Phase 33 is done (2026-12-31). Of phase 34, P34-07 is done. The Linux and macOS ports, targets, debugging and compiler speed run beside the phases as tracks with ids of their own (LX, MX, TG, DBG, CS): the table after the phases says where each is. §4 has the backlog.

## 1. Phases

| Phase | Theme | Sources | Gate | Depends on |
|---|---|---|---|---|
| 14 ✅ | Review fixes: examples, boot programs, cleanup-on-failure tests, likely bugs | ER §1, §3.1, §3.3–3.4, §4, §5; PC 1.6, 1.4 | — | — |
| 15 ✅ | Setters: `p count := v` | PC 2.6 | — | — |
| 16 ✅ | `@[noalloc]` | NA §1; PC Part 4 | D2 | — |
| 17 ✅ | Tuples and multiple results | design §3.6; SR §4 | D1 | — |
| 18 ✅ | Scoped cleanup: `destroy` and `defer` | PC 1.5; ER §2.1 | D3 | — |
| 19 ✅ | Syntax revisions (complete 2026-12-21) | SR §1, §2, §3 | D4–D8, D16–D19 | — |
| 20 ✅ | Errors: payload enums as error types, `@[fails:]` everywhere | ER §2.4–2.5; SR §3 | D9, D10 | 18 |
| 21 ✅ | bobimport ownership: owned COM and handles, factory wrappers | ER §1.3, §2.2–2.3; SR §1.6 | D11 | 18 |
| 22 ✅ | Freestanding showcase rewrite | ER §3.2–3.5 | — | 18, 20 |
| 23 ✅ | `@[mutating]` messages, `incr`/`decr` | PC Part 4, 2.7 | — | 15 |
| 24 ✅ | Class-side inheritance, `@[override]`, accessors as messages | PC 1.3, 1.2, 2.5 | D14 | 15 |
| 25 ✅ | `supports:` and `case` over classes | PC 3, 3.1 | — | — |
| 26 ✅ | Threads, part 1: identity, dedicated tasks, native handles, `@[threadLocal]` | TH §3, §5–7 | D13 | 16, 18 |
| 27 ✅ | Privacy rules, read-only fields, abstract messages; `@[final]` dropped | PC 2.2–2.4, 1.4, 1.9 | D12 | 24 |
| 28 ✅ | Subclassing across modules: `@[open]` | PC 1.1 | D15 | 24, 27 |
| 29 ✅ | `core.scalar`: built-in types defined in bob, loaded into the compiler | PC Part 4 | — | 23 |
| 30 ✅ | Threads, part 2: executors, `@[runsOn:]`, foreign threads | TH §4, §8 | D13 | 26 |
| 31 (S) ✅ | Solid ground: local checks (`tools/check.py`), sanitizers for the front end, download hash, licence | RV step 0; S9, I6, I8 | — | — |
| 32 (S) ✅ | Finish what's decided: generic classes constructed in an expression | RV step 1; L3 | — | 31 |
| 33 (S–M) ✅ | Cheap fixes: unused locals, constant traps, counts, hash seed, load order, block warning | RV step 2; L1, L4, L8, S4, S7, S8, S10 | §3 | 31 |
| 34 (M–L) | Check what the compiler trusts: `--check-escapes`, a debug heap, runtime sanitizers, leaks that name their cycle | RV step 3; L2, S3, S6, I4, I5; R31 §2a | — | 31 |
| 35 (M) | The trust boundary: what compile-time code and imported libraries may do | RV step 4; S1, S2 | §3 | 34 |
| 36 (M) | The value protocol: `=`, `hash`, `<`, operators on records | RV step 5.1; L6; newui P32 | §3 | 32 |
| 37 (S) | Core groundwork: layers, `@[runtime:]`, roles | core 31 | §3 | 29 |
| 38 (L) | `core.streams` and `core.text` | core 32; newui P33 | §3 | 37 |
| 39 (L) | `core.containers` | core 33 | §3 | 36, 38 |
| 40 (M–L) | Reflection and splicing | design §8.1, §8.3; newui P36, P39, P40 | §3 | 39 |
| 41 (M) | `core.console`, `core.time`, `core.machine`, `core.tasks`, timers | core 34; R31 §2a | §3 | 38, 39 |
| 42 (S–M) | Literal and constant hooks | core 35 | §3 | 37 |
| 43 (M) | Libraries: `io`, `test`, `json5` | core 36; newui P34, P35; R31 §2a | §3 | 34, 38, 41 |
| 44 (M each) | The remaining language decisions | RV steps 5.2, 5.3, 5.5, 5.6; L2, L3, L5, L7, L9 | §3 | 31–35 |
| 45 (M) | One specification | RV step 6; I7 | — | 44 |
| 46 (L) | COM server classes | newui P37 | — | before the port's NB-9 |
| 47 (M) | Destructible value records | newui P38 | the port's NB-3 | only if NB-3 shows the need |
| 48 (L) | A mid-level representation | RV step 7; I1–I3 | — | the port's first milestone |
| 49 (M) | `--harden`, and compile-time code in a process of its own | RV step 8; S1, S5 | — | the port's first milestone |

Sizes from phase 31 on: S a day or less, M a few days, L a week or more. The newui port (`bob-newui-port-plan.md`, NB-3 onward) starts after 44 (45 can go any time from then on), with a feature freeze in bob through its first milestone: until then bob changes only for what the port finds. NB-1 and NB-2 need nothing from bob.

Why this order from 31 on (R31 §1): the review's steps 0–4 are small and protect everything after them. The value protocol comes before the containers, which use it for their keys. Splicing needs the containers. The remaining language decisions come before the port's first milestone.

Tracks beside the phases, each with its own section in §2:

| Track | What | When |
|---|---|---|
| TG | Targets and build options | TG-01, TG-02, TG-04, TG-06 and TG-07 are done (2026-12-31). Left: TG-03 and TG-05, any time; TG-08 after LX-23 |
| LX | Linux x86-64 | Under way: steps 0 to 4 and 6 are done. Left: `bobc` on Linux (step 5) and shared libraries (step 7) |
| MX | macOS on Apple silicon | Done 2026-12-30: all steps, 0 to 7. Not tried: an Intel Mac, or another macOS than 26 |
| DBG | Debugging, steps 2–8 | None started. Steps 2 and 4 any time; the rest as listed |
| CS | Compiler speed | CS-01 to CS-03 are done; CS-07 is being built, the rest as listed |

Why this order for 14–19:
- **14 first:** no decisions needed, and the `CreateWindowExW` hang affects unattended test runs.
- **15 next:** the user decided the keyword setter goes "as soon as possible", and every later phase adds code that would need migrating.
- **16 and 17** are the two features asked for by name. `@[noalloc]` generalises the interrupt check that already exists (P9-05), so it's medium-sized and low-risk. Tuples are independent.
- **18** fixes a real leak class (ER §1.1). It comes before the error and bobimport phases, which lean on it.
- **19** is placed early because syntax changes get more expensive with every program written. Any of its items can move earlier as soon as its decision is taken.

## 2. Tasks

### Phase 14 — review fixes (no language changes)
| ID | Task | Source |
|---|---|---|
| P14-01 | Examples: return before the message loop when `RegisterClassExW` or `CreateWindowExW` fails (no hang); report `GetMessageW` = -1; `hello.bob` checks it saw `WM_PAINT` | ER §1.2 |
| P14-02 | `text.bob draw:` leak-free with today's bob (ownership split across messages); `WNDCLASSEXW meta size`; `E_POINTER` bound as a constant; check the dropped `setTextAlignment:` HRESULTs; `wide:into:` bounded through a slice | ER §1.1, §1.3 |
| P14-03 | `bootLoader read:`: check the name allocation; `got` starts at 0 and the read's status is checked; close `root` and `file` on every path; free pages; fail with a `LoadError` enum instead of 0 | ER §3.1 |
| P14-04 | `bootLoader start:`/`kernel.bob`: size the memory map with `GetMemoryMap` and loop; module-table capacity; `abort:` halts; stop on bad magic; guard `descriptorSize = 0`; APIC base read once with the full mask; IDT sizes from named constants; print the `IoError` | ER §3.3, §3.4 |
| P14-05 | Cleanup-on-failure tests, under the leak report: `fail` out of `use:` (semaphore, `@[spinLock]`, `@[mutex]` field), a `@[mutex]` message and `Tasks run:`; failures in loops with class locals and `break`/`continue`; a `File` held when a later send fails; an object error passed through two sections; leaving a payload `case` binding by `fail`, section and `break`/`continue` | ER §4 items 1–4, 7 |
| P14-06 | Pin down orphaned tasks (ER §4.5) and add a COM-shaped leak test with a fake interface counter, failing at each acquisition step | ER §4 items 5–6 |
| P14-07 | Test constants: `traces.bob` stops matching on a line number; `asyncFailures.bob` compares the string; named constants in `io.bob`/`externC.bob`; `workers * perWorker` in `locks`/`shareable`/`taskGroups`; `tasks.bob` "not done yet" made deterministic with a `Semaphore` | ER §5 |
| P14-08 | Fixes: two protocols supplying the same default (PC 1.6); `sema.unknownAttribute` for attributes nobody reads (PC 1.4, first half); a test that pins down the accessor-shadowing bug (PC 2.5, fixed in P24-03) | PC 1.6, 1.4, 2.5 |

### Phase 15 — setters (decided)
| ID | Task |
|---|---|
| P15-01 | Parser: a unary send as an assignment target (`p count := v`); setter declarations `msg count := v:T { … }`; `grammar.md` |
| P15-02 | Sema and codegen: setter selector `count:=`, generated for public fields, custom setters replace them, computed properties, protocols requiring setters (a public field satisfies them), `@[shareable]` rules, receiver evaluated once, reflection lists `count:=` |
| P15-03 | Pointer `contents :=`; `p count: 5` becomes `sema.setterSyntax` with a fix-it; migrate tests, examples, the book |
| P15-04 | `.bobi` round trip, Python bindings, `semantics.md`, `bob.md` |

### Phase 16 — `@[noalloc]` (done 2026-12-11)
Built as below; `semantics.md` § `@[noalloc]` is the spec. Left for later: borrowed returns, borrowed weak reads, non-atomic reference counts, an allocator guard build (`proposals.md` §1.9).

| ID | Task |
|---|---|
| P16-01 | `analyzerEffects.cpp`: the `mayAlloc` fixed point over every message and the operation table (NA §1.3); declared `@[noalloc]` is a requirement, with the call path in the error. The interrupt check (P9-05) becomes "`@[interrupt]` implies `@[noalloc]`" plus its own field rules |
| P16-02 | R2 (no managed stores, no owned results) and the alias rule; codegen borrow mode (no retain/release for aliases and +0 field reads) |
| P16-03 | Protocol and override contracts; `@[extern:]`/`@[unsafe]` trusted only when declared; `.bobi` writes the declared attribute only; `--explain-effects` |
| P16-04 | Effects on block-typed parameters (D2): pass-through block parameters, `@[noalloc]` block types named and inline |
| P16-05 | Tests (`run/noalloc.bob`, `Semantic.Noalloc` per diagnostic, `Modules.NoallocCrossModules`, the parser, Python), docs (`semantics.md`, `grammar.md`, `tooling.md`, `bob.md`) |

### Phase 17 — tuples and multiple results (done 2026-12-11)
Built as below; `semantics.md` § Tuples is the spec. Left for later: `=` on records.

| ID | Task |
|---|---|
| P17-01 | Parser: named tuple literals `[count: 3, name: "x"]`, destructuring `[x, count: y, _] := v`, `for [k, v] in …`, patterns at the start of a block body; `parse.invalidPattern`, `parse.unnamedTupleElement`; `grammar.md` |
| P17-02 | Sema: a tuple is an interned anonymous record (identical element lists are one type); the context rule for unnamed literals; `.name` access and assignment; labels checked in order; named converts to unnamed; `=`/`<>`, `printString`, hash and keys when every element allows it; optionals and containers of tuples; `sema.severalResults` |
| P17-03 | Codegen as an LLVM literal struct shared by named and unnamed forms; ARC glue for managed elements; destructuring (swap included) and loop patterns; generated equals/hash/print |
| P17-04 | Cross-cutting: escape analysis and `@[noalloc]` effects, shareable rule, compile-time constants (and iterating constants by name), `.bobi` spelling and the interface check, across a bob DLL, reflection `perform:`, C signatures refused (`sema.notCType`), Python `Type.kind == "tuple"` and `Type.elements` |
| P17-05 | Tests (`run/tuples.bob` leak-free at -O0/-O2, `Parser.Tuples`, `Semantic.Tuples`, `Modules.TuplesCrossModules`, Python); docs (`semantics.md`, `grammar.md`, `tooling.md`, `bob.md`, `python.md`) |

### Phase 18 — scoped cleanup
| ID | Task |
|---|---|
| P18-01 | `msg destroy` in the analyzer (PC 1.5): `declareDestroy`, at most one per class, no arguments/result/`@[static]`/`@[async]`, not in protocols or extensions of other types (`sema.invalidDestroy`, `sema.cannotExtend`); can't be sent (`sema.destroyNotSendable`), fail out (`sema.entryCantFail`) or keep `self` (`sema.destroyKeepsSelf`); written to interfaces. **Built 2026-12-11** |
| P18-02 | `destroy` in codegen and the runtime: the generated destroy function runs each class's `destroy`, subclass first, before releasing fields; `bobRetain`/`bobRelease` ignore a destroyed object, so a `destroy` that touches `self` can't revive it or destroy it twice; works across a static module and a bob DLL. `File`'s close stays its built-in destroy (File is synthesized, not written in bob). **Built 2026-12-11** |
| P18-03 | Copy rule: a class whose chain has a `destroy` gets no generated `copy` (`sema.noCopy`); through a base class the generated copy traps (`destroyCopy`, `bobDestroyCopyTrap`). **Built 2026-12-11** |
| P18-04 | Scope exit (design §6.1) and `defer` (D3): every local is released, and every stack object destroyed, when its scope ends, by any exit (`LocalInfo::scope`, codegen's scope stack, one unwind for `return`/`fail`/section/`break`/`continue` interleaved with task groups and locks); stack placement requires aliases to stay within the scope; `defer { }` / `defer ifFailed { [e] }` (parser, `sema.deferLeaves`, `sema.deferNeverFails`, `[e]` typed after the body). **Built 2026-12-11** |
| P18-05 | Tests (`run/destroy.bob`, `run/deferCleanup.bob`, `run/scopeExit.bob`, `run/trapDestroyCopy.bob`, Parser.Defer, Semantic.Destroy, Semantic.Defer, Modules.DestroyCrossModules); docs (semantics, grammar, bob.md). **Built 2026-12-11** |

### Phase 19 — syntax revisions (gate: D4–D8, D16–D19; done 2026-12-21)
| ID | Task | Source |
|---|---|---|
| P19-01 ✅ | **Done 2026-12-20.** Every block is a function (D4): `return` leaves the block, statement bodies leave the message, explicit `return` for a block's value; migrate `ifFailed: { return … }` uses. Migration (approved 2026-12-17): temporary diagnostics with fix-its under the current rules, `bobc --fix` over the repository plus a script for `tests/*.cpp` snippets, hand conversion of the `return`/`fail`/`break`/`continue` uses in blocks, then remove the temporary diagnostics and build the D4 semantics. **01a+01b built 2026-12-20:** `sema.blockLastValue` and `sema.leavesInlinedBlock` with fix-its (`return …;`, `if x <> nil`, `for`, `x ifNil: a`), E1's `sema.clauseValueAfterStatements`, `x ifNil: default` (E3); the repository converted (27 `.bob` files by `bobc --fix`, the `tests/*.cpp` snippets by a script, the `use:`/`Tasks run:` exits and E1 uses by hand). The value blocks of inlined sends (`ifNil:ifNotNil:`, `Tasks run:`, `use:`, `ifAbsent:`) can't say `return` until D4's meaning is in, so they move in 01c. **01c built 2026-12-20:** inlined blocks are functions (`return` leaves the block; a loop send's `return;` ends one pass), no last-expression rule (`sema.missingBlockValue`, E2 `sema.blockWithoutEffect`, both with fix-its), `break`/`continue` can't leave a block (`sema.jumpLeavesBlock`, `for` fix-it), option B `sema.returnInNilBlock`, `fail` in any block `sema.failInBlock`; the temporary codes removed; repository converted again with `bobc --fix` | SR §1.1 |
| P19-02 ✅ | **Done 2026-12-12.** `unsafe` as a contextual keyword (`unsafe { }`, `unsafe (expr)`, `unsafe msg`), `@[unsafe]` a migration error with a fix-it, repository converted; drop the redundant wrappers in the Win32 and Direct2D examples; a test for a C-function-pointer block inheriting the region (D5; inheritance itself built in phase 9) | SR §2 |
| P19-03 ✅ | **Done 2026-12-12.** Unit-level `msg` (D6): programs and modules drop the `extends <unit>` wrapper and the compulsory `@[static]`; old spellings migration errors with fix-its; repository, interface writer and bobimport converted; `main` unchanged. As built: `parse.unitExtends`, `parse.unitMessageStatic`; 138 `.bob` files converted by `bobc --fix`; bobimport needed no change | SR §2 |
| P19-04 ✅ | **Done 2026-12-20.** `if` and `case` as expressions with one-expression arms (D17); `ifTrue:`/`ifFalse:`/`ifTrue:ifFalse:`/`ifFalse:ifTrue:` removed (migration errors with fix-its, repository converted) | SR §3, §6 |
| P19-05 ✅ | **Done 2026-12-12.** Parenthesised parameter bindings `label: (name: Type)` / `label: (Type)` and one bracket rule for types (D7); old forms migration errors with fix-its; repository, interface writer and bobimport converted | SR §1.2, §1.3 |
| P19-06 ✅ | **Done 2026-12-12.** Call-site mark for async sends (`async x foo`, missing or misplaced mark an error with a fix-it; repository converted); failure handler `ifFailed { }` without the colon (parser clause, `ifFailed:` a migration error with a fix-it, analyzer suffix splitting and `sema.ifFailedSelector` removed, repository converted); `import`/`use` rule in the docs plus "did you mean `import x`?" / "namespaces are opened with `use`" hints (D8) | SR §1.4, §1.5, §1.7 |
| P19-07 ✅ | **Done 2026-12-21.** A send with no declared result answers the instance the message operates on: the receiver, a block, or the class for a class-side message (D16); built-in sends too; `sema.noInstance` where there's none (unit messages, `Console`, C functions, `@[deferred]`) | design §3.6 |
| P19-08 ✅ | **Done 2026-12-20.** Blocks as `ExecutableBlock` (D18): `run`/`run:` replace `value…` (migration errors with fix-its, repository converted); labelled block types and shorthand sends; explicit context entries; `meta` block queries and the Python query API | design §5.5 |
| P19-09 ✅ | **Done 2026-12-20.** `for … in` over a class with a `bool`-answering `do:` (D19): body lowered to a block, `break`/`continue`/`return` through it, trap on a misbehaving `do:`. As built: the analyzer lowers the loop to a synthetic `do:` send (`ForStmt::lowered`), hidden subject/state/result locals, trap `loopBodyAfterStop`; `fail` and unhandled failures in the body not yet supported; 501 tests | design §5.5 |

### Phase 20 — errors (done 2026-12-21)
| ID | Task |
|---|---|
| P20-01 ✅ | **Done 2026-12-21.** 01a payload enums as error types; 01b the section receives every type its body fails with, entries of a `case` on `[e]` name types. Payload enums as error types (ER §2.5, D9): the one-type rule, managed payloads in traces, async tasks retain and release the payload; the `error` section receives a union of the body's failure types, narrowed by `case` (`sema.mixedFailure` only on what the message passes on) |
| P20-02 ✅ | **Done 2026-12-21.** `@[fails: E]` on any message, not only protocol messages: optional, checked against the body and overrides (`sema.declaredFailure`) |
| P20-03 ✅ | **Done 2026-12-21.** Pass-through sugar for `error { [e] fail e; }` (D10): a bare `fail;` |
| P20-04 ✅ | **Done 2026-12-21.** The guide's idiom for errors (payload enum vs object vs class `case`); `errorHandling.bob` updated |

### Phase 21 — bobimport ownership (done 2026-12-24)
| ID | Task |
|---|---|
| P21-01 ✅ | **Done 2026-12-24.** `function X makes IY` in the manifest, and `CLSID_` constants (bobimport.md, "Factory functions"). Failing wrappers for COM factory functions (`riid` + `[ComOutPtr] void**`): `D2D1CreateFactory`, `DWriteCreateFactory`, `CoCreateInstance` |
| P21-02 ✅ | **Done 2026-12-24.** A class per interface, with a thread check and the manifest's `anyThread` (bobimport.md, "COM interfaces"). Owned COM references whose `destroy` calls `Release` (D11); failing wrappers answer the owned form; raw handles stay for borrowing |
| P21-06 ✅ | **Done 2026-12-24** (user's request). Agile references: hand a COM object to another thread, as C++'s `winrt::agile_ref` does, over `RoGetAgileReference` (bobimport.md, "Agile references") |
| P21-03 ✅ | **Done 2026-12-24.** `function X owned` in the manifest (bobimport.md, "Owned handles"). Owned Win32 handles from `RAIIFreeAttribute` (the free function is already read at `metadataImporter.cpp`) |
| P21-04 ✅ | **Done 2026-12-24** (bobimport.md, "What it writes"). Naming: lower-camel first keyword, Hungarian parameter names renamed (D11) |
| P21-05 ✅ | **Done 2026-12-24.** `text utf16Into: buffer` (semantics.md, "Strings into C"). Core library: a bounds-checked UTF-16 buffer from a `string`; both examples rewritten with owned references and `defer` |

### Phase 22 — freestanding showcase
| ID | Task |
|---|---|
| P22-01 ✅ | **Done 2026-12-25.** Shared modules: `bootInfo` (BootInfo, Module, magic, heap address) and `pcBoot` (Serial, debug exit, UEFI tables, page size); named constants used everywhere |
| P22-02 ✅ | **Done 2026-12-25.** PE loader over `@[packed]` records with `meta size`; bounds checks against the file size; PE32+ and machine checks; refuse an unrelocatable image |
| P22-03 ✅ | **Done 2026-12-25.** `LoadError` as a payload enum error with `defer`; a `freePages:count:` hook with a free list; named GUIDs (compile-time parse); `KernelEntry fromValue:` |
| P22-04 ✅ | **Done 2026-12-25.** QEMU tests still pass; docs (`boot.md`, `porting.md`) |

### Phase 23 — mutating messages
| ID | Task |
|---|---|
| P23-01 ✅ | **a done 2026-12-26:** variables, fields and fixed-array elements (semantics.md, "Messages that change a value"). **b done 2026-12-26:** accessors (read once, changed, stored with the setter; a public field in place), `add:` and the other container messages through them, and setters on values. `@[mutating]` on value-type messages: the receiver is a place, `self` by address, write-back through accessor sends with the receiver evaluated once; an error on classes |
| P23-02 ✅ | **Done 2026-12-26** (semantics.md, "`incr` and `decr`"); built in for now, P29-04 moves them into the core. `incr`/`decr` (and `incr:`) as ordinary messages; atomic fields map to the atomic add; enum and subrange bounds; refused from outside a `@[shareable]` object |

### Phase 24 — class-side inheritance and overrides
| ID | Task |
|---|---|
| P24-01 ✅ | **Done 2026-12-26** (semantics.md, "Class-side messages"). Class-side lookup walks the superclass chain; `self` is the receiving class (**decided 2026-12-26:** compiled once, the class passed as a hidden argument); `-> Self` as a class-side result type (decided with it); rule 1.3a |
| P24-02 ✅ | **Done 2026-12-26** (semantics.md, "`@[override]`"). Mandatory `@[override]` (D14), with a fix-it; not on a protocol's required messages (**decided 2026-12-26**). Built after P24-01 and P24-03, so the code is migrated once |
| P24-03 ✅ | **Done 2026-12-26** (semantics.md, "Fields"). Generated accessors and setters as overridable messages (fixes PC 2.5) |
| P24-04 ✅ | **Done 2026-12-26** (semantics.md, "Class values"). Class values, typed `Class of: Counter` (**decided 2026-12-26**) (added 2026-12-21, the user's call): `cls := Counter;` holds the class, and `cls hello` sends its class-side messages, so `(c class) hello`, `cls hello` and `Counter hello` agree. Needs a type for "`Counter` or a subclass" (today's `Class` is any class) and a class-side vtable, because `c class` may be a subclass; after P24-01 (PC 1.3 "Later") |

### Phase 25 — `supports:` and class `case`
| ID | Task |
|---|---|
| P25-01 ✅ | **Done 2026-12-26** (semantics.md, "`supports:`"). `supports:` with flow narrowing, for protocols and classes; no reflection level needed. **Decided 2026-12-26:** a narrowed object keeps its own type's messages; a test whose answer is known is an error; an optional is refused until it's checked for nil; class values keep `isKindOf:` |
| P25-02 ✅ | **Done 2026-12-26** (semantics.md, "`case` over classes"). `case` over classes: completeness over the closed hierarchy, narrowing binding, unreachable branches are errors (`checkClassCase`); also in `error` sections, for subclasses of a joined error type |
| P25-03 ✅ | **Done 2026-12-26.** `errorHandling.bob` drops its hand-made `code` tags; the guide on errors as classes and on equality by value; declaring `=` or `<>` is an error (`sema.reservedSelector`) |
| P25-04 ✅ | **Done 2026-12-27** (semantics.md, "Flow narrowing"). Narrowing in `defer` bodies follows when they run: a local assigned later in the scope isn't narrowed in them, and what they assign counts at the end of the scope (a hole in nil safety since phase 18, found by the 2026-12-26 review) |

### Phase 26 — threads, part 1
| ID | Task |
|---|---|
| P26-01 ✅ | **Done 2026-12-27** (semantics.md, "`Thread current`"). `Thread current` and `ThreadId`; bobimport's COM thread check uses it. Naming `Console`, `Clock`, `Cpu`, `Interrupts` or `Thread` as a type is `sema.notAValue` (it crashed `bobc`) |
| P26-02 ✅ | **Done 2026-12-27** (semantics.md, "Thread options"). `startOnNewThread: options` and `group start: { … } onNewThread: options`, with `name`, `stackSize`, `priority`, `processors` and `apartment`. A thread that can't be created traps |
| P26-03 ✅ | **Done 2026-12-27** (semantics.md, "Native handles"). `nativeHandle` of a task on its own thread and of `Thread current` (both unsafe), and `duplicateNativeHandle`, which answers a `NativeThread` that closes its handle |
| P26-04 ✅ | **Done 2026-12-27** (semantics.md, "Thread-local variables"). `@[threadLocal]` variables of a unit on hosted targets: made on first use, released newest first as the thread ends, shareable types only. Phase 26 is complete |

### Phase 27 — privacy and class rules
| ID | Task |
|---|---|
| P27-01 ✅ | Private fields (PC 2.2, decided) and private messages (PC 2.3) follow one rule |
| P27-02 ✅ | Read-only public fields (D12) |
| P27-03 ✅ | **Done 2026-12-27** (semantics.md, "Abstract messages"). A message without a body makes its class abstract; `@[final]` is dropped (D12). Phase 27 is complete |

### Phase 28 — subclassing across modules (`@[open]`)
Classes stay closed by default (PC 1.1). `@[open]` opts a class, and each of its messages, into subclassing and overriding from other modules, as in Swift. Placed after 24 (`@[override]`) and 27 (privacy, abstract messages), which open classes need most.
| ID | Task |
|---|---|
| P28-01 ✅ | **Done 2026-12-27** (semantics.md, "Open classes"). D15 settled; `@[open]` on classes and messages, written in interfaces, and what the module and its importers no longer assume: open messages go through the tables, declare what they fail with, and count as allocating and as keeping their arguments |
| P28-02 ✅ | **Done 2026-12-27** (semantics.md, "Open classes"). Another module, and a third one after it, may inherit an open class and override its open messages (`sema.closedMessage` for others); `sema.closedClass` points at `@[open]`; fields, `init`, `destroy`, `copy`, the class side, protocols and contracts work across the boundary, from a static module and a bob DLL; the class view, references, rename and Python know about open classes. Also: overriding a message that takes or answers a block |
| P28-03 ✅ | **Done 2026-12-27** (semantics.md, "New versions of a bob DLL"). Importers send to a DLL's classes through functions it exports, and subclasses elsewhere take what they inherit from the superclass at start, so a new version can add overrides; layout symbols stop an image from loading with a class or protocol laid out otherwise; `sema.breakingChange` and `--compare-interface=` (PC 1.11). Also: a bob DLL whose class defines `=`, `<=` or `>=` links |
| P28-04 | Left out of phase 28 (D15), each to get its own plan. Cheaper composition: forwarding sugar (`delegates Drawable to painter`), public fields satisfying protocol requirements, class-side messages in protocols, a `--test-of=module` build giving tests same-module rights |
| P28-05 ✅ | **Done 2026-12-27**, with each step. Tests: subclassing across a static module and a bob DLL, overrides, the `init` chain, a DLL version that adds overrides, one with another layout, breaking changes; docs (`semantics.md`, `bob.md` Part 8 and "What happens when I ship a new version of a bob DLL?") |

### Phase 29 — `core.scalar`: built-in types defined in bob (PC Part 4)
The basic types (`int*`, `uint*`, `real*`, `bool`, `char`, pointers, ports) get their messages from a bob source file that ships with `bobc` and is loaded before user code. (As planned with the user on 2026-12-27: pointers, ports and the loops `to:do:` and `timesRepeat:` stay in the compiler, and `incr`/`decr` are declared in the core as intrinsics.) Bodiless messages bind to compiler primitives with `@[intrinsic: "add"]`; the rest are ordinary `@[inline]` bob. The compiler keeps only representations, the intrinsic set, literal typing, `bool` in conditions, statements and the analyses. Users can add messages to core types but not redefine them (`sema.extensionClash`).
| ID | Task |
|---|---|
| P29-01 ✅ | **Done 2026-12-27** (semantics.md, "The core"). `src/core/scalar.bob`, compiled into `bobc` and the tooling library and read before every unit; `@[intrinsic:]`, for the core only (`sema.coreOnly`) |
| P29-02 | **Left out 2026-12-27** (user, with the phase 29 plan): reading the core was estimated at 2–3 ms for each compile, too little for a cache to be worth its complexity. Measured with all of P29-03 and P29-04: about 2 ms, on 14 ms without it |
| P29-03 ✅ | Integers moved into the core one family at a time (arithmetic, comparisons, `succ`/`pred`, conversions); a test checks the generated IR is identical before each special case is deleted. **Operators done 2026-12-27:** arithmetic, bitwise, shifts and comparisons; the generated code of the test programs is unchanged. **Done 2026-12-27:** the other messages too, `min:` and `max:` with bodies written in bob. `succ`/`pred` aren't added |
| P29-04 ✅ | **Done 2026-12-27** (semantics.md, "The core"): reals, `bool`, `char` and `incr`/`decr`; `isFalse` has a body. Pointers, ports, `to:do:` and `timesRepeat:` stay in the compiler (user, with the phase 29 plan): bob can't write their types in an `extends` |
| P29-05 ✅ | **Done 2026-12-27** (tooling.md, "The core"). Compile time: intrinsics fold and bodies run in the JIT, so constants keep working. Go-to-definition, hover, completion and the Python module show the core's declarations; its path is `bob:core/scalar.bob`, and `Workspace::builtinSource` and serve's `source` give the text. Run-time reflection has nothing to show: it lists classes only |
| P29-06 ✅ | **Done 2026-12-27.** `semantics.md`, and a `bob.md` section showing the core as the model for giving user types behaviour |

To settle at the start: whether the core is a readable file in the repo; how overflow modes meet `@[intrinsic:]`; what caching costs and saves. Later, not in this phase: the `core.text`, `core.containers` and `core.io` layers per profile, the analyzer taking rules from core code, and a saved snapshot of the analyzed core.

### Phase 30 — threads, part 2
| ID | Task |
|---|---|
| P30-01 | Executors and `@[runsOn:]`, enforced like `@[shareable]`. ✅ **Done 2026-12-27** (semantics.md, "Executors" and "`@[runsOn: ui]` classes"): `@[executor] ui;`, `ui run: { … }` with `wakeWith:` for a loop of the program's own instead of an `Executor` protocol, `@[runsOn: ui]` on messages and classes, `ui assume: { … }` for C callbacks, `examples/win32/worker.bob` |
| P30-02 ✅ | **Done 2026-12-27**, before P30-01, as it was a crash (semantics.md, "Threads that C started"). Attaching foreign threads: automatic in every function C calls, until the thread ends |
| P30-03 | `@[threadLocal]` in freestanding profiles (per-CPU data). Postponed (user, with the phase 30 plan) |

### Phase 31 — solid ground
| ID | Task | Source |
|---|---|---|
| P31-01 ✅ | Both suites run, debug and release, and recorded in the tracker. **Done 2026-12-29** (`308fcba`: bobTests 1031/1031, bobToolingTests 155/155) | RV step 0 |
| P31-02 ✅ | `tools/check.py`, the Windows part: the release build and both suites, on this machine; no hosted CI (user). **Done 2026-12-29** | RV step 0; I6 |
| P31-03 ✅ | `tools/check.py`, the Linux part, through WSL: the runtime and its tests, the three front-end libraries with clang and under ASan and UBSan, the `run` corpus through the analyzer, five minutes of fuzzing. A leak, a bad read and an overflow planted in the analyzer each failed it. `tools/hooks/pre-push` runs the quick mode, for whoever installs it. **Done 2026-12-29** | RV step 0; I6 |
| P31-04 ✅ | `<utility>` in `analyzer.cpp`; compilers other than MSVC accepted for the tooling-only build. **Done 2026-12-29** with the Linux port's step 0 (LX-01, LX-02), with Clang in `tools/check.py`; GCC isn't refused, but isn't tried there | RV step 0; I8 |
| P31-05 ✅ | A hash check on the metadata download in `CMakeLists.txt`. **Done 2026-12-29**, with `file(SHA256)`: `EXPECTED_HASH` also stops configuring when there's no network | RV step 0; S9 |
| P31-06 ✅ | README. **Done 2026-12-28** (`36ef08c`) | RV step 0 |
| P31-07 ✅ | A licence for bob. **Done 2026-12-29**: MIT (`LICENSE`) | RV step 0 |

### Phase 32 — finish what's decided
| ID | Task | Source |
|---|---|---|
| P32-01 ✅ | Construct a generic class in an expression, with the type in parentheses: `b := (Box of: string) v: "x"`. It means what an `@[alias]` for the type means, for bob's own types too; without the parentheses it's an error with a fix-it. **Done 2026-12-29** | RV step 1; L3 |
| P32-02 ✅ | `design.md` §4.5 brought up to date: it opened with "inferred, not written". **Done 2026-12-29**. The header of `semantics.md` is current (2026-12-28) | RV step 1 |
| P32-03 ✅ | The rest of the review's step 1. **Done 2026-12-28**: blank names (GN-14), `block { … }` types (GN-15), record fields meeting requirements (GN-16), weak blanks (GN-17), `requires` with a class (GN-18), blanks as keys with `hash` (GN-19). `Delegate`, `EditedRuns` and `Cache` run under the leak check (`run/genericTrio.bob`) | RV step 1 |

### Phase 33 — cheap fixes
P33-05 and P33-06 are the core's sort, built 2026-12-29 under the core plan's old number; they're listed in phase 39. Those two ids aren't used again here.

| ID | Task | Source |
|---|---|---|
| P33-01 ✅ | `sema.unusedLocal`: a warning for a variable that's never read, which is what a typo in an assignment makes; `_ := …` lets a value go. **Done 2026-12-30** (semantics.md, "Variables nobody reads") | RV step 2; L1 |
| P33-02 ✅ | A constant expression that must trap is an error when compiling (overflow, division by zero, an index or a shift out of range), except in code a constant rules out. **Done 2026-12-30** (semantics.md, "Constant expressions that must trap") | RV step 2; L4 |
| P33-03 ✅ | A reference count that reaches 2^31 stays there, and the object is never freed. **Done 2026-12-30** (semantics.md, "Reference counting") | RV step 2; S7 |
| P33-04 ✅ | A seed for table hashes, different for each process; `BOB_HASH_SEED=n` repeats a run. No test depended on the order of iteration. **Done 2026-12-30** (semantics.md, "The seed of the hashes") | RV step 2; S4 |
| P33-07 ✅ | `Library load:` with a bare name looks only in the application's and the system's directories, also for the DLLs that one needs. **Done 2026-12-30** on Windows, and 2027-01-01 on macOS, by the same rule (semantics.md, "Where a DLL is looked for") | RV step 2; S8 |
| P33-08 ✅ | Range checks where `bobc --serve` turns JSON numbers into integers (`line`, `column`, `version`). **Done 2026-12-30** (serve.md, "Errors") | RV step 2; S10 |
| P33-09 ✅ | **Cycles, part 2 (R31 §2a): a warning for a stored block that holds `self`.** A block that holds `self` strongly and is stored in a field of `self`, or passed to a parameter that keeps it on an object `self` owns, with a fix-it to `@[weak] me := self`. **Done 2026-12-31**: `sema.blockHoldsSelf` (semantics.md, "Blocks that hold `self`") | RV step 5.4; L8 |
| P33-10 ✅ | `bobc --warnings-as-errors`: every warning is an error, in the modules `--make` builds too. **Done 2026-12-30** | the user, 2026-12-30 |
| P33-11 ✅ | The count of weak and unowned references stops at 2^23, and the object's memory stays. It had 24 bits and wrapped, so a program with 2^24 weak references to one object crashed. **Done 2026-12-30** (semantics.md, "Weak and unowned references") | found with P33-03 |
| P33-12 ✅ | **Done 2027-01-01.** What the documentation review found in `bobc`'s messages: a private `@[deferred]` message was accepted in a `private { }` group; the hint for a distinct type named a message that doesn't exist (`as0hysAddr`), and now says `PhysAddr fromValue: n` or `value`; `--help` said `-g` isn't there for Linux; `sema.severalResults`, the error for a string in a C export, and the one for `@[links:]` on Linux named old or wrong things | the documentation review |
| P33-13 ✅ | **Done 2027-01-01.** A set of an enum with a member outside 0 to 63 is an error, `sema.enumSetRange`. The mask stopped at 64 bits without a check, so `count` and `includes:` were wrong, differently at `-O0` and `-O2` | the documentation review |
| P33-14 ✅ | **Done 2027-01-01.** `s: set;` whose element type comes from `add:` or `remove:` of an enum's member is a bitmask in every message sent to it. Those before the type was known, and the one that decided it, ran the hash set's code on the mask: wrong counts, a leak, or invalid IR | found in P33-13 |
| P33-15 ✅ | **Done 2027-01-01.** Two cases where a name that two imports (or two `use` lines) declare was the first one's without an error are `sema.ambiguousName`: a constant with no written type whose value is a bare number (`LIMIT := 1`) in an expression, and an enum in a range type (`Mode off to: Mode on`) | the documentation review |
| P33-16 ✅ | **Done 2027-01-01.** `tools/check.py` fails when a `.cpp` under `src/` or `tests/` is neither named by a CMake file nor on its list of files waiting for a task (`waitingSources`), and when that list is out of date. Waiting: `debugHeap.cpp` for P34-02, `mallocHeap.cpp` and `containerFuzz.cpp` for P34-03; each says so in its first line | the user |
| P33-17 ✅ | **Done 2027-01-02.** `bobc --make` didn't build programs of several hundred modules on Windows: the linker's command line, or that of a module with many imports, was longer than Windows takes. Both read a file now, always. New options for everyone: `--link-list=`, `--module-path-list=` and `--module-interface-list=`, a file with an entry on each line (building.md "Lists of files") | found by CS-03; the lists are the user's |

**Done when:** each has a test, and the book's safety chapter mentions the seed and the load rule.

### Phase 34 — check what the compiler trusts
| ID | Task | Source |
|---|---|---|
| P34-01 | `--check-escapes`: objects placed on the stack get real counts, and leaving the scope traps if anything still refers to one. The `run` corpus and the examples run with it in `tools/check.py`. **Done when:** an escape bug planted by a switch only the tests have is caught | RV step 3; S3, I4 |
| P34-02 | A debug heap: poison on free, a short quarantine, traps for a double free and a bad pointer. It makes P34-01's failures visible. The security review's prototype is in the tree, `platform/common/debugHeap.cpp` (guard pages, with `mmap`), but no build uses it yet | RV step 3; S6 |
| P34-03 | A host build of `runtime/core` and `pageHeap` under ASan, UBSan and TSan with tests of its own: arrays, tables, strings, Unicode decoding, frees across threads, task queues. LX-11 runs the task tests under TSan on Linux, so agree on one harness. In the tree from the security review, built by nothing yet: `platform/common/mallocHeap.cpp`, blocks from the C allocator so ASan sees them, and `tests/runtimeFuzz/containerFuzz.cpp` | RV step 3; I5 |
| P34-04 | The two `@[mutating]` cases from L2 added to `run/mutating.bob`: a block that assigns the receiver's variable while the message runs, for a record and for a payload enum inside `case self`. Tried 2026-12-29: both are accepted, and the enum case prints the right text | RV step 3; L2 |
| P34-05 | **Cycles, part 1 (R31 §2a): the exit report names the cycle.** In debug builds each class has a table of its reference fields. At exit the runtime finds the loops in what's left and prints each by class and field (`Window.button → Button.onClick → block → Window (self)`), with where `@[weak]` would break it | R31 §2a; L8 |
| P34-06 | **Cycles, part 4 (R31 §2a): `Heap leaks`,** a query a debug build can make at any time. The check for each test is P43-05 | R31 §2a; L8 |
| P34-07 ✅ | Stack probes in the code bobc makes for Linux and macOS, by a rule for each target, and in the Linux runtime's own C++. A function with a frame bigger than the guard page could step past it, onto other memory. Then the overflow as a trap: a handler on a stack of its own. **Done 2026-12-31**, and confirmed on macOS 2027-01-01 (semantics.md, "Stack overflow"). Freestanding and UEFI code calls `__chkstk`, as on Windows. On Windows an overflow still isn't a trap (P34-10) | SEC #1, high; with P44-02 |
| P34-08 | `bobStringSlice`, `bobStringDecodeAt` and `bobStringNextGrapheme` check the offsets they're given. Only the string loop calls them today, always in range, so do it before the core gets other callers (P38) | SEC #3, low |
| P34-09 | `cacheOf` (`core/objects.cpp`) traps `outOfMemory` when it gets no memory, as `bobAllocObject` does; it writes through the null pointer today | SEC #5, low |
| P34-10 | Stack overflow as a trap on Windows too, as on Linux and macOS (P34-07). Today the process ends with `0xC00000FD` and no bob message. The handler needs some stack kept back for it on each thread, and has to leave a debugger, C code's own handlers and programs that load a bob DLL as they are. **Done when:** deep recursion and a large local end with `bob: runtime trap: stack overflow` and exit 101, on the first thread and on one bob starts, and any other fault ends the program as before | the user, 2026-12-31; with P34-07 |

### Phase 35 — the trust boundary
| ID | Task | Source |
|---|---|---|
| P35-01 | `docs/security.md`: the threat model, what safe code guarantees and what that rests on (the stack, trust in modules, escape analysis), and what `bobc` does with the code it compiles | RV step 4 |
| P35-02 | Compile-time code gets no `File`, `unsafe` or `Library` by default; `--compiletime-read=<dir>` allows reading there. `Library load:` is refused already (`sema.reflectorRequired`); `File` and `unsafe` are allowed, and a `@[compiletime]` message wrote a file in a test on 2026-12-29. **Done when:** importing a module whose `@[compiletime]` message writes a file is an error that names the option | RV step 4; S1 (parts 1–2) |
| P35-03 | A hash of the `.lib` in its `.bobi`, checked on import. The review calls the error `sema.staleModule`, but that code exists already, for a module built against another version of an interface: use it for both or pick a new one | RV step 4; S2 |
| P35-04 | A protocol from another image is matched by more than its name: `sameProtocol` (`core/objects.cpp`) compares only the qualified name, so a plugin built with an older version of a protocol, with fewer messages, is accepted, and a send reads past its witness table. Compare the messages, best by a fingerprint. **Done when:** loading such a plugin fails and names the protocol | SEC #2, medium; S2 |
| P35-05 | `@[links:]` names can't leave the folders they're looked for in: no `/`, `\` or `..`, and no `-`, `/` or `@` at the start. `resolveLinks` (`driver/driver.cpp`) joins them to a folder unchecked, on every system | SEC #4, low; S1, S2 |

### Phase 36 — the value protocol
| ID | Task | Source |
|---|---|---|
| P36-01 | Decide it as one thing: what `=`, `hash`, `<` and the arithmetic operators mean on records, which are generated and which are written, and how classes fit in | RV step 5.1; L6 (T3, T4) |
| P36-02 | `=` and `hash` on records; equal values hash equally. Built already: both on tuples and payload enums, and `hash` on every key type (GN-19) | L6; newui P32; core P33-03 |
| P36-03 | `<` and the arithmetic operators on records (today `sema.cannotExtend`) | L6 (T4) |
| P36-04 | `printString` for records. It goes through `printOn:` once P38-02 has the hook | RV step 5.1 |
| P36-05 | `Enum fromName:` | newui P32 |

### Phase 37 — core groundwork
| ID | Task | Source |
|---|---|---|
| P37-01 | Layers: `src/core/<layer>/`, loaded in dependency order by profile. Moves `scalar.bob` and `containers.bob` | core P31-01 |
| P37-02 | `@[runtime: "bobX"]`, core only: a typed, safe binding to a runtime function, which compile-time code can call too | core P31-02 |
| P37-03 | `roles.bob`: what the compiler needs from the core, in one file; `core.missingRole` | core P31-03 |
| P37-04 | Measurements: a script for the two counts, and compile time with and without the core. `tools/bench/compileBench.py` measures the core's reading time already. The core plan's counts are out of date: `SendKind` has 160 members now, not 155 | core P31-04 |
| P37-05 ✅ | Generic `extends` inside the core. **Done 2026-12-29** with the sort (P33-05, P33-06) | core P31-05 |

### Phase 38 — `core.streams` and `core.text`
| ID | Task | Source |
|---|---|---|
| P38-01 | `core.streams`: `WriteStream`, `ReadStream`, `FixedStream` (no allocation), `IoError` moved here | core P32-01; streams §7 step 1 |
| P38-02 | `printOn:` on every core type, and the hook that finds it by selector; P36-04 finished through it | core P32-02 |
| P38-03 | `core.text`: the string messages as declarations; `StringStream`, `ByteBuffer`, `LineReader`; `printString` in bob on top of them | core P32-03; streams §7 step 2 |
| P38-04 | Interpolation into `write:` and `writeLine:` without allocating | core P32-04; streams §7 step 4 |
| P38-05 | String views and the simple predicates in bob, where the IR or a benchmark allows | core P32-05 |
| P38-06 | A string from a range of bytes; the `jsonParse` benchmark uses it | core P32-06; newui P33 |
| P38-07 | Search in strings. `startsWith:`, `endsWith:`, `includesSubstring:` and `split:` exist; finding a position doesn't | newui P33 |
| P38-08 | Byte and UTF-16 buffers that can be changed, and UTF-16 to string and back outside C calls. `utf16Into:` (P21-05) and `utf16Count` exist; `fromUtf16:` is `unsafe` | newui P33 |

### Phase 39 — `core.containers`
| ID | Task | Source |
|---|---|---|
| P39-01 | `array` and `slice` declared through generic `extends`; the analyzer's special case for what changes a container goes | core P33-01 |
| P39-02 | The `do:` hook. `for … in` over a class's own `do:` is built (P19-09, D19); left are the built-in containers through the same hook, with their loops' IR unchanged | core P33-02 |
| P39-03 | `dictionary`, `hashtable` and `set`; keys through phase 36's `=` and `hash` as the only rule. **Done when:** a record of the user's with both is a hashtable key, and the old checks are gone | core P33-03 |
| P39-04 | `optional` and `tuple` | core P33-04 |
| P33-05 ✅ | `sort` and `sort:` on arrays. **Done 2026-12-29** (semantics.md, "Sorting arrays"): 0.48x `std::sort` for 1M numbers, 0.75x for 200k strings. The core plan's P33-05, so there's no P39-05 | core P33-05 |
| P33-06 ✅ | `sort` and `sort:` on fixed arrays and slices, `swap:with:` on slices. **Done 2026-12-29** | core P33-05 |

### Phase 40 — reflection and splicing
| ID | Task | Source |
|---|---|---|
| P40-01 | Decide NB-8-1 from a prototype of each on `Button`: dynamic values or splicing (recommended: splicing, with the small run-time part in P40-04) | newui P36, NB-8-1 |
| P40-02 | Splicing: a `@[compiletime]` loop over `meta fields` unrolled into code | design §8.3; newui P36 |
| P40-03 | The `compiler` object makes messages | design §8.1 |
| P40-04 | At run time, what a `.newui` loader needs: `set:of:fromValue:`, the user's own attributes, the convention for collection properties | newui P36 |
| P40-05 | Derived `printOn:`, `=` and `hash` | core "Phase 37 and later" |
| P40-06 | `@[observable]` on fields | newui P40 |
| P40-07 | Selectors as values, with a cheap `respondsTo:`. Today it takes text and looks the selector up by it | newui P39 |
| P40-08 | Decide the default reflection level: metadata is about 1 MB of a 7.6 MB program at `introspect` | R31 §2 |

### Phase 41 — `core.console`, `core.time`, `core.machine`, `core.tasks`
| ID | Task | Source |
|---|---|---|
| P41-01 | `Console` as a bob class, with `Console out` and `error` as streams | core P34-01; streams §7 step 3 |
| P41-02 | `Duration` and `Clock` | core P34-02 |
| P41-03 | `Cpu` and ports in `core.machine.x64` | core P34-03 |
| P41-04 | `Task`, `TaskPool`, `Semaphore`, locks and atomics. The analyses stay in the compiler | core P34-04 |
| P41-05 | Timers: `Timer after:do:`, `every:do:`, `cancel`, on the executor that made them (executors are built, P30-01) | core P34-05 |
| P41-06 | **Cycles, part 3 (R31 §2a): the rule for stored blocks,** now **[Proposed]** in semantics.md ("Stored blocks and their targets"). Decide its wording and which existing APIs change; timers are the first to follow it, so before P41-05 | R31 §2a; L8 |

### Phase 42 — literal and constant hooks
| ID | Task | Source |
|---|---|---|
| P42-01 | `fromIntegerLiteral:` and `fromUnsignedLiteral:`; `sema.invalidHook` | core P35-01 |
| P42-02 | `fromStringLiteral:` (`Guid`, `IPv4`) | core P35-02 |
| P42-03 | `checkConstant` | core P35-03 |

### Phase 43 — libraries: `io`, `test`, `json5`
| ID | Task | Source |
|---|---|---|
| P43-01 | `lib/io`: `File`, directories and paths as an ordinary library; `import io;` with a fix-it | core P36-01 |
| P43-02 | `@[runtimeOnly]` and `sema.runtimeOnly`. Check against P35-02, which denies `File` to compile-time code first | core P36-02 |
| P43-03 | `FileWriter`, `FileReader` and the `close` lint | core P36-03; streams §7 |
| P43-04 | `lib/test`: suites, fixtures, `expect:`, a runner with filtering | newui P34 |
| P43-05 | **Cycles, part 4 (R31 §2a): a leak check for each test,** printing the cycles by name (P34-05) | R31 §2a; newui P34 |
| P43-06 | `lib/json5`: a reader and a writer | newui P35 |

### Phase 44 — the remaining language decisions
One at a time, each `[Decided]` in `design.md` before code.

| ID | Task | Source |
|---|---|---|
| P44-01 | Exclusivity for `@[mutating]`: a block passed to a mutating send can't assign or change the receiver's variable | RV step 5.2; L2 |
| P44-02 | For freestanding: allocation that can fail, and a stack bound. For every profile: release that doesn't recurse. A chain of 1,000,000 links still ends the program with a stack overflow (tried 2026-12-29) | RV step 5.3; L7 |
| P44-03 | The rule for what's a word and what's an attribute; whether `T?` on a blank that's already optional stays | RV step 5.5; L5, L3 |
| P44-04 | Contract conditions without side effects. Partly built: `sema.contractChanges` refuses an assignment, a setter and a mutating send in the condition itself. A send whose message assigns a field is still accepted | RV step 5.6; L9 |

### Phase 45 — one specification
| ID | Task | Source |
|---|---|---|
| P45-01 | `semantics.md` is the only normative text, arranged by topic and not by phase, with every `sema.*` code in it once | RV step 6 |
| P45-02 | `design.md` as the log of decisions; what was replaced goes to an archive | RV step 6 |
| P45-03 | Each rule names the test that pins it | RV step 6 |
| P45-04 | The tracker as a text file, so branches can merge it. It could go first: merging `linux-port` meant putting the `.xlsx` together by script | RV step 6; I7 |

### Phases 46 to 49 — with and after the newui port
| ID | Task | Source |
|---|---|---|
| P46-01 | COM server classes: `@[com: IDropTarget] class …`, with the vtable, `QueryInterface` and the counting made by the compiler. Before the port's NB-9 | newui P37 |
| P47-01 | Destructible value records, only if NB-3 shows class wrappers cost too much | newui P38 |
| P48-01 | A small typed representation between the analyzer and LLVM, with retain, release, borrow, scope exit and failure edges; counting and cleanup move there first. After the port's first milestone | RV step 7; I1 |
| P48-02 | A verifier: every path balances its counts, in debug builds of `bobc` | RV step 7; I1 |
| P48-03 | The analyzer stops writing into the syntax tree | RV step 7; I3 |
| P48-04 | `Analyzer` split along the passes this makes | RV step 7; I2 |
| P49-01 | `--harden`: Control Flow Guard, shadow stacks, stack cookies in `unsafe` messages | RV step 8; S5 |
| P49-02 | The compile-time evaluator in a child process. It also ends the `TerminateThread` that a timeout uses on Windows, which can leave `bobc`'s heap locked or damaged; on Linux and macOS the thread goes on running, and nothing else is evaluated after it | RV step 8; S1 (part 3); SEC #6, low |

### Linux port (LX) — hosted Linux x86-64
From `bob-proposal-linux-port.md` (**LP §n**), which replaces the sketch in `porting.md` §3.3. Hosted programs link libc only as the way into the OS (LD1, decided by the user 2026-12-28); freestanding and UEFI don't change. Steps 0–4 go in order, each one starting only when the one before meets its "Done when"; 5, 6 and 7 come after a report, 5 first. Every step ends with both Windows suites passing, debug and release.

**On main:** steps 0 to 3, LX-01 to LX-11, merged from the branch `linux-port`: steps 0 to 2 on 2026-12-29 (`8b2505e`), step 3 on 2026-12-30 (`19f5782`). Step 6, LX-18 to LX-20, came from the branch `linux-debug` on 2026-12-31 (`ced970b`). Step 4, LX-12 to LX-14 and LX-23, is done (2027-01-01). R31 §3 puts steps 1 to 7 after phase 34; the port has gone ahead of that.

| Step | ID | Task |
|---|---|---|
| 0 (S) ✅ | LX-01 | **Done 2026-12-28.** Replace the MSVC-only pieces in `locks.cpp`, `objects.cpp`, `atomics.h`, `crtSupport.cpp` and `pageHeap.cpp` with small wrappers that have a clang version |
| 0 ✅ | LX-02 | **Done 2026-12-28** (`src/runtime/linux`; the checks are in `tools/check.py`). Linux checks, plus compiling the runtime core with clang. **Done when:** all 13 core files, `crtSupport.cpp` and `pageHeap.cpp` compile for Linux in the checks, and the Windows suites still pass |
| 1 (M) ✅ | LX-03 | **Done 2026-12-29** (building.md "Linux"). `Target`, `--target=windows\|linux`, ELF objects and archives, `ld.lld` (LP §3.4). The built-in name `Target`'s Linux values and `sema.notOnTarget` are TG-06, done 2026-12-31: before it, `apartment:` wasn't refused for Linux |
| 1 ✅ | LX-04 | **Done 2026-12-29** (building.md "Linux", `src/runtime/platform/linux`). The libc stub (`libc.so.6`, version script), `_start`, entry, memory, console and trap exit; threads answer "none" for now (LP §3.1, §3.2). 160 of the 185 `run` programs already pass at `-O0` and `-O2`; the rest need the registry (6), files (1), threads (10), Linux versions (6) or records to C (2) |
| 1 ✅ | LX-05 | **Done 2026-12-29** (`platform/classRegistry.h`, `platform/linux/msgSend.S`). The class registry in ELF (`bobcls`, `__start_`/`__stop_`, weak and hidden), and `msgSend.S`. Classes nothing refers to stay in the registry, as on Windows, where the plan had them drop out (LP §3.3). 168 of the 187 `run` programs pass at `-O0` and `-O2`; the rest need files (1), threads (10), Linux versions (6) or records to C (2) |
| 1 ✅ | LX-06 | **Done 2026-12-29** (`tests/runProgramTests.cpp`, building.md "Linux"). A test runner that sends Linux programs through WSL; the runtime as its own CMake project built with clang, found with `--runtime-dir`. The programs that don't run yet are listed there with their task: 1 for LX-07 (which now passes), 10 for LX-08, 6 for LX-10, 2 for LX-12. **Done when:** the `run` programs without tasks, files or C functions pass at `-O0` and `-O2`, with the leak check and the same trap exit codes; freestanding and UEFI output unchanged. **Met, so step 1 is done**: 168 programs pass, and the reference images from step 0 differ only in their timestamps |
| 2 (S) ✅ | LX-07 | **Done 2026-12-29** (`platform/linux/linuxIo.cpp`, semantics.md "Console, File and Clock"). Files, console input, clocks, `dlopen`, with every `IoError` mapped, and tested but for `alreadyExists`, which no `FileMode` can give. `Library load:` itself is LX-22. `File readText:` and `readBytes:` of a `/proc` file were empty, as its size says 0; fixed 2026-12-30: a file of size 0 is read until it ends (`core/io.cpp`). **Done when:** the `io` programs pass. **Met** |
| 3 (M) ✅ | LX-08 | **Done 2026-12-29** (`platform/linux/linuxThreads.cpp`; semantics.md, "Thread options" and "Native handles"). Threads, sleeping on a word (`platformWaitWhile`, a futex; events and semaphores until the merge with P12-54), thread values, names, stack size, processors and priorities, and `nativeHandle` as LD4 has it. 179 of the 187 `run` programs pass at `-O0` and `-O2`; the rest need Linux versions (6) or records to C (2). Granted `high` and `realtime` priorities are untested, as they need rights the tests don't have; refused ones are tested |
| 3 ✅ | LX-09 | **Done 2026-12-29** (semantics.md, "Threads that C started"). A `pthread_key` destructor cleans up as each one ends (`platformThreadRoom`). Tested in the runtime's tests with C's own threads: the values and heaps of ended ones, one that's still there at the end, a leak and a trap on one, and C destructors that call bob before and after bob's own. Fixed with it: such a destructor on a thread that bob started used state that had gone. Windows had the same bug, in a C library's fiber-local storage callback, and lost the values of callbacks that ran after bob's own; both fixed the same day (`win64Threads.cpp`, `win64Start.cpp`, `threadEndCallbacks.bob`). The `run` programs for this are LX-10 |
| 3 ✅ | LX-10 | **Done 2026-12-29** (`tests/programs/runLinux`, which the runner takes in place of the program of the same name). Linux versions of the seven Windows-only `run` programs, and of `threadEndCallbacks`. The stub got `dlsym`, through which they reach the rest of libc. 187 of the 188 programs run on Linux; `payloadEnumsManaged` waits for LX-12, and so do `externC`'s records by value, `bool` and small integers, which its Linux version leaves out |
| 3 ✅ | LX-11 | **Done 2026-12-29** (`tests/threadSanitizer.sh`, building.md "Linux"). The runtime's task and cross-thread tests under ThreadSanitizer, with the generated code checked too: 75 programs, 100 times each, no reports, also after the merge with P12-54. Fixed with it: what threads share without a lock was read as plain `volatile`, which clang doesn't order between threads (now `load`, `store` and `peek` in `core/atomics.h`), and as a program ended it read other threads' newest thread-local and a pool's worker count without a lock. **Done when:** tasks, pools, executors, shareable classes and thread-locals pass 100 runs in a row, with no reports |
| 4 (M–L) ✅ | LX-12 | **Done 2026-12-31** (`cPassingSystemV`, semantics.md "ABI"). Records GCC and clang pass differently are refused. Tried with a copy of `cSignatureTests`: 40,000 signatures agree, 10,000 each with GCC and clang, without AVX and with it. LX-14 keeps that test. System V record classification, register counting, extension of 8- and 16-bit integers, `byval` (LP §3.5). Then add what `runLinux/externC.bob` leaves out, and take `payloadEnumsManaged` off `notOnLinuxYet` |
| 4 ✅ | LX-13 | **Done 2027-01-01** (`checkCTypes`, semantics.md "ABI"). Refuse records with bit-fields in a Linux C signature, by value or through a pointer. They were refused already, as unfinished; now for good, with one message for Linux and macOS that names the record with the bit-fields |
| 4 ✅ | LX-14 | **Done 2027-01-01** (`tests/cSignatureTests.cpp`, building.md "C signatures"). A generated test of random record shapes and signatures, bob and C, both directions, with GCC and clang, without AVX and with it. **Done when:** 10,000 generated signatures agree. **Met:** 10,000 with each of the four. It found one more kind of record that GCC and clang pass differently, now refused: with AVX, one of a 32-byte vector in a variadic function |
| 4 (S) ✅ | LX-23 | **Done 2027-01-01** (`resolveLinks` in `driver/driver.cpp`, `buildElfArguments` in `driver/linker.cpp`; semantics.md "Import libraries"). `@[links:]` on Linux, by LD6's one rule: `libx.so`, then `libx.a`, in the same folders and order as on Windows and macOS, and last the system's own library folders if `bobc` runs on Linux, which is untested until LX-15. Like macOS, only a program looks. A program records a library's run-time name, never a folder of the machine that built it, and looks beside itself too. **Done when:** a program links a C library named in its own `@[links:]` and one named by an imported module, built on Windows from a given folder; a missing library's error lists where it looked. **Met** (`tests/linuxLinkTests.cpp`), so step 4 is done |
| 5 (M) | LX-15 | `bobc` built on Linux with GCC or clang against LLVM's Linux packages; case-sensitive paths |
| 5 | LX-16 | `hostedRuntime` for Linux: traps return with `setjmp`/`longjmp`, a timeout reports and ends `bobc` |
| 5 | LX-17 | `bobTests` natively on Linux, in `tools/check.py`. **Done when:** both suites pass on Linux, Windows-only tests listed |
| 6 (S, M) ✅ | LX-18 | **Done 2026-12-30** (`codegen/debugInfo.h`, debugging.md "On Linux and macOS"). On main since 2026-12-31, as one path with MX-10's; only the linkage name differs between the two systems. DWARF: line numbers, names and variables. Most is shared with CodeView; `DebugInfo::isDwarf` is asked for the rest: hidden lines (0, not `0xFEEFEE`), variables behind an address, bob's names for basic types, no Natvis. Windows output is what it was. gdb and lldb run the same scripted sessions in WSL (`tests/linuxDebugTests.cpp`) |
| 6 ✅ | LX-19 | **Done 2026-12-30** (`src/shared/bobDebug.py`, debugging.md "On Linux and macOS"). One Python script for both debuggers, on macOS too since the merge with MX-10, shows strings, containers, optionals, enums with payloads and blocks as the Natvis does, and an object as its own class. gdb reads it from the program (`.debug_gdb_scripts`), lldb from the file beside `libbobrt.a`. The sessions are in `tests/linuxDebugTests.cpp` |
| 6 ✅ | LX-20 | **Tried 2026-12-30**, nothing built (debugging.md, "Freestanding programs under QEMU"). gdb debugs a UEFI program and the boot test's kernel under QEMU at `-O0`: lines, stepping, strings, arrays and objects. It would take an option that writes DWARF in place of the PDB, and a gdb script that finds the image and reads its `.pdata`. **Step 6's "Done when" holds** for Linux programs: scripted gdb and lldb sessions stop on a bob line and show a string, an array and an object |
| 7 (M–L) | LX-21 | bob libraries as `.so`: version-script exports, hidden by default, `-Bsymbolic`, `libbobrt.so` found through `$ORIGIN` |
| 7 | LX-22 | `Library load:` through `dlopen`, loading everything at once. A bare name follows the same rule as on Windows and macOS (P33-07; semantics.md, "Where a DLL is looked for"): beside the program, then in the system's folders, and not in `LD_LIBRARY_PATH`. `dlopen` alone doesn't look beside the program. **Done when:** the bob DLL tests pass as `.so` tests, `--compare-interface` included |

### macOS port (MX) — hosted macOS on arm64
From `bob-proposal-macos-port.md`, which has the tasks MX-01 to MX-11, their "Done when" and the decisions MD1 to MD6.

- **Done 2026-12-30:** MX-01 (arm64 versions of the x86 instructions in the shared runtime) and MX-02 (`src/runtime/platform/macos`; building.md "macOS"). The runtime's 22 checks pass in debug and release, and its thread checks 100 times each.
- **Done 2026-12-30:** MX-03 to MX-05: `bobc` builds and runs on macOS, `--target=macos`, and compile-time code there. 194 of the 205 `run` programs pass; the proposal's §5 says why the others can't yet.
- **Done 2026-12-30:** MX-06, `bobTests` on macOS: 1025 pass in debug and release, and 35 are skipped, each with its reason. 202 of the 205 `run` programs run, the other three are listed (the proposal's §6).
- **Done 2026-12-30:** MX-07 and MX-08, C calls by Apple's arm64 rules, `@[links:]`, and the generated test: 40,000 signatures agree with clang. 203 of the 205 `run` programs run (the proposal's §7).
- **Done 2026-12-30:** MX-09, ThreadSanitizer (78 programs, 100 times each, no reports) and a macOS part in `tools/check.py` (the proposal's §8).
- **Fixed 2026-12-30, on every system:** a union copied by value could lose bytes (the proposal's §7). Found on macOS; the code for unions changes on Windows and Linux too.
- **Done 2026-12-30:** MX-10, `-g` with DWARF and a display script for `lldb` (the proposal's §9). Merged 2026-12-31 with LX-18 and LX-19 into one DWARF path and one script (`src/shared/bobDebug.py`). All of `tests/lldbTests.cpp` passes with them (2027-01-01).
- **Done 2026-12-30:** MX-11, bob libraries as `.dylib`, C libraries, and `Library load:` (the proposal's §10). For LX-21 and LX-22 the tests are there already; the Linux side needs its own start of an image and link options.
- **On main since 2026-12-31,** merged from the branch `mac-port` (`0f693b4`). The merge added the seed of the hashes (P33-04), `platform/macos/macosHashSeed.cpp`. Built and tested on a Mac 2027-01-01 (branch `mac-catchup`): all of `tools/check.py` passes. P33-07 is done on macOS too (2027-01-01).

### Targets and build options (TG)
From `bob-proposal-target-and-build-options.md`. All its decisions are made: TD2 to TD6 on 2026-12-31 (`design.md` §13).

| ID | Task | When |
|---|---|---|
| TG-01 ✅ | `Target` with its enums, for Windows, Linux, macOS and the three profiles. **Done 2026-12-31** (semantics.md "`Target`"; `analyzerTarget.cpp`, `shared/targetFeatures.h`). The macOS answers for processor features are confirmed by an LLVM that makes arm64 code (2027-01-01) | Any time |
| TG-02 ✅ | Conditions decided when compiling, dropping the unused side, and one function for "not on this target". **Done 2026-12-31** (semantics.md "Conditions decided when compiling"; `analyzerDecided.cpp`). The editor doesn't grey an unused side out yet | Any time |
| TG-03 | The real processor features recorded in `built:` for `--cpu=native`, which writes only `cpu=native` today | Any time |
| TG-04 ✅ | Platform folders, `.bobi` files included. **Done 2026-12-31** (semantics.md "Platform folders"; `moduleSearch.cpp`) | Before LX step 4 |
| TG-05 | `buildOption`, `--option=`, `--list-options` | With TG-01 to TG-04 |
| TG-06 ✅ | `sema.notOnTarget` for Windows-only features on the other systems. **Done 2026-12-31** for Linux and macOS: `ThreadOptions apartment:` is the only one (semantics.md "Thread options"). `Target`'s Linux and macOS values came with TG-01. It was planned with LX-03, which is built without it | After TG-01 and TG-02 |
| TG-07 ✅ | `--check-targets=`, comparing the versions of each platform module by the rule of TD6, and run by `tools/check.py`. **Done 2026-12-31** (semantics.md "Checking for several systems"; `versionCompare.cpp`, `driver/targetCheck.cpp`). With it, a crash fixed: compile-time code that made an object of a module's class when compiling for another system | After TG-06 |
| TG-08 | `.def` files for Linux and macOS, so a binding carries its own list of symbols and builds for any system on any machine, without that system's development packages. Today `bobc` makes an import library from `x.def` on Windows only. It would make a small stand-in `.so` or `.tbd` from it, as the ones for libc and libSystem. To design first: where the file gives the library's run-time name (`libwayland-client.so.0`), and symbol versions on Linux. Not tried yet | After LX-23 |

### Debugging (DBG)
Steps 2 to 8 of `bob-proposal-debugging.md` §7, as DBG-2 to DBG-8. Step 1 is built (P12-38, P12-40).

| ID | Task | When |
|---|---|---|
| DBG-2 | `.bobmeta` in the program, the `.bobdb` file beside it, and a reader in codetools' `cppdebug` | Any time |
| DBG-3 | Error return traces shown in the debugger. The runtime records them already (`Console writeTrace`) | With or after DBG-2 |
| DBG-4 | A failed `check` shows the value of each part; the flight recorder (`@[trace]`) | Any time |
| DBG-5 | Heap queries, leaks and cycles in the debugger | After DBG-2 and phase 34 |
| DBG-6 | The task table and finding deadlocks | After DBG-2 and phase 41 |
| DBG-7 | bob expressions in the debugger | After P44-04's work on effects |
| DBG-8 | DWARF and the module table for QEMU | LX-20 tried it and says what it takes |

### Compiler speed (CS)
From R31 §3 C. LLVM takes 70% of an `-O0` compile and 97% of an `-O2` one, so the gains are in what bob gives it.

| ID | Task | Size, when |
|---|---|---|
| CS-01 ✅ | IR instructions for each bob line against clang's, by kind; a script in `tools/bench`, its table in `benchmarks.md`. **Done 2026-12-30**: `irBench.py`; 8.85 a line against 4.94 at `-O0` (1.79x), of which up to a quarter could go, leaving 1.32x ([IR for each line](benchmarks.md#ir-for-each-line)) | S, any time |
| CS-02 ✅ | `verifyModule` only in debug builds of `bobc`, with `--verify-ir`, for `.ll` inputs and in everything `bobTests` compiles, so `tools/check.py` always has it. **Done 2026-12-29**: 181 ms less for 100,000 lines at `-O0` (3.9%) | S, any time |
| CS-03 ✅ | A fairer benchmark: C++ with a file for each class and the headers real code includes, also precompiled; more generics on both sides. **Done 2027-01-02**: `compileBench.py --only=files` ([The files of real projects](benchmarks.md#the-files-of-real-projects)). bob is ahead on full builds; precompiled C++ is ahead after one changed interface when each class has a module of its own, which CS-07 is for | S, any time |
| CS-04 | Less IR at `-O0`, guided by CS-01. P12-59 did part of it: traps sit at the end of their function and checks that can't fail are gone (code −15%) | M, after CS-01 |
| CS-05 | Several threads for one unit: N LLVM modules, optimized and compiled at once, with the same output whatever N is. `--jobs=` already means modules at once with `--make`, so decide how the two share the processors | M, after CS-02 |
| CS-06 | A shorter pipeline for everyday builds, full `-O2` for release. `--make` has no `--release` yet | S–M, after CS-02 |
| CS-07 | **Building; the design was decided 2027-01-02** (design.md §11.5b). A change compiles only what depends on it. Today `--make` compiles every module that reaches a changed interface, also through other imports: 42 of 155 modules in the benchmark's 10,000 lines, where C++ compiles 17 files, and 616 of 1,524 in 100,000, where C++ compiles 118. `bobc` gives the analyzer only the parts of other interfaces that the module can use, and records them; `--make` compiles a module again when that selection changes. In this order: the selection (**built 2027-01-02**, not used by the compiler yet); the analyzer with markers for what was left out; the record and the new rule; class identities, the random test and the benchmark. It also fixes a bug: when a generic block only moves to other lines, importers aren't compiled again and their failure reports give the old line. **Done when:** random changes to random programs give the same bytes as a clean build, and every test program the same code as with everything loaded, both in `tools/check.py`; the two counts above are at most C++'s; a module whose record doesn't fit is an error when linking | L, after CS-03 |

Each core phase measures its cost with `tools/bench/compileBench.py`. When the core takes more than about 10 ms for a unit, the core's cache (P29-02) is built before the next core phase. It takes about 2 ms now.

### Tooling: `bobc --serve` (unscheduled)
The editor server and JSON diagnostics were built for the codetools++ IDE, outside the phases, and are tracked under phase 12. What's left is unscheduled: it has no place in the order of phases 21–30 until the user slots it.

**Built** (`serve.md`):
- P12-28: `bobc --serve` with diagnostics while typing, outline, definition and hover.
- P12-29: definitions that point into a module's source, open modules' unsaved text used by the documents that import them, `complete`, and `bobc --diagnostics=json` for batch compiles.
- P12-30: the `classes` request for a class view.
- P12-41, P12-42: `references`, `prepareRename` and `rename` (`tooling.md`).
- P12-43: `bobc --make` rebuilds what another `bobc` built, and keeps bob DLLs DLLs (`building.md`, "Make mode").
- P12-44: `sema.otherCompiler` warns about an imported module that another `bobc` built.
- P12-38: debug information, `bobc -g` (`debugging.md`).
- P12-40: Natvis for bob's types, embedded in the PDB. `.bobmeta` and the `.bobdb` sidecar (`bob-proposal-debugging.md`) are open (DBG-2). DWARF is built for Linux and macOS programs (LX-18, LX-19, MX-10), not for freestanding ones (DBG-8).

**Open in the server** (P12-28, P12-29, `serve.md` "Not yet"):
- Dispatch and effects views; refactorings other than rename (change signature, extract, move).
- Built-in types' selectors in `complete`.
- Incremental analysis: each change analyzes the whole unit again.
- Diagnostics from compile-time evaluation, which the server doesn't run.
- Cancelling an analysis: one that has started runs to its end. Only a `change` still waiting in the queue is replaced by a newer one.

**Open in `bobc`** (`bob-bobc-changes-for-ide.md`, which says how far each one is):
- an imports query (`--deps`);
- interface search order without `--make`;
- a query for stale importers;
- codes on the driver's own errors.

## 3. Decisions needed

| # | Question | Blocks | Starting recommendation |
|---|---|---|---|
| D1 | Tuple literal (an array literal `[1, "a"]` already uses brackets), destructuring, element access | P17 | **Decided 2026-12-11** (user): brackets shaped like the type; named literals always a tuple, unnamed only where a tuple is expected (the context rule); destructuring `[x, y] := …` (also in `for`, `_` skips, labels checked in order); `.name` access, no `.0` for now; structural types, named → unnamed converts. Details in `design.md` §3.6 |
| D2 | How a block type says it's noalloc (`@[noalloc] { int32 -> bool }`?) | P16-04 | **Decided 2026-12-11** (user): block parameters of `@[noalloc]` messages are pass-through (Swift `rethrows` style); stored blocks need `@[noalloc]` on the block type, named or inline; noalloc → plain converts, not the reverse. Details in `proposals.md` §1.9 |
| D3 | `defer` + an error-only form, or `ensure:` | P18-04 | **Decided 2026-12-11** (user): `defer { … }` on every exit of its scope and `defer ifFailed { … }` (optional `[e]`) only on a failure exit, in reverse, before ARC releases locals; the body can't leave; scope-level, not message-level; no `ensure:`. Details in `design.md` §5.6 item 4, decision 6 |
| D4 | Lexical `return`: (a) always the nearest block, or (b) a separate mark to leave the message | P19-01 | **Decided 2026-12-12** (user): every block is a function, inlined or not; `return` in a block literal leaves the block, in a statement body (`if`, `for`, `case`, `error`, `defer`) the message; a block answers a value only through `return` (no last-expression rule). Failures: the `error` section is a catch (`return x` swallows, `fail e` passes it on); one call's own exit is `ifFailed: { [e] return nil; }` then `if v = nil { return … }`; a guard statement is left to D8/D10. **2026-12-17** (user): `return` in a block of a statement-level `ifTrue:`/`ifFalse:`/`ifNil:`/`ifNotNil:` is an error with a fix-it to `if` (option B; not a warning); `break`/`continue` in `to:do:`/`timesRepeat:`/`do:` blocks an error with a fix-it to `for`; dropping the statement forms (option C) decided with D17. **2026-12-17** (user, `design.md` §3.5a): braces are message body / block / statement body / expression arm; `ifFailed { }` obeys that (one expression = the value; statements must leave, `return` leaves the message); a block whose only statement has no effect is an error. Details in `design.md` §5.5 |
| D16 | What a send with no declared result answers | P19-07 | **Decided 2026-12-12** (user): its receiver, for messages and blocks alike (one rule; the type comes from the call site); C, interrupt, deferred, `init`, `destroy` still answer nothing. Details in `design.md` §3.6 |
| D5 | `unsafe` as a keyword; blocks inheriting the region | P19-02 | **Decided 2026-12-12** (user): `unsafe` is a contextual keyword (before `{`, `(` or `msg`) replacing `@[unsafe]`, whose old spelling is a migration error with a fix-it; inheritance was already built (phase 9), and the examples' redundant wrappers go. Details in `design.md` §6.4 item 6 |
| D6 | Unit-level `msg` and `main:` | P19-03 | **Decided 2026-12-12** (user): a `msg` at unit level is the unit's own (class-side) message, replacing `extends <unit>` and the compulsory `@[static]` (migration errors with fix-its); `self` stays required; `main` keeps its declared `-> int32` (no optional result). Details in `design.md` §3.6 |
| D7 | Parenthesised parameter bindings; one bracket rule for types | P19-05 | **Decided 2026-12-12** (user): every declaration part is `label: (name: Type)` or `label: (Type)` (name = label); outside the parentheses is the selector; brackets only group a type message inside another type (as an argument or before `?`). Built 2026-12-12 (`parse.oldParameter`, `parse.typeBrackets`). Details in `design.md` §3.6 |
| D8 | Async mark at the call site; failure handler spelling | P19-06 | **D8.1 decided 2026-12-12** (user): an `@[async]` send is written `async x foo` (prefix; missing it, or putting it on a plain send, is an error with a fix-it); not colouring, because nothing is required of the enclosing message and waiting is never marked. Details in `design.md` §10.4 decision 2. **D8.2 decided 2026-12-12, provisional** (user): the handler is `ifFailed { [e] … }`, no colon, a clause on the send like `defer ifFailed`; colon = message part, bare word before `{` = language form; revisit after use in practice. Details in `design.md` §5.6 item 4. **D8.3 decided 2026-12-12** (user): keep `import` and `use`; state the rule ("`import` brings a module in; `use` only shortens names") in §11.5a, the book and grammar.md, with two diagnostics pointing the other way; not `open` (clashes with D15). Details in `design.md` §11.5a. Built 2026-12-12 (`sema.asyncUnmarked`, `sema.asyncMark`, `parse.oldFailureHandler`, the import/use hints). |
| D17 | `case` as an expression under D4: how an arm gives the expression its value, when `return` in a statement body leaves the message | P19-04 | **Confirmed 2026-12-24** (user), after a trial; built. **Trial 2026-12-17** (user, option B): `if` and `case` are expressions where a value is expected, each arm exactly one expression (Swift 5.9); `else` or full coverage required; consequence: the `ifTrue:` family goes (fix-its to `if`), `ifNil:`/`ifNotNil:`/`ifNil: default` stay. **2026-12-20** (user): an `if`/`case` expression stands anywhere, parenthesised as an operand; `isFalse` replaces `not` (postfix predicate reads better than `done not`; no `isTrue`), migrated in 04c. **Built 2026-12-20:** P19-04a `if` expressions, 04b `case` expressions, 04c the `ifTrue:` family and `not` removed (migration errors with fix-its, repository converted). Open: single-expression `ifFailed { }`. Details in `design.md` §3.5 |
| D18 | What a block is and what it understands | P19-08 | **Confirmed 2026-12-24** (user), after a trial; built. **Trial 2026-12-17** (user, provisional until used): a block is an `ExecutableBlock`, a compile-time object promoted only as far as needed; parameters / context / result; `run`, `run:` (tuple for several) replace `value…`; labelled shorthand `area width: 3 height: 4`; the context is the inferred capture tuple, extendable at creation; `self` is the owner (keeps its name, C++ `[this]`); no stored result, flag or `caller`; `meta` queries; named `ExecutableBlock` to leave room for other kinds of block. **2026-12-20** (user): C function pointers also run with `run`/`run:`; `context:` kept as the spelling; `ExecutableBlock` only in diagnostics and `meta`, not spellable in source; labelled block types are written without brackets, `{ width: int32, height: int32 -> int32 }` (brackets stay a tuple). Built 2026-12-20: 08a `run`, 08b labels and shorthand, 08c `context:` entries, 08d `meta` queries and Python `Block`. Open: extending, failing blocks, `messageFor:`. Details in `design.md` §5.5 |
| D19 | Leaving a loop over your own collection | P19-09 | **Confirmed 2026-12-24** (user), after a trial; built. **Trial 2026-12-17** (user): `for … in` accepts a class whose `do:` block answers `bool` (Go 1.23 style); `break` answers `false`, `return` stores the value and answers `false`; running the block after `false` or after the loop traps. Pull-style `iterator`/`next` later. Details in `design.md` §5.5 |
| D9 | Payload enum errors: one-type rule per family, `fail Enum member: x` parentheses | P20-01 | **Built 2026-12-21** (P20-01a payload enums as error types, P20-01b several types in an `error` section). **Part decided 2026-12-17** (user, reversing "no unions for errors"): the `error` section receives every type the body fails with and `case`s on it (narrowing, completeness); the message itself still fails with one type; then reconsider `fail` inside `ifFailed { }`. **2026-12-21** (phase 20 plan approved): the enum is the failure type, never a member; no parentheses (`fail LoadError status: n;`); `fail` stays allowed inside `ifFailed { }`, because the section sees neither the body's locals nor which send failed; type arms only in `error` sections for now. Details in `design.md` §5.6 item 4, decision 3 |
| D10 | Pass-through sugar: `try`-style prefix or an attribute | P20-03 | **Decided 2026-12-21** (phase 20 plan approved): neither; a bare `fail;` in an `error` section passes on the current failure (`error { fail; }`). Built 2026-12-21 |
| D11 | Owned COM shape (`ComRef of: T` or a class per interface); bobimport naming | P21 | **Decided 2026-12-24** (user, with the phase 21 plan): a class per interface; lower-camel first word (P21-04). Methods that only return an `HRESULT` fail when it's negative and otherwise answer it. COM objects trap when used or released on another thread, unless the manifest says `anyThread` |
| D12 | Read-only fields (`readable { }` or `@[readonly]`); keep or drop `@[final]` | P27 | **Decided 2026-12-27** (user, with the phase 27 plan): a `readable { }` section, whose fields a constructor can set; `@[final]` is dropped; an abstract message is one without a body, and defining it takes no `@[override]` |
| D13 | Threads' open questions (TH §12) | P26, P30 | **Decided for P26 (2026-12-27):** `@[threadLocal]` is the last step; bad options and threads that can't be created trap; no changes to a running task's options; no `Threads` capability; no NUMA, processors past 63, pools of dedicated threads or task-local values. The rest waits for P30 |
| D14 | `@[override]` spelling (attribute or keyword) | P24-02 | **Decided 2026-12-26:** the attribute, `@[override] msg` |
| D15 | `@[open]`: its shape (per class and per message), the DLL versioning rule, which composition helpers to build | P28 | **Decided 2026-12-27** (user, with the phase 28 plan): as in Swift, per class and per message; a subclass elsewhere may use private members on `self`; in an open class, abstract messages and overrides of open messages are open; open messages are assumed to keep their arguments; no composition helpers now (P28-04); no overriding a public field's accessor from another module, and no changing an open class's layout without rebuilding its users |
| LD1 | libc for hosted Linux? | LX | **Decided 2026-12-28** (user): yes, only as the way into the OS; bob keeps its own allocator, strings, containers, formatting and `memcpy` |
| LD2 | Oldest glibc | LX-04 | **Decided 2026-12-28** (user): 2.34 (threads and `dlopen` inside `libc.so.6`, one stub); a 2.34 container in `tools/check.py` |
| LD3 | One program for both systems | LX-12 | **Decided 2026-12-28** (user, revised): a module per system in `platform/windows/` and `platform/linux/`; for a few lines an ordinary `if` or `case` on the built-in `Target`; no `#if`. `Target`, the folder search and build options come from main (`bob-proposal-target-and-build-options.md`, TG-01 to TG-05), not this branch |
| LD4 | Windows-only features on Linux | LX-08 | **Decided 2026-12-28** (user, revised): a Windows-only feature such as `apartment:` is `sema.notOnTarget` on Linux, later only in code the target keeps, with every "not on this target" error sent through one function (TG-02, TG-06); `nativeHandle` answers the `pthread_t`, joined only once no task or `NativeThread` holds it; any priority the system refuses traps (design.md §11.7) |
| LD5 | Imported compile-time messages when cross-compiling | LX-03 | **Decided 2026-12-28** (user): importing is allowed; `compiletime.otherTarget` only where compile-time evaluation reaches the other system's code; `--make` building a host copy is later (§4) |
| LD6 | Finding C libraries | LX-23 | **Decided 2027-01-01** (user): one rule for every target, whatever machine `bobc` runs on. `links: "x"` is looked for in the source's folder (or the imported module's own), `--module-path=`, `--sdk-lib-path=`, then the target system's own libraries if this machine has them. Only the file name differs: `x.lib`, `libx.tbd`/`.dylib`/`.a`, `libx.so`/`.a`. `.def` files for Linux and macOS are TG-08 |

**From phase 31 on**, open but for those marked decided:

| Phase | Decisions | Written up in |
|---|---|---|
| 31 | The licence: **decided 2026-12-29**, MIT | — |
| 33 | **Decided 2026-12-30** (user), all three: `sema.unusedLocal` is a warning, with `_ := …` to let a value go; the hash seed may change the order of iteration; what counts as "kept by `self`" for the block warning | `design.md` §13, "Phase 33 decisions"; RV §5, L8 |
| 35 | What compile-time code may still do by default; `sema.staleModule` for both meanings, or a new code | RV S1, S2 |
| 36 | The value protocol, as one decision | RV L6 |
| 37–43 | C3, C5, C6, C9–C13, S1–S5, N1–N4. C2 (generics for containers) is answered by phase 39's sort, which uses them | `bob-plan-core-layers.md` §2 |
| 40 | NB-8-1, dynamic values or splicing; the default reflection level | `bob-newui-port-plan.md`; design §8.1 |
| 41 | The rule for stored blocks: its wording, and which existing APIs change | R31 §2a; semantics.md |
| 44 | L2, L7, L5 with L3, L9 | RV §2 |
| CS | What `--jobs=` means with threads in one unit; the everyday pipeline | R31 §3 C |

The Linux port's decisions, LD1 to LD6, are in the table above, all decided.

## 4. Not scheduled (backlog)
- **A back end of bob's own for `-O0`** (R31 §3 C, "Parked"), as Zig, Go and Jai have. It would translate from phase 48's representation and might make `-O0` 5 to 10 times faster, but it's a large project. Look again after phase 48, if CS-04 and CS-05 aren't enough.
- From the core plan's "Phase 37 and later": runtime functions rewritten in bob where a benchmark allows, control forms with bob bodies (needs `@[noescape]`), the analyzer taking range rules from the core.
- Kernel thread primitives (TH §9), as their own proposal.
- Task cancellation (design §10.4; ER §4.5).
- What generics leave out (`bob-proposal-generics.md` §6), and inheriting another module's generic class. Generic classes, records, enums and extensions are built (2026-12-28, tracker GN-01 to GN-19).
- A pull-style iterator (`iterator`/`next`), for example to walk two collections in step. The push style, `for … in` over a class's own `do:` answering `bool`, is built (P19-09).
- Nested patterns and guards in `case`.
- `super(Protocol)`, warnings for overrides reached during `init`, covariant results (PC 1.7, 1.8, 1.10). Interface diffing (1.11) is built (P28-03).
- PC Part 6: explanations (6.4) and reproducible builds (6.6 item 1) first; capabilities, proving no traps, record/replay, units of measure, signed modules later. Live editing isn't planned.
- Linux port, after LD5: `--make` also builds an imported module for the host, so compile-time code can use it when cross-compiling.
- Atomics as values and cells (SR §3); lossless integer widening where it's still missing (SR §2, check against P12-18 first).

## 5. Source coverage
Every recommendation in the four reviews has a home above, or is in §4. Exceptions, by decision:
- Compound assignment (`+=`, SR §2): **decided against** (PC 2.7); `incr`/`decr` in P23 replace it.
- Implicit dynamic sends: **rejected** (PC 3).

For phases 31–49, `bob-roadmap-31-onward.md` §4 shows where each item of the three merged plans went. Each of those plans also has a table of its old numbers and the new ones at its top.
