# Porting newui to bob: implementation plan

> **Renumbered 2026-12-29.** P31 to P40 below are this plan's own numbers. bob's `docs/roadmap.md` uses 31 to 49 for other things, in the order set by `bob-roadmap-31-onward.md`:
>
> | Here | Roadmap |
> |---|---|
> | P31 generic classes | Built 2026-12-28 (tracker GN-01 to GN-19) |
> | P32 `=`/hash on records, `Enum fromName:` | Phase 36: P36-02, P36-05 |
> | P33 `core.text` | Phase 38: P38-06 to P38-08 |
> | P34 `test` module | Phase 43: P43-04, P43-05 |
> | P35 JSON5 | Phase 43: P43-06 |
> | P36 reflection or splicing | Phase 40: P40-01 to P40-04 |
> | P37 COM server classes | Phase 46: P46-01 |
> | P38 destructible value records | Phase 47: P47-01, only if NB-3 shows the need |
> | P39 selectors as values | Phase 40: P40-07 |
> | P40 `@[observable]` | Phase 40: P40-06 |

Written 2026-12-12; revised the same day to fold in `bob-newui-simplifications.md` (translate the domain logic, redesign the plumbing), and again to make the translation a **one-time stepping stone**: the bob framework is expected to diverge from C++ newui, and that's fine. Builds on `bob-port-newui.md` (gaps, design, §6 revised order) and `bob-cpp2bob.md` (the two tools). Baselines: newui `b06869f`, bob `a96131c`.

**Status 2026-12-28 (bob `98059ad`).** Phases 18–30 are done (`@[final]` was dropped; `@[threadLocal]` in freestanding programs is postponed), and generics are built. Changes that affect this plan:
- `deinit` was built as **`destroy`**. Read `deinit` as `destroy` below.
- **P31 has a new form.** Type-returning messages are replaced by `generic` blocks (`bob-proposal-generics.md`), built 2026-12-28. A delegate becomes a generic class filled with a tuple.
- **The target form `connect: target do: { [me, …] … }` needs a generic message,** which that design allows only on a type or class. `bob-review-generics.md` §8 has the options; settle it before NB-5-2.

**Timing.** The port starts after bob's current roadmap is finished (phase 30; bob was at phase 19 when this was written). So every existing roadmap phase (P18–P30: `deinit`/`defer`, syntax revisions including `case` as an expression, errors, owned COM and handles, mutating messages, class-side inheritance and overridable accessors, `supports:`, threads, privacy, `@[open]`, `core.scalar`, executors) is assumed done. What the port still needs from bob is the new phases **31–40** in §3, which come first.

Task IDs follow bob's tracker style. **NB-n-m** are newui-port tasks (this plan). **P31…P40** are the proposed new bob phases (§3), to be added to `docs/roadmap.md` when accepted.

## 0. Principles

0. **The translation is a stepping stone, not a sync.** Each module is translated once, from a pinned newui commit, and from then on the bob code is edited directly. C++ newui (and curvy on it) carries on independently; the two frameworks will drift apart, and that's expected. Nothing in this plan tries to keep them in step: no regeneration loop, no override files, no parity requirement after the initial port. Later C++ changes worth having are ported by hand, case by case.
1. **Translate the domain logic, redesign the plumbing.** Layout, styles, text, controls' behaviour, rendering and input are translated from C++ by the tools. The machinery that exists only to make C++ safe or self-describing (reflection registry, lifetime guards, delegate connection bookkeeping, name-based commands, string-keyed settings, hand-raised property notifications, locking in UI code) is **redesigned in bob by hand**, using the C++ and its tests as a specification. §17 lists what is redesigned and what replaces it.
2. **The tools do the first draft; people finish it.** The translator's output goes into the bob repo as an ordinary commit, then gets fixed and cleaned up by hand like any other code. The redesigned plumbing is bob-native from the start; translated code reaches it through an **API map** (NB-1-10) that rewrites C++ call sites to the bob APIs at translation time. Tool quality matters only as far as it saves hand work on that first draft.
3. **Translate a module only when the bob features it needs exist.** With phases 18–30 done, only phases 31–40 gate anything; each port phase names which.
4. **The port is bob's acceptance test.** Every phase ends with something bob must compile and run leak-free, and its failures feed bob's tracker. Behaviour follows the C++ at the time of translation (and its tests); after that, the bob framework's own tests define it.
5. **Tests come across with the code.** newui's gtest files are C++ too; tests of translated code are translated with the same tools into a bob test module. Tests of redesigned plumbing (ownership, delegates, settings, reflection, commands) are rewritten for the new semantics, keeping each C++ test's intent as a checklist item.
6. **Measure before deciding.** Flag counts and `bobc` error counts per file and per kind decide which tool rules and which bob features come next.

## 1. Repositories and layout

| Where | What |
|---|---|
| `newui/tools/cpp2bob/` | `cpp2bob.py`, `cppowners.py`, a shared `astlib.py` (loading, unwrap, file tracking), rule files, golden tests. Lives with the C++ it reads, next to `reflectgen_lib`. |
| new repo `newui-bob` | The bob framework. `src/` (all bob code: translated modules once committed, the redesigned plumbing of §17, Blend2D wrappers), `tests/`, `examples/`, `tools-config/` (type map, std rules, API map, ownership overrides, skip list, used only while translating). It may want its own name once it has diverged. |
| `bob` repo | Language and library phases (P31–P40). Issues found by the port go to its tracker with an `NB` reference. |

`newui-bob/translate.ps1 <module>`: run the tools over the named newui files at the pinned commit and write the draft into `src/` on a branch, with the flag report. It's run once per module. After that, the module is ordinary bob code, built and tested with the usual `bobc` build.

## 2. Phase overview

Order of work after phase 30: bob phases 31–35 and 39–40 first (they're what the early port phases need), then the port, with 36–38 slotted in before the port phase that needs them.

| Phase | Theme | Needs (bob) | Milestone |
|---|---|---|---|
| P31–P35, P39–P40 | Delegates via type-returning messages, record equality and `fromName:`, `core.text`, test module, JSON5, selector checks, observable setters | — | bob side ready for NB-4…NB-7 |
| NB-1 | Tooling to production quality | — | Tools run over all of `src/` and `unittests/` on Windows; per-file report |
| NB-2 | Measure and steer | NB-1 | Flag/error census; confirms the order of P31–P40 |
| NB-3 | Interop spike: Blend2D + window | — | A bob window renders Blend2D paths and text |
| NB-4 | Test module and leaf modules | P32, P33, P34 | piecetree, texthistory, textfolding, undostack, geometry, color, displayunit, viewpath, namemanager pass their translated tests, leak-free |
| NB-5 | Core: redesigned plumbing, then the view tree | P31, P39, P40 | bob-native component lifetime, delegates, run loop, commands, observable properties; `View`/`SubView`/`RootView`, `Frame` translated on top — `example1` and `mvc1` equivalents run |
| NB-6 | Layout, style, controls | P32 | `controls1`, `layout1`, `mvc1` equivalents run; controls tests pass |
| NB-7 | Text and fonts | P33 | `TextControl`/`TextField` editing works; text tests pass |
| NB-8 | Reflection IO, bundles, binding, settings (redesigned) | P35, P36 | `binding1.newui` and `coloreditordialog.newui` load and run; no generated registration code |
| NB-9 | Modules, threads, platform extras | P37 | newui as bob modules; an app in its own module; drag and drop; DXGI |
| NB-10 | SVG, demos, port complete | NB-6..9 | `manyrows` and `sketch` demos in bob; translation tools retired |

NB-1 and NB-3 need nothing new from bob and can run in parallel with P31–P35. NB-1/NB-2 could even run a little before phase 30 ends, since their census is the best input for ordering 31–40; that's optional.

## 3. bob phases this plan needs

### 3.1 From the existing roadmap (done by the time the port starts)
| bob phase | What the port uses it for |
|---|---|
| P18 `deinit`, `defer` | Blend2D wrappers; HWND/HFONT/cursor ownership |
| P19-04 `case`/`if` as expression | `?:` (23 in piecetree alone) translates directly |
| P20 errors | `throw` sites (63) → `fail` with payload enums |
| P21 owned COM and handles | DirectWrite, DXGI, WIC, clipboard, drag and drop |
| P24 overridable accessors, `@[override]` | Properties overridden by controls |
| P25 `supports:`, class `case` | 115 `dynamic_cast` |
| P26/P30 threads, `@[runsOn: ui]` | RunLoop posting from workers, filewatcher, automation |
| P27 privacy, `@[final]` | Clean public API |
| P28 `@[open]` | Apps subclassing newui classes from another module |

When phase 30 is done, re-check this table against what was actually built; anything deferred moves into §3.2.

### 3.2 New phases (proposed P31–P40)
| Phase | Feature | Why | Size | Needed by |
|---|---|---|---|---|
| **P31** | Generic classes (`bob-proposal-generics.md`; this row first said type-returning compile-time messages): `Delegate of: [View, Size]` | 98 delegate signatures; also typed `Connections` and helpers | L | NB-5 |
| **P32** | Records: generated `=`/hash, user `=` allowed; `Enum fromName:` | Geometry/colour equality; `.newui` enums by name | S | NB-4 (equality), NB-8 (names) |
| **P33** | `core.text`: byte-range substring, search, mutable byte and UTF-16 buffers, UTF-16 ⇄ string outside C calls | Text editor stack, Win32 text | M | NB-4 (piecetree), NB-7 |
| **P34** | `test` module: suites, fixtures (`setUp`/`tearDown`), `expect:`/`expect:equals:`, runner with filtering, per-test leak check | 71 gtest files | S | NB-4 |
| **P35** | JSON5 reader/writer in the core library | Bundles, `.newui`, settings, themes | S | NB-6 (themes), NB-8 |
| **P36** | Dynamic-value reflection (`ReflectValue`, `set:of:fromValue:`, collection-property convention, runtime-visible user attributes) **or** compile-time splicing (design §8.1); decided in NB-8-1 | `.newui` loading, binding, settings, designer metadata | M | NB-8 |
| **P37** | COM server classes: `@[com: IDropTarget] class …` with generated vtable, thunks, `QueryInterface`, refcount bridge | Drag and drop (5 classes); later UIA, `IDWriteTextRenderer` | L | NB-9 |
| **P38** | Destructible value records, only if NB-3 shows class wrappers cost too much | Blend2D by-value core structs | M | conditional |
| **P39** | Selectors as values and a cheap "does this class understand selector X" check (`obj respondsTo: #copy` or equivalent), usable with `perform:` | Commands and the responder chain become real sends instead of `CommandId` strings (simplifications §4) | S | NB-5 |
| **P40** | `@[observable]` on fields: the compiler-generated setter raises a change notification (a hook message, e.g. `propertyChanged: #text`), overridable per class. Can instead fall out of splicing if P36 takes that form | Replaces hand-written `notifyPropertyChanged` calls and most of `Property`/`PropertyManager` (simplifications §5) | S | NB-5 (core), NB-8 (bindings) |

Suggested bob order: P34 and P32 first (small, unblock NB-4), then P31 (the big one, unblocks NB-5), P39, P40, P33, P35; P36 and P37 later, while NB-5…NB-7 are under way. P36 should also make user attributes visible at runtime, which `@[setting]` and designer categories need (§17).

Also to verify at the start (a test, no phase): **does bob keep the receiver alive during a send when it is held +0?** (`bob-port-newui.md` §4). NB-3-6 writes the test; if it fails, it's a bob bug to fix before NB-5.

## 4. NB-1 — Tooling to production quality

Goal: both tools run cleanly over all of newui on Windows and produce first drafts good enough that fixing them is cheaper than writing from scratch. They don't need to support regeneration.

| ID | Task | Done when |
|---|---|---|
| NB-1-1 | Move the tools into `newui/tools/cpp2bob/`; factor `astlib.py` (clang invocation with `-ast-dump-filter`, streaming JSON object reader, `unwrap`, node→file map, site formatting) shared by both | Both tools import it; no duplicated AST code |
| NB-1-2 | Windows driver: find clang (`clang-cl` from VS or LLVM install), pass MSVC target and the newui CMake include paths/defines (read `compile_commands.json` from the CMake build; `CMAKE_EXPORT_COMPILE_COMMANDS=ON`) | Every file in `src/` and `unittests/` parses with 0 errors |
| NB-1-3 | Configuration files in `newui-bob/tools-config/`: `typemap.json5` (per-directory or per-file overrides; e.g. `std::wstring` → `[array of: uint16]` for text files, `string` elsewhere), `stdrules.json5` (std calls/methods → bob forms with argument templates), `ownership.json5` (manual verdicts that override `cppowners`) | The hard-coded tables in `cpp2bob.py` move to these files |
| NB-1-5 | Multi-file units: translate a set of `.cpp`/`.h` into one bob unit (newui's natural split: one bob unit per area, §5 lists them). Cross-unit selector map so calls into other units get the right keywords, including units already translated and since edited (read from the bob sources, not regenerated) | `cpp2bob --unit text src/text*.cpp src/piecetree.cpp …` works, calls into `core` resolve |
| NB-1-6 | gtest translation: `TEST(Suite, Name)` / `TEST_F` → a test class and message for P34's runner; `EXPECT_EQ`/`ASSERT_TRUE`/`EXPECT_NEAR` → `expect:` forms; fixtures → `setUp`/`tearDown` | `unittests/test_piecetree.cpp` translates with < 5% placeholders |
| NB-1-7 | Golden tests for the tools: small C++ inputs per rule with expected bob output | The commonest rules have golden tests (enough to change rules safely, not exhaustive) |
| NB-1-8 | `cppowners` improvements: follow ownership through the generic component list (report "owned via `components_`" on typed fields instead of "borrowed"); per-class "who owns me" summary; JSON schema for hints; merge with `config/ownership.json5` | `childControllers_` reads "owned via component list"; overrides applied |
| NB-1-9 | Report: per file and per flag kind, counts and top examples, written next to each draft | `translate.ps1` writes the report with the draft |
| NB-1-10 | **API map** (`tools-config/apimap.json5`): rewrites C++ call sites of redesigned plumbing to the bob APIs. Initial rules: `connect(d, [this](…){…})` and `d.add([this]…)` → target form `d connect: self do: { [me, …] … }` with `this` → `me`; `assignSetting("x")` → removed (the field carries `@[setting]`); `notifyPropertyChanged("x")` → removed when the field is `@[observable]`, else `self propertyChanged: #x`; `canPerformCommand(CommandId("copy"))`/`performCommand(…)` → selector forms; captures of `aliveFlag_` and checks of `*alive` → weak-target posting; query delegates with a `T&` argument → handlers returning `T?`; `createOwned<T>(…)` → construct then `owner adopt:`; `free()` → `close` (per ND5); enum flag operators → `set of:` operations | The census (NB-2) shows no placeholders from these patterns |
| NB-1-11 | **Skip list** (`tools-config/skip.json5`): files and declarations not translated because §17 redesigns them (`reflection.*`, `reflectionio.h`, `property.*`, `componentsettings.*` internals, `delegate.h`, `command.*`, the lifetime parts of `component.*`, the locking and alive-flag parts of `runloop.*`). The translator still reads them for types and selectors, and the census counts call sites into them | Skipped code produces no output; call sites into it are counted per rule |

## 5. NB-2 — Measure and steer

Goal: data on where the hand work is and which bob features pay off most.

| ID | Task | Done when |
|---|---|---|
| NB-2-1 | Pin the newui commit the port translates from (ND12). Run both tools over all of `src/`, `include/newui/` and `unittests/` at it; census per file and kind | `reports/census.md` |
| NB-2-2 | Feed every generated unit to `bobc` (even with placeholders: `«…»` becomes a compile error, counted separately); bucket compiler errors by diagnostic id | Error buckets per file; top 20 diagnostics |
| NB-2-3 | Fix the translator for the top recurring misses (expect: overloaded enum operators → `set of:`, `std::` algorithms, default arguments → extra selectors, constructors with arguments → `@[static]` factories) | Placeholder rate halves on the census |
| NB-2-4 | Write up which bob features and API-map rules remove the most flags (for example: "P31 removes N placeholders in M files") and confirm or change the order of P31–P40 | Recommendation recorded in `docs/roadmap.md` decisions |
| NB-2-5 | Assign every `src/` file to a bob unit, a port phase, and **translate** or **redesign** (table below, refined by the census) | `newui-bob/docs/units.md` |
| NB-2-6 | Count call sites into the redesigned plumbing per pattern (connections, settings, notifications, commands, alive flags, `free`) to size NB-1-10 and confirm the API shapes in §17 before NB-5 | Counts recorded in the census |

Initial unit assignment. **T** = translated with the tools, **R** = redesigned by hand in bob (§17), **T+R** = translated around a redesigned core.

| bob unit | Files | How | Port phase |
|---|---|---|---|
| `newui.base` | geometry (h), color (+constants), displayunit, curveinterpolation (h), utils, namemanager, viewpath, undostack | T | NB-4 |
| `newui.text` | piecetree, texthistory, textfolding, textstyle, text, font (h), fontmanager | T | NB-4 (first three), NB-7 |
| `newui.core` | delegate (h) | R | NB-5 |
| | component | T+R: lifetime and connections redesigned, the rest translated | NB-5 |
| | runloop | T+R: Win32 loop and timers translated; posting, locking, alive checks redesigned | NB-5 |
| | command, action, actioncontext | R (selectors and the responder chain) | NB-5 |
| | property | R (`@[observable]`, P40) | NB-5 |
| | application, models, items, groupedlist, animation, animationframe (h) | T | NB-5 |
| `newui.view` | view, subview, rootview, frame, toolframe, popupframe, overlay, underlay, viewbuilder (h), rootcontroller (h), controllers, uiinputmanager, cursor, keyboard/mouse constants | T (alive flags and commands through the API map) | NB-5 |
| | rootviewproxy, frameproxy | Decided by ND9: possibly dropped | NB-8 |
| `newui.render` | graphics, pen, shapes, dibimage, presentsurface, gdipresentsurface, dxgipresentsurface, svgimage | T (plus hand-written Blend2D wrappers) | NB-3, NB-5, NB-9 |
| `newui.ui` | layout, viewstyle, themedata, uicolormanager, controls, segmentedcontrol, splitter, menus, dialogs, popuptool | T | NB-6 |
| `newui.io` | reflection, reflectionio, componentsettings | R (bob reflection, P36, `@[setting]`) | NB-8 |
| | bundle, binding | T+R: bundle translated; binding's sources and rules redesigned on `@[observable]` | NB-8 |
| `newui.platform` | clipboardmgr, dragndrop, enum_format_etc, filewatcher, automation | T (COM servers per P37) | NB-9 |

## 6. NB-3 — Interop spike: Blend2D and a window

Goal: prove the platform layer before anything depends on it. Hand-written bob, not translated.

| ID | Task | Done when |
|---|---|---|
| NB-3-1 | Build Blend2D (+ asmjit) as a static `.lib` with CMake (MSVC, `/MD` matching bob's runtime) | `blend2d.lib` links into a bob program |
| NB-3-2 | `blend2d.bobimport` manifest over `blend2d.h` in C mode: `bl_context_*`, `bl_path_*`, `bl_image_*`, `bl_font*`, `bl_gradient_*`, `bl_pattern_*`, `bl_glyph_buffer_*`, core structs and constants | bobimport output compiles; `bob_type` sizes match `sizeof` (a C test prints them) |
| NB-3-3 | Wrapper classes in `src/render/`: `Path`, `Image`, `Font`, `FontFace`, `Gradient`, `Pattern`, `GlyphBuffer`, `Context`, each holding the core struct and calling `bl_*_reset` in `deinit`. Fluent messages (`path moveTo: p`, `ctx fillPath: path with: color`) | `run/` tests: create/destroy in loops leak-free; `--explain-dispatch` shows stack placement for locals |
| NB-3-4 | A window (Win32 via bobimport winmd), a DIB section, a `Context` on it, `BitBlt` on `WM_PAINT`; resize | Window shows paths, gradients and text; resize works; exits cleanly |
| NB-3-5 | Measurements: wrapper allocation (stack vs heap per frame), cost per draw call against the C++ build on the same scene | Numbers recorded; decides P38 |
| NB-3-6 | The receiver-lifetime test (§3): an object whose last strong reference is dropped inside its own message, which then touches a field | Passes, or a bob bug filed and fixed |

## 7. NB-4 — Test module and leaf modules

Goal: first generated code compiles and passes its own translated tests.

| ID | Task | Done when |
|---|---|---|
| NB-4-1 | Wire the P34 test module into `newui-bob`'s build and the translated tests | A bob test suite runs, reports per test, checks leaks per test |
| NB-4-2 | `newui.base`: geometry and colour as records with operators and `=` (P32), colour constants as `@[constant]`, displayunit, curveinterpolation, viewpath, namemanager, undostack | Their translated tests pass |
| NB-4-3 | Text leaves: piecetree (typemap: `std::wstring` → `[array of: uint16]`; pointer ranges → slices; buffers from P33), texthistory, textfolding | `test_piecetree`, `test_texthistory`, `test_textfolding` translated and passing |
| NB-4-4 | Review the output for idiom (not just correctness): rewrite mechanical patterns in bob style directly in the code; feed recurring ones back into rules for later modules | A short "idioms" list in `newui-bob/docs/` |
| NB-4-5 | Benchmarks: piecetree insert/erase/line lookup, against C++ | Within 2× of C++ at `-O2`, or the gap explained |

Done-for-phase: the leaf units are committed as ordinary bob code and pass their tests. Hand fixes to the drafts are expected; recurring ones become translator rules before the next module is translated.

## 8. NB-5 — Core: redesigned plumbing, then the view tree

Goal: write newui's plumbing bob-natively (§17), then translate the view tree on top of it through the API map. The redesigned parts come first, because everything translated afterwards calls them.

**Part A: redesigned plumbing (hand-written in `src/core/`)**

| ID | Task | Done when |
|---|---|---|
| NB-5-1 | **Behaviour spec.** From `test_component`, `test_viewownership`, `test_frameownership`, `test_runloop`, `test_command`, `test_actioncontext`, `test_property` and `test_componentsettings`, list each behaviour the C++ tests check, and mark it *keep*, *changed by ARC* (with the new expected behaviour) or *obsolete* | `newui-bob/docs/core-spec.md`; every C++ test case accounted for |
| NB-5-2 | **Delegates** on P31: one `Delegate of: { Sender, Args… }` with the **target form** `connect: target do: { [me, sender, …] … }` (target held weakly, handler dropped when it's gone) and a capturing `add:` for blocks that don't capture `self` (ND4). A connection handle for explicit disconnect, as a plain object; no `Connections` per component and no state back-pointers. Query delegates answer `T?`, first non-nil wins. Type map rule `newui::Delegate<S, A…>` → `Delegate of: { S, A… }` | Delegate tests (rewritten) pass; a control created and destroyed 1000 times leaves no leaks; the five self-subscriptions found by `cppowners` come out in target form |
| NB-5-3 | **Component lifetime.** `components` strong, `@[weak] owner`, owner and parent both strong holders (no owned-vs-parented special cases). States reduced to `Initializing`, `Initialized`, `Closing` (the old `Destroying`, for skipping layout during subtree teardown) and `Closed`; `Freeing`, `TornDown` and `delete this` go. `close` (ND5) disconnects, raises `onClosing` (the old `onFreeing`, kept for listeners that do real work), calls `beforeDestruction`, detaches from owner and parent, and closes owned children. Native resources in `deinit`. Debug builds assert when a `Closed` component is used | Spec items from NB-5-1 pass; leak report clean across the ownership tests; the receiver-lifetime test (NB-3-6) passes |
| NB-5-4 | **Run loop.** The Win32 message loop is the `ui` executor (P30). `postIdle:`/`postDelayed:`/`post:` take a weakly held target (`loop postIdle: self do: { [me] … }`) and drop the task when it's gone; `cancelPosts:` stays. Cross-thread posting is ordinary sends to `@[runsOn: ui]` objects, so UI code has no locks and no alive flags | `test_runloop` spec items pass, cross-thread included; `aliveFlag_` has no counterpart in the port |
| NB-5-5 | **Commands and the responder chain** on P39. A view handles a command by implementing its selector (`msg copy`); enabling by an optional companion (`msg canCopy -> bool`) or a `Validating` protocol. `RootView` walks the chain asking `respondsTo:` and sends with `perform:`. `Action` keeps text, shortcut, icon and checked state and names a selector instead of holding two delegates. `CommandId` and the command map go | `test_command`/`test_actioncontext` spec items pass; `menus` and keyboard shortcuts work against selectors in a small example |
| NB-5-6 | **Observable properties** on P40: `@[observable]` fields raise `propertyChanged: #name` from their generated setters; `onPropertyChanged` delegate on `Component` fed from it. `Property`/`PropertyManager` go | `test_property` spec items pass; no hand-written `notifyPropertyChanged` in the port |
| NB-5-7 | **Error convention** (ND7): one payload-enum error type per unit; `throw` sites become `fail`, "maybe none" results `T?`, multiple results tuples, out-parameters gone | Documented in `newui-bob/docs/conventions.md`; API map rules for `throw` follow it |

**Part B: translated on top (through the API map)**

| ID | Task | Done when |
|---|---|---|
| NB-5-8 | **View, SubView, RootView, Frame**: view tree (`childViews` strong, `@[weak] parent`, `@[weak] rootView`), invalidation and paint through `newui.render`, input routing, focus, hit testing | `example1` equivalent: a frame with nested views painting and receiving clicks |
| NB-5-9 | **Controllers, models, items, animation, application** | `mvc1` equivalent runs |
| NB-5-10 | Review: anything in the translated view code still doing plumbing work by hand (manual pointer clearing, guard flags) gets an API map rule or an override | No `onClosing` listener whose only job is clearing a pointer; no guard flags |

## 9. NB-6 — Layout, style, controls

| ID | Task | Done when |
|---|---|---|
| NB-6-1 | `layout` (flex and others) | `test_layout` passes |
| NB-6-2 | `viewstyle`, `themedata`, `uicolormanager` (theme files through P35's JSON5) | `test_viewstyle`, `test_themedata` pass |
| NB-6-3 | `controls.cpp` (6.5k lines) split into one bob file per control family; `dynamic_cast` capability checks → protocols and `supports:`/class `case` (a translator rule, with protocols named in the API map); controls' `aliveFlag_` idle tasks → weak-target posting | `test_controls`, `test_controlsize` pass; `controls1` equivalent runs |
| NB-6-4 | `segmentedcontrol`, `splitter`, `menus`, `dialogs`, `popuptool`, `popupframe`, `toolframe` | Their tests pass |
| NB-6-5 | Visual check at translation time: screenshots of the same examples from C++ (at the pinned commit) and bob compared, to catch translation mistakes. Not kept up afterwards | Differences are intended, or fixed |

## 10. NB-7 — Text and fonts

| ID | Task | Done when |
|---|---|---|
| NB-7-1 | `fontmanager`, `font`, `textstyle` over Blend2D fonts (and DirectWrite through owned COM references) | `test_fontmanager` passes |
| NB-7-2 | `text.cpp` (layout, caret, selection, editing) on P33 buffers | `test_text` passes |
| NB-7-3 | `TextField`, `TextControl` wired to the text stack; IME and clipboard text (clipboard via `newui.platform`, text-only first) | Editing works in a bob example; undo/redo works |

## 11. NB-8 — Reflection IO, bundles, binding, settings

Goal: replace the C++ reflection registry, the generators and string-keyed settings with bob reflection, attributes and P36. This is redesign, not translation: `reflection.h`/`.cpp`, `reflectionio.h`, `property.*` and `componentsettings.*` (about 6–7k lines) have no translated counterpart.

| ID | Task | Done when |
|---|---|---|
| NB-8-1 | Decide P36's form, dynamic values vs compile-time splicing (design §8.1), from the census and a prototype of each for `Button`; ideally before P36 is built | Decision recorded in bob `design.md` |
| NB-8-2 | **Metadata as attributes.** The 331 `// @reflect` comments become attributes (`@[category: "basic"]`, `@[designTime: false]`, `@[proxyFor: RootView]` if proxies survive ND9). A one-off script converts them from the C++ comments into an attribute table the translator applies | Every `@reflect` tag has an attribute; designer metadata readable through bob reflection |
| NB-8-3 | **`.newui` reader/writer** on bob reflection + P36 + P35: create by `Class named:`, set properties from JSON5 values, collections through an attribute-marked add message, enums by name (P32). Written fresh from the format, using `reflectionio.h` as the spec | `test_reflectionio` spec items pass (rewritten tests); existing `.newui` files load unchanged |
| NB-8-4 | `bundle`: `Info.json`, resources, `.newui` frame loading (translated around NB-8-3) | `loaddialog1` and `loadcoloreditor1` equivalents run |
| NB-8-5 | **Settings** by attribute: `@[setting] windowSize: Size;`; the settings manager enumerates fields with the attribute and reads/writes them through reflection. `assignSetting` and its string names go | `settings1` equivalent runs; `test_componentsettings` spec items pass |
| NB-8-6 | **Binding** on `@[observable]` (P40): sources observe `propertyChanged:`; converters and rules as before (`CustomRule` registry by name) | `binding1.newui` runs; `test_binding` spec items pass |
| NB-8-7 | Remove `reflectgen`/`scriptgen` from the bob side entirely | No generated registration code in `newui-bob` |

## 12. NB-9 — Modules, threads, platform extras

| ID | Task | Depends on | Done when |
|---|---|---|---|
| NB-9-1 | Split into the units in §5 as bob modules; mark extension points `@[open]` (View, Control, Controller, FrameController, Model …) | — | An app in its own module subclasses `View` and `Controller` |
| NB-9-2 | UI classes `@[runsOn: ui]`; filewatcher on a dedicated task | — | `crossthread1`, `idletasks1` equivalents run |
| NB-9-3 | Drag and drop and clipboard formats with COM server classes | P37 | `dragdrop1` equivalent; drop files from Explorer |
| NB-9-4 | DXGI present surface, DirectWrite custom text rendering (the latter needs P37 for `IDWriteTextRenderer`) | P37 (renderer only) | `presentbackend1` equivalent |
| NB-9-5 | Automation library (named pipe server) on bob tasks and JSON5 | — | `guitest` drives a bob app |

## 13. NB-10 — SVG, demos, port complete

| ID | Task | Done when |
|---|---|---|
| NB-10-1 | SVG: the small bob icon renderer (svg, g, path, rect, circle, ellipse, gradients, defs/use, transforms, style attribute) for icons and cursors. Can move as early as NB-6 | All icons under `demos/*/Resources` render; pixel diff against svgandme |
| NB-10-2 | Full SVG, if needed: svgandme behind a C shim DLL | `peacockspider.svg` renders |
| NB-10-3 | `manyrows` demo translated and running | Runs; scrolling performance within 1.5× of C++ |
| NB-10-4 | `sketch` demo (6k+ lines of app code): the real test of the public API and `@[open]` | Runs |
| NB-10-5 | **Port complete**: every module translated or redesigned and committed; the translation tools are retired (kept in the newui repo for reference). From here the bob framework develops on its own; anything from C++ newui is ported by hand when wanted | Tools no longer part of the bob build |

## 14. Decisions to take, and when

| # | Question | Needed by | Starting recommendation |
|---|---|---|---|
| ND1 | Repository layout (§1) | NB-1 | As in §1 |
| ND2 | `std::wstring` mapping per area | NB-1-3 | `[array of: uint16]` in text and Win32-facing code, `string` elsewhere |
| ND3 | Selector naming: keep generated `name: a param: b`, or a renaming table for public API | NB-2 | Generated, plus a rename table for public API, reviewed once |
| ND4 | Delegate API spelling in bob (`onClick connect: self do:` vs `onClick add:`) | NB-5-1 | Target form as the main spelling; a capturing `add:` for blocks that capture nothing of `self` |
| ND5 | What `free` becomes | NB-5-3 | Rename to `close` (and `onFreeing` to `onClosing`): under ARC it no longer frees memory, and the old name would mislead. The API map rewrites call sites |
| ND6 | P36's form: dynamic values vs splicing | Before P36 starts | Prototype both; prefer splicing if §8.1 is close |
| ND7 | Error model for newui APIs (payload enums per area) | NB-5-7 | One `NewuiError` payload enum per unit |
| ND8 | Whether curvy (or other apps) move to the bob framework | After NB-10 | Not part of this plan; curvy stays on C++ newui unless decided otherwise |
| ND9 | `RootView` hierarchy and the design-time proxies (`RootViewProxy`, `FrameProxy` exist because `RootView` derives from `View`, not `SubView`) | NB-8 | Prototype a designer that hosts a real root view; drop the proxies if it works |
| ND10 | Command validation spelling: companion messages (`canCopy`) or a `Validating` protocol with `canPerform: #copy` | NB-5-5 | Protocol: one place to look, works for selectors added later |
| ND11 | Which parts of `component` and `runloop` are redesigned vs translated (the T+R split in §5) | NB-2-6 | As in §5; adjust from the call-site counts |
| ND12 | The newui commit to translate from | NB-2-1 | The newui head when NB-2 starts; later modules may use a newer commit if C++ work in that area is worth having, since each module is translated once |

## 15. Risks and checkpoints

| Risk | Signal | Response |
|---|---|---|
| Translator output needs heavy hand editing | Overrides grow faster than generated code shrinks after NB-4 | Stop translating that area; hand-write it in bob using the C++ as a reference |
| Redesign changes behaviour the translated code relied on | Translated view or control tests fail in NB-5-8…NB-6 | The NB-5-1 spec is the contract during the port; fix the plumbing, the translated code, or the spec |
| Redesign during the port delays having something that runs | Domain-logic areas redesigned before the example apps work | During NB-4…NB-6, prefer translate-then-improve for domain logic; deeper redesign once examples run |
| Phases 31–40 take longer than planned | A port phase waiting on one | Leaf, render and tool work continue meanwhile; P31 is the one that must not slip, since NB-5 onward depends on it |
| Performance | NB-4-5 or NB-10-3 > 2× slower | Profile with `--explain-dispatch`/`--explain-effects`; escape analysis and borrow mode first; P38 if Blend2D wrappers dominate |
| ARC teardown differences (use after `close`) | Tests that use a component after `close` fail differently | Assert on `Closed` in debug builds; fix call sites |
| Translating from different newui commits | A module translated from a newer commit than its neighbours calls APIs they don't have | Translate a dependency group from one commit; when a module needs newer C++, port that change to its bob dependencies by hand |
| Debugging freshly translated bob | Time lost working out what the C++ meant | The translator emits `# from src/x.cpp:123 @<commit>` on each message; keep the comments until the module has settled, then strip them |

Checkpoints: end of NB-2 (go/no-go for translation at scale), end of NB-5 (ownership model holds in practice), end of NB-8 (reflection approach works), NB-10-5 (port complete, tools retired).

## 16. Sizes

Relative, not calendar: S ≈ a few days of focused work, M ≈ one to two weeks, L ≈ several weeks, at the pace the bob phases have been moving.

| Phase | Size | Notes |
|---|---|---|
| NB-1 | S–M | Tool work for first drafts only; no regeneration support |
| NB-2 | S | Plus the bob roadmap discussion |
| NB-3 | M | Can run alongside P31–P35 |
| NB-4 | M | First contact with `bobc` at scale |
| NB-5 | L | The heart of it: part A is design work, part B translation; needs P31, P39, P40 |
| NB-6 | L | `controls.cpp` alone is 10k lines with its header |
| NB-7 | M | Needs P33 |
| NB-8 | M–L | Needs P35/P36; mostly redesign, but much smaller than the C++ it replaces |
| NB-9 | L | Mostly available; drag and drop gated by P37 |
| NB-10 | M–L | Depends on how much SVG and on `sketch` |

bob work needed after phase 30: P31 (L), P33 (M), P36 (M), P37 (L), P32/P34/P35/P39/P40 (S each), P38 only if measured.

## 17. Redesign ledger

What is written fresh in bob instead of translated during the port, and what replaces it. Details and reasoning: `bob-newui-simplifications.md`. Since the frameworks are allowed to diverge, this is a record rather than a limit: more areas can move here when redesigning is cheaper than fixing a translation. After the port, the bob framework redesigns whatever it likes.

| Area | C++ today (lines incl. headers) | bob replacement | bob support | Port task |
|---|---|---|---|---|
| Reflection registry and generators | `reflection` (4,826), `reflectionio.h` (926), `reflectgen`, `scriptgen`, 331 `@reflect` tags | Built-in reflection; metadata as attributes; `.newui` reader/writer on it | P36, P35, P32 | NB-8-2, NB-8-3, NB-8-7 |
| Observable properties | `property` (504), hand-written `notifyPropertyChanged` calls | `@[observable]` fields | P40 | NB-5-6 |
| Settings | `componentsettings` (837), `assignSetting("name")` | `@[setting]` fields enumerated by reflection | P36 (runtime attributes) | NB-8-5 |
| Delegates and connections | `delegate.h` (710), `Connections` in `Component` | One generic `Delegate` with weak-target connections | P31 | NB-5-2 |
| Component lifetime | the freeing paths and five states in `component` (481), `onFreeing` pointer clearing, owned-vs-parented logic in `view` | ARC + `@[weak]`; `close` with four states | — (P18 `deinit`) | NB-5-3 |
| Posting and locking | the posting and locking parts of `runloop` (830), 54 `std::mutex` uses, `aliveFlag_` guards | `ui` executor, weak-target posting, `@[runsOn: ui]` | — (P26/P30) | NB-5-4 |
| Commands | `command` (160), `action` (159), `actioncontext` (241), `CommandId` | Selectors, responder chain by `respondsTo:`/`perform:`, `Validating` protocol | P39 | NB-5-5 |
| Errors and out-parameters | 63 `throw`, `bool&`/`Size&` parameters, mixed `optional` | `fail` + payload enums, `T?`, tuples | — (P20) | NB-5-7 |
| Design-time proxies | `rootviewproxy` (93), `frameproxy` (127) | Possibly none (ND9) | — | NB-8 |

Roughly 9–10k lines of C++ in these areas; the bob replacements should come to perhaps 2–3k lines. Everything not listed here is translated.
