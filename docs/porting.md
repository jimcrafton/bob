# Porting bob

bob runs on Windows x64 (hosted) and on bare x86-64 (`--profile=freestanding|uefi`). This page explains what a new platform has to provide, how to write it, and what that looks like on Linux, macOS and Android. The last section covers microcontrollers (Arduino, ESP32) and FPGA soft cores.

The code samples for platforms that don't exist yet are sketches of the shape, not code in the tree.

## 1. The layers

A bob executable is three things linked together:

```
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

A port touches the bottom layer (always) and the compiler's target description (when the CPU or object format changes). The core stays as it is. It reaches the OS only through `platform/platform.h` and `bobRuntimeWrite`, and the compiler only through `core/atomics.h` (atomics) and `core/intrinsics.h` (byte swaps, bit scans, the flags register, `cli`/`sti`), which have MSVC and GCC/Clang versions. Nothing else in `core/` tests the compiler or the OS; the Linux CI job checks that. The class registry's brackets depend on the object format, so they're in the platform layer: `platform/common/coffClassRegistry.cpp` for Windows, freestanding and UEFI.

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
| `void* platformLoadLibrary(path, pathCount, error)` | `Library load:` (`core/objects.cpp`, design §6.9) | Maps a bob DLL and runs its entry (which registers its classes); answers its image handle, the same value the DLL's entry receives. On failure, null and `*error` an `abi::IoError` (`notFound` when the file or one it needs is missing). Libraries are never unloaded. Freestanding: always fails with `other`, since `Library load:` is rejected there; a freestanding program uses `Library loadImage:` instead, which the runtime's own PE loader serves (`platform/freestanding/freestandingLibrary.cpp`, no platform function). Linux: `dlopen`. |
| `ThreadStart platformThreadStart(entry, argument, options, handle)`, `platformApartmentOpen`, `platformApartmentClose`, `platformEventCreate`, `platformEventSet`, `platformEventWait(event, timeoutNanoseconds)`, `platformEventClose` | `Task` (`core/tasks.cpp`, design §10.4) | Start `entry(argument)` on a new thread and answer `started`, `none` (the platform has no threads; the runtime then runs it in place), `failed` or `badProcessor` (both trap). `options` may be null; otherwise set its name, stack size, priority and processors before `entry` runs. The apartment functions are COM's (`CoInitializeEx`, `CoUninitialize`); elsewhere, return false and do nothing. A manual-reset event per task: set once, waited on with a timeout (< 0 is for ever), true when set. Windows: `CreateThread`, `CreateEventW`, `SetEvent`, `WaitForSingleObject`. Linux: `clone` or a minimal pthread, with a futex word for the event. Once a thread exists, `pageHeap` and the method caches lock (`SpinLock` in `runtimeInternal.h`). |
| `platformProcessorCount`, `platformSemaphoreCreate`, `platformSemaphoreRelease`, `platformSemaphoreWait`, `platformSemaphoreClose`, `platformThreadValue`, `platformSetThreadValue` | Task pools (`core/tasks.cpp`): the default pool and `TaskPool` | How many workers the default pool runs (at least 1). A counting semaphore starting at 0: release adds one, wait blocks until it can take one, and close frees it once a released `TaskPool`'s last worker has left. One thread-local pointer for the whole runtime: the thread's state (a worker's pool, its heap, its leak counts, the error-return trace), set on the main thread by `bobThreadMain`, which the platform's entry calls first; null on a thread that C started, until it enters bob. Until a second thread exists the runtime doesn't read it at all. Windows: `GetSystemInfo`, `CreateSemaphoreW`/`ReleaseSemaphore`/`WaitForSingleObject`/`CloseHandle`, `TlsAlloc`/`TlsGetValue`/`TlsSetValue`. Linux: `sysconf(_SC_NPROCESSORS_ONLN)`, a futex counter, and `arch_prctl`/TLS or a `pthread_key_t`. With no threads, return 1 and make the rest no-ops: tasks then run in place. |
| `platformHasThreads`, `platformThreadHasValue`, `platformThreadRoom(size, ended)` | Threads that C started (`core/tasks.cpp`) | Whether there can be more than one thread. Whether the calling thread's value is set, keeping the OS's error value. Zeroed memory from outside bob's heap that becomes the calling thread's value, with a function to call on that thread as it ends, but not when the process ends or the code is unloaded. Windows: `HeapAlloc`, `FlsAlloc`'s callback, `RtlDllShutdownInProgress`. Linux: `pthread_key_create`'s destructor. With no threads: false, true and null. |
| `platformCurrentThread` | `@[shareable]` turns (`core/tasks.cpp`) | A nonzero number unique to the calling thread while it runs: which thread is inside an object, for the re-entry and own-queue traps. Windows: `GetCurrentThreadId() + 1`. Linux: `gettid()`. With no threads: 1. |
| `platformThreadHandle`, `platformThreadHandleDuplicate`, `platformThreadHandleClose`, and `platformThreadStart`'s `handle` | `nativeHandle`, `NativeThread` (`core/tasks.cpp`) | The native handle of the calling thread, open until it ends; a new handle to the same thread; closing one. 0 on failure, which traps. `platformThreadStart` leaves the new thread's handle open when asked for it. Windows: `DuplicateHandle`, fiber-local storage, `CloseHandle`. With no threads: 0. |
| `platformThreadNumber` | `Thread current` (`core/tasks.cpp`) | A nonzero number for the calling thread that no other thread gets, before or after: a thread-local value, taken from a counter when the thread first asks. It must work on threads the runtime didn't start, and keep the OS's error value. With no threads: 1. |
| `int64_t platformMonotonicNanoseconds()`, `int64_t platformWallNanoseconds()` | `Clock` | Monotonic nanoseconds from any start, and nanoseconds since 1970 UTC. Windows: `QueryPerformanceCounter`, `GetSystemTimePreciseAsFileTime`. Linux: `clock_gettime(CLOCK_MONOTONIC / CLOCK_REALTIME)` (syscall 228 on x86-64). Freestanding: the `nanoseconds` hook, or timestamp ticks, and 0. |
| `void* platformAllocatePages(uint64_t count)`, `void platformFreePages(void*, uint64_t count)`, `void* platformReallocatePages(void*, uint64_t oldCount, uint64_t newCount)`, `bool platformDecommitPages(void*, uint64_t count)`, `bool platformRecommitPages(void*, uint64_t count)` | only `platform/common/pageHeap.cpp` | Optional, and recommended. Runs of `abi::platformPageSize` (4096) bytes, at least 16-byte aligned and **zeroed** (fresh OS pages are). Resizing keeps the contents and zeroes new pages, in place when the OS can. Decommit gives the memory behind whole pages inside a run back to the OS while keeping the addresses (`VirtualFree MEM_DECOMMIT`, `madvise(MADV_DONTNEED)`); recommit makes them usable again, zeroed. A platform that can't decommits nothing (return false) and recommits trivially (true). A platform that provides these gets the shared size-class allocator instead of writing the four block functions: blocks up to 256 KB come from 52 size classes in 64 KB-aligned regions (asked for 1 MB at a time, growing to 16 MB, and just what's needed when a bigger run fails), found again through a 64 KB slot map per 4 GB of addresses; larger ones are page runs. Empty chunks are pooled and, past an adaptive limit, decommitted. Windows and freestanding both use it (docs/benchmarks.md "The object heap"). |

### 2.2 The entry point (hosted platforms)

The image starts at `abi::entrySymbol` (`bobStart`, named by the linker's entry option) or wherever the OS's loader enters. The platform's entry must:

1. Set up whatever output needs (Windows opens the console handles).
2. Build the arguments: an `array of: string` holding the arguments after the program name, as UTF-8, using `bobStringFromBytes` and `bobArrayPush` with a string element descriptor (see `win64Entry.cpp`).
3. Call `int32_t bobMain(void* args)`, which the compiler generates. It calls the program's `main`.
4. Release the arguments, call `bobRuntimeReportLeaks()`, and exit with `bobMain`'s result.

A freestanding image has no such entry: it starts at the program's own C export (`--entry=`).

### 2.3 Rules every implementation follows
- **No C runtime.** The runtime is built `/GS- /Zl /GR- /EHs-c-` (MSVC) or `-ffreestanding -nostdlib -fno-exceptions -fno-rtti -fno-stack-protector` (GCC/Clang). It may call only the OS's own interface: kernel32 on Windows, libSystem on Apple, where that is the only stable interface, and libc on hosted Linux, used only as the way into the OS and only from `platform/linux` (`bob-proposal-linux-port.md`, LD1). `crt/crtSupport.cpp` builds with both compilers; with GCC/Clang its functions are `no_builtin`, so their loops aren't turned back into calls to themselves.
- **Threads.** Interrupt handlers can't allocate (§6.8), so nothing re-enters `pageHeap.cpp`. Each thread allocates from its own heap without a lock, and a block freed on another thread goes back to its owner through a lock-free list. One `SpinLock` guards the shared regions, slot map and heap registry, and it's taken at most once per 64 KB chunk. The ARC counts use atomics. A platform that writes its own block functions instead also implements `platformReleaseThreadHeap(heap)`, which is called as a thread ends; it can do nothing if its heap is shared.
- **`@[threadLocal]`** values hang off the runtime's per-thread state (`core/threadLocals.cpp`), so they need nothing from the platform beyond its one thread value. As a program exits, its entry calls `bobThreadLocalsRelease` and then `bobTasksQuiesce`, before the leak report.
- **The implicit C runtime.** Code generated by LLVM and MSVC can call `memcpy`, `memset`, `memmove` and `memcmp` (`crt/crtSupport.cpp`). Windows also wants `_fltused` and a `__chkstk` stack probe. 32-bit targets also need the compiler-rt builtins for 64-bit division (`__udivdi3` and friends).

### 2.4 ABI glue, per CPU and calling convention (assembly)
- **`bob_msgSend`:** the trampoline for dynamic sends. It probes the receiver class's method cache (`BobClass.cache` at offset 48, `{mask, entries[{selector, imp}]}`). On a miss it saves every argument register, calls `bobMsgSendLookup(isa, selector)`, restores them and **tail-jumps** to the implementation, so the callee sees the caller's arguments unchanged. One per calling convention (§3).
- **The class registry** (`platform/classRegistry.h`), per object format: the linker gathers a pointer to each class at `invoke` in one section, and the header gives the core its range. COFF brackets `.bobcls$m` with sections that sort before and after it (`platform/common/coffClassRegistry.cpp`); ELF linkers define `__start_bobcls` and `__stop_bobcls`. A Mach-O port adds its own.
- **Stack probe:** Windows only (`__chkstk`, for frames larger than 4 KB). ELF and Mach-O toolchains don't emit calls to it.

### 2.5 Steps for a new platform
1. Create `src/runtime/platform/<os>/` with memory, console and entry files implementing §2.1 and §2.2. Reuse `platform/common/pageHeap.cpp` if the OS gives you pages.
2. Add the `msgSend` for the platform's calling convention.
3. In `src/runtime/CMakeLists.txt`, add `BOB_RUNTIME_<OS>_SOURCES`. Build a `bobrt` variant from `BOB_RUNTIME_CORE_SOURCES` + `core/trap.cpp` + the CRT list + yours, using the right compiler flags.
4. Teach the compiler the target (§4): triple, linker invocation, C ABI, and the CPU-specific features.
5. Run `bobTests`. The run programs in `tests/programs/run` are the conformance suite.

## 3. Examples

### 3.1 Windows x64 (built; the reference)
`platform/win64/`:
- `win64Memory.cpp`: the page source for `pageHeap.cpp`, which is `VirtualAlloc`. Each run reserves twice its size and commits what's asked; resizing commits more in place while the run's own reservation has room (checked with `VirtualQuery`), else moves. Decommit and recommit are `VirtualFree(MEM_DECOMMIT)` and `VirtualAlloc(MEM_COMMIT)`.
  - `bobrtHosted` runs compile-time code on worker threads, so it uses `win64HeapBlocks.cpp` instead: the four block functions straight on the locked process heap.
- `win64Console.cpp`: `WriteConsoleW` (UTF-8 → UTF-16 chunks) or `WriteFile`.
- `win64Entry.cpp`: `bobStart`, its own `CommandLineToArgvW`-compatible splitter, `ExitProcess`.
- `msgSend.asm`: `rcx`=self, `rdx`=selector; saves `rcx rdx r8 r9 xmm0–3`.
- `chkstk.asm`, plus `kernel32.def` turned into an import library.

### 3.2 Freestanding / UEFI (built)
`platform/freestanding/freestandingPlatform.cpp`:
- The pages come from the program's `allocatePages:`/`freePages:count:` hooks, under `pageHeap.cpp`. The platform zeroes them, since hooks needn't, and resizes a run by allocating, copying and freeing. There's no decommit hook, so the program keeps its pages, though empty chunks are still reused across size classes. A simple page source with a free list is `PageHeap` in `tests/programs/boot/pcBoot.bob`. Leave it room: small blocks come from regions of 1 MB, then 2 MB and up to 16 MB (or just what's needed, when that much isn't there), which the runtime keeps.
- `bobRuntimeWrite` goes to its `write:stream:` hook.
- `platformTrapExit` calls `halt:`, then `cli; hlt` forever.

The compiler generates the `bobPlatform*` C functions from `extends Platform { … }` (design §6.4).

### 3.3 Linux x86-64 (sketch, superseded)
**Superseded by `bob-proposal-linux-port.md`**, which is being built (roadmap, "Linux port (LX)"): hosted programs link libc as the way into the OS, with a generated `libc.so.6` stub, bob's own `_start` and `-pie`. What's built so far is in `platform/linux/`: `linuxStart.S`, `linuxEntry.cpp`, `linuxConsole.cpp`, `linuxMemory.cpp` (`mmap`, `mremap`, `madvise`), `linuxThreads.cpp` (no threads yet), `msgSend.S`, and `libc.map` with `libcStub.cpp`, the stub. This section is rewritten when step 1 is done. The original sketch follows.

Linux's syscall interface is stable, so the runtime needs no libc at all, as on Windows with kernel32.

```cpp
// platform/linux/linuxSyscalls.h: x86-64 numbers. aarch64: write 64, mmap 222, munmap 215, exit_group 94 (svc #0, x8 = number).
inline long linuxSyscall(long number, long a = 0, long b = 0, long c = 0, long d = 0, long e = 0, long f = 0)
{
    register long r10 asm("r10") = d;
    register long r8 asm("r8") = e;
    register long r9 asm("r9") = f;
    long result;
    asm volatile("syscall" : "=a"(result) : "a"(number), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return result;   // -4095..-1 is -errno
}
enum : long { sysWrite = 1, sysMmap = 9, sysMunmap = 11, sysExitGroup = 231 };
```

```cpp
// platform/linux/linuxMemory.cpp: page source for platform/common/pageHeap.cpp
void* bob::runtime::platformAllocatePages(uint64_t count)
{
    long p = linuxSyscall(sysMmap, 0, long(count * 4096), 3 /* PROT_READ|PROT_WRITE */, 0x22 /* MAP_PRIVATE|MAP_ANONYMOUS */, -1, 0);
    return p < 0 && p > -4096 ? nullptr : reinterpret_cast<void*>(p);
}
void bob::runtime::platformFreePages(void* pages, uint64_t count) { linuxSyscall(sysMunmap, long(pages), long(count * 4096)); }
// mremap (25 on x86-64, 216 on aarch64) with MREMAP_MAYMOVE: grows in place or moves the pages, new ones zeroed.
void* bob::runtime::platformReallocatePages(void* pages, uint64_t oldCount, uint64_t newCount)
{
    long p = linuxSyscall(25, long(pages), long(oldCount * 4096), long(newCount * 4096), 1 /* MREMAP_MAYMOVE */);
    return p < 0 && p > -4096 ? nullptr : reinterpret_cast<void*>(p);
}
```
Anonymous `mmap` pages are zeroed, as `platform.h` requires.

```cpp
// platform/linux/linuxConsole.cpp
extern "C" void bobRuntimeWrite(int32_t stream, const uint8_t* bytes, uint64_t count)
{
    while (count > 0) {
        long n = linuxSyscall(sysWrite, stream, long(bytes), long(count));
        if (n == -4 /* EINTR */) { continue; }
        if (n <= 0) { return; }
        bytes += n;
        count -= uint64_t(n);
    }
}
void bob::runtime::platformTrapExit(int32_t) { linuxSyscall(sysExitGroup, bob::abi::trapExitCode); __builtin_unreachable(); }
```

```asm
# platform/linux/linuxStart.S: the kernel enters with argc, argv[], 0, envp[] on the stack.
    .globl _start
_start:
    xor   %ebp, %ebp
    mov   %rsp, %rdi           # bobLinuxStart(uint64_t* stack)
    and   $-16, %rsp           # SysV: 16-byte aligned at the call
    call  bobLinuxStart        # builds args from argv[1..argc), calls bobMain, reports leaks, exit_group
    hlt
```

`msgSend` for System V has the same algorithm with other registers. Self is in `rdi` and the selector in `rsi`. On a miss it saves `rdi rsi rdx rcx r8 r9` and `xmm0–7`, calls `bobMsgSendLookup(isa, selector)` with `rdi`/`rsi`, restores them and does `jmp *%rax`. `r10`/`r11` are free scratch registers. (As built, it also keeps `rax`, which variadic calls use, and jumps through `r11`.)

Build: `-target x86_64-unknown-linux-gnu -ffreestanding -nostdlib -fno-pic`, archived into `libbobrt.a`. Link: `ld.lld -static -nostdlib -e _start prog.o libbobrt.a`, or `-pie` with a self-relocating start, which is more work. Compiler side: §4. The C ABI is the biggest piece.

### 3.4 macOS (sketch)
Apple doesn't support raw syscalls (their numbers aren't a stable ABI) or fully static executables. Every binary links `libSystem.dylib`, so the platform layer is a thin libSystem client:

```cpp
// platform/darwin/darwinPlatform.cpp: libSystem, no other library.
extern "C" void* mmap(void*, size_t, int, int, int, long long);
extern "C" int munmap(void*, size_t);
extern "C" long write(int, const void*, size_t);
extern "C" [[noreturn]] void _exit(int);
void* bob::runtime::platformAllocatePages(uint64_t count)
{
    void* p = mmap(nullptr, count * 4096, 3 /* PROT_READ|PROT_WRITE */, 0x1002 /* MAP_PRIVATE|MAP_ANON */, -1, 0);
    return p == reinterpret_cast<void*>(-1) ? nullptr : p;
}
// bobRuntimeWrite: write(2) in a loop, as on Linux; platformTrapExit: _exit(101).
// Entry: dyld calls `int main(int argc, char** argv)` (LC_MAIN), so the runtime defines main, not _start:
extern "C" int main(int argc, char** argv) { /* args from argv[1..argc), then bobMain, leak report */ }
```

- Mach-O: C symbols get a leading underscore (`_bobMain`). LLVM adds it when the triple is `arm64-apple-macos13` or `x86_64-apple-macos13`.
- Apple Silicon: the arm64 `msgSend` takes self in `x0` and the selector in `x1`, and arguments in `x2–x7` and `v0–v7`. It must also preserve `x8`, the indirect-result register, and `lr`, because it makes a call. It tail-jumps with `br x16`. Apple's arm64 ABI differs from AAPCS64 for variadic arguments (they go on the stack).
- Link: `ld64.lld` or Apple `ld` with `-lSystem -e _main -platform_version macos 13.0 13.0`. On arm64 every executable must be code-signed; the linker applies an ad-hoc signature.
- The Objective-C runtime is not needed. bob's own msgSend and class tables are independent of it.

### 3.5 Android (sketch)
Android is Linux, so the kernel side is the same as §3.3, with aarch64 syscall numbers and `svc #0`. There are two shapes:

- **Command-line executable** (run with `adb shell`): the Linux port as it is, built for `aarch64-linux-android` and linked `-pie`. Android 5 and later refuse non-PIE executables, so `_start` has to apply its own relocations, or link against bionic's start-up code (`crtbegin_dynamic.o`).
- **App** (an APK): there's no `main`. The system loads a shared library and calls into it, either `android_main(android_app*)` through the NDK's `native_app_glue` (NativeActivity) or JNI functions from Java/Kotlin. This matches the freestanding model: bob builds a `.so` whose entry is a C export (`--entry=android_main`). The platform layer implements §2.1 with bionic: `mmap`, `__android_log_write(ANDROID_LOG_INFO, "bob", …)` for `bobRuntimeWrite` (stdout goes nowhere in an app), and `abort()` for traps. It does no argument handling.

## 4. The compiler side: where Windows x64 is assumed today

| What | Where | For another target |
|---|---|---|
| Target triple, object format, file names | `src/shared/target.h` (`TargetSystem`), `driver/objectEmitter.cpp` | `--target=windows\|linux` picks one; another system is another `TargetSystem`. The data layout comes from LLVM's TargetMachine. Freestanding and UEFI always use Windows' |
| Linking: `lld-link` options, `kernel32.lib`, SDK fallback, `/subsystem` | `driver/linker.cpp`, `driver/toolchain.cpp`, names in `src/shared/abi.h` | Linux: `ld.lld` (`buildElfArguments`), `libbobrt.a`, `libc.so.6`. Mach-O needs `ld64.lld` arguments and library names |
| Module static libraries | `driver/objectEmitter.cpp` (`writeStaticLibrary`) | COFF archives for Windows, GNU ones for Linux; LLVM's `writeArchive` does BSD's too |
| C ABI for `@[extern: "C"]` records | `codegen/codegenExtern.cpp` (`cSignature`, `toC`, `fromC`) | Only Windows x64 so far: for Linux, `Analyzer::refuseLinuxCType` refuses what would be passed wrongly. LLVM leaves aggregate passing to the front end: System V classifies by eightbytes (INTEGER/SSE), AAPCS64 has HFAs and indirect returns via `x8`, RISC-V has its own rules |
| Interrupt stubs | `codegen/codegenHardware.cpp` (`emitInterruptStub`): Windows volatile set, frame in `rcx` | System V x86-64: also `rdi rsi`, `xmm6–15`, frame in `rdi`. Cortex-M: no stub (hardware stacks `r0–r3 r12 lr pc xPSR`). RISC-V: a stub ending in `mret` |
| `port of:`, `Cpu` messages | `semantic/analyzerHardware.cpp` (`cpuMessages`), `codegen/codegenHardware.cpp` | x86 only. Other CPUs need their own `Cpu` table (`wfi`, `cpsid i`, `csrr`…). Ports don't exist there; MMIO through `volatilePointer` already works |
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
   - `abi.h` layouts, which assume 8-byte pointers in places: object header, `BobClass` offsets, the 48-byte cache offset used by `msgSend`.
2. **The allocator's page size.** `pageHeap.cpp` works in 64 KB slots (a 64 KB slot map, chunks of at least one slot, regions of at least one slot plus up to 60 KB of alignment slack), far more than many microcontrollers have. The page size and chunk size need to be per target, for example 256-byte pages and a 4 KB chunk, or a single fixed arena from the linker script.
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
