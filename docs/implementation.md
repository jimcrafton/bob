# How bob is implemented

This is a guide to the code for people who want to work on bob itself: what happens to a `.bob` file, which part of the C++ does it, what a running bob program rests on, and why LLVM and the other dependencies are there. It explains the shape. The exact rules are in [semantics.md](semantics.md), and the reasons behind the language in [design.md](design.md).

- [The big picture](#the-big-picture)
- [From source to program](#from-source-to-program)
- [One program, stage by stage](#one-program-stage-by-stage)
- [The compiler, in C++](#the-compiler-in-c)
- [LLVM](#llvm)
- [The runtime](#the-runtime)
- [What's written in bob](#whats-written-in-bob)
- [Third-party dependencies](#third-party-dependencies)
- [Where to make a change](#where-to-make-a-change)

## The big picture
bob has three parts:

| Part | Written in | What it is |
|---|---|---|
| The compiler, `bobc` | C++20 | reads bob, decides everything it can while compiling, and writes native code through LLVM |
| The runtime, `bobrt` | C++20 and a little assembly | what a compiled program calls while it runs: memory, reference counts, strings, containers, tasks, traps |
| The core, `scalar.bob` and `containers.bob` | bob | the messages of the scalar types (`int32`, `real64`, `bool`, `char` …) and sorting for arrays, fixed arrays and slices, built into the compiler |

So the runtime itself is **not** written in bob. A bob programmer sees `string`, `array` or `Task` as types with messages, but the compiler turns those messages into inline code or calls to C++ functions. Only the core is bob source, so far.

One idea shapes the compiler: **the analyzer decides, the code generator carries out.** By the time any LLVM code exists, it's settled which implementation every message goes to, where every object lives and which checks are needed. That's why editors and other tools can use the same front end without LLVM.

## From source to program
```mermaid
flowchart TD
    SRC["area.bob"] --> LEX

    subgraph SYN["bobSyntax: src/syntax"]
        LEX["Lexer: tokens, spaces and comments"] --> PAR["Parser: syntax tree"]
    end

    subgraph SEM["bobSemantic: src/semantic"]
        DECL["Declarations: core, imports, then the unit's own"] --> BODY["Bodies: types, sends, failures"]
        BODY --> ESC["Escape analysis: stack or heap"]
        ESC --> EFF["Effects: allocation and reference counts"]
        EFF --> MODEL["SemanticModel"]
    end

    CORE["the core, built into bobc"] --> DECL
    BOBI["geometry.bobi: imported interfaces"] --> DECL
    PAR --> DECL

    subgraph COMP["bobCompiler: src/compiler"]
        CT["Compile-time code, run in a JIT"] --> GEN["Code generator: LLVM IR"]
        GEN --> OPT["LLVM: optimize, then machine code"]
    end

    MODEL --> CT
    OPT --> OBJ["object file"]
    OBJ --> LINK["lld-link"]
    RT["bobrt.lib and kernel32.lib"] --> LINK
    LIBS["geometry.lib: imported modules"] --> LINK
    LINK --> EXE["area.exe"]
    OBJ --> MOD["for a module: area.lib and area.bobi"]
```

The sequence is `Driver::runBobSource` in `src/compiler/driver/driver.cpp`. It reads top to bottom, and is the best place to start reading the code.

| # | Stage | In | Out | Main entry point |
|---|---|---|---|---|
| 1 | Lex | text | tokens, with every space and comment kept | `lexer/lexer.h` |
| 2 | Parse | tokens | syntax tree (`ast::Unit`) | `parser::parseSource` |
| 3 | Analyze | syntax tree, core, `.bobi` files | `sema::SemanticModel` | `sema::analyze` |
| 4 | Run compile-time code | syntax tree and model | constant values, put in the model | `compiletime::evaluate` |
| 5 | Generate | syntax tree and model | `llvm::Module` | `codegen::generateModule` |
| 6 | Optimize and emit | `llvm::Module` | object file | `driver::emitObjectFile` |
| 7 | Link, or archive | object, libraries, runtime | `.exe`, `.dll`, `.efi`; or `.lib` + `.bobi` | `driver::runLink`, `Driver::buildModule` |

The diagram and the table use Windows' names. What differs for `--target=linux` and `--target=macos` is asked of `src/shared/target.h`: the object file is ELF or Mach-O (`area.o`), the linker is `ld.lld` or `ld64.lld`, the runtime is `libbobrt.a` with a stub that stands in for the system's libc or libSystem, the program is `area` without an extension, and a module's library is `libarea.a`.

**Errors stop it between stages.** The parser and the analyzer always run to the end and report everything they find. The driver goes on to the next stage only if there were no errors, so the code generator never sees a wrong program.

**`bobc --make`** adds a step in front: it finds the modules the unit imports, directly or not, and builds those that are out of date, in order. Each goes through the same stages, in `bobc` processes running side by side. See [building.md](building.md#make-mode).

**`bobc --check-targets=`** builds nothing. It runs stages 1 to 4 on the unit and on the source of every module it imports, once for each system in the list, and compares the versions of a module in platform folders (`driver/targetCheck.cpp`, `semantic/versionCompare.cpp`).

### Inside the analyzer
Stage 3 is the largest. `Analyzer::run` in `src/semantic/analyzer.cpp` does this, in order:
1. **Load the core,** then the interfaces of imported modules. Which file an `import` means, platform folders included, is decided in `moduleSearch.cpp`, for make mode and the tools too.
2. **Collect the unit's own declarations,** then work out enums, named types, records and classes, and the messages of each. Bodies wait, so the order of declarations in a file doesn't matter.
3. **Check bodies.** Each expression gets its type, and each send its implementation. A block's result is inferred here if it isn't declared (a message's never is), and generic classes are filled in as they're used. `Target`'s messages are constants (`analyzerTarget.cpp`), and a condition made of them is decided here: the side that isn't taken is still checked, but an error that only says "not on this target" is left out, and no code is generated for it (`analyzerDecided.cpp`).
4. **Escape analysis** (`analyzerEscape.cpp`). For each message: may it keep `self` or a parameter after it returns? The answers are recomputed until nothing changes, so recursion works. An object that nothing keeps goes on the stack.
5. **Effects** (`analyzerEffects.cpp`). Which messages may allocate or touch a reference count? This checks `@[noalloc]`. It also finds messages that can borrow all their references, which are then compiled without any counting.
6. **Last checks,** which need everything before them: constant expressions that can only trap (`analyzerConstantTraps.cpp`), variables nobody reads (`analyzerUnused.cpp`), and blocks that hold `self` while `self` holds them (`analyzerKeptBlocks.cpp`).

Steps 4 to 6 run only when there are no errors so far.

**Generics are done early.** `Vector of: int32` makes a copy of the generic class's syntax tree, filled in, with its own node ids. Everything after that sees an ordinary class (`analyzerGenerics.cpp`). [generics.md](generics.md#inside-the-bob-compiler) has the whole path, linker included, and compares it with C++, Swift and Rust.

**There's no middle language.** Between the syntax tree and LLVM IR, bob has no representation of its own. The code generator walks the syntax tree and looks each node up in the model. `design.md` §11.1 leaves room for one, should optimizing reference counts ever need it.

## One program, stage by stage
Every stage can be looked at with a `bobc` option. Take this program:
```bob
program area, 1.0.0
{
    class Shape {
        msg area -> int32 { return 0; }
    }

    class Square inherits Shape {
        public { side: int32; }
        @[override] msg area -> int32 { return side * side; }
    }

    msg main: (args: array) -> int32 {
        square := Square side: 6;
        return square area + 6;
    }
}
```

**1. Tokens,** `bobc --dump-tokens area.bob`. Line 14 is `return square area + 6;`:
```text
14:9 kwReturn "return"
14:16 identifier "square"
14:23 identifier "area"
14:28 binaryOperator "+"
14:30 integerLiteral "6"
14:31 semicolon ";"
```

**2. Syntax tree,** `bobc --dump-ast area.bob` (or `--dump-ast=json`). `area` is a unary message, so it binds tighter than `+`:
```text
statement: Return
  value: Binary selector=+
    receiver: Unary selector=area
      receiver: Ident name=square
    argument: Int value=6
```

**3. What the analyzer decided,** `bobc --explain-dispatch area.bob`, shortened here:
```text
9:53:  '*' -> tier 0, intrinsic int32 (overflow: trap)
13:9:  'Square' object 'square' -> stack (it doesn't outlive this frame; no reference counting)
14:23: 'area' -> tier 1, direct call to 'Square>>area' (the only implementation in the hierarchy below 'Square')
14:28: '+' -> tier 0, intrinsic int32 (overflow: trap)
```
`area` is overridden, yet the call is direct: `square` is a `Square`, and nothing below `Square` overrides it. `--explain-effects` shows the last step: `main:` allocates nothing and counts no references.

**4. Compile-time code:** there's none in this program.

**5. LLVM IR,** `bobc --dump-llvm area.bob`. The same line, at `-O0`:
```llvm
  %2 = call i32 @bob.area.Square.area(ptr %square2)
  %3 = call { i32, i1 } @llvm.sadd.with.overflow.i32(i32 %2, i32 6)
  %4 = extractvalue { i32, i1 } %3, 0
  %5 = extractvalue { i32, i1 } %3, 1
  br i1 %5, label %trap, label %cont

trap:
  call void @bobRuntimeTrap(i32 1)
  unreachable
```
The message send is a plain call, and `+` is one instruction with an overflow check. `--dump-llvm` always shows the code before LLVM optimizes it.

**6 and 7. Object file and link.** `bobc -v area.bob` prints the linker command: on Windows `lld-link /nodefaultlib /entry:bobStart … bobrt.lib kernel32.lib`, on macOS `ld64.lld -arch arm64 … libbobrt.a libSystem.tbd`. The program exits with 42.

### How a send is compiled
Nearly everything in bob but control flow and assignment is a message send, so this is what performance depends on. For each send the analyzer picks the cheapest form that's correct:

| Tier | When | Becomes |
|---|---|---|
| 0 Intrinsic | arithmetic, field accessors, many built-in messages | inline instructions |
| 1 Static | only one implementation is possible | a direct call, which LLVM may inline |
| 1v Vtable | a class with overrides | a load from the class's vtable and an indirect call |
| 2 Protocol | the receiver is known only by a protocol | a lookup of the class's witness table for that protocol, then a slot |
| 3 Dynamic | reflection (`perform:`) | `bob_msgSend`, which looks the selector up in a cache |

Tier 1 is common because a class can only be inherited from inside its own module unless it's marked `@[open]`. The compiler sees every override there is. The choice is a `SendKind` in the model (`semanticModel.h`), and the code generator has a case for each.

## The compiler, in C++
```mermaid
flowchart BT
    SYNTAX["bobSyntax"]
    SEMANTIC["bobSemantic"] --> SYNTAX
    TOOLING["bobTooling"] --> SEMANTIC
    SERVE["bobServe"] --> TOOLING
    COMPILER["bobCompiler"] --> SERVE
    COMPILER --> SEMANTIC
    COMPILER --> LLVM["LLVM"]
    COMPILER --> HOSTED["bobrtHosted"]
    IMPORT["bobImport"] --> SYNTAX
    IMPORT --> CLANG["libclang, winmd"]
    BOBC["bobc.exe"] --> COMPILER
    BOBIMPORT["bobimport.exe"] --> IMPORT
    PYTHON["bob Python module"] --> SEMANTIC
```
An arrow means "uses". Each library is a folder in `src/`, and only `bobCompiler` uses LLVM's C++ libraries.

| Library | Folder | What it does |
|---|---|---|
| `bobSyntax` | `src/syntax` | Source text, diagnostics, lexer, parser, syntax tree, lint. The tree is lossless (the source can be rebuilt from the tokens) and tolerates errors (half-typed code still gives a tree). The parser is written by hand. |
| `bobSemantic` | `src/semantic` | The analyzer, split by topic into `analyzer*.cpp`; types and layouts; the `SemanticModel`; reading and writing `.bobi` interfaces; finding the file an `import` means (`moduleSearch.cpp`); comparing two versions of an interface (`interfaceChanges.cpp`, `versionCompare.cpp`); `query.h`, a simpler view for tools. |
| `bobTooling` | `src/tooling` | Open documents, and what an editor asks about them: problems, completion, hover, references, rename. See [tooling.md](tooling.md). |
| `bobServe` | `src/serve` | `bobc --serve`: the same over JSON. See [serve.md](serve.md). |
| `bobCompiler` | `src/compiler` | `codegen/` (model to LLVM IR, one file per topic, debug information too), `compiletime/` (the JIT), `driver/` (options, make mode, object files, linking, `--check-targets=`). |
| `bobImport` | `src/import` | Turns C headers and Windows metadata into bob modules. See [bobimport.md](bobimport.md). |

`bobc.exe` and `bobimport.exe` (`src/tools`; `bobc` and `bobimport` on macOS) are thin `main` functions over these. The Python module is `src/python` ([python.md](python.md)). `src/shared` has what more than one of them needs:
- `objectModel.h`: how objects, classes, strings and containers are laid out in memory. The compiler and the runtime both include it;
- `abi.h`: symbol names, file names, trap numbers and other constants, for both as well;
- `target.h`: `TargetSystem`, the system a unit is compiled for, and what follows from it: the triple, the names of files, whether code probes the stack itself;
- `targetFeatures.h`: the `Target has…` messages and what LLVM calls each processor feature;
- `bobDebug.py`: the script that shows bob's values in `gdb` and `lldb`. The build puts it into `bobc` and into the Linux runtime.

**Results are kept beside the tree, not in it.** Every syntax node has an id, and the `SemanticModel` maps ids to results: an expression's type, a send's implementation, the variable behind a name. The tree doesn't change after parsing, with two exceptions: the analyzer sets `ForStmt::lowered`, the send behind a `for … in` over your own class, and `FailStmt::lowered`, the caught error that a bare `fail;` reads.

**Rules for the front end.** `bobSyntax`, `bobSemantic` and `bobTooling` run inside editors. So they have no LLVM dependency, never end the process (`BOB_INVARIANT` instead of `assert`), keep no changing global state, and limit recursion. [tooling.md](tooling.md#rules-for-the-libraries-own-code) has the list.

## LLVM
LLVM is a library for building compilers. A front end describes a program in LLVM's intermediate representation (IR), a typed, portable assembly language. LLVM optimizes it and turns it into machine code.

### Why bob uses it
bob is meant for work where C and C++ are used today, up to an operating system kernel. That needs optimized native code, control over instructions and layout, and real debug information. Each is a large project of its own. With LLVM, bob's own code can stay on what's particular to bob: the language, the analysis and the runtime.

### What bob uses it for
| Need | What LLVM gives | Where |
|---|---|---|
| Generating code | IR, built in memory with `IRBuilder`; its verifier checks it in the tests, in a debug `bobc` and with `--verify-ir` | `src/compiler/codegen` |
| Optimizing | the standard `-O1` to `-O3` pipelines: inlining, loops, vectorizing | `driver/objectEmitter.cpp` |
| Machine code | the x86-64 back end, from baseline to AVX-512 (`--cpu=`), or arm64's for macOS, and COFF, ELF or Mach-O object files (`--target=`) | `driver/objectEmitter.cpp` |
| Stack probes | for Linux and macOS, LLVM's inline probes in every function with a large frame; for Windows it calls `__chkstk` unasked | `codegen/stackProbes.cpp` |
| Overflow checks, atomics, vectors | intrinsics and vector types, which become the best instructions the processor has | `src/compiler/codegen` |
| Processor instructions, ports, interrupts | inline assembly and naked functions | `codegen/codegenHardware.cpp` |
| Running code while compiling | ORC, LLVM's JIT compiler | `compiletime/evaluator.cpp` |
| Debugging | debug information, written as CodeView for Windows, from which `lld-link` makes a PDB, and as DWARF for Linux and macOS, which `dsymutil` collects into a `.dSYM` on macOS | `codegen/debugInfo.cpp`, `codegenDebug.cpp`, `codegenDebugTypes.cpp`, `driver/symbolBundle.cpp` |
| Libraries | writers for `.lib` and `.a` archives and import libraries | `driver/objectEmitter.cpp`, `driver/importLibrary.cpp` |
| Linking | `lld-link`, or `ld.lld` for Linux and `ld64.lld` for macOS, run as a separate program | `driver/linker.cpp`, `driver/toolchain.cpp` |

### What bob doesn't leave to it
- **Anything about the language.** LLVM never sees a class or a message. Dispatch, stack placement and reference counting are settled first, or appear as plain calls.
- **Checks that can be proven away.** The analyzer knows some ranges that LLVM can't see, and leaves those checks out (`semantic/ranges.cpp`).
- **Interrupt entry.** bob writes its own small stub, because LLVM's interrupt calling convention has a poor record ([design.md](design.md) §6.8).
- **Layouts.** `semantic/layout.cpp` works out sizes and offsets without LLVM, for tools. A test compares them with LLVM's.

### Compile-time code
`@[constant]` values and `@[compiletime]` code can call ordinary bob messages. There's no interpreter. The same code generator compiles the code, ORC loads it into `bobc` itself, and it runs there. So it means the same thing while compiling as in the program. It runs on a thread of its own: a trap ends that thread and becomes a compile error, as does running for more than 20 seconds. It runs on the system `bobc` runs on, so when compiling for another one it can't call an imported module's code (`compiletime.otherTarget`). A plain literal skips all this.

### Living with LLVM
- **Versions:** LLVM's C++ interface changes between releases, so the version is pinned to 23.1.2 in the Windows presets; the macOS presets take Homebrew's. 22.1.7 is the oldest tried; nothing checks the version when you configure.
- **Builds must match,** on Windows: a Debug bob needs a Debug LLVM, and both need the same MSVC version. Configuring checks this. [building.md](building.md#llvm-and-the-msvc-version) has the story.
- **The front end is free of it:** the `x64-tooling-*` presets build and test the front end with no LLVM installed.
- **Its mistakes are worked around in one place:** `codegen/arm64Workarounds.cpp`, for two of LLVM 23.1 on Apple's arm64 ([porting.md](porting.md#34-macos-arm64)).

## The runtime
On Windows, a bob program links no C runtime; on Linux it links glibc and on macOS libSystem, only as the way into the OS. What it needs comes from `bobrt`, a small library in three layers:
```mermaid
flowchart TD
    PROG["Your program: machine code from bobc"] --> CORE["Runtime core: src/runtime/core"]
    PROG --> CRT["crt: memcpy, memset and friends"]
    CORE --> PLAT["platform.h: what an operating system must offer"]
    PLAT --> WIN["win64: kernel32.dll"]
    PLAT --> FREE["freestanding: your extends Platform messages"]
    PLAT --> LIN["linux: libc, only as the way into the OS"]
    PLAT --> MAC["macos: libSystem, only as the way into the OS"]
```
- **`core/`** knows no operating system: objects and reference counts, strings and Unicode, arrays, hash tables, files, tasks, locks, executors, thread-local values, error traces, traps.
- **`platform/`** is the only part that does. `platform.h` lists what a system has to provide: memory pages, files, threads, clocks. There's a folder for each: `win64`, `linux`, `macos` and `freestanding`. `common` has what several share: the allocator, the class registry's brackets for COFF, and the stack overflow trap of Linux and macOS. [porting.md](porting.md) explains how to write another.
- **`crt/`** has the few functions compilers call without being asked, such as `memcpy`.
- **`hosted/`** is for the runtime inside `bobc`, which compile-time code runs against: its console, its traps, and the thread that code runs on.

Generated code calls the functions in `src/runtime/include/bobRuntime.h`.

### Starting and ending
Windows enters at `bobStart`. The runtime sets up the console, turns the command line into an array of strings and calls `bobMain`, which `bobc` generated to call your `main:`. Afterwards it releases the arguments, reports objects that were never freed (unless a task is still running, when that would mean nothing), and exits with `main:`'s result. A Linux program enters at `_start` (`linuxStart.S`), which hands over to libc's start-up, and that calls `bobLinuxMain`. On macOS, dyld calls the runtime's `main` (`macosStart.cpp`). Both then do the same as Windows. Every hosted entry also seeds the hashes of tables, from `BOB_HASH_SEED` or a random number, and on Linux and macOS makes running out of stack a trap (`platform/common/stackOverflow.cpp`). A program that breaks a rule (an index out of range, an overflow) **traps**: it prints the reason and exits with code 101.

### What things look like in memory
| Value | In memory |
|---|---|
| A number, plain enum or record | just its bytes; no header, never counted |
| An object | a pointer to a 16-byte header (class pointer, reference count, flags), then the fields |
| A class | a constant-size description (superclass, name, size, `destroy`, reflection data, protocols), then the vtable |
| A `string` | 16 bytes: up to 15 bytes of text in place, or a pointer to a shared, counted buffer |
| An `array` | a pointer to a counted block with count, capacity and the elements; copied when changed while shared |
| `dictionary`, `hashtable`, `set` | a pointer to a counted table |

`src/shared/objectModel.h` defines these. The code generator builds matching LLVM types by hand, so **a change there needs the same change in `codegen/`**.

### Memory
Objects are counted, not garbage collected. The compiler inserts `bobRetain` and `bobRelease` where a reference is kept or dropped, and leaves them out for stack objects and borrowed references. Two objects that refer to each other would never be freed, so one of the two references has to be `@[weak]` or `@[unowned]`. A count that reaches 2^31 stays there, and the object is never freed. Memory comes from bob's own allocator (`platform/common/pageHeap.cpp`): blocks sorted by size, with a heap for each thread, so most allocations need no lock.

### One runtime, several builds
| Library | For |
|---|---|
| `bobrt.lib` | ordinary Windows programs, which then need only `kernel32.dll` |
| `bobrt.dll` with `bobrtShared.lib` and `bobrtImage.lib` | programs and bob DLLs that share one runtime, so objects can pass between them |
| `bobrtFreestanding.lib` | kernels and UEFI programs: no operating system, and memory and output go through the program's own `extends Platform` messages |
| `bobrtHosted.lib` | compile-time code, inside `bobc`; `libbobrtHosted.a` on macOS |
| `libbobrt.a` with `libc.so.6` | Linux programs, and the stub of libc they're linked against. Built on Linux by a project of its own, `src/runtime/linux` ([how far the port is](porting.md#linux-port-status)) |
| `libbobrt.a` with `libSystem.tbd` | macOS programs, and the stub of libSystem they're linked against. Built on a Mac with `bobc`, or alone from `src/runtime/macos` |
| `libbobrt.dylib` with `libbobrtImage.a` | macOS programs and bob libraries that share one runtime, as `bobrt.dll` on Windows |

The runtime is compiled without exceptions, RTTI or anything else that would pull in the C runtime. Keep that in mind when you change it: standard library containers won't link, and nothing runs the constructors of global variables.

### The assembly
For what C++ can't express, two files in `platform/win64`: `msgSend.asm` finds a message's implementation and jumps to it with all arguments untouched, and `chkstk.asm` touches the pages of a large stack frame in order. For Linux programs, `platform/linux` has its own `msgSend.S`, and `linuxStart.S`, where they start. `platform/macos` has a `msgSend.S` for arm64. Neither system has a `chkstk`: there the generated code touches the pages itself (`codegen/stackProbes.cpp`).

## What's written in bob
**The core** (`src/core/scalar.bob`) declares the messages of the integers, reals, `bool` and `char`:
```bob
extends int32 {
    @[intrinsic: "int.add"] msg + (other: int32) -> int32;
    msg min: (other: int32) -> int32 {
        if self < other {
            return self;
        }
        return other;
    }
    …
}
```
- `@[intrinsic: "…"]` names code the compiler generates itself. The names are in `analyzerCore.cpp`.
- A message with a body is ordinary bob.

`src/core/containers.bob` has `sort` and `sort:` for arrays, fixed arrays and slices, as generic code that each unit fills in for the types it sorts.

The build embeds both files in `bobSemantic`, so there's no file to install or lose. Every compile reads them before the unit, for about 2 ms. Editors use it too: go to the definition of `min:` and this is where you land.

**Everything else built in** (strings, containers, `Console`, `Task`) is still known to the analyzer in C++, for example in `builtinMessages.cpp`. Moving more of it into bob is a goal, designed in [bob-proposal-compiletime-core.md](bob-proposal-compiletime-core.md).

**Other bob code in the repository** is written the way users write it: the programs in `tests/programs`, among them [a UEFI boot loader and a small kernel](boot.md), and the ones in `examples` and `bench`.

## Third-party dependencies
Most of these serve the compiler, its tools or its tests. A program compiled by `bobc` contains none of their code, only the runtime with its Unicode tables and, if it sorts an array, the core's sort. That one is ported from Microsoft's STL (Apache 2.0 with the LLVM exception, which asks nothing of compiled programs; the notice is in `src/core/containers.bob`). An ordinary one needs `kernel32.dll` and whatever it imports itself; on Linux it's `libc.so.6`, and on macOS libSystem.

**Needed to build bob**

| Dependency | Why | How you get it |
|---|---|---|
| **LLVM** 23.1.2 | [the section above](#llvm) | installed by you; `BOB_LLVM_ROOT` points at it. On macOS it's Homebrew's `llvm` |
| **libclang** (part of LLVM) | `bobimport` reads C headers with it. Understanding real Windows headers takes a real C compiler. Only its C interface is used | in the LLVM folder; on Windows the build copies `libclang.dll` |
| **`lld-link`**, **`ld.lld`**, **`ld64.lld`** (part of LLVM) | link bob programs for Windows, Linux and macOS, so users of `bobc` don't need the system's linker | found in LLVM, `C:\Program Files\LLVM\bin` or on the PATH; on macOS `ld64.lld` is Homebrew's `lld` |
| **`llvm-dlltool`** (part of LLVM) | makes `kernel32.lib` from `kernel32.def`, so programs link without the Windows SDK. That file lists every Windows function the runtime uses | as above; without it, `bobc` falls back to the SDK's library |
| **winmd** (Microsoft, MIT) | a header-only reader for Windows metadata, used by `bobimport` | in the repository, `3rdparty/winmd` |

**For tests and extras**

| Dependency | Why | How you get it |
|---|---|---|
| **GoogleTest** 1.15.2 | the test framework | downloaded by CMake |
| **Win32 metadata** (Microsoft) | describes the whole Windows API, COM included, more exactly than the headers: who owns a pointer, which function closes a handle | downloaded by CMake into `3rdparty/win32metadata`; not tracked (24 MB) |
| **pybind11** 3.1.0 | the C++ side of the [`bob` Python module](python.md) | in the repository, `3rdparty/pybind11` |
| **Python** 3.13 | what that module is built for | copied by you into `3rdparty/python`; not tracked (120 MB). Without it the module is skipped |
| **Unicode data** 16.0 | where one visible character ends and the next begins | in the repository; `tools/unicodegen` turns it into a C++ table |
| **QEMU**, **Windows debuggers**, `llvm-pdbutil` | tests that boot a kernel, drive a debugger and read PDBs | optional; those tests are skipped without them |
| **WSL** with the Linux runtime, `gdb`, `lldb`, `llvm-dwarfdump`, `clang` | tests that run Linux programs from Windows, drive their debuggers, read DWARF, and compare C signatures with a C compiler's | optional; those tests are skipped without them |

Building also takes Visual Studio 2026 and CMake 3.30 ([building.md](building.md#requirements)); on macOS, Xcode's command line tools and CMake 3.30 ([building.md](building.md#macos)).

## Where to make a change
| To … | Look at |
|---|---|
| change the syntax | `src/syntax/parser/parser.cpp`, `ast/ast.h`; then [grammar.md](grammar.md) |
| add an attribute | the analyzer's code for its feature, and the order in `src/syntax/lint/lint.cpp` |
| add a message to a number type | `src/core/scalar.bob` |
| change how arrays are sorted | `src/core/containers.bob`, both versions of it |
| add a message to `string` or a container | `builtinMessages.cpp`, `analyzerContainers.cpp`, `codegenContainers.cpp`, and the runtime if it isn't inline |
| add a runtime function | `bobRuntime.h` and a file in `src/runtime/core`; `core/runtimeExports.inc`, so compile-time code finds it; the call in `codegen` |
| add a file to the runtime | the lists in `src/runtime/CMakeLists.txt`, `src/runtime/linux/CMakeLists.txt` and `src/runtime/macos/bobrt.cmake` |
| call a new system function from the Linux or macOS runtime | `platform/linux` or `platform/macos`; its name in `platform/linux/libc.map` and `libcStub.cpp`, or in `platform/macos/libSystem.tbd` |
| change a type rule or an error | the `analyzer*.cpp` for that topic; then [semantics.md](semantics.md) |
| make sends or objects cheaper | `analyzerEscape.cpp`, `analyzerEffects.cpp`, `ranges.cpp`; check with `--explain-dispatch` and [the benchmarks](benchmarks.md) |
| improve what editors show | `src/tooling` |
| add a command-line option | `driver/driverOptions.cpp`, its text in `--help` there, and [building.md](building.md) |
| add a `Target` message or a processor feature | `analyzerTarget.cpp`, `src/shared/targetFeatures.h`; then [semantics.md](semantics.md) |
| change what a condition decided when compiling may be made of | `analyzerDecided.cpp` |
| refuse a feature that a target doesn't have | `Analyzer::reportNotOnTarget` in `analyzerDecided.cpp`, through `refuseWindowsOnly` there or `refuseX64Only` in `analyzerHardware.cpp` |
| change which file an `import` finds, platform folders included | `moduleSearch.cpp` |
| change what `--check-targets=` checks or compares | `driver/targetCheck.cpp`, and `Surface` in `versionCompare.cpp` |
| change how values pass to and from C | `codegen/codegenExtern.cpp` (`cPassingSystemV`, `cPassingArm64`), and `Analyzer::checkCTypes` for what's refused |
| change what a debugger shows | `codegen/debugInfo.cpp`, `codegenDebug.cpp`, `codegenDebugTypes.cpp`; `codegen/natvis.cpp` for Windows' debuggers, `src/shared/bobDebug.py` for `gdb` and `lldb`; then [debugging.md](debugging.md) |
| change how a program is linked, or where its libraries are found | `driver/linker.cpp`, `driver/toolchain.cpp`, and `resolveLinks` in `driver/driver.cpp` |
| run on another system | `src/shared/target.h`, and [porting.md](porting.md) |
| change how generics are filled in or checked | `analyzerGenerics.cpp`, `analyzerRequirements.cpp`, `analyzerGenericExtensions.cpp`; see [generics.md](generics.md) |

A change to behaviour comes with a test and with its documentation. [The documentation's front page](README.md#working-on-bob) shows the usual round trip.
