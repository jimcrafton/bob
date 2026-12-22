# bobc changes the IDE needs

Status: proposal, 2026-12-20. Collected while building bob support in the codetools++ IDE (cpp_codetools,
`docs/ide-bob-plan.md`, phases B-0 to B-2, against bob `abc8ef9`). Each item is something the IDE had to work around.
Nothing here is built.

| # | Change | Why | Priority |
|---|---|---|---|
| 1 | Debug info (`-g`) | No PDB or line tables today, so no breakpoints, stepping or locals. Blocks B-6 and `bob-proposal-debugging.md`. | High |
| 2 | JSON diagnostics | Fix-its have no location; the IDE parses text. | High |
| 3 | An imports query (`--deps`) | The IDE re-derives imports from its own lexer outline and copies bobc's lookup order. | Medium |
| 4 | Interface search order | A stale `.bobi` beside the sources hides the one the build just wrote. | Medium (a trap) |
| 5 | Stale importers and fingerprints | bobc names stale importers but has no query, so the IDE rebuilds by timestamps. | Medium |
| 6 | Codes on driver errors | `bobc: error: ...` lines have no `[code]`. | Low |
| 7 | `bobc --serve` (**built 2026-12-21**, docs/serve.md) | The front end for the IDE while typing: diagnostics (fix-its with ranges, which also covers most of #2 for editors), outline, definition, hover. | Done |

## 1. Debug info
- `-g` (implied by a debug profile): CodeView line tables, functions, locals and types from LLVM's debug metadata,
  and `/DEBUG` to lld-link so a PDB is written beside the image with the `RSDS` record.
- This is the baseline `bob-proposal-debugging.md` §1 assumes ("CodeView + PDB"); it doesn't exist yet. Natvis,
  `.bobmeta` and the `.bobdb` sidecar build on it.
- Freestanding and UEFI targets: DWARF as well, for QEMU's gdbstub (§1 of the debugging proposal).

## 2. JSON diagnostics
- `--diagnostics=json`: one JSON object per line, so the IDE can stream it.
- Each diagnostic: `file`, `range` (start and end line and column), `severity`, `code`, `message`, `notes` (each with
  its own location), `fixes` (each a `range` and the replacement text).
- Fix-its with ranges let the IDE apply them as edits instead of showing "replace 'X' with 'Y'" as text.
- The same output serves the IDE's Problems, its MCP problems tool and the Claude panel.

## 3. An imports query
- `bobc --deps <file.bob> [--module-path=...]`, JSON: the unit's kind and name, and each import with the file bobc
  resolved it to (`.bob` source or prebuilt `.bobi`), using exactly the compiler's search order.
- The IDE then asks bobc instead of keeping its own copy of the lookup rules, which can drift.

## 4. Interface search order
- Today an import is looked up in the source's own folder before `--module-path`. A `.bobi` left beside the sources
  (from a manual build) shadows the fresh one the build wrote into the output folder, which is on `--module-path`.
- Options:
  - explicit `--module-path` entries first, the source's folder last;
  - or keep the order but warn when an interface is found in more than one place with different fingerprints.
- The first is simpler to reason about; the warning is the smaller change.

## 5. Stale importers and fingerprints
- bobc records, in each `.bobi`, the fingerprints of the interfaces it was compiled against, and names stale
  importers when it meets one, but doesn't rebuild them and offers no query.
- A query (`bobc --fingerprint file.bobi`, or `--check-stale file.bob`) would let the IDE rebuild only importers whose
  recorded fingerprint changed. Today it compares timestamps, which rebuilds importers after any change to a module,
  even when its interface is unchanged.

## 6. Codes on driver errors
- Driver errors (`bobc: error: ...`, e.g. a missing input or a bad flag) carry no code, unlike the front end's
  `[sema.xxx]` diagnostics. A `driver.*` code on each makes them filterable and explainable like the rest.
