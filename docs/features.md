# What bob has

Every main feature, briefly, with a link to where it's explained. Everything here is built, unless it says otherwise. What's still missing is [at the end](#not-built-yet).

- [The language](#the-language)
- [Types](#types)
- [Classes and protocols](#classes-and-protocols)
- [Generics](#generics)
- [Memory](#memory)
- [Errors and safety](#errors-and-safety)
- [Concurrency](#concurrency)
- [Compile time and reflection](#compile-time-and-reflection)
- [Modules and builds](#modules-and-builds)
- [Working with C and Windows](#working-with-c-and-windows)
- [Kernels and hardware](#kernels-and-hardware)
- [Tools](#tools)
- [Platforms](#platforms)
- [Not built yet](#not-built-yet)

## The language
- **Smalltalk's message syntax, statically typed.** `list add: x`, `3 + 4` and `window close` are all message sends. [Basics](bob.md#part-4-the-basics)
- **Nearly every send is decided while compiling:** inline code, a direct call, or a vtable or protocol table where it must be. `--explain-dispatch` shows which. [Dispatch](bob.md#when-is-a-message-send-resolved-at-compile-time-and-when-at-run-time)
- **Inferred types.** Only fields, parameters and results need theirs written.
- **`if`, `while`, `for` and `case`** are statements, and `if` and `case` are expressions too. `case` has to cover every member of an enum. [`case`](bob.md#what-is-case-and-why-does-it-sometimes-not-need-an-else)
- **Blocks** (closures) capture variables, and live on the stack when they don't escape. [Blocks](bob.md#part-5-blocks)
- **`for … in`** works over ranges, containers, enums and your own classes. [Your own collection](bob.md#can-i-iterate-over-my-own-collection-with-for--in)

## Types
- **Numbers** from 8 to 64 bits, signed and unsigned, `real32` and `real64`, and vectors of reals for SIMD. [Primitive types](bob.md#what-are-the-primitive-types), [vectors](bob.md#does-bob-have-simd-vectors)
- **Records** are values with C's layout; **classes** are counted references. [Records and classes](bob.md#whats-the-difference-between-a-record-and-a-class)
- **Enums**, plain or with payloads (tagged unions), and sets of enums as bitmasks. [Enums](bob.md#what-are-enums), [payloads](bob.md#what-are-tagged-unions-what-are-c-style-unions-and-bit-fields-for)
- **Optionals** (`T?`). Nothing else can be `nil`, and a test narrows the type. [Optionals](bob.md#what-are-optionals-and-how-do-i-deal-with-nil)
- **Subranges** (`0 to: 100`), **distinct types** and **tuples**. [Subranges](bob.md#what-are-subranges-and-when-are-they-checked), [named types](bob.md#what-are-named-types-and-how-do-they-differ-from-an-alias), [tuples](bob.md#how-do-i-answer-several-values-what-are-tuples)
- **Containers:** arrays, fixed arrays, dictionaries, hash tables and sets. They're values, copied only when a shared one changes. Arrays have `sort` and `sort:`. [Containers](bob.md#what-are-the-built-in-containers-are-they-values-or-references)
- **Strings** are UTF-8, with views as bytes, code points and visible characters. Up to 15 bytes need no allocation. [Text](bob.md#part-10-text)

## Classes and protocols
- **Classes** with single inheritance, `public`, `readable` and `private` sections, and abstract messages. [Classes](bob.md#how-do-i-declare-a-class-what-are-public-and-private-sections)
- **Protocols** with default implementations. [Protocols](bob.md#what-is-a-protocol-how-is-it-different-from-a-java-interface-or-a-swift-protocol)
- **Extensions** add messages to any class, record, enum or built-in type. [Extensions](bob.md#what-are-extensions-can-i-add-messages-to-int32-or-string)
- **Closed by default.** Another module can inherit a class only if it's `@[open]`, so sends inside a module can be direct. [`@[open]`](bob.md#how-do-i-let-other-modules-subclass-my-class)

## Generics
- **Generic classes, records, enums and extensions,** with types or constants as blanks.
- **`requires`** says what a type must have. The generic code is checked against it once, where it's written.
- **A copy for each type,** merged by the linker. `--explain-generics` shows the size of each.

[Generics in bob, C++, Swift and Rust](generics.md) explains how they work, with diagrams; [the book](bob.md#does-bob-have-generics) teaches them.

## Memory
- **Reference counting,** with no garbage collector. Counting is left out where the compiler can prove it isn't needed. [ARC](bob.md#what-is-arc-and-what-does-it-cost)
- **Objects go on the stack** when nothing keeps them. [Stack or heap](bob.md#when-does-an-object-live-on-the-stack-instead-of-the-heap)
- **Weak and unowned references** break cycles, and a **leak report** at exit says how many objects, and how many bytes, were never freed. [Weak references](bob.md#what-are-weak-and-unowned-references-how-do-i-break-a-reference-cycle)
- **`@[noalloc]`** makes any allocation in a message a compile error. [`@[noalloc]`](bob.md#how-do-i-write-code-that-never-allocates)
- **Cleanup:** `destroy` for objects, `defer` and `defer ifFailed` for scopes. [Cleaning up](bob.md#how-do-i-clean-up-resources-other-than-memory)

## Errors and safety
- **Checked failures, no exceptions.** A failure that nobody handles is a compile error, and costs about as much as a return. [Errors](bob.md#how-does-bob-handle-errors-are-there-exceptions)
- **Contracts:** `pre` and `post` conditions, and guards that fail instead of trapping. [Contracts](bob.md#what-are-contracts-pre-and-post)
- **Overflow, bounds, division and narrowing are checked,** and checks that can't fail are removed. Wrapping and saturating arithmetic are there if you ask. [Overflow](bob.md#what-happens-on-integer-overflow)
- **Error-return traces** show where a failure started and what it passed through. [Traces](bob.md#what-is-an-error-return-trace)
- **`unsafe`** marks raw pointers, C calls and casts. [Safety](bob.md#part-14-safety-and-unsafe)
- **Warnings** for a variable nothing reads, and for a block that holds `self` while `self` holds it; a constant expression that can only trap is an error. `--warnings-as-errors` makes warnings errors. [Diagnostics](bob.md#how-do-i-read-bobs-diagnostics-and-error-codes)
- **Stack overflow is a trap** on Linux and macOS; on Windows it ends the process, and isn't a trap yet. [Traps](bob.md#what-is-a-trap-and-what-happens-when-one-fires)
- **Hash tables are seeded** anew for each run of a hosted program, so chosen keys can't slow a program down. [Keys](bob.md#can-someone-slow-my-program-down-by-choosing-its-keys)

## Concurrency
- **Tasks,** task pools, structured groups and timeouts. No `async`/`await` colouring. [Tasks](bob.md#part-12-concurrency)
- **`@[shareable]` classes** take one message at a time, and the compiler refuses to send unshareable data to another task. [Shareable](bob.md#what-is-a-shareable-class-is-it-an-actor)
- **`@[runsOn:]`** ties a class to an executor, such as a UI thread. [Executors](bob.md#how-do-i-keep-some-work-on-one-thread-such-as-a-ui-thread)
- **Locks, atomics, semaphores, thread options and thread-local values.** [Locks](bob.md#what-about-mutexes-and-condition-variables)

## Compile time and reflection
- **Ordinary bob code can run while compiling,** to work out constants or check code. [Compile time](bob.md#can-i-run-code-at-compile-time)
- **`meta`** answers questions about types and code while compiling. [`meta`](bob.md#what-is-meta)
- **Run-time reflection** with levels, down to none at all. [Reflection](bob.md#does-bob-have-run-time-reflection-what-are-the-security-levels)

## Modules and builds
- **Modules** in the style of Object Pascal's units: an interface, an implementation, compiled separately. No headers. [Modules](bob.md#part-3-program-structure)
- **`bobc --make`** builds a program and every module it needs, in parallel, and only what's out of date. [Make mode](building.md#make-mode)
- **Static libraries, C DLLs and bob DLLs,** with a check that a new DLL still fits old programs. [New versions](bob.md#what-happens-when-i-ship-a-new-version-of-a-bob-dll)
- **Code for several systems:** `Target` says what a program is built for, a condition the compiler can decide leaves no code for the other side, and a module can have a version for each system in `platform/` folders. `bobc --check-targets=windows,linux` checks a program for each system without building it. [Several systems](bob.md#how-do-i-write-code-for-several-systems)
- **Small programs:** on Windows, no C runtime: a program needs only `kernel32.dll`. On Linux, glibc is linked only as the way into the OS, and on macOS libSystem is.

## Working with C and Windows
- **Calls to and from C,** function pointers and callbacks, unions and bit-fields. [C functions](bob.md#how-do-i-call-c-functions-how-do-i-pass-a-c-function-pointer)
- **`bobimport`** turns C headers and Windows' own metadata into bob modules, COM included. [bobimport.md](bobimport.md)
- **Windows programs:** Win32 and Direct2D examples are in `examples`. [GUI programs](bob.md#how-do-i-write-a-windows-gui-program-or-use-a-dll)

## Kernels and hardware
- **Freestanding and UEFI programs,** with no operating system underneath. [Freestanding](bob.md#what-is-a-freestanding-program)
- **Interrupt handlers, I/O ports, processor instructions, assembled `.obj` files and volatile memory.** [Hardware](bob.md#how-do-i-use-io-ports-processor-instructions-and-assembly)
- **A boot loader and a small kernel,** both in bob, are in the tests and boot in QEMU. [boot.md](boot.md)

## Tools
- **Debugging** with WinDbg on Windows, `gdb` and `lldb` on Linux, and `lldb` on macOS: lines, variables, and bob's types shown properly. [debugging.md](debugging.md)
- **For editors:** a C++ library, and `bobc --serve` with JSON, for problems, completion, hover, references and rename. [tooling.md](tooling.md), [serve.md](serve.md)
- **A linter,** and errors that suggest a fix `bobc --fix` can apply. [Linter](bob.md#is-there-a-linter)
- **A Python module** for reading and analyzing bob code. [python.md](python.md)
- **Options that explain:** `--explain-dispatch`, `--explain-effects`, `--explain-generics`, `--time-phases`. [building.md](building.md#using-bobc-on-bob-source)

## Platforms
| Platform | State |
|---|---|
| Windows x64 | complete; `bobc` itself runs here |
| UEFI, and bare x86-64 | built; no threads (a task runs in place) and no thread-local values |
| Linux x86-64 | **partly:** programs built on Windows with `--target=linux` run, threads, C calls and `-g` included. `bobc` itself doesn't run on Linux yet, and `--dll`, `Library load:` and `@[links:]` are refused. [Linux port status](porting.md#linux-port-status) |
| macOS on Apple silicon (arm64, macOS 14.4 or later) | built: `bobc` runs there and makes programs, static libraries, C libraries and bob libraries (`.dylib`), with `-g`. What needs x86-64 or Windows is a compile error. [macOS port status](porting.md#macos-port-status) |
| Android, ARM and RISC-V boards | not built; [porting.md](porting.md) has sketches |

## Not built yet
The ones people ask about first. The book has [the longer list](bob.md#g-whats-not-built-yet), and [roadmap.md](roadmap.md) the plan.
- `=` and hashing defined by your own types, and operators on records (a class can have its own `<`, and `sort` uses it)
- Format specifiers for numbers, and turning strings into numbers
- Generating code from `meta`
- Cancelling tasks, and timers
- On Linux: `bobc` itself, bob and C libraries as `.so` files with `Library load:`, and `@[links:]`
- Stack overflow as a trap on Windows
