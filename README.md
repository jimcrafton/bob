# bob

Another language attempt: a statically typed, compiled language whose syntax reads like Smalltalk-80. Almost everything is a message send, and the compiler resolves nearly all of them at compile time. It generates native code with LLVM and has its own runtime; on Windows, its programs use no C runtime.

```bob
program hello, 1.0.0
{
    msg main: (args: array) -> int32 {
        Console printLine: "Hello, world";
        return 0;
    }
}
```

## Features
- **Reads like Smalltalk, runs like C++.** Statically typed messages, nearly all resolved while compiling ([benchmarks](docs/benchmarks.md)).
- **Memory without a garbage collector:** reference counting, objects on the stack where possible, a leak report.
- **No null and no exceptions:** optionals, and failures the compiler makes you handle.
- **Modern types:** records, enums with payloads, protocols, tuples, and [generics](docs/generics.md) checked where they're written.
- **Checked arithmetic, bounds and contracts,** with the checks that can't fail removed.
- **Tasks and shareable classes,** with data races caught by the compiler.
- **Compile-time code, and separately compiled modules** in the style of Object Pascal's units.
- **C, Win32 and COM,** imported from headers and Windows metadata.
- **Kernels too:** `tests/programs/boot` has a UEFI boot loader and a small kernel in bob.
- **Tools:** a debugger experience in WinDbg, gdb and lldb, an editor server, a linter, a Python module.

**[The full list of features](docs/features.md)** links each one to its explanation, and says what isn't built yet.

**Platforms:** Windows x64, macOS on Apple silicon, UEFI and bare x86-64. Linux x86-64 is [under way](docs/porting.md#linux-port-status): programs built on Windows run there.

## Building
You need Visual Studio 2026's C++ tools, CMake 3.30 and LLVM 23.1.2 ([docs/building.md](docs/building.md) says how to get it and point the build at it). From an x64 developer prompt:
```text
cmake --preset x64-release
cmake --build --preset x64-release
out\build\x64-release\bin\bobTests.exe
out\build\x64-release\bin\bobc.exe hello.bob
```
On a Mac with Apple silicon it's Xcode's command line tools, CMake 3.30 and Homebrew's LLVM, and the preset `mac-release` ([docs/building.md](docs/building.md#macos)).

## Documentation
**[docs/README.md](docs/README.md)** is the way in: getting started, working on bob, and every document. The main ones:

| | |
|---|---|
| [The Book of Bob](docs/bob.md) | the programmer's guide: start here |
| [features.md](docs/features.md) | what bob has, in one page |
| [generics.md](docs/generics.md) | how generics work, compared with C++, Swift and Rust |
| [grammar.md](docs/grammar.md), [semantics.md](docs/semantics.md) | the language exactly as implemented |
| [design.md](docs/design.md) | what was decided, and why |
| [implementation.md](docs/implementation.md) | how the compiler and runtime work, why LLVM, the dependencies |
| [building.md](docs/building.md) | building bob, and using `bobc` |
| [debugging.md](docs/debugging.md) | `bobc -g` with WinDbg, gdb, lldb and other debuggers |
| [bobimport.md](docs/bobimport.md) | C headers, Win32 and COM from bob |
| [boot.md](docs/boot.md) | the boot loader and kernel |
| [tooling.md](docs/tooling.md), [serve.md](docs/serve.md), [python.md](docs/python.md) | writing tools: the C++ libraries, the editor server, the Python module |
| [porting.md](docs/porting.md) | what a new platform needs, and the state of the Linux and macOS ports |
| [benchmarks.md](docs/benchmarks.md) | bob against C++ |
| [roadmap.md](docs/roadmap.md), [project-tracker.xlsx](docs/project-tracker.xlsx) | what's built, what's left and the backlog |

The other files in `docs/`, the `bob-*` and `proposals*` ones, are proposals, plans and dated reviews. They keep the syntax and state of their time.

## Licence
[MIT](LICENSE).
