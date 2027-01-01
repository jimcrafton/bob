# Porting bob

bob runs on Windows x64 (hosted) and on bare x86-64 (`--profile=freestanding|uefi`), and in part on [Linux x86-64](#linux-port-status); `bobc` and its programs also run on [macOS arm64](#macos-port-status). This page explains what a new platform has to provide, how to write it, and what that looks like on Linux, macOS and Android. The last section covers microcontrollers (Arduino, ESP32) and FPGA soft cores.

The code samples for platforms that don't exist yet are sketches of the shape, not code in the tree.

## Linux port status
As of 2027-01-01. Steps 0 to 3 of the plan's 8 are done, and so are step 6, debugging, and the first task of step 4, calls to C. The plan is [bob-proposal-linux-port.md](bob-proposal-linux-port.md), its decisions are in [design.md](design.md) §11.7, and each task is in [roadmap.md](roadmap.md) under "Linux port (LX)".

**In one sentence:** `bobc` on Windows makes Linux programs that run on glibc 2.34 or later, threads included; `bobc` doesn't run on Linux yet.

```mermaid
flowchart LR
    S0["0: shared code<br/>builds with clang"]:::done --> S1["1: programs<br/>from Windows"]:::done
    S1 --> S2["2: files,<br/>clocks"]:::done
    S2 --> S3["3: threads"]:::done
    S3 --> S4["4: C calls"]:::next
    S4 --> S5["5: bobc<br/>on Linux"]
    S5 --> S6["6: debugging"]:::done
    S5 --> S7["7: shared<br/>libraries"]
    classDef done fill:#d5f0d9,stroke:#2e7d32,color:#000
    classDef next fill:#fff0c2,stroke:#b27a00,color:#000
```

| Step | Tasks | State |
|---|---|---|
| 0. Shared runtime code and the tooling libraries build with clang | LX-01, LX-02 | ✅ |
| 1. Linux programs made on Windows | LX-03 to LX-06 | ✅ |
| 2. Files, console input, clocks | LX-07 | ✅ |
| 3. Threads: tasks, pools, executors, locks | LX-08 to LX-11 | ✅ |
| 4. C calls: records by value, small integers, `@[links:]` | LX-12 to LX-14, LX-23 | LX-12 to LX-14 ✅, LX-23 **next** |
| 5. `bobc` and its tests on Linux | LX-15 to LX-17 | not started |
| 6. Debugging with DWARF, `gdb` and `lldb` | LX-18 to LX-20 | ✅ LX-20, DWARF for freestanding programs, was tried and not built ([debugging.md](debugging.md#freestanding-programs-under-qemu-an-experiment)) |
| 7. bob libraries as `.so`, `Library load:` | LX-21, LX-22 | not started |

**What a Linux program can and can't do today:**

| Feature | On Linux |
|---|---|
| The language: classes, generics, failures, contracts, reflection | works |
| Strings, containers, bob's own allocator, the leak report, traps | works |
| Files, console, clocks | works; [semantics.md](semantics.md#console-file-and-clock-design-103) lists the small differences |
| Modules | work as static libraries; each is compiled for one system (`sema.otherTarget`) |
| `Task` and everything on it, threads that C starts | works; [semantics.md](semantics.md) lists the differences in thread priorities and native handles |
| Calls to C | works, records by value included. Records with bit-fields are refused (`sema.unsupported`), and so are a few that GCC and clang pass differently ([semantics.md](semantics.md)) |
| `-g` | works: lines, names and variables in gdb and lldb, with strings, containers and objects in bob's terms once the debugger is told of the script ([debugging.md](debugging.md#on-linux-and-macos)) |
| `@[links:]`, `--dll`, `Library load:` | refused by `bobc`, which names the roadmap entry that brings them. The rule for `@[links:]` is decided (LD6) and not built (LX-23); until then a C library's `.a` file can be given to `bobc` |
| Windows-only features, such as COM apartments | refused when compiling (`sema.notOnTarget`, `Analyzer::refuseWindowsOnly`); `platformApartmentOpen` answers false |

**How it's tested.** `bobTests` on Windows also compiles the `run` programs for Linux and runs them through WSL. All of them are meant to pass. A program that calls Windows has a Linux version in `tests/programs/runLinux`. Without WSL those tests are skipped. `python tools/check.py --linux` runs the port's own checks ([building.md](building.md#checks-before-pushing)).

To try it, see [building.md](building.md#linux). How the platform layer works is in [§3.3](#33-linux-x86-64-built-in-part).

## macOS port status
As of 2027-01-01. All of the plan's steps, MX-01 to MX-11, are done and on main. The plan, with what each step found, is [bob-proposal-macos-port.md](bob-proposal-macos-port.md), and the tasks are in [roadmap.md](roadmap.md) under "macOS port (MX)".

**In one sentence:** `bobc` runs on a Mac with Apple silicon and makes programs for macOS 14.4 or later, bob libraries and debug information included.

| Feature | On macOS |
|---|---|
| The language, strings, containers, bob's own allocator, the leak report, traps | works |
| Files, console, clocks, `Task` and everything on it, threads that C starts | works; [semantics.md](semantics.md) lists the differences in thread priorities, processors and native handles |
| Modules, and compile-time code | work; compile-time code runs in `bobc`, on the Mac |
| Calls to C, `@[links:]` | work, by Apple's arm64 rules. Records with bit-fields are refused, and so is a record with vectors as a variadic argument (`sema.unsupported`) |
| `-g` | works: DWARF in a `.dSYM`, which needs `dsymutil`, and `lldb` shows bob's types ([debugging.md](debugging.md#on-linux-and-macos)) |
| `--dll`, `--dll=bob`, `Library load:` | work, as `.dylib` files. A bare name is looked for beside the program, then in the system's folders, and nowhere else |
| What needs x86-64: a port's `contents`, `@[interrupt]`, every `Cpu` message but `pause` | refused when compiling (`sema.notOnTarget`, `Analyzer::refuseX64Only`) |
| Windows-only features: `ThreadOptions apartment:`, `.def` files, `--subsystem=windows` | refused: the first when compiling (`sema.notOnTarget`), the others by `bobc` |

**How it's tested.** `bobTests` on a Mac runs the `run` programs but two, which need x86-64 (`notOnMacos` in `tests/runProgramTests.cpp`). A program that calls Windows has a version in `tests/programs/runMacos`, or in `tests/programs/runLinux` when one does for both. `python3 tools/check.py` has a macOS part ([building.md](building.md#checks-before-pushing)).

To try it, see [building.md](building.md#macos). How the platform layer works is in [§3.4](#34-macos-arm64).

## 1. The layers

A bob executable is three things linked together:

```text
 ┌─────────────────────────────────────────────┐
 │ the program: LLVM output of bobc            │  target triple, data layout, C ABI,
 │                                             │  interrupt stubs, Cpu/port instructions
 ├─────────────────────────────────────────────┤
 │ runtime core: src/runtime/core              │  OS-independent: objects, ARC, strings,
 │ (+ atomics.h, intrinsics.h, crt/)           │  containers, Unicode, msgSend lookup, traps
 ├─────────────────────────────────────────────┤
 │ platform layer: src/runtime/platform/<os>   │  memory, output, exit, entry,
 │ (+ ABI assembly: msgSend, stack probe)      │  the msgSend trampoline
 └─────────────────────────────────────────────┘
```

A port touches the bottom layer (always) and the compiler's target description (when the CPU or object format changes). The core stays as it is. It reaches the OS only through `platform/platform.h` and `bobRuntimeWrite`, and the compiler only through `core/atomics.h` (atomics) and `core/intrinsics.h` (byte swaps, bit scans, 128-bit products, the flags register, `cli`/`sti`), which have MSVC and GCC/Clang versions. Nothing else in `core/` tests the compiler or the OS; `tools/check.py` checks that. The class registry's brackets depend on the object format, so they're in the platform layer: `platform/common/coffClassRegistry.cpp` for Windows, freestanding and UEFI.

## 2. What the platform layer provides

### 2.1 The functions (`src/runtime/platform/platform.h`)

| Function | Called by | Must do |
|---|---|---|
| `void* platformAllocate(uint64_t size)` | object, string, array and table creation; method caches | Return a **zeroed**, **16-byte-aligned** block of at least `size` bytes, or `nullptr`. The core then traps with "out of memory". |
| `void* platformReallocate(void* block, uint64_t size)` | growing strings, arrays and tables | Resize, keeping the old contents and **zero-filling the growth**. On failure return `nullptr` and leave `block` valid. |
| `uint64_t platformBlockSize(void* block)` | the leak counter, `bobGrowBuffer` | Return the size last asked for. |
| `void platformFree(void* block)` | the last release of an object or buffer | Free the block. It's never null. |
| `[[noreturn]] void platformTrapExit(int32_t reason)` | `bobRuntimeTrap`, after it has written `bob: runtime trap: <reason>` | End the process with `abi::trapExitCode` (101), or halt, on a bare machine. Never return. |
| `extern "C" void bobRuntimeWrite(int32_t stream, const uint8_t* bytes, uint64_t count)` | traps, the leak report (later: `print`, I/O) | Write UTF-8 bytes to stream 1 (out) or 2 (error) (`abi::StreamId`). Writing partially or not at all is allowed, but it must not fail loudly. |
| `platformFileOpen(path, pathCount, mode, error)`, `platformFileRead`, `platformFileWrite`, `platformFileSeek`, `platformFileSize`, `platformFileClose` | `File` (`core/io.cpp`, design §10.3) | Handles are opaque nonzero `int64` values (0 = not open). Paths are UTF-8, not NUL-terminated. On failure, set `*error` to an `abi::IoError` code: map the OS's "not found", "access denied" and "exists" errors, everything else `other`. Read returns 0 at the end, -1 on failure; write writes everything. Linux: `open`/`read`/`write`/`lseek`/`fstat`/`close`, `errno` mapped the same way. |
| `int64_t platformReadInput(uint8_t*, uint64_t)` | `Console readLine` | Standard input as UTF-8, 0 at the end. Windows converts console input from UTF-16 (`ReadConsoleW`); a pipe passes bytes through. Linux: `read(0, …)`. |
| `void* platformLoadLibrary(path, pathCount, error)` | `Library load:` (`core/objects.cpp`, design §6.9) | Maps a bob DLL and runs its entry (which registers its classes); answers its image handle, the same value the DLL's entry receives. On failure, null and `*error` an `abi::IoError` (`notFound` when the file or one it needs is missing). A name without a directory means the program's own directory or the system's, for it and for what it needs, never the current directory or `PATH`; a path is the OS's business. Libraries are never unloaded. Windows: `LoadLibraryExW`. Freestanding: always fails with `other`, since `Library load:` is rejected there; a freestanding program uses `Library loadImage:` instead, which the runtime's own PE loader serves (`platform/freestanding/freestandingLibrary.cpp`, no platform function). Linux: `dlopen`. |
| `ThreadStart platformThreadStart(entry, argument, options, handle)`, `platformApartmentOpen`, `platformApartmentClose` | `Task` (`core/tasks.cpp`, design §10.4) | Start `entry(argument)` on a new thread and answer `started`, `none` (the platform has no threads; the runtime then runs it in place), `failed` or `badProcessor` (both trap). `options` may be null; otherwise set its name, stack size, priority and processors before `entry` runs. The apartment functions are COM's (`CoInitializeEx`, `CoUninitialize`); elsewhere, return false and do nothing. Windows: `CreateThread`. Linux: `pthread_create`. Once a thread exists, `pageHeap` and the method caches lock (`SpinLock` in `runtimeInternal.h`). |
| `platformWaitWhile(word, value, timeoutNanoseconds)`, `platformWakeOne(word)`, `platformWakeAll(word)` | Every wait (`core/waiting.cpp`): tasks, turns, locks, pools, executors | Sleep if `*word` is `value`, comparing and going to sleep in one step, until a wake of that address or the timeout (< 0 is for ever). It may return early for no reason; the caller looks again. The runtime spins before it calls this and wakes only when a thread sleeps, so these need no spinning of their own. A wake uses only the address: the memory may be gone. Windows: `WaitOnAddress`, `WakeByAddressSingle`, `WakeByAddressAll`, looked up in `kernelbase.dll`. Linux: `futex` with `FUTEX_WAIT_PRIVATE` (its timeout is on the monotonic clock) and `FUTEX_WAKE_PRIVATE`. With no threads: do nothing. |
| `platformProcessorCount`, `platformThreadValue`, `platformSetThreadValue` | Task pools (`core/tasks.cpp`): the default pool and `TaskPool` | How many workers the default pool runs (at least 1): the processors the process may use. One thread-local pointer for the whole runtime: the thread's state (a worker's pool, its heap, its leak counts, the error-return trace), set on the main thread by `bobThreadMain`, which the platform's entry calls first; null on a thread that C started, until it enters bob. Until a second thread exists the runtime doesn't read it at all. Windows: `GetProcessAffinityMask`, `GetSystemInfo`, `TlsAlloc`/`TlsGetValue`/`TlsSetValue`. Linux: `sched_getaffinity`, and `thread_local`. With no threads, return 1 and make the rest no-ops: tasks then run in place. |
| `platformHasThreads`, `platformThreadHasValue`, `platformThreadRoom(size, ended)` | Threads that C started (`core/tasks.cpp`) | Whether there can be more than one thread. Whether the calling thread's value is set, keeping the OS's error value. Zeroed memory from outside bob's heap that becomes the calling thread's value, with a function to call on that thread as it ends, but not when the process ends or the code is unloaded. Windows: `HeapAlloc`, `FlsAlloc`'s callback, `RtlDllShutdownInProgress`. Linux: `pthread_key_create`'s destructor. With no threads: false, true and null. |
| `platformCurrentThread` | `@[shareable]` turns (`core/tasks.cpp`) | A nonzero number unique to the calling thread while it runs: which thread is inside an object, for the re-entry and own-queue traps. Windows: `GetCurrentThreadId() + 1`. Linux: the address of a `thread_local`. With no threads: 1. |
| `platformThreadHandle`, `platformThreadHandleDuplicate`, `platformThreadHandleClose`, and `platformThreadStart`'s `handle` | `nativeHandle`, `NativeThread` (`core/tasks.cpp`) | The native handle of the calling thread, open until it ends; a new handle to the same thread; closing one. 0 on failure, which traps. `platformThreadStart` leaves the new thread's handle open when asked for it. Windows: `DuplicateHandle`, fiber-local storage, `CloseHandle`. Linux: `pthread_self`, and a count of holders (§3.3). With no threads: 0. |
| `platformThreadNumber` | `Thread current` (`core/tasks.cpp`) | A nonzero number for the calling thread that no other thread gets, before or after: a thread-local value, taken from a counter when the thread first asks. It must work on threads the runtime didn't start, and keep the OS's error value. With no threads: 1. |
| `int64_t platformMonotonicNanoseconds()`, `int64_t platformWallNanoseconds()` | `Clock` | Monotonic nanoseconds from any start, and nanoseconds since 1970 UTC. Windows: `QueryPerformanceCounter`, `GetSystemTimePreciseAsFileTime`. Linux: `clock_gettime(CLOCK_MONOTONIC / CLOCK_REALTIME)` (syscall 228 on x86-64). Freestanding: the `nanoseconds` hook, or timestamp ticks, and 0. |
| `void* platformAllocatePages(uint64_t count)`, `void platformFreePages(void*, uint64_t count)`, `void* platformReallocatePages(void*, uint64_t oldCount, uint64_t newCount)`, `bool platformDecommitPages(void*, uint64_t count)`, `bool platformRecommitPages(void*, uint64_t count)` | only `platform/common/pageHeap.cpp` | Optional, and recommended. Runs of `abi::platformPageSize` bytes (4096; 16384 on macOS), at least 16-byte aligned and **zeroed** (fresh OS pages are). Resizing keeps the contents and zeroes new pages, in place when the OS can. Decommit gives the memory behind whole pages inside a run back to the OS while keeping the addresses (`VirtualFree MEM_DECOMMIT`, `madvise(MADV_DONTNEED)`); recommit makes them usable again, zeroed. A platform that can't decommits nothing (return false) and recommits trivially (true). A platform that provides these gets the shared size-class allocator instead of writing the four block functions: blocks up to 256 KB come from 52 size classes in 64 KB-aligned regions (asked for 1 MB at a time, growing to 16 MB, and just what's needed when a bigger run fails), found again through a 64 KB slot map per 4 GB of addresses; larger ones are page runs. Empty chunks are pooled and, past an adaptive limit, decommitted. Every platform in the tree uses it: Windows, freestanding, Linux and macOS (docs/benchmarks.md "The object heap"). |

### 2.2 The entry point (hosted platforms)

The image starts at `abi::entrySymbol` (`bobStart`, named by the linker's entry option) or wherever the OS's loader enters. The platform's entry must:

1. Set up whatever output needs (Windows opens the console handles).
2. Call `startHashes(text, count, random)` (`core/runtimeInternal.h`) once, before anything is hashed: the value of the environment variable `BOB_HASH_SEED` (`count` 0 when it isn't set), and a random number from the OS or the processor. Without the call the seed is 0, as in a freestanding program. A DLL with a runtime of its own does it in its entry (`win64HashSeed.cpp`, `linuxEntry.cpp`, `macosHashSeed.cpp`).
3. Build the arguments: an `array of: string` holding the arguments after the program name, as UTF-8, using `bobStringFromBytes` and `bobArrayPush` with a string element descriptor (see `win64Entry.cpp`).
4. Call `int32_t bobMain(void* args)`, which the compiler generates. It calls the program's `main`.
5. Release the arguments, call `bobRuntimeReportLeaks()`, and exit with `bobMain`'s result.

A freestanding image has no such entry: it starts at the program's own C export (`--entry=`).

### 2.3 Rules every implementation follows
- **No C runtime.** The runtime is built `/GS- /Zl /GR- /EHs-c-` (MSVC) or `-fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics` (clang, for Linux and macOS). It may call only the OS's own interface: kernel32 on Windows, libSystem on Apple, where that is the only stable interface, and libc on hosted Linux, used only as the way into the OS and only from `platform/linux` and `platform/common/stackOverflow.cpp` (`bob-proposal-linux-port.md`, LD1). `crt/crtSupport.cpp` builds with both compilers; with GCC/Clang its functions are `no_builtin`, so their loops aren't turned back into calls to themselves.
- **What threads share without a lock** is read and written through `core/atomics.h` (`load`, `store`, `peek`), never as a plain `volatile`: MSVC orders those between threads by default, and clang doesn't. `tests/threadSanitizer.sh` finds one that was missed.
- **Threads.** Interrupt handlers can't allocate (§6.8), so nothing re-enters `pageHeap.cpp`. Each thread allocates from its own heap without a lock, and a block freed on another thread goes back to its owner through a lock-free list. One `SpinLock` guards the shared regions, slot map and heap registry, and it's taken at most once per 64 KB chunk. The ARC counts use atomics. A platform that writes its own block functions instead also implements `platformReleaseThreadHeap(heap)`, which is called as a thread ends; it can do nothing if its heap is shared.
- **`@[threadLocal]`** values hang off the runtime's per-thread state (`core/threadLocals.cpp`), so they need nothing from the platform beyond its one thread value. As a program exits, its entry calls `bobThreadLocalsRelease` and then `bobTasksQuiesce`, before the leak report.
- **The implicit C runtime.** Code generated by LLVM and MSVC can call `memcpy`, `memset`, `memmove` and `memcmp` (`crt/crtSupport.cpp`). Windows also wants `_fltused` and a `__chkstk` stack probe. 32-bit targets also need the compiler-rt builtins for 64-bit division (`__udivdi3` and friends).

### 2.4 ABI glue, per CPU and calling convention (assembly)
- **`bob_msgSend`:** the trampoline for dynamic sends. It probes the receiver class's method cache (`BobClass.cache` at offset 48, `{mask, entries[{selector, imp}]}`). On a miss it saves every argument register, calls `bobMsgSendLookup(isa, selector)`, restores them and **tail-jumps** to the implementation, so the callee sees the caller's arguments unchanged. One per calling convention (§3).
- **The class registry** (`platform/classRegistry.h`), per object format: the linker gathers a pointer to each class at `invoke` in one section, and the header gives the core its range. COFF brackets `.bobcls$m` with sections that sort before and after it (`platform/common/coffClassRegistry.cpp`); ELF linkers define `__start_bobcls` and `__stop_bobcls` around the section `bobcls`; Mach-O linkers define `section$start$__DATA$__bobcls` and `section$end$__DATA$__bobcls`. Another object format adds its own.
- **Stack probe:** a frame larger than a page must touch each page as it's taken, or it can step over the guard page. A new target needs one of two:
  - `__chkstk`, which LLVM calls unasked on Windows, freestanding and UEFI included.
  - Probes in the code itself, for the targets that `probesStackInCode` names (`shared/target.h`): Linux and macOS. They're 4 KB apart, so the guard has to be at least that. The runtime's own C++ needs them too: `-fstack-clash-protection` on Linux; Apple's clang does it unasked.
- **Stack overflow:** `platform/common/stackOverflow.cpp`, for Linux and macOS. A program's entry calls `trapStackOverflows()`, which handles `SIGSEGV` and `SIGBUS` on a signal stack, and each thread bob starts has a `SignalStack`. A fault within a page of the stack pointer is an overflow, thanks to the probes. Any other ends the program as if there were no handler, so core dumps and exit codes stay the same.

### 2.5 Steps for a new platform
1. Create `src/runtime/platform/<os>/` with memory, console and entry files implementing §2.1 and §2.2. Reuse `platform/common/pageHeap.cpp` if the OS gives you pages.
2. Add the `msgSend` for the platform's calling convention.
3. In `src/runtime/CMakeLists.txt`, add `BOB_RUNTIME_<OS>_SOURCES`. Build a `bobrt` variant from `BOB_RUNTIME_CORE_SOURCES` + `core/trap.cpp` + the CRT list + yours, using the right compiler flags. A system with another compiler has a project of its own, which lists the same core files: `src/runtime/linux/CMakeLists.txt`, and `src/runtime/macos/bobrt.cmake`, which `bobc`'s build on a Mac includes.
4. Teach the compiler the target (§4): triple, linker invocation, C ABI, and the CPU-specific features.
5. Run `bobTests`. The run programs in `tests/programs/run` are the conformance suite.

## 3. Examples

### 3.1 Windows x64 (built; the reference)
`platform/win64/`:
- `win64Memory.cpp`: the page source for `pageHeap.cpp`, which is `VirtualAlloc`. Each run reserves twice its size and commits what's asked; resizing commits more in place while the run's own reservation has room (checked with `VirtualQuery`), else moves. Decommit and recommit are `VirtualFree(MEM_DECOMMIT)` and `VirtualAlloc(MEM_COMMIT)`.
  - `bobrtHosted` runs compile-time code on worker threads, so it uses `win64HeapBlocks.cpp` instead: the four block functions straight on the locked process heap.
- `win64Console.cpp`: `WriteConsoleW` (UTF-8 → UTF-16 chunks) or `WriteFile`.
- `win64Entry.cpp`: `bobRunProgram`, with its own `CommandLineToArgvW`-compatible splitter and `ExitProcess`. `bobStart`, which calls it, is in `win64Start.cpp`; a program that shares `bobrt.dll` has a `bobStart` of its own.
- `msgSend.asm`: `rcx`=self, `rdx`=selector; saves `rcx rdx r8 r9 xmm0–3`.
- `chkstk.asm`, plus `kernel32.def` turned into an import library.

### 3.2 Freestanding / UEFI (built)
`platform/freestanding/freestandingPlatform.cpp`:
- The pages come from the program's `allocatePages:`/`freePages:count:` hooks, under `pageHeap.cpp`. The platform zeroes them, since hooks needn't, and resizes a run by allocating, copying and freeing. There's no decommit hook, so the program keeps its pages, though empty chunks are still reused across size classes. A simple page source with a free list is `PageHeap` in `tests/programs/boot/pcBoot.bob`. Leave it room: small blocks come from regions of 1 MB, then 2 MB and up to 16 MB (or just what's needed, when that much isn't there), which the runtime keeps.
- `bobRuntimeWrite` goes to its `write:stream:` hook.
- `platformTrapExit` calls `halt:`, then `cli; hlt` forever.

The compiler generates the `bobPlatform*` C functions from `extends Platform { … }` (design §6.4).

### 3.3 Linux x86-64 (built in part)
[Linux port status](#linux-port-status) says what's done. A hosted program links libc, but only as the way into the OS: memory, strings and formatting stay bob's own.

`platform/linux/`:
- `linuxStart.S`: `_start`, which calls libc's `__libc_start_main` with `bobLinuxMain`. libc then initialises itself and any C libraries.
- `linuxEntry.cpp`: ignores `SIGPIPE`, makes the arguments (bytes that aren't UTF-8 become U+FFFD), calls `bobMain`, reports leaks, and ends with `exit`, so C libraries clean up.
- `linuxMemory.cpp`: the page source for `pageHeap.cpp`. `mmap` gives zeroed pages, `mremap` grows a run in place or moves it, `madvise(MADV_DONTNEED)` decommits, and recommitting needs nothing.
- `linuxConsole.cpp`: `write`, again when a signal interrupts it. A trap ends with `_exit(101)`.
- `linuxThreads.cpp`: the only file that uses `pthread`.
  - Sleeping on a word is the `futex` system call, through libc's `syscall`. Timeouts go by the monotonic clock.
  - The record of each thread comes from pages the file keeps for itself, never given back: a thread lets go of its own after its bob heap has gone.
  - A new thread sets its own name and priority, and its creator waits for that. If the priority is refused, the thread ends without running its entry. Stack size and processors are set before it's created.
  - A handle is the `pthread_t`. The thread and each holder count as a reference, and the last one to go detaches the thread, which never waits.
  - The thread's value and number are `thread_local`, in the initial-exec model, so reading them calls nothing. `pthread_key` is only for its destructor (`platformThreadRoom`). A thread that bob started clears its value once its entry returns, so a C library's destructor that calls bob after that registers it as one of C's.
- `linuxIo.cpp`: `open`, `read`, `write`, `lseek`, `fstat` and `close`, made again when a signal interrupts them (`close` never is, as the descriptor is gone by then). A handle is the descriptor + 1. `errno` maps to the `IoError` Windows gives for the same mistake, so opening a folder is refused too. Clocks are `clock_gettime`; libraries are `dlopen` with `RTLD_NOW`.
- `msgSend.S`: `rdi`=self, `rsi`=selector; saves `rdi rsi rdx rcx r8 r9 xmm0–7`, and `rax`, which variadic calls use. `r10` and `r11` are scratch.
- `libc.map` and `libcStub.cpp`: a stub `libc.so.6` with the names and versions of the functions above, at most glibc 2.34. Programs link against it, so linking needs no Linux SDK, and find the real one when they run.

Build: the project in `src/runtime/linux`, with clang on Linux. Link: `ld.lld -pie`, with `-z relro -z now` and `--gc-sections` (`driver/linker.cpp`, `buildElfArguments`). Tests: the runtime's own, and the `run` programs through WSL (building.md, "Linux"). Compiler side: §4. The C ABI: §4.

### 3.4 macOS arm64
[macOS port status](#macos-port-status) says what's done. `bobc` runs on a Mac and makes programs for it; `bobTests` runs all the `run` programs there but two, which need x86-64 (`bob-proposal-macos-port.md` has what each step found). `-g` writes DWARF, and `lldb` shows bob's types (debugging.md). `--dll`, `--dll=bob` and `Library load:` make and load `.dylib` files (semantics.md, "bob DLLs"). Apple supports neither raw system calls nor static executables, so programs link libSystem, only as the way into the OS.

`platform/macos/`:
- `macosEntry.cpp`: `bobRunProgram`, which `main` calls (`macosStart.cpp`, or the program's own when it shares the runtime). dyld calls `main` once C libraries are ready. Otherwise as on Linux.
- `macosLibrary.cpp` and `macosImages.cpp`: the start of a library, which then stays loaded, and of each image that shares `libbobrt.dylib`.
- `macosMemory.cpp`: the page source, in pages of 16 KB. There's no `mremap`, so a run grows in place when the addresses after it are free, and is copied otherwise. Decommitting maps new pages over the old, as `madvise` doesn't promise zeros.
- `macosConsole.cpp`, `macosIo.cpp`: as on Linux, at most 1 GB at a time, since macOS refuses over 2 GB. The monotonic clock is `CLOCK_UPTIME_RAW`, the one timeouts go by.
- `macosThreads.cpp`: the only file that uses `pthread`.
  - Sleeping on a word is `os_sync_wait_on_address`, public since macOS 14.4.
  - The thread's value is under a pthread key, as dyld may free `thread_local` ones before bob's destructor runs. macOS clears every key as a thread ends, so the destructor sets the value again first.
  - Stacks are 8 MB unless asked otherwise: macOS's default is 512 KB.
- `msgSend.S`: `x0`=self, `x1`=selector; saves `x0–x8` and `q0–q7`. arm64 may reorder loads, so it reads an entry's selector with `ldar` before its `imp`.
- `libSystem.tbd`: a stub with the names of the functions above. Linking needs no Xcode.
- `macosHeapBlocks.cpp`: the block functions straight on `malloc`, for `bobrtHosted`, as `win64HeapBlocks.cpp`. `hosted/compileThreadPosix.cpp` has the thread that compile-time code runs on: a trap leaves it with `longjmp`, and one that runs too long can't be ended.
- The class registry is the section `__DATA,__bobcls`, between `section$start$__DATA$__bobcls` and `section$end$__DATA$__bobcls`.

In the compiler, `codegen/arm64Workarounds.cpp` keeps LLVM 23.1 from two mistakes on arm64: it loses fields of 4-byte records passed on the stack, and fails at `-O0` on large frames with a variable aligned past 16 bytes. Try without it when LLVM is updated: `tests/programs/runMacos/smallRecordArguments.bob` and `tests/cSignatureTests.cpp` show both.

Build: with `bobc`, or alone from `src/runtime/macos` (building.md, "macOS"). Link: `ld64.lld -arch arm64 -platform_version macos 14.4 14.4 -dead_strip`, which also signs the program ad hoc, as arm64 requires (`driver/linker.cpp`, `buildMachOArguments`). LLVM adds Mach-O's leading underscore to C symbols.

### 3.5 Android (sketch)
Android is Linux, so the kernel side is the same as §3.3, with aarch64 syscall numbers and `svc #0`. There are two shapes:

- **Command-line executable** (run with `adb shell`): the Linux port as it is, built for `aarch64-linux-android` and linked `-pie`. Android 5 and later refuse non-PIE executables, so `_start` has to apply its own relocations, or link against bionic's start-up code (`crtbegin_dynamic.o`).
- **App** (an APK): there's no `main`. The system loads a shared library and calls into it, either `android_main(android_app*)` through the NDK's `native_app_glue` (NativeActivity) or JNI functions from Java/Kotlin. This matches the freestanding model: bob builds a `.so` whose entry is a C export (`--entry=android_main`). The platform layer implements §2.1 with bionic: `mmap`, `__android_log_write(ANDROID_LOG_INFO, "bob", …)` for `bobRuntimeWrite` (stdout goes nowhere in an app), and `abort()` for traps. It does no argument handling.

## 4. The compiler side: where Windows x64 is assumed today

| What | Where | For another target |
|---|---|---|
| Target triple, object format, file names | `src/shared/target.h` (`TargetSystem`), `driver/objectEmitter.cpp` | `--target=windows\|linux\|macos` picks one; another system is another `TargetSystem`. The data layout comes from LLVM's TargetMachine. Freestanding and UEFI always use Windows' |
| Linking: `lld-link` options, `kernel32.lib`, SDK fallback, `/subsystem` | `driver/linker.cpp`, `driver/toolchain.cpp`, names in `src/shared/abi.h` | Linux: `ld.lld` (`buildElfArguments`), `libbobrt.a`, `libc.so.6`. macOS: `ld64.lld` (`buildMachOArguments`), `libbobrt.a`, `libSystem.tbd` |
| Module static libraries | `driver/objectEmitter.cpp` (`writeStaticLibrary`) | COFF archives for Windows, GNU ones for Linux, Darwin's for macOS |
| C ABI for `@[extern: "C"]` records | `codegen/codegenExtern.cpp` (`cSignature`, `toC`, `fromC`) | Windows x64, Linux x86-64 (`cPassingSystemV`) and Apple's arm64 (`cPassingArm64`). `Analyzer::checkCTypes` refuses what would be passed wrongly, such as records with bit-fields, or what C compilers pass differently. `tests/cSignatureTests.cpp` compares random signatures with clang on macOS, and with GCC and clang for Linux. LLVM leaves aggregate passing to the front end: System V classifies by eightbytes (INTEGER/SSE), AAPCS64 has HFAs and indirect returns via `x8`, RISC-V has its own rules |
| Interrupt stubs | `codegen/codegenHardware.cpp` (`emitInterruptStub`): Windows volatile set, frame in `rcx` | System V x86-64: also `rdi rsi`, `xmm6–15`, frame in `rdi`. Cortex-M: no stub (hardware stacks `r0–r3 r12 lr pc xPSR`). RISC-V: a stub ending in `mret` |
| `port of:`, `Cpu` messages | `semantic/builtinMessages.cpp` (the `Cpu` table), `semantic/analyzerHardware.cpp` (`checkCpuSend`), `codegen/codegenHardware.cpp` | x86 only: `Analyzer::refuseX64Only` refuses the rest of `Cpu` but `pause` on macOS. Other CPUs need their own `Cpu` table (`wfi`, `cpsid i`, `csrr`…). Ports don't exist there; MMIO through `volatilePointer` already works |
| `bobMain`, `bobStart`, runtime symbol names | `src/shared/abi.h`, `codegen/codeGenerator.cpp` (`emitEntryPoint`) | unchanged; Mach-O adds the underscore by itself |

The syntax library (`src/syntax`) and the analyzer (`src/semantic`) are target-independent, apart from the hardware tables above.

## 5. Small processors: Arduino, ESP32, FPGA

### 5.1 Size today
Measured with `bobc -O2`:

| Program | Total size | Code |
|---|---|---|
| `--profile=freestanding`, no allocation | 944 bytes | 468 bytes |
| UEFI hello (strings, arrays, number formatting, traps) | 24 KB | 4.5 KB |

The linker leaves out runtime object files nothing references. But `core/unicode.cpp` holds both the UTF-8 codec and the grapheme tables, so any string use probably brings the tables in. They're likely most of the hello's 19 KB of read-only data. That hasn't been checked; splitting the file would settle it.

The 9e rule (no allocation and no ARC in interrupt handlers) and freestanding `Platform` hooks are exactly the model firmware needs. Code that never allocates pulls in no heap at all.

### 5.2 Targets

| Target | CPU / memory | LLVM backend | Fit |
|---|---|---|---|
| Arduino Uno R4, Nano 33, Due; most STM32/nRF/RP2040 boards | ARM Cortex-M0+/M3/M4/M33, 32–512 KB SRAM | ARM, in tree (`thumbv6m/v7m/v7em/v8m-none-eabi`) | **Good.** Freestanding profile, Platform hooks over a linker-script heap, MMIO via `volatilePointer` |
| ESP32-C3 / C6 / H2 | RISC-V RV32IMC, 320–512 KB SRAM | RISC-V, in tree (`riscv32-unknown-none-elf`) | **Good**, bare metal or as an ESP-IDF component |
| ESP32 / S2 / S3 | Xtensa LX6/LX7, 320–520 KB SRAM, dual core | Xtensa: Espressif's LLVM fork; upstream is partial | **Doable** with the fork. ESP-IDF integration as below |
| FPGA soft cores: VexRiscv, NEORV32, PicoRV32, Intel Nios V, AMD MicroBlaze V | RV32I/IMC, KBs of block RAM to MBs of DDR | RISC-V, in tree | **Good**: the same as a RISC-V microcontroller (classic MicroBlaze has no upstream LLVM backend) |
| Arduino Uno / Nano / Mega (ATmega328P, 2560) | 8-bit AVR, 2–8 KB SRAM, 32–256 KB flash | AVR, in tree | **Subset only**: records, fixed arrays, static messages and MMIO, with no heap objects |
| FPGA fabric itself | n/a | n/a | **No.** bob compiles to instructions, not circuits. High-level synthesis (C/C++ → RTL, or CIRCT-based flows) is a different compiler. bob fits next to the FPGA: on its soft core, or in a host driver talking to it over PCIe/MMIO |

### 5.3 What has to change, roughly in order
1. **Target plumbing (§4)**:
   - triple and 32-bit pointers;
   - the AAPCS / RISC-V C ABI;
   - ELF output and linker scripts (a vector table at a fixed address, `.data` copied from flash, `.bss` zeroed by a reset handler);
   - the layouts of `src/shared/objectModel.h`, which assume 8-byte pointers in places: object header, `BobClass` offsets, the 48-byte cache offset used by `msgSend`.
2. **The allocator's page size.** `pageHeap.cpp` works in slots of 16 pages, 64 KB with 4 KB pages (a 64 KB slot map, chunks of at least one slot, regions of at least one slot plus up to 60 KB of alignment slack), far more than many microcontrollers have. The page size and chunk size need to be per target, for example 256-byte pages and a 4 KB chunk, or a single fixed arena from the linker script.
3. **Per-CPU hardware messages.**
   - **Cortex-M:** `Cpu` becomes `wfi`, `cpsid i`/`cpsie i`, `dsb`/`isb`. `@[interrupt]` needs no stub, because the hardware saves registers and handlers are plain AAPCS functions placed in the vector table.
   - **RISC-V:** `wfi`, `csrr`/`csrw`, and a stub that saves the caller-saved registers and ends in `mret`.
   - **AVR:** LLVM's `avr-interrupt` convention plus `reti`.
   - **Ports:** `port of:` is rejected off x86.
4. **64-bit arithmetic on small cores.** `count` and indices are `int64`. On 32-bit cores that's a register pair, and division needs compiler-rt helpers. On AVR it's slow and big, which is one reason AVR gets only a subset.
5. **Flash vs RAM.**
   - Literals and immortal constants are already read-only data, so on Cortex-M, RISC-V and ESP32 they execute and read in place from flash.
   - AVR is a Harvard machine: reading flash needs `lpm` and LLVM address space 1. Every pointer to a constant would carry that, which is too invasive for now.
6. **Concurrency (ESP32 under FreeRTOS, multi-core).**
   - The allocator needs a lock, or one heap per core.
   - Hooks map to `heap_caps_malloc(…, MALLOC_CAP_8BIT)`/`heap_caps_free`, `uart_write_bytes` or `esp_rom_printf`, and `abort()`.
   - The entry is ESP-IDF's `app_main` (`--entry=app_main`), with bob linked as a component's static library.
   - Atomics need the S32C1I instruction or libatomic calls on Xtensa.
7. **Size.** `--reflect-max=none` already removes reflection metadata. Splitting `core/unicode.cpp` into the UTF-8 codec and the grapheme segmenter would keep the tables out of programs that never ask for graphemes.

Best first target: a Cortex-M4 board (Arduino Uno R4, STM32 Nucleo) or an ESP32-C3 (RISC-V) with the freestanding profile. They have enough RAM for the ARC heap, in-tree LLVM backends and plain vector-table interrupts.
