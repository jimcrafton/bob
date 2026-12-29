# bobc changes the IDE needs

Status, checked against the code 2026-12-28: items 1, 2 and 7 are built, items 3, 4 and 5 partly (`bobc --make`,
2026-12-22), item 6 not yet. Proposed 2026-12-20, collected while building bob support in the codetools++ IDE
(cpp_codetools, `docs/ide-bob-plan.md`, phases B-0 to B-2, against bob `abc8ef9`). Each item is something the IDE had
to work around. What's left is unscheduled (`roadmap.md`, "Tooling").

| # | Change | Why | Priority | Status |
|---|---|---|---|---|
| 1 | Debug info (`-g`) | Breakpoints, stepping and locals. Blocked B-6 and `bob-proposal-debugging.md`. | High | Built 2026-12-25 (P12-38) |
| 2 | JSON diagnostics | Fix-its have no location; the IDE parses text. | High | Built 2026-12-21 (P12-28, P12-29) |
| 3 | An imports query (`--deps`) | The IDE re-derives imports from its own lexer outline and copies bobc's lookup order. | Medium | Partly: `--depfile`, no query |
| 4 | Interface search order | A stale `.bobi` beside the sources hides the one the build just wrote. | Medium (a trap) | Partly: fixed with `--make` |
| 5 | Stale importers and fingerprints | bobc names stale importers but has no query, so the IDE rebuilds by timestamps. | Medium | Partly: `--make` uses them, no query |
| 6 | Codes on driver errors | `bobc: error: ...` lines have no `[code]`. | Low | Not built |
| 7 | `bobc --serve` (docs/serve.md) | The front end for the IDE while typing: diagnostics (fix-its with ranges, which also covers most of #2 for editors), outline, definition, hover. | Done | Built 2026-12-21 (P12-28 to P12-30) |

## 1. Debug info
**Built 2026-12-25:** `bobc -g` ([debugging.md](debugging.md)): CodeView line tables, functions, locals and types, and a
PDB beside every image, `--profile=uefi` and `freestanding` included. codetools' `cppdebug_mcp` launches such a program,
stops at a line, steps and shows locals with no change on its side.
- There is no debug profile that implies `-g`; the IDE passes it itself.
- For the IDE to do: a source breakpoint on a line compiled in several places stays pending and never stops, because the
  engine calls `` `file:line` `` ambiguous there. A `defer` body is such a line, and so is an inlined message at `-O2`.
  `IDebugSymbols3::GetSourceEntriesByLine` lists the places (once plain and once with `DEBUG_GSEL_INLINE_CALLSITE`), as
  `tests/debuggerTests.cpp` does.
- The PDB has Natvis for bob's types, which the engine applies by itself. Container and optional types have C++-style names
  there (`array<int32>`), and a module's types its name (`geometry.Point`).
- Not built: `.bobmeta` and the `.bobdb` sidecar, which build on this, and DWARF for QEMU's gdbstub
  (`bob-proposal-debugging.md` §1).

## 2. JSON diagnostics
**Built 2026-12-21:** `--diagnostics=json` (P12-29), and pushed by `--serve` while typing (P12-28). Two differences from
the proposal below: the file is `path`, and a note is a line of its own with severity `note` rather than inside an
error. The driver's own errors stay text (item 6).
- `--diagnostics=json`: one JSON object per line, so the IDE can stream it.
- Each diagnostic: `file`, `range` (start and end line and column), `severity`, `code`, `message`, `notes` (each with
  its own location), `fixes` (each a `range` and the replacement text).
- Fix-its with ranges let the IDE apply them as edits instead of showing "replace 'X' with 'Y'" as text.
- The same output serves the IDE's Problems, its MCP problems tool and the Claude panel.

## 3. An imports query
**Partly built:** `--make --depfile=app.d` writes a Makefile rule naming every file the build read, resolved with bobc's
own search. Missing: a query that doesn't build, as JSON, saying which import each file belongs to. Python's
`Unit.imports` gives the names only.
- `bobc --deps <file.bob> [--module-path=...]`, JSON: the unit's kind and name, and each import with the file bobc
  resolved it to (`.bob` source or prebuilt `.bobi`), using exactly the compiler's search order.
- The IDE then asks bobc instead of keeping its own copy of the lookup rules, which can drift.

## 4. Interface search order
**Partly built:** `--make` tells each compile exactly which interface to read (`--module-interface=name=file`, which a
build system can pass itself), so an old `.bobi` can't hide a fresh one. Missing: without those options the order is
still the one below, with no warning.
- Today an import is looked up in the source's own folder before `--module-path`. A `.bobi` left beside the sources
  (from a manual build) shadows the fresh one the build wrote into the output folder, which is on `--module-path`.
- Options:
  - explicit `--module-path` entries first, the source's folder last;
  - or keep the order but warn when an interface is found in more than one place with different fingerprints.
- The first is simpler to reason about; the warning is the smaller change.

## 5. Stale importers and fingerprints
**Partly built:** `--make` rebuilds a module when its own source changed or when the fingerprint of an interface it was
compiled against did, and `-v` says why. Missing: a query that answers without building.
- bobc records, in each `.bobi`, the fingerprints of the interfaces it was compiled against, and names stale
  importers when it meets one, but doesn't rebuild them and offers no query.
- Since 2026-12-27 `--make` also rebuilds what another `bobc` built, and `sema.otherCompiler` warns about such an import
  (P12-43, P12-44).
- A query (`bobc --fingerprint file.bobi`, or `--check-stale file.bob`) would let the IDE rebuild only importers whose
  recorded fingerprint changed. Today it compares timestamps, which rebuilds importers after any change to a module,
  even when its interface is unchanged.

## 6. Codes on driver errors
**Not built:** the driver's errors have no code, `--make`'s included, and stay text under `--diagnostics=json`.
- Driver errors (`bobc: error: ...`, e.g. a missing input or a bad flag) carry no code, unlike the front end's
  `[sema.xxx]` diagnostics. A `driver.*` code on each makes them filterable and explainable like the rest.
