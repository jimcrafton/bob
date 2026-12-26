# bob: tooling libraries (one front end for bobc, codetools and other tools)

Status: spec for implementation in the bob repo, written 2026-12-25 against bob `40ab20b`. Built the same day, steps 1-9; section 11 has the result.
Written for whoever implements it there; it needs no other context.

The aim is clang's arrangement: `clang` is a thin program over `clangAST`, `clangSema` and `clangTooling`, and other
tools link the same libraries. `bobc` becomes one client of bob's libraries, codetools another.

## 1. Where bob is today

| clang | bob | State |
|---|---|---|
| `clangLex`, `clangParse`, `clangAST` | `bobSyntax` | Shared, no LLVM |
| `clangSema` | `bobSemantic` | Shared, no LLVM |
| `clangTooling`, clangd's core | `bobServe`: `Workspace` | Plain C++ API, but in one library with the JSON server |
| `clangCodeGen` | `bobCompiler` | Needs LLVM; tools don't want it |

### What was measured
A throwaway project outside both repos built only `src/syntax`, `src/semantic` and `src/serve` (RelWithDebInfo, MSVC):
- They build and link without LLVM, in about 12 s. `workspace.h` compiles as C++17 (codetools is C++17).
- bob's 176 `.bob` files, opened then diagnostics and classes for each: about 60 ms in-process, 110 ms through
  `bobc --serve`. Speed is a bonus, not the reason for this.
- Two `Workspace`s on two threads gave the same number of types.

### Four faults found, to fix as part of this
1. **Answers depend on the order of the questions.** `analyzed()` calls `openInterfaces()`, which analyzes every other
   open document while the first is still marked as being analyzed. Open `shapes` (a module) and `app` (imports it), then
   ask for `shapes` first: `app` is analyzed without `shapes`, and the wrong result is kept:

   | | Problems reported in `app` |
   |---|---|
   | Ask `app` first | 0 (right) |
   | Ask `shapes` first | 2, starting with `can't find module 'shapes'` |
   | Either order, `importersOf()` called after each `open` | 0 |

   `Server` always calls `importersOf()`, so `--serve` doesn't show it. A library client would.
2. **Recursion over documents.** The same code nests one analysis per open document: 1000 open modules overflow a 1 MB
   stack (300 are fine; 1000 are fine with 16 MB).
3. **No nesting limit.** An expression in 1000 nested parentheses overflows a 1 MB stack (300 are fine; 10000 are fine
   with 16 MB). In a compiler that ends one process; in an IDE it ends the user's session.
4. **Paths are read in the ANSI code page.** `std::filesystem::path(std::string)` and `path.string()` don't use UTF-8 on
   Windows, but the strings are UTF-8. An import next to a file in `café_日本` isn't found. **bobc has this bug today**
   (`bobc -c` there reports `sema.importNotFound` with the `.bobi` in the folder).

## 2. Libraries after the change

```
bobSyntax      lexer, parser, AST, diagnostics              no LLVM
  bobSemantic  analyzer, semantic model, query::Session     no LLVM
    bobTooling Workspace: documents and answers             no LLVM   <- new; what tools link
      bobServe JSON around bobTooling                       no LLVM
      codetools, bob.pyd (later), other tools
    bobCompiler  codegen, driver                            LLVM
bobc = bobCompiler + bobServe
```

CMake aliases: `bob::syntax`, `bob::semantic`, `bob::tooling`.

Rules:
- `bobTooling` depends on `bobSemantic` only. No JSON, no iostream protocol, no LLVM, no process or console use.
- `bobServe` holds nothing but the protocol: JSON values, parameter checks, the queue, notifications.
- `bobc --serve` stays, for other editors.

### Files

| Now | After |
|---|---|
| `src/serve/workspace.h` (structs) | `src/tooling/include/bob/tooling/types.h` |
| `src/serve/workspace.h` (`Workspace`) | `src/tooling/include/bob/tooling/workspace.h` |
| (new) | `src/tooling/include/bob/tooling/version.h` |
| `src/serve/workspace.cpp`, `classes.cpp`, `sourceText.h` | `src/tooling/` (private) |
| `serve::problemsOf` | `src/tooling/problems.{h,cpp}` (private to bob; the driver uses it) |
| `src/serve/json.*`, `server.*` | stay; `diagnosticLines`, `optionsFrom`, `runStdio` stay in `bob::serve` |

Move the files with `git mv`-style history in mind: move first, edit second (§8).

## 3. Public API (`bob::tooling`)

Today's structs move unchanged from `bob::serve` to `bob::tooling`: `Options`, `Position`, `Range`, `Fix`, `Problem`,
`Completion`, `Completions`, `OutlineItem`, `Location`, `Hover`, `TypeUse`, `FieldItem`, `ParameterItem`, `MessageItem`,
`TypeItem`. One change: `Problem::severity` becomes `bob::tooling::Severity` (`error`, `warning`, `note`), so `types.h`
needs no compiler header.

```cpp
#pragma once
#include "bob/tooling/types.h"

namespace bob::query { class Session; }

namespace bob::tooling {

class Workspace {
public:
    Workspace();
    ~Workspace();
    Workspace(Workspace&&) noexcept;
    Workspace& operator=(Workspace&&) noexcept;
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    void setDefaults(Options options);          // for documents opened later
    const Options& defaults() const;

    // Each returns the other open documents whose answers may differ now (they import this one, directly or through
    // another open module).
    std::vector<std::string> open(const std::string& path, std::string text, int64_t version,
                                  std::optional<Options> options = std::nullopt);
    std::vector<std::string> change(const std::string& path, std::string text, int64_t version);
    std::vector<std::string> close(const std::string& path);
    bool isOpen(const std::string& path) const;
    std::vector<std::string> openPaths() const;

    int64_t version(const std::string& path) const;
    std::vector<Problem> diagnostics(const std::string& path);
    bool hasSyntaxError(const std::string& path);      // classes() is then from the syntax only
    std::vector<OutlineItem> outline(const std::string& path);
    std::vector<TypeItem> classes(const std::string& path);
    std::vector<Location> definition(const std::string& path, Position position);
    std::optional<Hover> hover(const std::string& path, Position position);
    Completions complete(const std::string& path, Position position);

    // The analysis behind the answers. To use it, link bob::semantic and include its query.h.
    std::shared_ptr<const query::Session> session(const std::string& path);

    static std::string keyOf(const std::string& path);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
```

### Contract (goes in `docs/tooling.md`)
- **Encoding.** Text and paths are UTF-8, in and out. Positions are 1-based with columns in code points; offsets are
  UTF-8 bytes. Ranges are end-exclusive.
- **Order.** The same open documents give the same answers, whatever order they were opened or asked about in.
- **Threads.** A `Workspace` is used by one thread at a time; several can be used at once on different threads. No
  mutable global state in the three libraries. A `Session` handed out is immutable and outlives the document.
- **Stack.** Callers run on a thread with at least 8 MB of stack. No input overflows that, in Debug or Release.
- **Errors.** A path that isn't open throws `std::out_of_range`. Bad source never throws: it gives problems. Nothing
  exits, aborts, or writes to stdout or stderr. After any exception the workspace is still usable.
  - **No crash on bad input, by design.** Nothing in `bobSyntax`, `bobSemantic` or `bobTooling` calls `abort`, `exit`,
    `std::terminate` or a bare `assert` on input it was given. Invariant checks use `BOB_INVARIANT(cond, "what")`: in
    these three libraries it throws `bob::tooling::InternalError` (derived from `std::logic_error`, with file and line);
    in `bobc`'s own code (driver, codegen) it may still abort, so a compiler bug stays loud. The three
    libraries have no asserts today (checked 2026-12-25), so it's there for new checks.
  - **No `noexcept` on a path that can throw** (a throw through `noexcept` calls `std::terminate`). The three
    libraries have none today; `Workspace`'s move operations (above) only move a pointer.
  - Out of memory is `std::bad_alloc` like any other exception; no new-handler that exits.
  - After any exception the document whose request threw is re-analyzed from scratch on its next change; other documents
    are unaffected.
- **Files.** It reads only imported `.bobi` files and, for `definition`, module sources. It writes nothing.
- **Copies.** Answers are plain values that hold no pointer into the workspace.

`importersOf()` leaves the public API: a caller must not need to remember it. `Server` pushes diagnostics for what
`open` / `change` / `close` return, in the order `importersOf` gives today.

### Why the header is shaped this way
- **`bob/tooling/` prefix.** Today's include folders are public and hold names like `workspace.h`, `types.h`,
  `query.h` and `analyzer.h`. codetools has its own `Workspace.h` (two of them), and Windows ignores case. A tool must
  see only `include/`.
- **`Impl`.** `workspace.h` includes `diagnostics.h` and `query.h` now, which would bring those folders back.
- **C++17 in the public headers.** The library itself stays C++20.

### Version (`bob/tooling/version.h`)
```cpp
inline constexpr int kApiVersion = 1;      // raised when the public headers change incompatibly
const char* bobVersion();                  // PROJECT_VERSION
const char* frontEndId();                  // hash of the sources of bobSyntax, bobSemantic and bobTooling
```
- `PROJECT_VERSION` is `0.1.0` for every build, so it can't say whether an IDE and a `bobc` match. `frontEndId()` can.
- Make it at build time, not configure time: a custom command that depends on those source files and writes a small
  `.cpp` only when the hash changes. Normalize `\r\n` to `\n` first.
- `bobc --version` keeps its first line (`bobc 0.1.0`) and adds a second: `front end <id>`.

## 4. The four fixes, precisely

### 4.1 Analysis order (faults 1 and 2)
Replace the recursion with a plan made before analyzing:
1. For each open document keep a **header**: unit kind, unit name, imported names. Get it from parsing the text only;
   cache it until the text changes.
2. To analyze document D: from the headers, collect the open modules D imports, directly or through other open modules.
3. Order them so imported modules come first, with a loop, not recursion.
4. Analyze in that order whatever has no session. Give each one `AnalyzeOptions::interfaces` for **its own** import
   closure only, not for every open module.
5. **Import cycles:** a module in a cycle doesn't get the in-memory interfaces of the others in that cycle; they come
   from their `.bobi`, or are not found. The result must not depend on order.
6. Two open documents with the same module name: the one whose `keyOf(path)` sorts last wins, as today.

`open`, `change` and `close` drop the session, interface text and interface files of the document **and** of every open
document that reaches it through imports. For a renamed module, use the name before and after. For `close`, dependents go
back to the `.bobi`. An import that wasn't found counts as an import: opening that module later re-analyzes the importer.

Result: asking about one document analyzes that document and what it imports, not the whole folder.

### 4.2 Nesting limit (fault 3)
- The parser counts nesting (parentheses, blocks, brackets, nested types, nested statements). Past a limit it reports
  `parse.tooDeep` once ("nested more than N levels deep"), makes an `Error` node, skips to the matching close and goes on.
- Suggested N: 256. No file in the repo may hit it.
- Long flat chains (`a + b + c ...`, long cascades) also build deep trees in some parsers. Check with 5000 operands: it
  must work, or give `parse.tooDeep`.
- Link `bobc` with `/STACK:8388608` so the compiler meets the contract too.
- Document the limit in `docs/grammar.md` and the code in `docs/tooling.md`.

**Recursion over declarations.** The analyzer also recurses from one declaration to the next, and a parser limit doesn't
bound that. Each place needs a depth limit or a loop, and a cycle check. Probed 2026-12-25 through `--serve` (Debug, 8 MB stack
unless noted):

| Chain | Overflows at | Cycle |
|---|---|---|
| aliases and distinct types | 5000 | `sema.recursiveType` |
| class `inherits` | 5000 | `sema.recursiveClass`, then **never ends** if a class in the cycle has a message: the link up stays |
| protocol `inherits` | 5000 | `sema.recursiveClass` |
| handles | 5000 | `sema.recursiveType` |
| records, class fields | 5000 | reported |
| constants using constants | 5000 (Release too) | `sema.constantCycle` |
| messages calling messages (escape, failure and `@[noalloc]` analysis) | 1000 (Release: 5000) | fine: recursion is ordinary code |

### 4.3 UTF-8 paths (fault 4)
- Add two helpers to `bobSyntax` (`source/pathText.h`): `pathFromUtf8(std::string_view)` and
  `utf8FromPath(const std::filesystem::path&)`.
- Use them everywhere the three libraries turn a string into a path, or back. Seen in: `workspace.cpp` (`inSource`),
  `analyzerModules.cpp` (lines 168-260), `query.cpp` (`analyzeFile`). Opening an `ifstream` or calling `exists()` with a
  `std::string` is the same mistake.
- `bobc`'s arguments should already be UTF-8 through `llvm::InitLLVM`; confirm that, then check the driver's own paths
  (output, `--make`, `--module-path`, `--depfile`) the same way.

### 4.4 Completion while typing (added 2026-12-25)
Found by using the IDE: typing `Console ` offers nothing. There are two causes. Tried in codetools' `bob_classes_demo`,
with the caret at the end of a new line before `return 0;`:

| Typed | Now | Same line ending in `;` | Wanted, without the `;` |
|---|---|---|---|
| `canvas ` | nothing | `areaOf:`, `copy`, `summary` | the same three |
| `Color ` | nothing | `red`, `green`, `blue` | the same three |
| `can` | nothing | `canvas` | `canvas` |
| `Console ` | nothing | nothing (receiver `Console`) | `print:`, `printLine:`, `error:`, `readLine`, `writeTrace`, `trace` |
| `Con` | nothing | nothing | `Console` |

**Cause 1: a syntax error turns analysis off.** `Session::analyze` skips `sema::analyze` when parsing gave any error, and a
line being typed is nearly always one.
- **Needed now:** `complete()` answers from a repaired private copy of the text. Up to the caret the copy is the
  document's text, so offsets there stay valid; after it, close what the unfinished statement leaves open (a name when an
  expression is missing, then `)` or `]`, then `;`). Analyze the copy with the same options and interfaces.
  - It never touches the document's own session, version, diagnostics or interface.
  - Cache it for the statement being typed, so each further letter of the same word doesn't analyze again.
  - If the text elsewhere has syntax errors too, still answer as far as possible (next point).
- **Better, and wanted later for all answers:** analyze a tree that has `Error` nodes: skip the broken statement or member
  and check the rest, as clang does. Errors that only follow from an `Error` node aren't reported. If this is done
  first, the repaired copy may not be needed. The compiler still refuses to generate code after a syntax error.
  `Workspace::hasSyntaxError` keeps its meaning.

**Cause 2: built-in types' messages are only in code.** `Console`, `Clock`, `File`, `Library`, `string`, `array`, `hashtable`,
`set`, numbers and the rest check selectors in `analyzerIo.cpp`, `analyzerContainers.cpp` and others, with the names
repeated in message texts (`consoleMessages`).
- Put them in one table: type, selector, class or instance side, parameter types, result.
- `complete()`, the analyzer's "it understands ..." texts and, where practical, the checks themselves read that table.
- Names in scope include the built-in type names that can receive a message (`Console`, `Clock`, ...).

## 5. Building the libraries without LLVM

`option(BOB_TOOLING_ONLY "Build only bobSyntax, bobSemantic and bobTooling (no LLVM)" OFF)`. When it is ON:
- `project()` enables only `CXX` (no `ASM_MASM`); there is no `find_package(LLVM)`, `checkLlvmAbi`, `llvm-dlltool`,
  `lld-link`, Win32 metadata download, Python, runtime, compiler, import, `bobServe`, `bobc` or benchmarks.
- Tests: only `bobToolingTests` (§6), and only when bob is the top-level project or `BOB_BUILD_TESTS` is set on purpose.
  Nothing is downloaded otherwise.

It must work as a subproject:
```cmake
set(BOB_TOOLING_ONLY ON)
add_subdirectory("D:/code/bob" bob EXCLUDE_FROM_ALL)
target_link_libraries(codetools PRIVATE bob::tooling)
```
So:
- Set `CMAKE_*_OUTPUT_DIRECTORY` only when `PROJECT_IS_TOP_LEVEL`, and use `PROJECT_SOURCE_DIR` / `PROJECT_BINARY_DIR`,
  never `CMAKE_SOURCE_DIR` / `CMAKE_BINARY_DIR`, in what this build reaches.
- `bobTooling` links `bobSemantic` as `PRIVATE`, and its only `PUBLIC` include folder is `src/tooling/include`.
- `bobSyntax`'s `/W4 /permissive- /Zc:__cplusplus` are `PUBLIC` today and would reach codetools' own files. `PRIVATE`
  linking stops that; `bobTooling` must not add public compile options of its own.
- Don't set the runtime library: the parent decides (`/MD`, `/MDd`). Nothing is written into the bob source folder.
- Add presets `x64-tooling-debug` and `x64-tooling-release`.

## 6. Tests

GoogleTest, run directly, as in bob's `CLAUDE.md`.

**Layout.** `tests/toolingTests.cpp` holds the `ServeWorkspace` tests that need no driver; it goes into both `bobTests`
and a new `bobToolingTests` that links only `bob::tooling` and gtest. `serveTests.cpp` keeps `ServeJson`, `ServeServer`
and anything that needs the driver.

**New tests**

| Test | Checks |
|---|---|
| Order | Module and importer, both orders: no problems. A chain of three modules in all six orders: equal answers. |
| Cycle | `a` imports `b` imports `a`: ends, and gives the same answers in both orders. |
| Change flows | `open`, `change` and `close` return the right dependents: direct, through another module, a renamed module, an import not found before. |
| Only what's needed | Asking about one of 1000 open unrelated modules analyzes one document (count through a test hook or timing-free counter). |
| Many documents | A chain of 1000 modules, each importing the one before, on an 8 MB thread. |
| Deep nesting | Parentheses, blocks, brackets and types at 255, 257 and 100000 levels; 5000 operands. On an 8 MB thread, Debug and Release. |
| Paths | Folder `café_日本` (written as code points): import found, `definition` goes to the module's source with a UTF-8 path. The same through `bobc -c`. |
| Threads | Four threads, a workspace each, over `tests/programs`: the answers equal a single-threaded run's. |
| Session lifetime | A `Session` taken before `change` and `close` is still readable after. |
| C++17 client | `toolingClient17.cpp`, compiled as C++17 with only `bob::tooling`'s include folder. |
| Completion, unfinished line | Every row of the §4.4 table, with and without the `;`. Also inside `(`, as an argument (`Console printLine: canvas `), in a block, and as the last line of a message. |
| Completion leaves no trace | Diagnostics, version and classes are the same before and after `complete()`. |
| Built-in messages | For each type in the table, every listed selector is accepted by the analyzer. |
| Half-typed text | Every prefix of a few run programs: no throw, no crash. |
| Invariants throw | A test hook that trips a `BOB_INVARIANT` during analysis: `diagnostics()` throws `InternalError`, and the next request on another document works. |
| No abort | A test (or CMake check) that the three libraries' sources contain no `abort(`, `exit(`, `std::terminate(` or bare `assert(`. |
| Fuzz (required; a target of its own, not in the default build) | A libFuzzer target (`clang-cl -fsanitize=fuzzer,address`) over `Workspace::open` + `diagnostics` + `classes` + `outline` + `complete` at random positions, built with AddressSanitizer and seeded with `tests/programs` and with inputs for deep and cyclic type aliases, long inheritance chains and deep nesting. Run it for 10 minutes once it builds; each crash it finds becomes a regression test and gets fixed. |

**STL hardening.** The test and fuzz builds set `_MSVC_STL_HARDENING=1`; the libraries codetools links never do, because a
hardened failure is a `__fastfail`, which nothing can catch.

**No change in `--serve`.** Before starting, save what `bobc --serve` answers for all of `git ls-files '*.bob'`: `open`
each, then `diagnostics`, `outline` and `classes` for each. After each step compare byte for byte. The only
differences allowed are ones that §4 explains; list them in the tracker note.

## 7. Not part of this
- `references`, `prepareRename` and `rename`: built since, in `bobTooling` and `--serve` (`docs/tooling.md`, "References,
  and the symbols behind them" and "Rename"). Changing a message's number of keywords (change signature), extracting and
  moving code are still open.
- Python bindings of `Workspace`. The plain structs keep that easy.
- Incremental analysis inside a document, and skipping importers when a module's interface text didn't change.
- Cancelling an analysis that is running.
- A `libbob.dll` with a C interface. Only worth it when a client can't build with the same compiler.
- Compile-time evaluation: it needs the JIT, so its diagnostics still come only from a real `bobc` build.
- Catching hardware faults (access violations, stack overflow): that is the client's job. bob promises only that its own
  code throws rather than aborts.

## 8. Order of work
Each step builds, passes all tests and can be committed alone.

1. **Baseline.** Save the `--serve` answers (§6).
2. **Move.** Create `bobTooling`, move the files and rename the namespace; `bobServe` and `bobCompiler` link it. No
   behavior change: answers identical.
3. **Public headers.** `include/bob/tooling/`, `Impl`, `Severity`, private linking, the C++17 client test.
4. **Analysis order** (§4.1), with the new return values; `Server` uses them.
5. **Paths** (§4.3), then **nesting** (§4.2).
6. **Completion while typing** (§4.4): unfinished lines first, then the built-in table.
7. **`BOB_TOOLING_ONLY`** (§5), presets, `bobToolingTests`.
8. **Version** (§3).
9. **Docs and tracker.** `docs/tooling.md` (the contract, how to link), `docs/serve.md` (where the code is now),
   `docs/building.md` (tooling-only build), `docs/grammar.md`, bob's `CLAUDE.md` layout list; tracker rows from the next
   free P12 number.

Follow bob's own `CLAUDE.md`. The user makes all commits. At the time of writing the user had uncommitted edits in
`src/semantic/analyzerEscape.cpp`, `tests/programs/io/io.bob` and `docs/project-tracker.xlsx`: don't revert or mix them in.

## 9. Done when
- [x] `bobTests` and `bobToolingTests` pass in Debug and Release.
- [x] A tooling-only configure and build works from a clean folder with no `BOB_LLVM_ROOT` set and no network
      (tests off).
- [x] A separate C++17 CMake project builds with the three lines in §5 and prints a file's classes.
- [x] `--serve` answers match the baseline, apart from listed differences.
- [x] `bobc` compiles an importer in a folder with a non-ASCII name.
- [x] Typing `Console ` on a new line offers `printLine:`, through the library and through `--serve`.
- [x] Opening all of bob's `.bob` files and asking diagnostics and classes for each stays under 100 ms in Release
      (about 60 ms today).
- [x] The no-abort test passes.
- [x] The fuzz target ran 10 minutes with no open crash.

Tell codetools: the commit, `kApiVersion`, and any difference from this document.

## 10. What codetools does afterwards (not bob's work)
For context, so the API fits its first client.
- CMake setting `CPPCODETOOLS_BOB_ROOT`; without a bob checkout the IDE still builds, with bob analysis off.
- One `BobService`: a worker thread with an 8 MB stack owns one `Workspace` holding all the folder's `.bob` files, with
  the tabs' unsaved text over the disk's. The editor and the class view share it. Today each runs its own `bobc --serve`.
- It replaces `BobServer` and its JSON parsing, apart from reading `bobc --diagnostics=json` during builds.
- `bobc.exe` is then needed only to build and run. Symbols, squiggles and completion work without a bob root, and the
  IDE no longer holds `bobc.exe` open while bob is being rebuilt.
- It compares `frontEndId()` with the project's `bobc --version` and says so when they differ.
- **Accepted risk:** a crash in the front end ends the IDE, and an endless loop stops bob analysis until restart. That is
  why §4.2 and the half-typed text test matter.

## 11. Result, for codetools
- **Commit:** `8737eeb` or later (later ones may have another front end id). **`kApiVersion`:** 1. **`frontEndId()`:** `4ed81019bc3d5908`.
- **Contract and linking:** [tooling.md](tooling.md). Link `bob::tooling` with the three lines of section 5.
- **Give the calling thread 8 MB of stack.** A test program with Windows' default 1 MB overflowed on bob's own deeply nested
  test files.

Different from this document:
- `definition`, `hover` and `complete` are as in section 3. `InternalError` and `BOB_INVARIANT` have their own header,
  `bob/tooling/internalError.h`, used by all three libraries.
- `frontEndId()` also covers `src/shared/abi.h`, which `bobSemantic` compiles in. Comments count, so another id means other
  sources, not always other answers: warn, don't refuse.
- To use `session()`, link `bob::semantic` in a source file that includes no Windows header: the Windows SDK has a `Query.h`.
- `complete` on an enum's name gives only its members, not `first`, `count`, `fromValue:` or `do:`. It doesn't offer the
  accessors of public fields (`canvas width`), as before.
- In a text with a syntax error, `complete` gives nothing inside a string or a comment.
- Since step 5, `diagnostics` gives some errors once that it used to repeat (in bob's own files: `bootLoader.bob` and
  `modules/app.bob`). Nothing else in the saved `--serve` answers changed.
- Very long chains are slow rather than fatal: thousands of constants that use each other, or classes that inherit each other.
