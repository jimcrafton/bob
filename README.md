# bob

Another language attempt: a statically typed, compiled language whose syntax reads like Smalltalk-80. Almost everything is a message send, and the compiler resolves nearly all of them at compile time. It generates native code with LLVM and has its own runtime, without the C runtime.

```
program hello, 1.0.0
{
    msg main: (args: array) -> int32 {
        Console printLine: "Hello, world";
        return 0;
    }
}
```

What it has: reference counting with stack placement, optionals, enums with payloads, protocols, generics, checked failures instead of exceptions, tasks and shareable classes, compile-time code, separately compiled modules in the style of Object Pascal's units, and a freestanding profile in which `tests/programs/boot` has a UEFI boot loader and a small kernel. It runs on Windows x64, UEFI and bare x86-64.

## Building
You need Visual Studio 2026's C++ tools, CMake 3.30 and LLVM 22.1 or later ([docs/building.md](docs/building.md) says how to point the build at it). From an x64 developer prompt:
```
cmake --preset x64-release
cmake --build --preset x64-release
out\build\x64-release\bin\bobTests.exe
out\build\x64-release\bin\bobc.exe hello.bob
```

## Documentation
**[docs/README.md](docs/README.md)** is the way in: getting started, working on bob, and every document. The main ones:

| | |
|---|---|
| [The Book of Bob](docs/bob.md) | the programmer's guide: start here |
| [grammar.md](docs/grammar.md), [semantics.md](docs/semantics.md) | the language exactly as implemented |
| [design.md](docs/design.md) | what was decided, and why |
| [implementation.md](docs/implementation.md) | how the compiler and runtime work, why LLVM, the dependencies |
| [building.md](docs/building.md) | building bob, and using `bobc` |
| [debugging.md](docs/debugging.md) | `bobc -g` with WinDbg and other debuggers |
| [bobimport.md](docs/bobimport.md) | C headers, Win32 and COM from bob |
| [boot.md](docs/boot.md) | the boot loader and kernel |
| [tooling.md](docs/tooling.md), [serve.md](docs/serve.md), [python.md](docs/python.md) | writing tools: the C++ libraries, the editor server, the Python module |
| [porting.md](docs/porting.md) | what a new platform needs |
| [benchmarks.md](docs/benchmarks.md) | bob against C++ |
| [roadmap.md](docs/roadmap.md), [project-tracker.xlsx](docs/project-tracker.xlsx) | what's built, what's left and the backlog |

The other files in `docs/`, the `bob-*` and `proposals*` ones, are proposals, plans and dated reviews. They keep the syntax and state of their time.

## Licence
[MIT](LICENSE).
