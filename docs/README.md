# bob documentation

bob is a statically typed, compiled language whose syntax reads like Smalltalk-80. This page helps you find the right document, and gets you from a fresh clone to a first change.

| I want to … | Read |
|---|---|
| see what bob can do | [What bob has](features.md) |
| learn the language | [The Book of Bob](bob.md), from the top |
| build bob and run a program | [Getting started](#getting-started), below |
| know how the compiler and runtime work | [How bob is implemented](implementation.md) |
| understand generics, or compare them with C++, Swift and Rust | [Generics](generics.md) |
| run bob programs on Linux | [Linux port status](#linux-port-status), below |
| build and use bob on a Mac | [macOS port status](#macos-port-status), below |
| look up an exact rule | [semantics.md](semantics.md), or [grammar.md](grammar.md) for syntax |
| find out what an error means | [Appendix B of the book](bob.md#appendices), then search `semantics.md` for the code |
| know why something is the way it is | [design.md](design.md) |
| see what's done and what's next | [roadmap.md](roadmap.md) |

## Getting started
These steps are for Windows. On a Mac with Apple silicon, [building.md](building.md#macos) has what to install and the same commands with the preset `mac-release`; steps 3 and 4 are the same but for the paths.

### 1. Install the tools
- **Windows on x64** and **Visual Studio 2026** with the C++ tools. CMake 3.30 and Ninja come with it.
- **LLVM 23.1.2,** built from source: LLVM's own download of that version leaves out two libraries it needs. [building.md](building.md#building-llvm) has the commands. A Debug build of bob needs a second, Debug LLVM, so **start with the release preset**.

Then say where LLVM is (the folder that holds `lib\cmake\llvm`), and open a new prompt:
```text
setx BOB_LLVM_ROOT C:\code\LLVM-23.1.2
```

### 2. Build and test
From an **x64 Native Tools** prompt, in the repository:
```text
cmake --preset x64-release
cmake --build --preset x64-release
out\build\x64-release\bin\bobTests.exe
```
The first configure needs the internet, for GoogleTest and the Win32 metadata. Tests that need QEMU, Python, WSL or a debugger are skipped when those are missing. If something goes wrong here, [building.md](building.md) covers it.

### 3. Run a program
Save this as `hello.bob`:
```bob
program hello, 1.0.0
{
    msg main: (args: array) -> int32 {
        Console printLine: "Hello, world";
        return 0;
    }
}
```
```text
out\build\x64-release\bin\bobc.exe hello.bob
hello.exe
```

### 4. Find your way in the code
1. Read [From source to program](implementation.md#from-source-to-program): one diagram and one table.
2. Follow a program through the compiler. These options show each stage: `--dump-tokens`, `--dump-ast`, `--explain-dispatch`, `--dump-llvm`.
3. Open `Driver::runBobSource` in `src/compiler/driver/driver.cpp`. It's the whole compiler in one function.
4. Browse `tests/programs/run`: about 200 small programs, each about one feature.

No LLVM yet? The `x64-tooling-release` preset builds and tests the parser, the analyzer and the editor library without it.

## Linux port status
`bobc --target=linux`, run on Windows, makes programs for Linux x86-64 with glibc 2.34 or later. `bobc` itself doesn't run on Linux yet.

| | |
|---|---|
| **Works** | the language and its runtime, threads, files, console input, clocks, static libraries of modules, calls to C with records by value and small integers, `-g` for gdb and lldb |
| **Next** | the rest of the C calls: records with bit-fields, which are refused for now, and a generated test of C signatures; then `@[links:]` |
| **Later** | `bobc` on Linux, shared libraries and `Library load:` |

[porting.md](porting.md#linux-port-status) has the details, and [building.md](building.md#linux) the commands.

## macOS port status
`bobc` builds and runs on macOS 14.4 or later on Apple silicon, and makes programs for it. Every task of the port is done.

| | |
|---|---|
| **Works** | the language and its runtime, threads, files, console input, clocks, calls to C, `@[links:]`, static libraries of modules, bob libraries as `.dylib`, `Library load:`, `-g` for lldb, `bobTests` |
| **Not there** | what needs an x86-64 processor (`Cpu cpuid:`, `@[interrupt]`), Windows-only features such as COM apartments, the benchmarks. `Library load:` with a bare name looks wherever `dlopen` does, not only beside the program and in the system's directories |
| **Not tried** | an Intel Mac |

[porting.md](porting.md#macos-port-status) has the details, and [building.md](building.md#macos) the commands.

## Working on bob
A typical change goes like this:
1. **Write the program you want to work** as a new file in `tests/programs/run`. The header says what should happen, and nothing else needs registering:
   ```bob
   # expect-exit: 0
   ```
   `bobTests` compiles and runs it at `-O0` and `-O2`, and fails if it leaks.
2. **Find the code** with [Where to make a change](implementation.md#where-to-make-a-change).
3. **Add a unit test** too, when it's about an error or one stage: `tests/parserTests.cpp`, `tests/semanticTests.cpp` and so on.
4. **Run your tests, then all of them:**
   ```text
   out\build\x64-release\bin\bobTests.exe --gtest_filter=*yourProgram*
   out\build\x64-release\bin\bobTests.exe
   ```
5. **Update the documents:** `semantics.md` for a rule, `grammar.md` for syntax, and `bob.md` when users should know.

Two things to know early:
- `src/syntax`, `src/semantic` and `src/tooling` also run inside editors. They must not use LLVM or end the process. A test checks the second.
- `src/runtime` is built without the C runtime. See [The runtime](implementation.md#the-runtime).

New source files go in the `CMakeLists.txt` of their folder.

## All documents

### The language
| Document | What's in it |
|---|---|
| [features.md](features.md) | what bob has, in one page, with links |
| [bob.md](bob.md) | The Book of Bob: the guide, with appendices for diagnostics, attributes and what isn't built |
| [semantics.md](semantics.md) | every rule as the compiler applies it, with its error codes |
| [grammar.md](grammar.md) | the syntax as the parser accepts it |
| [generics.md](generics.md) | generics: what the compiler and linker do, compared with C++, Swift and Rust |
| [benchmarks.md](benchmarks.md) | bob against C++: how it's measured, and results |

### Using bob
| Document | What's in it |
|---|---|
| [building.md](building.md) | building bob; `bobc`'s options; make mode; tests and fuzzing |
| [debugging.md](debugging.md) | `bobc -g`, with WinDbg, gdb, lldb and other debuggers |
| [bobimport.md](bobimport.md) | using C libraries, Win32 and COM from bob |
| [boot.md](boot.md) | a boot loader and a kernel in bob |

### How it's made
| Document | What's in it |
|---|---|
| [implementation.md](implementation.md) | the compiler's stages, the C++ libraries, LLVM, the runtime, dependencies |
| [design.md](design.md) | decisions and their reasons, phase by phase; older examples keep older syntax |
| [porting.md](porting.md) | what another operating system or processor needs; the state of the Linux and macOS ports |
| [roadmap.md](roadmap.md) | phases, decisions and the backlog |
| [project-tracker.xlsx](project-tracker.xlsx) | every task and its state |
| [handoff.md](handoff.md) | where the work stands, for carrying on from another machine |

### Writing tools for bob
| Document | What's in it |
|---|---|
| [tooling.md](tooling.md) | the C++ libraries for editors and other tools |
| [serve.md](serve.md) | `bobc --serve`: the same over JSON, from any language |
| [python.md](python.md) | the `bob` Python module |

### Proposals and reviews
Working papers, kept for their reasoning. They describe bob on the day they were written, often in older syntax. **Where one disagrees with the documents above, it's the older one that's wrong.** Most say at the top what has been built since.

| Topic | Documents |
|---|---|
| Classes and core types | [bob-classes-and-core-types.md](bob-classes-and-core-types.md) (start here), [proposals-classes.md](proposals-classes.md), [bob-proposal-compiletime-core.md](bob-proposal-compiletime-core.md); superseded: [inheritance](bob-proposal-inheritance.md), [further issues](bob-inheritance-further-issues.md), [mutating messages](bob-proposal-core-types-mutating-messages.md) |
| Generics | [bob-proposal-generics.md](bob-proposal-generics.md) (the design), [background](bob-review-generics.md), [branch review](bob-generics-branch-review-2026-12-28.md) |
| Syntax | [block and tuple types](bob-proposal-block-types.md), [parameters](bob-proposal-parameter-syntax.md), reviews at [f19daf8](bob-syntax-review-f19daf8.md) and [4531dab](bob-syntax-review-4531dab.md) |
| Allocation, protocols, errors | [proposals.md](proposals.md), [an earlier version](bob-proposals-noalloc-itables-errors.md), [review of the examples](bob-review-examples-errors-resources.md) |
| Threads and streams | [threads](bob-proposal-threads.md) (built, except in freestanding programs), [streams](bob-proposal-streams.md) (not built) |
| Debugging | [part 1](bob-proposal-debugging.md), [part 2, ideas from the RAD Debugger](bob-proposal-debugging-raddbg.md) |
| Editors and tools | [tooling libraries](bob-proposal-tooling.md), [crash containment](bob-tooling-crash-containment.md), [changes for the IDE](bob-bobc-changes-for-ide.md) |
| Security | [security review](bob-security-review-2026-12-31.md) (partial; it lists what it didn't reach), [plan for test tools](bob-security-test-tools-plan-2026-12-31.md) for the areas it didn't reach |
| Platforms | [Linux port](bob-proposal-linux-port.md) (being built), [macOS port](bob-proposal-macos-port.md) (built), [targets and build options](bob-proposal-target-and-build-options.md) (built in part) |
| Plans | [phases 31 on](bob-roadmap-31-onward.md) (where the roadmap's came from), [layers for the core](bob-plan-core-layers.md), [porting the newui framework](bob-newui-port-plan.md) |
| History | [the first idea](bob-plan.txt), [the book's outline](bob-outline.md), [progress review](bob-progress-review-2026-12-26.md), [full review](bob-full-review-2026-12-28.md), [documentation review](bob-docs-review-2026-12-29.md), book reviews of [2026-12-09](bob-book-review-2026-12-09.md) and [2026-12-26](bob-book-review-2026-12-26.md) |
