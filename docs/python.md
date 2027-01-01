# The `bob` Python module

`import bob` gives read-only access to the compiler's semantic model: analyze a `.bob` file, then walk its classes, messages, fields, types and send sites, with the types the compiler inferred and how it implements each send. It's phase 10 of the plan (design §11.4).

```python
import bob

unit = bob.analyze("tests/programs/run/locks.bob")
for cls in unit.classes:
    print(cls.name, "synchronized" if cls.is_synchronized else "")
    for message in cls.messages:
        print("  ", message.selector, [str(p.type) for p in message.parameters], message.result)
        for send in message.sends:
            print("     ", send.line, send.selector, send.kind, send.dispatch)
```
`tools/python/listUnit.py <file.bob> [--sends]` is a complete example: it lists a unit's classes, fields (with their locks), messages and send sites.

## Building
- The module is built from `src/python` with **pybind11** (vendored in `3rdparty/pybind11`, 3.1.0), against a **bundled Python** in `3rdparty/python`: python-build-standalone 3.13 x64, with `include/` and `libs/`. This is the same layout as curvy.
- The Python folder is about 120 MB and isn't tracked (`.gitignore`). Copy it into `3rdparty/python` on each machine.
- When it's missing, `BOB_BUILD_PYTHON` defaults to off. The module isn't built, and `Python.ModuleScriptPasses` is skipped.
- CMake is told to use exactly that Python (`PYBIND11_FINDPYTHON`, `Python_ROOT_DIR`, `Python_FIND_STRATEGY LOCATION`, `Python_FIND_REGISTRY NEVER`, `Python_FIND_VIRTUALENV ONLY`), not whatever is installed.
- The module is set up for Windows only so far: `src/python/CMakeLists.txt` gives the compiler MSVC's options, and the bundled Python is the Windows x64 one.
- The output is `out/build/<preset>/bin/bob.cp313-win_amd64.pyd`. Put that folder on `sys.path` (or `PYTHONPATH`) and use the bundled interpreter, `3rdparty/python/python.exe`:
  ```powershell
  $env:PYTHONPATH = "out\build\x64-release\bin"
  3rdparty\python\python.exe tools\python\listUnit.py tests\programs\run\locks.bob
  ```
- The module links only `bobSyntax` and `bobSemantic`, not LLVM, so it's small and quick to load.

## What it does and doesn't do
- **Parse and analyze, nothing more.** No code is generated and no compile-time code runs, so constants' values aren't available, though their uses are typed.
- Imports are found next to the source file, then in `module_paths`, as with `bobc --module-path=`, platform folders included (`semantics.md`, "Platform folders"): for the system of the file's own platform folder, else the one Python runs on. `analyze_source` has no file to look next to: it searches only `module_paths`, for the system Python runs on. Imports need their `.bobi` interfaces to exist, so build modules with `bobc` first.
- **Analysis always completes.** A unit with errors still has a (partial) model. Check `unit.ok` and `unit.diagnostics`. A unit with a syntax error isn't analyzed: it has its `name`, `kind`, `imports` and `diagnostics`, and the other lists are empty.
- **Read-only.** Nothing in the model can be changed from Python.
- Every object keeps the analysis it came from alive, so values stay valid for as long as Python holds them.

## API
Names are snake_case. A type, class or message that doesn't exist is `None`. Lines and columns are 1-based.

**Functions**
- `bob.analyze(path, module_paths=[], freestanding=False, entry="")` → `Unit`. Raises `ValueError` if the file can't be read. `freestanding=True` is `--profile=freestanding`, with `entry` as the `--entry` symbol.
- `bob.analyze_source(text, path="<source>", module_paths=[], freestanding=False, entry="")` → `Unit`.
- `bob.core_source(path="bob:core/scalar.bob")` → the text of a file of bob's core (semantics.md, "The core"): the scalar types' messages, or with `"bob:core/containers.bob"` `sort` and `sort:` for arrays, fixed arrays and slices. Raises `ValueError` for any other path.
- `bob.__version__`.

**`Unit`:** `path`, `name`, `kind` (`"program"`, `"module"`, `"lib"`, `"fragment"`), `ok`, `diagnostics`, `imports` (module names), `classes`, `records`, `enums`, `messages` (the program's own), `sends` (every send site, in source order), `blocks` (every block literal, in source order), `class_named(name)`.
- Only what the unit itself declares is listed: not imported declarations, and not built-ins like `File`, `IoError` or the reflection meta classes.

**`Class`:** `name`, `namespace` (its namespace path, `""` at unit level), `line`, `column`, `is_protocol`, `is_open` (`@[open]`: other modules may inherit it), `is_abstract` (it can't be constructed: a message is left without a body), `is_shareable`, `is_synchronized` (shareable because every field is `@[atomic]`/`@[mutex]`/`@[spinLock]`), `executor` (the name of the one whose thread uses its objects, from `@[runsOn:]`, or `None`), `superclass`, `protocols`, `subclasses`, `fields` (inherited ones first), `messages` (its own instance messages), `class_messages` (its own `@[static]` ones), `init` and `destroy` (its own, or `None`; not in `messages`, since nothing sends them), `message(selector)` (inherited too, either side).
- Classes and messages compare equal when they're the same declaration and can be dictionary keys.

**`Field`:** `name`, `type`, `owner`, `is_public`, `is_read_only` (in `readable { }`; `is_public` is true too), `lock` (`"atomic"`, `"mutex"`, `"spinLock"` or `None`), `ownership` (`"strong"`, `"weak"`, `"unowned"`), `line`, `column`.

**`Message`:** `selector`, `owner` (`None` for the program's), `is_instance`, `is_private`, `is_open` (subclasses in other modules may override it), `is_abstract` (no body: abstract, or required by a protocol), `is_mutating`, `is_async`, `executor` (the name of the one it runs on, from `@[runsOn:]` on it or its class, or `None`), `is_interrupt`, `is_deferred`, `is_init`, `is_destroy`, `is_extern`, `is_noalloc` (declared or required), `may_allocate` and `allocation_reason` (the effect analysis, `a → b what`), `runs_blocks` (the block parameters it runs), `parameters` (`Parameter`: `name`, `type`), `result` (`None` for none), `failure` (what it fails with, inferred; `None` when it can't fail), `section_errors` (the types that reach its `error` section), `sends` (the send sites in its body, blocks included), `extends` (the type whose `extends` declares it, or `None`), `path`, `line`, `column`.
- `path` is the file that declares it: the unit's own, an imported module's `.bobi`, or one of the core's (`bob:core/scalar.bob`, `bob:core/containers.bob`). `line` and `column` are in that file.

**`Send`:** a message sent somewhere in the unit.
- `selector`, `line`, `column`.
- `kind`: how the compiler implements it, for example `directMethodCall`, `vtableCall`, `dynamicSend`, `staticCall`, `arithmetic`, `containerAt`, `lockOperation` or `taskOperation`. The names are `SendKind`'s in `src/semantic/semanticModel.h`.
- `dispatch`: the text `bobc --explain-dispatch` writes for it, such as `tier 1, direct call to 'Stats>>hit' (the only implementation in the hierarchy below 'Stats')`. It's empty for the sends `--explain-dispatch` leaves out.
- `target`: the `Message` it calls, when it calls one.
- `core`: for a scalar type's message (`a + b`, `n min: 3`), the `Message` that bob's core declares; `target` is `None` then.
- `result`, `operand`: types, or `None`.
- `answers_receiver`: true when the message has no result and the send's value is used, so the value is the receiver (or the class, for a class-side message); `result` is then its type.

**`Type`:** `name` (as bob spells it: `int64`, `array of: string`, `Counter?`) and `kind` (`integer`, `classType`, `optional`, `array`, … : `TypeKind`'s names, except `tuple` for a tuple) and `elements` (a tuple's `(label, Type)` pairs, the label `""` when unnamed; empty for other types) and `parameters` (a block's or C function's `(label, Type)` pairs, the label `""` when unlabelled) and `instance` (for a `Class of: C`, the type C; else `None`) and `core_messages` (what bob's core declares for a scalar type, class side included; empty for other types). `str(t)` is the name, and two types compare equal when they're the same type.

**`Block`:** a block literal, with the same answers as `b meta …` (design §5.5, D18). `type`, `representation` (`"inlined"`, `"function"`, `"stackFunction"`, `"heapClosure"`, `"cFunction"`), `escapes`, `escape_reason` (`""` when it doesn't), `context` (what it captures, as `(name, held)` pairs, held `"reference"`, `"box"` or `"copy"`; a `context:` entry under its own name), `line`, `column`. `Unit.blocks` lists them in source order.

**`Record`:** `name`, `namespace`, `fields` (name and type pairs, in layout order), `line`. **`Enum`:** `name`, `namespace`, `members` (names), `has_payloads` (a payload enum, phase 13), `payloads` (name and type pairs of the members that carry one), `line`.

**`Diagnostic`:** `severity`, `code` (stable, see `docs/tooling.md`), `message`, `path`, `line`, `column`, `fix_its` (a list of `(begin, end, replacement)`: byte offsets into the source and the text to put there). `str(d)` is the compiler's own format.

## Under the hood
- `src/semantic/query.h` is the query API the bindings wrap, usable from C++ tools too.
  - A `Session` owns the source, syntax tree, semantic model and diagnostics of one unit.
  - It lists what the unit declares and its send sites (`sends()`, `sendsIn(message)`), and gives stable kind names (`sendKindName`, `typeKindName`).
- `src/python/bobModule.cpp` is a thin pybind11 layer. Each Python object is the session plus a pointer into its model.
- Tests: `Query.*` (C++), and `Python.ModuleScriptPasses`, which runs `tests/python/moduleTests.py` with the bundled interpreter against the built module.
