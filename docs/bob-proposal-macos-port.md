# bob — proposal: hosted macOS (Apple silicon)

Status: approved plan, 2026-12-30, against `342a11e`. All steps are built. It follows `bob-proposal-linux-port.md`, and says only what differs.

## 1. Summary
- **Goal:** `bobc` runs on a Mac and makes ordinary macOS programs.
- **The order differs from Linux's.** There, `bobc` on Windows makes the programs and comes to Linux last. A Mac has no `bobc` to begin with, so it's built second here.
- **Programs link libSystem only as the way into the OS,** as with libc on Linux (LD1). bob keeps its own allocator, strings, containers and formatting.
- **Windows, Linux, freestanding and UEFI output don't change.**

**Out of scope:** Intel Macs, iOS, app bundles, notarizing, and bindings for Apple's frameworks.

## 2. Decisions
| ID | Question | Answer |
|---|---|---|
| MD1 | Which processors? | **Decided 2026-12-30** (user): arm64 only |
| MD2 | Oldest macOS? | **Decided 2026-12-30** (user): 14.4, the first with a public call for sleeping on a word (`os_sync_wait_on_address`) |
| MD3 | How are programs linked? | **Decided 2026-12-30** (user): `ld64.lld`, against bob's own `libSystem.tbd`, so no Xcode is needed. It also signs them (ad hoc), which arm64 requires |
| MD4 | Which LLVM? | **Decided 2026-12-30** (user): Homebrew's `llvm` and `lld`, 23.1, for now |
| MD5 | `ThreadOptions processors:`? | **Decided 2026-12-30** (user): naming all of them works, naming some traps (`threadNotStarted`), as LD4 does with a priority the system refuses. Apple's arm64 can't keep a thread on chosen processors |
| MD6 | `ThreadOptions priority:`? | **Decided 2026-12-30** (user): `idle`, `low` and `high` are the quality-of-service classes background, utility and user-interactive; `realtime` is `SCHED_FIFO` at its highest. None needs special rights |

## 3. How macOS differs from Linux
| | Linux | macOS |
|---|---|---|
| Pages | 4 KB | 16 KB, so `abi::platformPageSize` is too |
| Growing a run of pages | `mremap` | In place when the addresses after it are free, otherwise a copy |
| Giving pages back | `madvise(MADV_DONTNEED)` | New pages mapped over them: `madvise` doesn't promise zeros |
| A thread's own value | `thread_local` | A pthread key. As a thread ends macOS clears every key, so `endThreadRoom` sets the value again |
| A new thread's stack | 8 MB | 512 KB by default, so bob asks for 8 MB |
| Reading and writing | Any size | Refused over 2 GB, so done in parts |
| Class registry | `__start_bobcls` | `section$start$__DATA$__bobcls` |
| Memory ordering | x86-64: strong | arm64: weak. `msgSend.S` reads a cache entry's selector with `ldar`, or it could see the selector and not yet its `imp` |

## 4. Steps
| Step | ID | Task |
|---|---|---|
| 0 ✅ | MX-01 | arm64 versions of the x86 instructions in `intrinsics.h` and `crtSupport.cpp`. **Done when:** the shared runtime files compile for arm64. **Met** |
| 1 ✅ | MX-02 | `src/runtime/platform/macos` and its project, `src/runtime/macos`. **Done when:** the runtime's tests pass, threads included. **Met** |
| 2 ✅ | MX-03 | `bobc` built on macOS: CMake without MSVC, and what `src/compiler` and `src/import` assume about Windows |
| 2 ✅ | MX-04 | `--target=macos`: arm64 code, Mach-O objects and archives, `ld64.lld`. x86-only messages (`port of:`, most of `Cpu`) are an error on arm64; `vectors` gets an arm64 square-root estimate |
| 2 ✅ | MX-05 | Compile-time code: `hostedRuntime` for macOS (with LX-16). **Done when:** a hello world compiles, links and runs. **Met:** so do 194 of the 205 `run` programs (§5) |
| 3 ✅ | MX-06 | `bobTests` on macOS, and macOS versions of the programs that call Windows. **Done when:** the `run` programs pass at `-O0` and `-O2`, with exceptions listed |
| 4 ✅ | MX-07 | C calls by Apple's arm64 rules: records of up to four equal reals in registers, others up to 16 bytes in integer registers, larger ones by reference; small integers widened by the caller; variadic arguments on the stack. Also `@[links:]` |
| 4 ✅ | MX-08 | The generated test of LX-14, on macOS. **Done when:** 10,000 signatures agree with clang. **Met** |
| 5 ✅ | MX-09 | ThreadSanitizer, and a macOS part in `tools/check.py`. **Done when:** 100 runs in a row have no reports. **Met** |
| 6 ✅ | MX-10 | DWARF and `lldb` display scripts (with LX-18, LX-19) |
| 7 ✅ | MX-11 | bob libraries as `.dylib`, and `Library load:` (with LX-21, LX-22) |

Each step ends with its tests on macOS, and `tools/check.py` on Windows when it touched shared code.

## 5. What step 2 found
- **The `run` programs, on an M4:** 194 of 205 pass at `-O0`, `-O1`, `-O2` and `-O3 --cpu=native`. The others don't compile, for reasons that were planned:

| Programs | Why | Until |
|---|---|---|
| `foreignThreads`, `foreignThreadAtExit`, `nativeHandles`, `threadEndCallbacks`, `threadIds`, `threadOptions`, `trapForeignThread` | They call Windows. Two of their Linux versions in `runLinux` pass here: `threadIds` and `trapForeignThread` | MX-06 |
| `externC`, `payloadEnumsManaged` | Records by value to C | MX-07 |
| `hardware`, `trapInterruptBound` | `Cpu cpuid:`, `Cpu timestamp` and `@[interrupt]` are x86-64 only (`sema.notOnTarget`) | they stay Windows and Linux programs |

- **Mach-O has no COMDATs.** Its linker keeps one of each weak symbol, so `codegen::dropComdats` takes them off and link-once linkage does the rest. A shared generic class's registry entry has a name of its own there, or each copy would stay.
- **`reciprocalSqrtEstimate`:** arm64's `frsqrte` has 8 good bits, so one `frsqrts` step follows. The result is a little better than SSE's 12 bits, and the same at 0 and infinity.
- **A trap in compile-time code** returns with `longjmp`. **A time limit** can't end the thread, so it's reported, no more compile-time code runs, and the thread goes when `bobc` does.
- **Homebrew's LLVM** has every target, so `bobc` on a Mac also makes Windows and Linux objects (`-c`). Freestanding and UEFI programs need their runtime, which only MSVC builds.
- **`bobimport`** builds and reads C headers, but as Windows' (`x86_64-pc-windows-msvc`): bindings for macOS headers need it to know the target. `3rdparty/winmd` has one change, for libc++.

## 6. What step 3 found
- **`bobTests` on an M4:** 1025 pass in debug and in release, 35 are skipped, none fails. 202 of the 205 `run` programs run at `-O0` and `-O2`.
- **Programs that call the system** have a version of the same name in `tests/programs/runMacos`: `foreignThreadAtExit`, `foreignThreads`, `nativeHandles`, `threadEndCallbacks` and `threadOptions`. `externC`, `threadIds` and `trapForeignThread` use the one in `runLinux`.
- **The exceptions** are in `notOnMacos` (`tests/runProgramTests.cpp`), with the error each has to fail with: `payloadEnumsManaged` (MX-07), and `hardware` and `trapInterruptBound`, which need x86-64. `MacosPrograms.ExceptionsAreRefused` fails once one compiles.
- **The skipped tests** say why:

| Tests | Why | Until |
|---|---|---|
| 10 | DLLs and bob DLLs. Tests that build a module both ways do the static one | MX-11 |
| 2 | `@[links:]`, and records by value to C | MX-07 |
| 7 | The freestanding runtime, which MSVC builds | |
| 3 | x86-64 interrupts, `.def` files | |
| 9 | The Windows SDK or its metadata | |
| 3 | The runtime for Linux isn't built on a Mac | |
| 1 | The Python module isn't built here | |

  `debugInfoTests.cpp` and `debuggerTests.cpp` aren't compiled there; `lldbTests.cpp` is, since step 6.
- **The heap kept too much.** A free chunk keeps its first page, and with 16 KB pages that was a quarter of a 64 KB chunk. A slot is now 16 pages: still 64 KB with 4 KB pages, 256 KB on macOS.
- **`--explain-generics`** found no sizes, as Mach-O puts an underscore before every symbol.

## 7. What step 4 found
- **40,000 generated signatures agree with clang**, 10,000 from each of four seeds, each batch built with one side at `-O0` and the other optimized, then the other way (`tests/cSignatureTests.cpp`). bob calls C, C calls bob's exports, and some go through function pointers, blocks or variadic arguments. Every field is checked. Breaking any of four rules on purpose makes it fail. `bobTests` tries 1,000 each time; for more, set `BOB_C_SIGNATURES=10000` and `BOB_C_SEED`.
- **`bobTests`:** 1038 pass in debug and in release, 33 are skipped. 203 of the 205 `run` programs run; `hardware` and `trapInterruptBound` need x86-64.
- **Still refused** (`sema.unsupported`):
  - records with bit-fields, by value or through a pointer: C lays them out in another way there;
  - an empty record;
  - a record with vectors as a variadic argument. clang (23.1, and Apple's 21) passes those at another place than its own `va_arg` reads, so there's nothing right to do.
- **The check for bit-fields missed some.** A message on the program was checked before its records had their fields, so `pointer to:` such a record got through, on Linux too. All C types are now checked at the end.
- **A union could lose bytes, on every system.** Its LLVM type was its most aligned field's, and copying it by value drops that field's padding, with what another field keeps there. In `@[union] record U { bytes: array of: uint8 by: [0 to: 7]; gap: Gap; }`, where `Gap` is a `uint8` and a `uint32`, 3 of the 8 bytes are lost. A union is now integers (`Generator::structType`), first on macOS alone, as a port mustn't change the others' output, and since Jim's decision on every system. `run/unionCopies.bob` tests it.
- **Two mistakes of LLVM 23.1 on arm64**, neither about C, are worked around in `codegen/arm64Workarounds.cpp`: an argument of a 4-byte record with small fields could lose all but the first, and at `-O0` a large frame with a variable aligned past 16 bytes could end `bobc`.
- **clang aligns a 32-byte vector to 16** on Apple's arm64, bob to 32. C that shares a record with a `real32x8` or `real64x4` has to say `aligned(32)`.
- **`@[links: "z"]`** finds `libz.tbd`, `.dylib` or `.a` beside the source or in `--module-path=`, then the SDK's `.tbd`. `links: "System"` gives all of libSystem, which the stub has only the runtime's part of.

## 8. What step 5 found
- **No data races:** 78 programs, the runtime's own thread tests among them, 100 times each under ThreadSanitizer: 7800 runs without a report. It's the same `tests/threadSanitizer.sh` as on Linux, and both the runtime and the generated code are checked. It does find races: one planted in `core/atomics.h` made 38 of the 78 fail, and one in a bob program was reported each time.
- **A test that measured too early.** In a first round of 100, one run ended with 33: the test counts the memory of 1000 ended threads, but some can still be ending. ThreadSanitizer, which reports a thread that's never let go, reported none. The test now waits, up to 10 seconds.
- **And one that couldn't fail.** macOS frees a thread's stack when it ends, whether or not its handle is closed, so the same test's limit, 4 GB, let every handle leak. It's 16 MB on macOS now: a planted leak fails 24 times of 24, and 300 runs without one pass.
- **`tools/check.py` runs on macOS,** as `python3 tools/check.py`: the build, all tests, ThreadSanitizer, AddressSanitizer with LeakSanitizer and UndefinedBehaviorSanitizer, and five minutes of fuzzing. The debug build isn't part of it, as on Windows.
- **libFuzzer's `-fork` ends with 0 on macOS** after it finds something, and also when its path has a space in it, which keeps it from starting. `check.py` starts it by a path without one, and looks for its last line.
- **The fuzzing found a mistake in the shared front end:** an editor crashed on `type Key := Missing;`, with an unknown type, in a module that another open document imports. Fixed in `interfaceWriter.cpp`, with a test in `ToolingFuzz`.

## 9. What step 6 found
- **`bobc -g` on macOS** describes the same functions, variables and types as on Windows, in DWARF 5. `dsymutil` gathers it into `prog.dSYM`, with a script in the place of Natvis (since the merge with LX-19 it's `src/shared/bobDebug.py`, the same as on Linux). `tests/lldbTests.cpp` asks `lldb` what the Windows tests ask `dbgeng`. Windows' and Linux' objects are byte for byte what they were, in 213 programs.
- **`lldb` doesn't load the script by itself.** A setting allows it (debugging.md), and `bobc` can't set it.
- **Where `lldb` needed another description than Windows:**
  - bob's name as the linkage name, or it shows and looks up the symbol;
  - a scope for each copy of a `defer`, with a hidden variable in it so that LLVM keeps it: `lldb` stops at one address for each line and scope, so it missed every way out but one;
  - no overlapping fields in `string`: `p self->size.h` read 16 bytes too far when a string came before, while `frame variable` was right;
  - numbers as typedefs, or they have C++'s names.
- **The work-around for over-aligned variables** (§7) has to move their debug information too.
- **At `-O2`** more is lost than at `-O0`, as on Windows: some variables aren't available, and a string can show as `?`.

## 10. What step 7 found
- **bob libraries, C libraries and `Library load:` work as on Windows,** with the differences in semantics.md ("bob DLLs", "On macOS"). The ten tests that were skipped for this now run (`bobTests`: 1067 pass, 23 are skipped), and those that build a module both ways do both. `MacosLibraries` tests what only macOS has: names, search paths, and what stays inside.
- **`dlclose` must not unload.** A `pthread_key` calls the runtime as a thread ends, and a thread that ends after its library has gone ends the process. A library now keeps itself loaded. Taking that out makes two tests fail.
- **A changed class layout is noticed at the start,** as on Windows: dyld binds every symbol before the program runs, those that stand for layouts too.
- **`dlopen`'s handle isn't an address in the library,** and a library registers its classes while `dlopen` still runs. So a symbol that each library exports stands for it.
- **`bobc` puts the runtime beside a program as a new file,** instead of writing over the one there, which a running program may have mapped. (Writing over one did no harm when tried.)
- **Compile-time code** can't call into a bob library, on any system.
