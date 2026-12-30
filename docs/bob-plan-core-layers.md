# bob: plan for the rest of the core (phases 31–37)

> **Renumbered 2026-12-29.** The phase numbers below are this plan's own. The roadmap's numbers are in
> `bob-roadmap-31-onward.md`: core 31 → **37**, 32 → **38**, 33 → **39**, 34 → **41**, 35 → **42**, 36 → **43**, and
> derived messages (37) → **40**. Task ids move the same way (P31-01 → P37-01, P33-05 → P39-05). P33-03's `=`/`hash`
> rule now comes from phase **36**, the value protocol.
>
> `docs/roadmap.md` has these phases and tasks now. The one exception to the rule above is P33-05: the sort was built
> under that number before the renumbering, so it kept it.
>
> | Here | Roadmap |
> |---|---|
> | Phase 31: P31-01 to P31-04 | Phase 37: P37-01 to P37-04 |
> | P31-05 | P37-05, built 2026-12-29 |
> | Phase 32: P32-01 to P32-06 | Phase 38: P38-01 to P38-06 |
> | Phase 33: P33-01 to P33-04 | Phase 39: P39-01 to P39-04; P33-03's rule for `=` and `hash` is P36-02 |
> | P33-05 | P33-05 and P33-06 (phase 39), built 2026-12-29 |
> | Phase 34: P34-01 to P34-05 | Phase 41: P41-01 to P41-05 |
> | Phase 35: P35-01 to P35-03 | Phase 42: P42-01 to P42-03 |
> | Phase 36: P36-01 to P36-03 | Phase 43: P43-01 to P43-03 |
> | Phase 37: derived messages | P40-05 |
> | Phase 37: the rest | The backlog (roadmap §4) |

Written 2026-12-29 against bob `main` at `579f1a5`. The roadmap's phases 1–30 are all done or decided, so this is the
next block of work. It turns `bob-proposal-compiletime-core.md` (§12's phases 31–35) and `bob-proposal-streams.md` (§7)
into phases, updated for what was built since they were written.

## 0. Where things stand

**Built (phase 29, 2026-12-27):** `src/core/scalar.bob`, compiled into `bobc` and `bob::tooling` and read before every
unit. Integers, reals, `bool`, `char`; `@[intrinsic:]` (core only); bodies in bob (`min:`, `max:`, `isFalse`), inlined at
`-O1`; constants fold and bodies run in the JIT; tools show the core (`bob:core/scalar.bob`). The consistency test
(`Core.TypesOfAKindDeclareTheSameMessages`) and the IR-identical gate exist. About 2 ms per unit; no cache (P29-02
dropped).

**Still in the compiler:** everything else a built-in type or core class can do.
- `src/semantic/builtinMessages.cpp` (515 lines): one table of messages for `Console`, `Clock`, `File`, `Library`, strings,
  arrays, dictionaries, sets, optionals, slices, vectors, blocks, `Task`, `TaskPool`, `Semaphore`, native handles and more.
- `SendKind`: **155 kinds**. Most are messages on built-in types, handled by special cases in the analyzer and codegen.
- The runtime (`bobrt`, C++) implements strings, containers, I/O and tasks, reached only from codegen special cases.

**What changed under the proposals:**
1. **Generics are built and merged** (2026-12-28). A generic block can already write `extends array of: T { … }`
   (semantics.md, "Extensions"). So the core's containers need **no** `Element`/`Key`/`Value` privilege (proposal §4
   item 4, decision C2): the core uses the same generic `extends` a user can. That removes the one privilege the core
   proposal was least comfortable with.
2. **Phase 30 is done** (executors, `@[runsOn:]`), so timers (proposal §5.9) no longer have to wait.
3. **The parsed core is shared** by every analysis in a process, but `bobc` compiles one unit per process. Each new layer
   adds to every compile. The cache dropped in P29-02 may be needed once text and containers are in (§2, N1).
4. **Phase 22's shared boot modules** (`pcBoot`'s one `Serial`) are ready to adopt `FixedStream` as soon as it exists.

## 1. How every phase works (the migration rules)

These come from phase 29, which worked:
- **One group of messages at a time.** Declare the group in the core, compile `tests/programs` before and after: the
  generated IR must be identical. Delete the analyzer's and codegen's special cases for that group **in the same change**
  that turns the core declarations on, so there are never two sources of truth.
- **Measure two numbers per phase:** `SendKind`'s count (155 now) and `builtinMessages.cpp`'s size (515 lines). Both
  should fall. Also the analyzer's line count.
- **Compile-time cost per phase:** time a hello-world and the Win32 bindings build before and after. The budget is in N1.
- **Tools come for free and are checked:** go-to-definition, hover, completion and semantic tokens on a moved message land
  in the core file. One tooling test per phase.
- **Errors stay on the user's side:** "string has no message 'foo'", with the core only as a note.
- **Each phase updates** semantics.md ("The core"), tooling.md if the API changes, the Book where it quotes the core, and
  the roadmap rows.

## 2. Decisions to settle first

From the core proposal (§13), the streams proposal (§8) and new ones. Recommendations are the proposals' own unless noted.

| ID | Question | Recommendation |
|---|---|---|
| C2 | Containers: `Element`/`Key`/`Value`, or compiler-declared? | **Neither: generic `extends array of: T`**, which exists now. No new privilege. |
| C3 | `@[runtime: "bobX"]` as a binding separate from `@[extern:]` | Yes: safe, typed, works at compile time |
| C5 | Hooks found by selector and shape, open to users | Yes |
| C6 | Literal hooks' parameter | `int64`, plus `fromUnsignedLiteral: (n: uint64)` |
| C9 | `File` at compile time | `@[runtimeOnly]`; reads only through `compiler readFile:` |
| C10 | The core-or-library rule (proposal §2.3) | Yes |
| C11 | `File` moves to `lib/io` with `import io;` and a fix-it | Yes (phase 36) |
| C12 | `Cpu` and ports in `core.machine.<arch>` | Yes |
| C13 | Timers as executor-bound objects | Yes, and now possible (phase 34) |
| S1 | Writes don't fail; the first failure is kept for `error`/`flush`/`close` | Yes |
| S2 | `WriteStream` / `ReadStream` | Yes |
| S3 | Interpolation as `write:`'s argument lowers to `printOn:` per piece | Yes |
| S4 | `IoError` moves to `core.streams` and gains `full` | Yes |
| S5 | Lint for a `FileWriter` that may not be closed | Yes, a warning |
| N1 | **Compile-time budget for the core.** | Each phase may add at most ~3 ms per unit; when the whole core passes ~10 ms per unit, build the cache (a serialized analyzed core, keyed by compiler hash, target and profile) before the next phase |
| N2 | **File layout.** One file per layer (`scalar.bob` today), or the proposal's directories? | Directories per layer (`src/core/text/string.bob` …), `scalar.bob` moved to `src/core/scalar/` in phase 31 |
| N3 | **Layers per profile.** | As the proposal's §2.1 table: `scalar`, `time`, `machine`, `streams`, `console` everywhere; `text`, `containers`, `tasks` only with a heap. A message from a layer the profile doesn't load is `sema.unknownMessage` with a note naming the layer |
| N4 | **Breaking changes now.** `File` moving to `lib/io` breaks every program using it, including newui's bob port if it has started | Do it in phase 36 with a fix-it, and migrate `tests/programs`, examples and any newui-bob code in the same change |

## 3. The phases

Numbered after the roadmap's 30. 31 is groundwork; 32–34 move the layers; 35 and 36 are the hooks and `io`; 37 collects
the optional rewrites. 35 doesn't depend on 32–34 and can move earlier.

### Phase 31: groundwork
| Task | What | Exit |
|---|---|---|
| P31-01 | Layers: `src/core/<layer>/` directories, loaded in dependency order by profile (N2, N3); `scalar.bob` moved to `src/core/scalar/` | Every test passes; a freestanding program sending a `core.text` message gets the layer note |
| P31-02 | `@[runtime: "bobX"]` (C3), core only: a typed, safe binding to a `bobrt` function, callable at compile time through the hosted runtime linked into `bobc` | A core message bound with it works at run time and in a `@[constant]` |
| P31-03 | `roles.bob`: the couplings between compiler and core in one file (`condition`, `stringLiteral`, `iteration`, `interpolation`, `failure`, `trap`); `core.missingRole` | The roles used so far are in it |
| P31-04 | Measurements in the repo: the two counts (§1), compile-time per unit with and without the core, a script that prints them | `docs/benchmarks.md` has the baseline |
| P31-05 | Generic extends inside the core: the core may use `generic [T] { extends array of: T { … } }` (it's already open to users, so check only that the core's loading order and the IR gate work with it) | One trivial container message moved through it, IR identical |

### Phase 32: `core.streams` and `core.text`
The streams proposal's steps 1–4, plus strings.
| Task | What | Exit |
|---|---|---|
| P32-01 | `core.streams`: `WriteStream` and `ReadStream` protocols, `IoError` moved with `full` (S4), `FixedStream` (allocation-free, `@[noalloc]`-checked) | A kernel test formats a number into a `FixedStream`; `pcBoot`'s `Serial` implements `WriteStream` |
| P32-02 | `printOn:` on every core type (numbers write digits straight to the stream); the `printOn:` hook found by selector (C5) | `p printOn: s` works for every scalar and for a user class that answers it |
| P32-03 | `core.text`: `extends string` with the string kinds, as `@[runtime:]` first; `StringStream`, `ByteBuffer`, `LineReader`; `printString` rewritten in bob on `printOn:` + `StringStream`; `bob.print.N` reached through `printOn:` | IR or benchmark identical for `printString` and interpolation; `string*` kinds gone from `SendKind` |
| P32-04 | Interpolation into `write:`/`writeLine:` lowers to `printOn:` per piece (S3): no allocation | `@[noalloc]` accepts `out writeLine: "irq \(v)"` on a `FixedStream` |
| P32-05 | String views (`bytes`, `codepoints`, `graphemes`) and the simple predicates rewritten in bob, where the IR or benchmark allows | Each rewrite passes the gate or stays `@[runtime:]` |
| P32-06 | A string from a range of bytes (`copyFrom:to:` or a byte-range view that converts), missing today: the 2026-12-29 `jsonParse` benchmark had to collect bytes in an array first | `jsonParse` uses it; no extra copy |

### Phase 33: `core.containers`
| Task | What | Exit |
|---|---|---|
| P33-01 | `array` and `slice` through generic `extends … of: T` (C2): `count`, `at:`, `at:put:` as intrinsics, `add:` and the other mutators as `@[mutating, runtime:]`, replacing the analyzer's special case for container mutators | IR identical; the mutator special case deleted |
| P33-02 | The `do:` hook: `for x in c` lowers to `c do:` when the type answers it (matching D19's block that answers `bool`); the built-in containers keep their fast loops through intrinsics | User iterators work; container loops' IR unchanged |
| P33-03 | `dictionary`, `hashtable`, `set` (bit sets stay compiler-made); the `=`/`hash` hooks as the one rule for keys, replacing `payloadComparable` and the descriptor-kind checks | A user record with `=` and `hash` is a hashtable key; the old checks deleted |
| P33-04 | `optional` (`ifNil:` and the rest), `tuple` | `optional*` kinds gone |
| P33-05 | `sort` and `sort:` (a comparison block) on arrays, in the core: missing today, and the 2026-12-29 `sortInts` benchmark's hand-written generic quicksort ran 2.3x behind `std::sort` | `sortInts` / `sortStrings` within ~1.2x of `std::sort` |

### Phase 34: `core.console`, `core.time`, `core.machine.x64`, `core.tasks`
| Task | What | Exit |
|---|---|---|
| P34-01 | `Console` as a bob class with `@[runtime:]` bindings; `Console out` / `error` as `WriteStream`s; freestanding through the `Platform write:` hook as today | `TypeKind::console` gone |
| P34-02 | `Duration` and `Clock` in `core.time` | `Clock` messages gone from the table |
| P34-03 | `Cpu` and ports in `core.machine.x64` (C12); `CpuidResult` nameable; privileged instructions stay `unsafe msg` | The analyzer's hardware special cases replaced by declarations |
| P34-04 | `Task`, `TaskPool`, `Semaphore`, locks, atomics in `core.tasks`. The analyses (structured concurrency, `@[shareable]`, `@[runsOn:]`, locks) stay in the compiler; the core declares the messages they check | The tasks table entries gone |
| P34-05 | Timers (C13): `Timer after:do:`, `every:do:`, `cancel`, bound to the executor that made them | A `@[runsOn: ui]` object's timer fires on the UI thread (the Win32 worker example) |

### Phase 35: literal and constant hooks
Independent of 32–34. The most visible user feature of the lot.
| Task | What | Exit |
|---|---|---|
| P35-01 | `@[compiletime, static] msg fromIntegerLiteral: (n: int64) -> T?` and `fromUnsignedLiteral:` (C6); shape checked at the declaration (`sema.invalidHook`); a nil reported at the literal | `Meters`, `Percent` examples |
| P35-02 | `fromStringLiteral: (s: string) -> T?` | `Guid` from its text replaces `Guids parse:` in `pcBoot`; an `IPv4` example |
| P35-03 | `@[compiletime] msg checkConstant -> string?` for `@[constant]`s of a type | "port above 0xFFFF" example |

### Phase 36: the library `io`
| Task | What | Exit |
|---|---|---|
| P36-01 | `lib/io`: `File`, `FileMode`, directories and paths as an ordinary library over `bobrt` through `@[extern: "C"]` (no privileges); `import io;`; "unknown name 'File'; it's in the io library" with a fix-it (C11, N4) | Every test program and example migrated; `File` gone from the table; no measurable slowdown in the file benchmark |
| P36-02 | `@[runtimeOnly]` and `sema.runtimeOnly` (C9) | `File` in compile-time code is a compile error, not a trap |
| P36-03 | `FileWriter`, `FileReader` (the streams proposal §3.4), the `close` lint (S5) | `FileWriter` matches today's `File write:` loop in benchmarks.md |

### Phase 37 and later (optional, one at a time)
- `@[runtime:]` functions rewritten in bob where the benchmark allows (string predicates, `split:`, `join:`, printing).
- Control forms with bob bodies (needs `@[noescape]` block parameters).
- Derived messages (`derive: printOn:`, `=`, `hash`), once compile-time splicing exists.
- The analyzer taking range rules from the core.

## 4. Order and size

| Phase | Depends on | Size |
|---|---|---|
| 31 | 29 | small |
| 32 | 31 | large (strings are everywhere) |
| 33 | 31, 32 (printing of elements) | large |
| 34 | 32 (streams for `Console out`), 33 (tasks use containers) | medium |
| 35 | 31 | small to medium; can go right after 31 |
| 36 | 32, 34 | medium, mostly migration |

At the pace of phases 23–30 (about a day each), 31–36 is roughly one to two weeks. 32 and 33 are the big ones, and the
compile-time budget (N1) may add a cache step between them.

## 5. Risks
- **Compile speed** (N1). Measured every phase; the cache is built when the budget says so, not after the fact.
- **Two sources of truth.** Avoided by the one-change rule (§1).
- **Privilege creep.** The list (proposal §4) gets shorter with generics: `@[intrinsic:]`, `@[runtime:]`, extending types
  users can't, binary operators in extensions, `@[role:]`. Adding to it needs a decision.
- **Breaking changes** (N4): only `File` → `import io;`. With a fix-it, and migrated in the same change.
- **The IDE.** codetools shows core declarations already (`bob:core/scalar.bob`, `builtinSource`). Each phase should check
  that go-to-definition, hover, completion and semantic tokens still work for moved messages, and that `frontEndId()`
  changes (it will), so codetools warns until its bob checkout catches up.

## 5a. Numbering clash with the newui port plan (found 2026-12-29)

**Settled in `bob-roadmap-31-onward.md`**, which merges this plan, the newui plan's P31–P40 and the full review's steps
into one numbering. The table below is kept as the record of what clashed.

bob's `docs/bob-newui-port-plan.md` §3.2 also proposes "P31–P40", for different things:

| newui plan | What | Where it goes in this plan |
|---|---|---|
| P31 | Generic classes | Done (generics, 2026-12-28) |
| P32 | Records: generated `=`/hash, user `=`; `Enum fromName:` | `=`/`hash` hooks are P33-03 here; `fromName:` is a small addition there |
| P33 | `core.text`: byte-range substring, search, mutable byte and UTF-16 buffers, UTF-16 ⇄ string | Phase 32 here (P32-06 is the substring); add the UTF-16 buffer to P32-03 |
| P34 | `test` module | A library (`lib/test`), by the core-or-library rule; any time |
| P35 | JSON5 reader/writer | A library (`lib/json5`), after phase 32 (needs `core.text`) |
| P36 | Dynamic-value reflection **or** compile-time splicing | Not in this plan: its own phase, see the reflection note below |
| P37 | COM server classes | Not in this plan: its own phase |
| P38 | Destructible value records (conditional) | Not in this plan |
| P39 | Selectors as values, cheap `respondsTo:` | Not in this plan: small, its own phase |
| P40 | `@[observable]` fields | Not in this plan; falls out of splicing if P36 is splicing |

Suggested single order: core 31 → 32 (text) → 33 (containers) → reflection/splicing → 34 (console, time, tasks) → 35
(hooks) → 36 (`io`), with the newui items (test, JSON5, selectors, observable, COM) slotted in when the port needs them.

## 6. First prompt (phase 31, now roadmap phase 37)
To give local Claude in the bob repo once the decisions in §2 are settled. Use the roadmap's ids (P37-01…) when giving it:

```
Phase 31 of claude/bob-plan-core-layers.md (in the scratchlang project; the relevant text follows). Read
docs/semantics.md "The core", src/core/scalar.bob, the analyzer's core loading (analyzerCore.cpp), and
bob-proposal-compiletime-core.md §2-4 and §6.4 if you have it.

P31-01 Layers: move scalar.bob to src/core/scalar/; load src/core/<layer>/ in dependency order by profile (scalar, time,
       machine.<arch>, streams, console everywhere; text, containers, tasks only with a heap). A send to a message of a layer
       the profile doesn't load is sema.unknownMessage with a note naming the layer.
P31-02 @[runtime: "bobX"], core only (sema.coreOnly): a safe, typed binding to a bobrt function; no unsafe region; callable
       at compile time through the hosted runtime linked into bobc. Test: a core message bound with it, at run time and in a
       @[constant].
P31-03 src/core/roles.bob with @[role:] for the couplings used so far (condition, stringLiteral, iteration, interpolation,
       failure, trap); core.missingRole when one is missing while the core is built.
P31-04 Measurements: a script printing SendKind's count, builtinMessages.cpp's line count, the analyzer's line count, and
       compile time per unit (hello world, the Win32 bindings) with and without the core. Record the baseline in
       docs/benchmarks.md.
P31-05 Check generic `extends … of: T` works inside the core (load order, the IR gate): move one trivial container message
       (array isEmpty, say) through it, IR identical, its special case deleted in the same change.
Rules: each task passes bobTests, the run tests and the tooling tests in Debug and Release; the IR-identical gate for
anything moved; stop after P31-02 and report. Check git status first and keep my uncommitted edits out of your changes.

Don't commit or push; I do all commits.
```
