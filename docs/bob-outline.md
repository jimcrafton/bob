# The Book of Bob — Outline

Nov 29, 2026

A list of topics for a programmer's guide to bob. Each part names the docs in the bob repo (`docs/`) that already cover it.

> **Superseded.** The book is written: [bob.md](bob.md). This is the plan it started from, kept for reference. What it calls a proposal (tagged unions, error handling, `@[noalloc]`, itables, C-header import) is built.

## Part 1: Introduction

- What is bob?
- Inspiration (Smalltalk-80, Objective-C's `objc_msgSend`, Swift's ARC, Object Pascal units, scratch-lang)
- What is bob good for?
- What is bob *not* trying to be? (design §1, goals and non-goals)
- How fast is bob compared to C++? (benchmarks.md)

## Part 2: Getting started

*Sources: building.md*

- Where to get started
- How to build bob
- What do I need installed? (CMake presets, LLVM)
- What does the build produce? What is `bobc`?
- How to build a bob-based program
- Where is main?
- What does "Hello, world" look like?
- How do I run the test programs?
- What platforms does bob run on? (Windows x64, UEFI, freestanding; Linux and macOS sketched in porting.md)

## Part 3: Program structure

*Sources: design §3.1, §11.5; semantics "Modules and libraries"*

- How is a program structured?
- What are modules?
- What is a library?
- What is a unit, and what does it have to do with Object Pascal?
- What is an interface file, and when do importers have to recompile?
- What are namespaces?
- What are attributes (`@[...]`), and which ones will I use most?

## Part 4: The basics

*Sources: grammar.md; semantics "Types", "Expressions", "Statements"*

- What does bob syntax look like if I've never seen Smalltalk?
- Unary, binary and keyword messages: how do I read `a foo: 1 bar: 2`?
- How do I declare variables? What does `:=` mean?
- What are the primitive types (`int32`, `real64`, `bool` …)? How can an `int` receive a message?
- What implicit conversions are there, and which ones are not allowed?
- How do I write if / while / for when everything is a message?
- What is `case`, and why does it sometimes not need an `else`?
- Why can't I assign to a parameter or a loop variable?
- What happens on integer overflow? (semantics "Overflow and traps")

## Part 5: Types

*Sources: design §4; semantics*

- What's the difference between a record and a class?
- What are enums? What are sets of enums?
- What are subranges (`0 to: 100`), and when are they checked?
- What are named types (`type PhysAddr := uint64`)? How do they differ from an alias?
- What are optionals, and how do I deal with `nil`?
- What is flow narrowing (why `x` stops being optional after a nil check)?
- What are tagged unions? What are C-style unions and bit-fields for?
- What are the built-in containers (arrays, dictionaries, sets)? Are they values or references?
- What is copy-on-write, and when does a copy actually happen?
- How do constants work?

## Part 6: Objects and messages

*Sources: design §4.3–4.8, §5*

- Does bob support OO programming?
- What are messages? Are they the same thing as Smalltalk's or Objective-C's messages?
- How do I declare a class? What are public and private sections?
- How do I create an object? (replaced `Name new` on 2026-11-27)
- What are required fields, and what does `init` do?
- How does inheritance work? What does `super` do?
- What are private messages, and who is allowed to send them?
- What is a protocol? How is it different from a Java interface or a Swift protocol?
- What are extensions? Can I add messages to `int32` or `string`?
- When is a message send resolved at compile time and when at run time? (§5.1, resolution tiers)
- What is a closed class hierarchy, and why would I want one?
- How do I see how the compiler dispatched each send? (`bobc --explain-dispatch`)

## Part 7: Blocks

*Sources: semantics "Blocks"*

- What is a block? Is it a lambda or a closure?
- How do I write a block's type (`{ int32 -> bool }`)?
- How do blocks capture variables?
- Can I return or store a block? What does "escaping" mean in bob?
- Why can't I `return` from inside a block?
- Which messages (`ifTrue:`, `whileTrue:` …) compile to plain loops and branches?

## Part 8: Memory

*Sources: design §6; semantics "Where objects live", "Reference counting (ARC)"*

- How does bob manage memory? Is there a garbage collector?
- What is ARC, and what does it cost?
- When does an object live on the stack instead of the heap?
- What are weak and unowned references? How do I break a reference cycle?
- What is the leak report, and what does it mean when I see it at exit?
- What is the tracked allocator?
- Can I use raw pointers? What are slices?
- How do I control alignment?
- What is `@[noalloc]`? (proposals.md, not built yet)

## Part 9: Text

*Sources: design §7; semantics "Strings"; tests/programs/unicode*

- How do I deal with text?
- Does bob support Unicode?
- How is a string stored? (UTF-8, 16-byte layout)
- What's the difference between byte, code point and grapheme views?
- Why is there no plain `length` (no ambiguous length)?
- How do I turn bytes into a string and back? (explicit, checked conversions)
- How do I format numbers into strings?

## Part 10: Errors and correctness

*Sources: semantics "Error handling", "Contracts"; proposals.md §3*

- How does bob handle errors? Are there exceptions?
- What is an error-return trace?
- What are contracts (pre/post)?
- What is a trap, and what happens when one fires?

## Part 11: I/O and the runtime

*Sources: design §10; semantics "Console, File and Clock"*

- How do I read from and write to disk?
- How do I print to the console and read input?
- How do I get the time, or measure how long something took? What is a `Duration`?
- What is in the bob runtime, and why doesn't it use the C runtime?

## Part 12: Concurrency

*Sources: design §10.4; semantics "Tasks and durations"*

- How do I use threads? Does bob support threads?
- What is a `Task`? What do `start` and `wait` do?
- Why is there no `async`/`await` (no function colouring)?
- How do timeouts work?
- What is structured concurrency (`Tasks run:`)?
- What does `@[async]` on a message do?
- What is a `@[shareable]` class? Is it an actor?
- How does bob prevent data races? What counts as "shareable"?
- What about low-level threading constructs like a mutex or a condition variable? (`@[mutex]`, `waitUntil:then:`, `Semaphore`, `@[atomic]`, `@[spinLock]`)
- What are task pools, and when do I need `startOnNewThread`?
- How can I deadlock, and how do I avoid it?

## Part 13: Compile time and reflection

*Sources: design §8, §9; semantics "Compile time", "Reflection"*

- Can I run code at compile time?
- What is `meta` (compile-time reflection)?
- Does bob have run-time reflection? What are the security levels?
- What is a `Reflector`, and why do I need one to call `perform:`?

## Part 14: Systems programming

*Sources: design §6.4–6.9; boot.md; bobimport.md; porting.md; semantics phases 9a–9f*

- Can I really write an operating system in bob?
- What is a freestanding program?
- How do I call C functions? How do I pass a C function pointer?
- How do I import a C header? (bobimport.md)
- How do I write a Windows GUI program or use a DLL? (examples/win32)
- How do I use I/O ports, processor instructions and inline assembly?
- How do I write an interrupt handler?
- How does the bob bootloader boot a bob kernel? (boot.md)
- How do I port bob to a new platform or CPU? (porting.md)
- Can bob run on small processors like Arduino or ESP32?

## Part 15: Tools

*Sources: tooling.md; python.md; design §11*

- How does the compiler work (the pipeline)?
- How do I read bob's diagnostics and error codes?
- Is there a linter?
- How do I write a tool against bob's syntax library (bobSyntax / bobSemantic)?
- Can I drive the compiler from Python?

## Appendices

- Grammar reference (grammar.md)
- Diagnostic code reference
- Attribute reference
- bob for Smalltalk programmers
- bob for C/C++ programmers
- bob for Swift and Objective-C programmers
- What's not built yet (the proposals and "not yet" notes)
