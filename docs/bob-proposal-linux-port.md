# bob — proposal: hosted Linux (x86-64)

Status: draft plan, 2026-12-28, against `a32fea3`. Everything is **[Proposed]** unless marked **[Decided]**. It replaces the Linux sketch in `porting.md` §3.3, which assumed no libc.

**How it was checked.** I read the platform layer, driver, C ABI code and debug info. I compiled the runtime core with clang for Linux, and built a small prototype of the linking scheme (§3). No bob program has been compiled for Linux, and `bobc` hasn't been built there.

## 1. Summary
- **Goal:** `bobc --target=linux` makes ordinary Linux programs, from Windows first, then `bobc` itself runs on Linux.
- **Hosted programs link to libc, but only as the way into the OS [Decided, user, 2026-12-28].** bob keeps its own allocator, strings, containers, number formatting and `memcpy`.
- **Freestanding and UEFI don't change.** They stay libc-free and keep the Windows object format and calling convention.
- **First useful result:** steps 1–3, console programs with files and tasks running under WSL.
- **Hardest part:** step 4, passing records to and from C. A mistake there corrupts data silently.

**Out of scope:** no-libc hosted programs, static musl programs, ARM, macOS, and Linux GUI bindings. COM and Win32 bindings stay on Windows.

## 2. What was found
| Area | State |
|---|---|
| Parser, analyzer, tooling | Build and run on Linux with small build-file changes |
| Runtime core | 11 of 13 files compile unchanged. `locks.cpp` needs `intrin.h`, `objects.cpp` uses `__declspec`. `crtSupport.cpp` and `pageHeap.cpp` also use `intrin.h` |
| Windows calls in `bobc` | Only `hostedRuntime.cpp` (runs compile-time code) and `_setmode` in `--serve` |
| Test programs | 7 of the 179 in `run` call Windows directly: `externC`, `foreignThreads`, `foreignThreadAtExit`, `nativeHandles`, `threadIds`, `threadOptions`, `trapForeignThread` |

**Four things `porting.md` doesn't mention:**
1. **The class registry is Windows-only.** It relies on the linker sorting `.bobcls$a`, `$m` and `$z`. ELF linkers don't do that (§3.3).
2. **Small integers to C.** `addCAttributes` marks only `bool` as extended. C code on Linux built by clang assumes the caller has widened `int8` and `int16` arguments; on Windows it widens them itself. I confirmed this with clang: without a fix, a negative `int8` can arrive as garbage.
3. **Bit-fields** follow MSVC's layout rules (`semantics.md`), and Linux C uses different ones.
4. **Compile-time code from imported modules.** The evaluator runs it from the module's `.lib`. When cross-compiling, that library holds Linux code, which `bobc` on Windows can't run (§5, LD5).

## 3. Design

### 3.1 The way into libc
bob generates its own small import library from a list, as `kernel32.def` does today. No Linux SDK or C start-up files are needed, so linking works from Windows.
- The stub is a shared library named `libc.so.6` with empty functions and a version script. `ld.lld` links against it; the real libc is used when the program runs.
- bob has its own `_start`, which calls libc's `__libc_start_main` with bob's entry. That initialises libc properly, so C libraries work.
- Programs are position-independent (`-pie`), with `-z relro -z now`.

**Prototype result.** A program linked this way ran on Ubuntu 24.04. It read its arguments, started a `pthread` with working thread-local storage, opened `libm` with `dlopen`, and exited with the right code. The file was 4,928 bytes and depended only on `libc.so.6`.

**Oldest supported system: glibc 2.34** (August 2021; Ubuntu 22.04, Debian 12, RHEL 9 and later). From that version threads and `dlopen` are inside `libc.so.6`, so one stub is enough. Going older needs separate stubs for `libpthread` and `libdl`.

### 3.2 Platform layer: `src/runtime/platform/linux/`
| File | Contents |
|---|---|
| `linuxStart.S` | `_start` |
| `linuxEntry.cpp` | Arguments as UTF-8 strings, `bobMain`, leak report. Ends with `exit`, so C libraries clean up; a trap uses `_exit(101)` |
| `linuxMemory.cpp` | `mmap`, `munmap`, `mremap`, `madvise`, under the shared `pageHeap.cpp` |
| `linuxIo.cpp` | Files, console, clocks, `dlopen`. Retries when a call is interrupted (`EINTR`) |
| `linuxThreads.cpp` | The only file that uses `pthread` |
| `msgSend.S` | Same algorithm as Windows; saves `rdi rsi rdx rcx r8 r9` and `xmm0–7`, and also `rax`, which variadic calls use |
| `libc.map`, `libcStub.c` | The function list for the stub |

Behaviour to settle in code and document:
- **Broken pipes:** ignore `SIGPIPE` at start-up, so a failed write is an `IoError` instead of ending the program silently.
- **Sleeping and timeouts** *(changed on main in P12-54)*: tasks, locks and pools sleep on a 32-bit word through `platformWaitWhile`, `platformWakeOne` and `platformWakeAll` (`platform.h`), so there are no events or semaphores to provide. `futex` does this, with timeouts on the monotonic clock, so changing the system time can't affect `wait:`.
- **Opening files:** Linux doesn't lock files opened for writing. The Windows `accessDenied` on a second open won't happen.
- **Arguments** that aren't valid UTF-8 are converted lossily.
- **Stack overflow** is a trap *(since P34-07; this draft had it end with `SIGSEGV`)*.

### 3.3 The class registry
Put entries in a section named `bobcls`. ELF linkers then define `__start_bobcls` and `__stop_bobcls` around it. The prototype did this and counted its classes correctly.
- Every class at `invoke` keeps its entry, used or not, as on Windows: `Class named:` must find it. The entries stay in `llvm.used`, which on ELF marks them for the linker to keep. *(Corrected in LX-05. This draft said unused classes disappear on Windows; they don't, generic ones included. `!associated` does drop them with `ld.lld`, so it would have made `Class named:` answer nil only on Linux.)*
- Declare the two symbols weak, or a program with no classes won't link.
- Each program and `.so` needs its own range, so the symbols must be hidden.
- Three places change together: `objectModel.h` (the section's name), `platform/classRegistry.h` (the range, which `objects.cpp` walks) and `codegenReflection.cpp`. `codeGenerator.cpp` has its own brackets for shared images, which come with LX-21.

### 3.4 The target in the compiler
- `--target=windows|linux`, defaulting to the system `bobc` runs on. One `Target` value replaces the hardcoded triple, library format and linker choice.
- `ld.lld` is the same program as `lld-link` under another name, and comes with LLVM on Windows.
- Output names: `app`, `libgeometry.a`, `libgeometry.so`.
- The target goes into each module's `.bobi` and its `built:` stamp. Importing a module built for the other system is an error, `sema.otherTarget`.
- Compile-time code runs on the machine `bobc` runs on, so it uses that machine's C rules, not the target's.

### 3.5 Records to and from C
Windows: 1, 2, 4 or 8 bytes in one register, anything else by reference. Linux:

| Record | Passed as |
|---|---|
| Up to 16 bytes | Split into 8-byte halves. A half with only reals goes in a floating-point register, otherwise an integer one |
| Over 16 bytes, or packed with unaligned fields | A copy on the stack (LLVM `byval`), **not** a pointer as on Windows |
| Up to 16 bytes, but not enough registers left | The whole record on the stack, never half of it. LLVM won't do this for us, so bob must count registers |
| Results over 16 bytes | A hidden pointer, as on Windows |

Also here: sign or zero extension for 8- and 16-bit integers, and unions, where a half shared by an integer and a real counts as integer.

**Bit-fields:** a record with bit-fields in a Linux C signature is refused, by value or through a pointer. *(Built in LX-13. Linux's layout rules aren't planned.)*

## 4. Steps
Sizes: S is a day or less, M a few days, L a week or more. IDs are for the tracker.

### Step 0 — make the shared code portable (S)
- **LX-01** Replace the MSVC-only pieces in `locks.cpp`, `objects.cpp`, `atomics.h`, `crtSupport.cpp` and `pageHeap.cpp` with small wrappers that have a clang version.
- **LX-02** The Linux checks from step 0 of the full review (`tools/check.py`, on this machine through WSL), plus compiling the runtime core with clang.
- **Done when:** all 13 core files, `crtSupport.cpp` and `pageHeap.cpp` compile for Linux in `tools/check.py`, and the Windows suites still pass.

### Step 1 — hello from Windows (M)
- **LX-03** `Target`, `--target=`, ELF objects and archives, `ld.lld`.
- **LX-04** The libc stub, `_start`, entry, memory, console and trap exit. Thread functions answer "no threads" for now, which the runtime already supports.
- **LX-05** The class registry (§3.3) and `msgSend.S`.
- **LX-06** A test runner that sends Linux programs through WSL.
- The runtime gets its own small CMake project, like `tests/fuzz`, built with clang in WSL. `bobc` finds it with `--runtime-dir`.
- **Done when:** the `run` programs without tasks, files or C functions pass at `-O0` and `-O2`, with the leak check and the same trap exit codes.

### Step 2 — files and clocks (S)
- **LX-07** `linuxIo.cpp`, with every `IoError` mapped and tested.
- **Done when:** the `io` programs pass.

### Step 3 — threads (M)
- **LX-08** Threads, events, semaphores, thread values, names, stack size and processors.
- **LX-09** Threads that C started: a `pthread_key` destructor cleans up as each one ends.
- **LX-10** Linux versions of the seven Windows-only programs.
- **LX-11** Run the runtime's task and cross-thread tests under ThreadSanitizer.
- **Done when:** tasks, pools, executors, shareable classes and thread-locals pass 100 runs in a row, with no reports.

### Step 4 — C functions (M–L)
- **LX-12** ✅ (2026-12-31) Classification and register counting, extension of small integers, `byval`.
- **LX-13** ✅ (2027-01-01) Refuse bit-field records (§3.5).
- **LX-14** A generated test: random record shapes and signatures, bob on one side and C built with clang on the other, in both directions, checking every field.
- **LX-23** `@[links:]`, found by the one rule of LD6 (§5). Added 2027-01-01.
- **Done when:** 10,000 generated signatures agree. Until then, a record by value in a Linux C signature is `sema.unsupported`, so nobody gets a wrong answer meanwhile.

### Step 5 — `bobc` on Linux (M)
- **LX-15** Build with GCC or clang against LLVM's Linux packages; case-sensitive paths.
- **LX-16** `hostedRuntime` for Linux. A trap returns with `setjmp`/`longjmp`. A timeout reports the error and ends `bobc`, since Linux has no safe way to kill a thread. The child process in the full review (S1, part 3) replaces both later.
- **LX-17** `bobTests` running natively on Linux, as a step of `tools/check.py`.
- **Done when:** both suites pass on Linux, apart from Windows-only tests, which are listed and not just skipped.

### Step 6 — debugging (S, then M)
- **LX-18** Line numbers, names and variables. bob already describes programs through LLVM's neutral debug format, so much of this should be choosing DWARF instead of CodeView. I checked only that LLVM writes line tables for a function named the way bob names them.
- **LX-19** Display scripts for strings, containers and optionals in `lldb` and `gdb`, in place of Natvis.
- **LX-20** Try DWARF for freestanding programs too, for `gdb` with QEMU.
- **Done when:** a scripted debugger session stops on a bob line and shows a string, an array and an object.

### Step 7 — bob libraries as `.so` (M–L)
- **LX-21** Exports by version script, hidden by default, `-Bsymbolic`; a shared `libbobrt.so` found beside the program (`$ORIGIN`).
- **LX-22** `Library load:` through `dlopen`, loading everything at once so a version mismatch fails there and not later.
- **Done when:** the bob DLL tests pass as `.so` tests, `--compare-interface` included.

### Order
- **Steps 0–4 in order.** 5, 6 and 7 can then go in any order; I'd take 5 first.
- **Step 0 can start now.** For the rest, I'd finish steps 0–3 of the full review first.
- **For a Linux newui in bob:** steps 0–5 are needed, and 6 will be wanted.

## 5. Decisions
| ID | Question | Recommendation |
|---|---|---|
| LD1 | libc or not? | **Decided (user, 2026-12-28):** libc for hosted Linux, only as the way into the OS |
| LD2 | Oldest glibc? | 2.34 |
| LD3 | How does one program support both systems? | A module per system with the same interface, in `platform/windows/` and `platform/linux/`. For a few lines, an ordinary `if` or `case` on the built-in `Target`. No `#if`. Details: `bob-proposal-target-and-build-options.md` |
| LD4 | What do Windows-only features do on Linux? | COM apartments: a compile error, but only in code the target keeps (`bob-proposal-target-and-build-options.md` §4.2). `nativeHandle` answers the `pthread_t`. `realtime` priority usually needs special rights on Linux: trap or ignore? I'd trap, as other bad options do |
| LD5 | Imported compile-time messages when cross-compiling? | A clear error at first. Later, `--make` also builds the module for the machine `bobc` runs on |
| LD6 | How are C libraries found? | **Decided (user, 2027-01-01):** by the same rule for every target, on every machine: the source's folder or the imported module's own, `--module-path=`, `--sdk-lib-path=`, then the target system's own libraries if this machine has them. `links: "wayland-client"` means `libwayland-client.so`, then `.a` |

LD2 and LD4 are needed by step 3, LD5 by step 1. LD3 and LD6 can wait for step 4. `Target`'s Linux values (TG-06) go with LX-03 in step 1.

## 6. Risks
| Risk | Answer |
|---|---|
| Records passed wrongly to C | The generated test, and refusing them until it passes |
| Thread bugs that show up rarely | ThreadSanitizer and repeated runs, before step 3 counts as done |
| Windows slows down or breaks | Every step ends with both Windows suites passing |
| Two systems to keep working from now on | A platform function added on one must fail `tools/check.py` for the other, not a surprise later |

## 7. Test machines
- **WSL, Ubuntu 24.04:** everyday work.
- **The Mac Pro, Fedora 45:** a real machine with a newer glibc. A 2012 Mac Pro's processor should predate AVX, so programs built with `--cpu=v3` won't run there; the default `baseline` will.
- **A glibc 2.34 container** (AlmaLinux 9) in `tools/check.py`, to hold the oldest supported version.

## 8. Documents to change
- `porting.md` §3.3: replace the no-libc sketch; add the registry, small integers and bit-fields to §4.
- `semantics.md`: "ABI (Windows x64)" gains a Linux section; also threads, files, exit codes and stack size.
- `building.md`, `debugging.md`, the driver's `--help`, and the book's "It runs on Windows x64".

## Prompt: implementing this plan
Copy this document into the repository's `docs/` folder, then give this to the Claude working there.

```
Read docs/bob-proposal-linux-port.md in full, then docs/porting.md. The proposal is the plan for
hosted Linux; where the two disagree, the proposal wins.

What's known and what isn't
- §2 and the prototype in §3.1 were checked with clang on Linux. No bob program has been compiled
  for Linux yet. Confirm each claim before building on it, and tell me if one is wrong.
- Tested in LX-05: the ELF registry keeps unused classes, as Windows does (§3.3).

How to work
1. Add the steps to docs/roadmap.md and docs/project-tracker.xlsx with their LX ids. Show me the
   list, and take me through LD2, LD4 and LD5 one at a time with a recommendation. Record the
   answers in design.md as [Decided]. Wait for my go-ahead before building.
2. Then one task at a time, in order: test first, the change, both Windows suites in debug and
   release, the Linux tests that exist so far, documents, tracker, commit.
3. Don't start a step until the one before meets its "Done when". Tell me when it does, with the
   test counts for both systems.
4. Stop and ask before anything that changes what a bob program means, changes behaviour on
   Windows, or uses a libc function for something the runtime already does itself (memory,
   strings, formatting).

Rules
- pthread appears only in linuxThreads.cpp, and other libc calls only in platform/linux.
- No #ifdef for the operating system in src/runtime/core: use platform.h, or a wrapper such as
  atomics.h.
- Never let an unfinished C signature compile to something that might be wrong. Refuse it with
  sema.unsupported until its test passes.
- Freestanding and UEFI output must not change. Compare the QEMU tests before and after step 1.

Build steps 0 to 4. Stop there and report before starting 5, 6 or 7.
```
