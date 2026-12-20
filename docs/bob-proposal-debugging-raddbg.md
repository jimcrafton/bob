# bob: debugging proposal, part 2 — ideas from the RAD Debugger

Status: draft for discussion, 2026-12-20. Follows `bob-proposal-debugging.md` (part 1); section numbers like §4 refer to part 1. Everything is **[Proposed]** unless marked **[Open]**. Based on reading the source of EpicGames/raddebugger at its current `master` (`src/lib_rdi/rdi.h`, `rdi_parse.c`, `src/lib_raddbg_markup/raddbg_markup.h`, `src/raddbg/raddbg.mdesk`). Nothing was built or run.

## 1. What raddebugger is, briefly

- A native x64 debugger (Windows, early Linux), MIT licensed, alpha.
- It never debugs from PDB or DWARF directly. It converts them **on demand, in a separate process**, into its own format, **RDI** (RAD Debug Info), and caches the result. The RAD Linker can also write RDI directly, next to a normal PDB.
- `lib_rdi` (format + parser) is standalone C with no dependencies, about 4,800 lines. `lib_rdi_make` builds RDI files. `radbin` converts and dumps them.
- Expressions go through a real compiler pipeline (lex, parse, type-check, IR, IR evaluation) that runs in the debugger. Visualization is done by composable **view rules** (`slice`, `array`, `list`, `bitmap`, …), not Natvis. Natvis is still a TODO in raddbg.
- Programs can talk to the debugger through `raddbg_markup.h`: strings placed in a `.raddbg` image section, and special exception codes raised at run time.

## 2. Format ideas worth taking for `.bobmeta` / `.bobdb`

Part 1's chunk container already has the right shape (header, chunk table, RVAs, no pointers). RDI adds these refinements.

### 2.1 Every table is an array of fixed-size records, addressed by `u32` index, and index 0 is a nil record
Every RDI table starts with an all-zero element. A bad or out-of-range index returns that element, so readers never null-check, and a corrupt file degrades to blank output instead of a crash. Strings are `u32` indices into one string table; variable-length lists are runs in a shared `IndexRuns` table.
**For bob:** adopt this for every sidecar chunk. It also fits the soft-failing reader in `coffobj.cpp`.

### 2.2 Address lookups are "vmaps"
A vmap is a sorted array of `{voff, idx}`: binary search an address, get the index of the unit, scope or global that covers it. RDI has one per kind (`UnitVMap`, `ScopeVMap`, `GlobalVMap`).
**For bob:** `METH` (§4) becomes a record table plus a vmap: RVA → method record (class, selector, kind, span). `BLKS` gets its own vmap so "which block am I in" is one search.

### 2.3 Prebuilt name maps
RDI ships hash tables keyed by name for procedures, types, link names, source paths and units, so a debugger can search by name without building indexes at load time.
**For bob, this is the most useful addition:** a `NAMS` chunk with maps for
- selector → every implementing method (Smalltalk's *implementors of*),
- class name → class record, protocol → conforming classes,
- site kind → sites (every `fail` in the module).
This lets `cppdebug` offer "break on all implementors of `draw:`", "go to class", and MCP tools like `bob_implementors`, cheaply.

### 2.4 Reverse line maps
`SourceLineMaps` go from file + line to code addresses, precomputed, so setting a breakpoint on a line is a lookup, not a scan of every line table. bob can keep lines in the PDB for now (part 1, §4); add this only if bob tools set breakpoints from the sidecar.

### 2.5 Scopes, containers and inline sites
Each symbol has a *container* (a type, a scope or a namespace). Scopes form a tree per procedure, and a scope can carry an *inline site* (the inlined function's name, type and its own line table).
**For bob:** methods' container is their class, blocks' container is a scope in the home method. Synthesized accessors and small sends will be inlined everywhere, so `METH` needs inline records too, or frame names (§5.2) lose `Window>>frame` as soon as the optimizer runs. **[Open]** whether LLVM's CodeView inlinee records are enough and bob only adds the bob name per inlinee.

### 2.6 Compact locations
An `RDI_Location` is one `u64`: a kind in the top byte, and either a register + offset, a module offset, a TLS offset, or an offset to a small stack-machine bytecode. A location *set* gives different locations for different address ranges.
**For bob:** use the same packing for captured-variable locations in `BLKS` (box pointer in the block, offset inside the box), so the reader shares one decoder with the evaluator.

### 2.7 Per-chunk compression and 64-bit internal offsets
Each RDI section records its encoding (unpacked, LZB, zstd) and both sizes. All offsets inside the file are 64-bit; the README points out that very large PDBs overflow their 32-bit tables.
**For bob:** add `encoding` and `unpackedSize` to the sidecar's chunk record, and use `u64` file offsets in the sidecar (RVAs stay `u32`). `.bobmeta` in the image stays uncompressed.

### 2.8 What not to copy: no extensibility
RDI's section table is indexed by section kind, with no kind field, and the encoding version is 27 and still changing. Unknown sections can't be added by a third party. bob's tagged chunks (`kind, rva, size`) are better here; keep them.

## 3. Should bob just emit RDI?

| Option | Gain | Cost |
|---|---|---|
| Emit only PDB (+ sidecar), as in part 1 | raddbg already converts the PDB, so bob programs debug in raddbg with C-like names and types today | none |
| Also emit an RDI file from bobc, with `lib_rdi_make` | no conversion delay, bob names in raddbg | tracks an unstable format; nowhere to put bob-only data |
| Make `.bobdb` an RDI file plus bob chunks | one file | impossible without forking the format (§2.8) |

**Proposed:** stay with part 1. Revisit emitting RDI only if raddbg becomes a main bob debugger. Its type views (§4.2) give most of the benefit without it.

## 4. Visualization ideas

### 4.1 Views as expressions, not format strings
raddbg's view rules are functions applied to an expression, and they compose:
`slice(x)`, `array(ptr, count)`, `list(head, next)`, `omit(x, a, b)`, `only(x, a)`, `rows(x, e1, e2)`, `columns(x, …)`, `sequence(n)`, `range1(x, min, max)`, `hex`/`bin`/`oct`, `text`, `disasm`, `memory`, `bitmap`, `color`, `geo3d`. Generic types match with `?`: `std::vector<?>`.
**For bob:** make part 1's `@[debugDisplay:]` the summary line, and add `@[debugView: …]` with an expression in this style, written in bob syntax and checked by bobc against the class:
```
@[debugView: (pixels viewAs: #bitmap width: width height: height format: format)]
Image subclass: Bitmap ...
```
`bitmap`, `color` and `geo3d` views are directly useful for newui and the Blend2D work (images, colours, paths, render targets).
bob's own slices, optionals and error unions need no rule: `TYPS` already says what they are.

### 4.2 Type views stored in the image, as text
`raddbg_type_view(Type, expr)` puts a string like `type_view: {type: ```Type```, expr: ```…```}` into a `.raddbg` section of the image. raddbg reads it when the module loads. That is the whole mechanism.
**For bob:** bobc can generate these from `TYPS` and `@[debugView:]` into a `.raddbg` section in debug builds, in the same pass that writes Natvis. One source, three readers: VS/WinDbg/`cppdebug` (Natvis), raddbg (`.raddbg`), bob tools (`DISP`). This bends part 1's rule 1 (debugger-only data lives in the sidecar); it is a few KB in debug builds only. **[Open]** confirm raddbg reads `.raddbg` from DLLs, not only the main exe.

## 5. Runtime → debugger channel

`raddbg_markup.h` shows a small, useful protocol:

| Markup | Mechanism | bob use |
|---|---|---|
| `raddbg_is_attached()` | reads one byte in a dedicated `.rdbgia` section; the debugger writes 1 into it on attach | the runtime checks it cheaply, e.g. to keep a longer error-return trace (§5.3) or turn on the flight recorder (§5.9) only under a debugger |
| `raddbg_thread_name` | the standard MSVC `0x406D1388` exception, so every debugger understands it | name every bob task's thread; also call `SetThreadDescription` |
| `raddbg_thread_color` | private exception code | colour tasks by pool in `cppdebug`'s thread list |
| `raddbg_load_module(ptr, size, name, dbgPath)` | private exception with the base, size and debug-info path | **`Library loadImage:`** (P12-20): the Windows loader never sees these images, so dbgeng and VS don't either. Raising one event per loaded image is how a debugger learns about them. This is the Windows counterpart of the GDB JIT interface in §5.10. |
| `raddbg_annotate_vaddr_range(ptr, size, label)` | private exception | label allocator arenas, task stacks, GPU upload buffers in memory views and crash dumps |
| `raddbg_add_breakpoint(ptr, size, r, w, x)` | private exception | data breakpoints set from bob code (`watch: window frame`) |
| `raddbg_entry_point` | string in `.raddbg` | tell the debugger to stop at bob's `main` rather than the C runtime's |

All of these are "the target tells the debugger", so they keep part 1's rule 5 (no code runs in the target on the debugger's behalf).

**Proposed:** define a bob debugger-event protocol: one exception code (e.g. `'BOB\x01'`), a small header with event kind and version, and payloads for *module loaded/unloaded*, *task created/renamed/ended*, *range annotated*, *error escaped to top level*. `cppdebug` handles them in its dbgeng exception callback and continues the exception. bobrt also raises raddbg's codes for module load, thread name and annotations, so raddbg shows the same thing. Under no debugger, `RaiseException` with no handler is costly, so every event is guarded by the is-attached byte.

**[Open]** The kernel has no `RaiseException`; the equivalent is the in-memory module table plus a breakpoint-on-update function (GDB JIT style), as in §5.10.

## 6. Debugger architecture ideas for `cppdebug`

- **Convert in another process, cache by build ID.** A bad PDB or sidecar can't crash the debugger, and conversion doesn't block the engine thread. For `cppdebug` this means loading `.bobdb` off the engine thread, keyed by GUID+age, with an async "symbols pending" state in snapshots.
- **The evaluator is a compiler to an IR, interpreted in the debugger.** That is what §5.4 needs: compile bob expressions to a stack IR (RDI's eval ops are a good reference: memory read, register read, frame offset, module offset, TLS offset, *object offset*, arithmetic, conversions), with the effect check from `EFCT` at type-check time.
- **A dumper from day one.** `radbin --dump` is how RDI is debugged. Write `bobdump` (text dump of `.bobmeta` and `.bobdb`) before the `cppdebug` reader.
- **Fuzzy search across all symbols** runs asynchronously in `dbg_info`. With `NAMS` (§2.3), `cppdebug` can offer a "go to method" box over every loaded module.

## 7. Changes to part 1

1. §4 chunk record: add `encoding`, `unpackedSize`; `u64` file offsets in the sidecar. Nil element at index 0 in every table.
2. §4: `METH` and `BLKS` get vmaps; add inline-site records; `BLKS` uses RDI-style packed locations.
3. §4: new chunk `NAMS` (selector → implementors, class name → class, protocol → conformers, site kind → sites).
4. §5.1: add `@[debugView:]` with composable views; bobc also writes a `.raddbg` section in debug builds.
5. §5.6, §5.10: add the bob debugger-event protocol (§5) with the is-attached byte, and use it for `loadImage:` modules on Windows.
6. §7 order of work: `bobdump` goes in step 2, before the `cppdebug` reader.

## 8. To verify

- That raddbg debugs a current bob PDB acceptably (frame names containing `>>` and `:` included).
- That raddbg reads `.raddbg` type views from DLLs and from images it learns about through `raddbg_load_module`.
- That dbgeng reports first-chance exceptions with private codes to `cppdebug`'s callback without the user seeing a break, and what that costs per event.
- That LLVM's CodeView inlinee records survive for bob code, so §2.5 needs only names.
