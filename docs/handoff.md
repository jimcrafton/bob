# Where the work stands

Written 2026-12-30 to carry on from another machine, and brought up to date on 2027-01-01, after LX-12 and LD6. The roadmap (`roadmap.md`), the tracker (`project-tracker.xlsx`) and `design.md` stay the record; this file holds only what they don't say. Update or delete it once it's out of date.

## State
- Nothing is half done.
- `linux-port` is merged into `main` (`19f5782`): the Linux port's steps 0 to 3, LX-01 to LX-11, are done.
- Phase 33 is done: P33-01 (`sema.unusedLocal`, `_ := …`), P33-10 (`--warnings-as-errors`), P33-02 (`sema.alwaysTraps`), P33-03 and P33-11 (the counts of strong and of weak references stop at a limit), P33-04 (the seed of the hashes), P33-07 (where `Library load:` looks for a bare name), P33-08 (the server's numbers), P33-09 (`sema.blockHoldsSelf`).
- **`mac-port` is merged into `main`** (`0f693b4`, 2026-12-31): MX-01 to MX-11, `bobc` and its programs on macOS arm64. **The merged tree was built on a Mac on 2027-01-01** (`mac-release`, Homebrew's LLVM 23.1.8): `bobc` and the runtime build, but `bobTests` doesn't compile, as `tests/serveTests.cpp:252` mixes `long` and `long long` in one list. With that line changed it links, and only its `Doc*` tests were run (23 pass); nothing else below has been run there. Look first at `platform/macos/macosHashSeed.cpp`, which the merge added for P33-04, and at `Modules.HashSeedOfDlls`. `Library load:` with a bare name looks beside the program there, then wherever `dlopen` does (`platformLoadLibrary` in `macosIo.cpp`), so P33-07 isn't done on macOS.
- **P34-07 is done** (2026-12-31), which the user put before TG-01: stack probes and the `stack overflow` trap on Linux and macOS. On a Mac, look at `platform/common/stackOverflow.cpp`, the runtime tests "a stack overflow" to "nor is a signal that's sent", and the programs `trapStackOverflow` and `trapDeepRecursion`: none of it has been built there. The other security findings (P34-08, P34-09, P35-04, P35-05) and P34-10, the same trap on Windows, have no place in the order yet.
- **TG-01 is done** (2026-12-31): the built-in name `Target` (`semantics.md`), with its Linux and macOS values already, so TG-06 had only `sema.notOnTarget` to add. On a Mac, look at `LinuxTarget.TargetAnswersWhileCompiling` and the program `target`: the names LLVM has for arm64's features haven't been tried.
- **TG-02 is done** (2026-12-31): conditions decided when compiling, and unused sides without code (`semantics.md`). A new "not on this target" error goes through `Analyzer::reportNotOnTarget`, or `requireSystem` for `sema.platformHosted`; that's how TG-06 follows the rule. The editor doesn't grey an unused side out yet: `SemanticModel::unusedSides` has what it would show. On a Mac, look at the arm64 case at the end of `MacosTarget.X64OnlyFeaturesAreRefused`.
- **TG-04 is done** (2026-12-31): platform folders (`semantics.md`). `sema::findModule` chooses for the analyzer, `--make` and the editor. No program with a `platform/apple/` module has been built on a Mac: `PlatformFolders.MacosHasTwoFamilies` asks only the search.
- **TG-06 is done** (2026-12-31), for Linux and macOS: `ThreadOptions apartment:` is `sema.notOnTarget` there. It's the only Windows-only feature: native handles and refused priorities already work as LD4 says. A new one goes in `Analyzer::refuseWindowsOnly`.
- **TG-07 is done** (2026-12-31): `bobc --check-targets=windows,linux,macos` (`semantics.md`, "Checking for several systems"). `tools/check.py` runs it on the sample modules. Anything new that a caller can write, such as an attribute of a message, needs a line in `Surface` (`src/semantic/versionCompare.cpp`), or a difference in it goes unnoticed. On a Mac, look at `DriverOptions.MacosProgramsAreForAnM1`: the processor features it lists are what an LLVM without arm64 answers with, and no LLVM with arm64 has confirmed them.
- **LX-12 is done** (2026-12-31): records by value and small integers to and from C on Linux (`semantics.md`, "ABI"; `cPassingSystemV`). GCC and clang differ on two kinds of record, which `Analyzer::checkCTypes` refuses (`isDisputedUnion`, `hasUnalignedPart`). The 40,000 signatures tried came from a scratch copy of `tests/cSignatureTests.cpp` with both compilers, which isn't in the repository. For LX-14, its generator must not make those records, its C code can only call what's in the libc stub (so `write`, not `printf`), and GCC needs `-fno-stack-protector`.
- **`linux-debug` is merged into `main`** (`16135eb`, 2026-12-31): LX-18 to LX-20 and the rest of LX-07. MX-10 had done the same for macOS, so the two are one now: `codegen/debugInfo.h` asks the target, and `src/shared/bobDebug.py` serves gdb and lldb on both systems. **On a Mac, run all of `tests/lldbTests.cpp`:** neither has run there. In place of that, 13 of its 15 tests were asked of lldb 21 in WSL, about Linux programs, and passed. Look first at:
  - `BobLibraries` and `OnlyWithTheOption`, the two that couldn't be asked: the script in the `.dSYM`, and an object whose class is in another image;
  - `BreaksInADeferAtEveryExit`: the hidden variable that keeps each copy's scope has no name now, as gdb listed it;
  - breakpoints by name and names in the stack, which depend on the linkage name that only macOS gets;
  - `ShowsBuiltInTypes`: `suits` is `clubs | hearts (0x5)` now.
- Last checks (2026-12-31, after LX-12; not on macOS): bobTests has 1605 tests, debug and release. With gdb and lldb in WSL, 1586 pass and 19 are skipped; without lldb, its 9 are skipped too. The 19: 5 for want of QEMU and the bundled Python, 14 that need macOS or an LLVM with arm64. bobToolingTests 159/159 on Windows and Linux. All of `tools/check.py` passes, sanitizers and fuzzing included, except the glibc 2.34 check, skipped as there was no Docker in WSL. `tests/threadSanitizer.sh`: 77 programs, once each, no reports.

## What comes next, in the user's order
Decided 2026-12-30; LX-23 was added on 2027-01-01, with LD6. One task at a time; stop and report after each.

TD2 to TD6 are decided (2026-12-31, `design.md` §13), and `mac-port` and `linux-debug` are merged, and TG-01, TG-02, TG-04, TG-06 and TG-07 are done.

1. **LX-13 and LX-14**: the rest of step 4 of the Linux port, C signatures. LX-12 is done. For LX-13, a record with bit-fields is refused already, by value and through a pointer, as not built yet (`sema.unsupported`, `Analyzer::checkCTypes`). For LX-14, the generator is `tests/cSignatureTests.cpp`, which is skipped unless it runs on macOS.
2. **LX-23**: `@[links:]` on Linux, by the one rule of LD6 (decided 2027-01-01, `design.md` §11.7). TG-08, `.def` files for Linux and macOS, comes later and has no place in the order yet.
3. **CS-03**: the fairer C++ benchmark: a `.cpp` for each class, the headers real code includes, more generics on bob's side. CS-04 isn't to be started unasked.

## Rules that came up in conversation
`CLAUDE.md` has the main ones. **It isn't in git**, so a fresh clone lacks it. Neither are `.claude/`, `.codetools/` and `.mcp.json`, which belong to each machine. Besides what it says:

- The user makes every commit and push. End a task with a report and the exact commit commands, whose messages end with a `Co-Authored-By:` line.
- When asked for a plan, show it and wait for an explicit yes. Approval of one phase isn't approval of the next.
- Language questions: talk them through in prose, with code and one recommendation. Consistency beats exceptions for convenience, and nothing should depend on an invisible rule.
- The allocator zeroes every block on purpose. Don't propose skipping it.
- The tests and `tools/check.py` must always verify the IR (`DriverOptions::verifyIr` is on by default for that).
- The user works on more than one machine. If they remember a decision that isn't in the docs, fetch first, then say what is and isn't recorded.

## Working tips
- **Run the debug tests too**, not only `check.py --quick`, which runs release. A stack overflow in P33-02 showed only in debug.
- **Run the tests in parts** to save time: `GTEST_TOTAL_SHARDS=8` and `GTEST_SHARD_INDEX=0` to `7`, one `bobTests.exe` for each. Check that every part prints its total: one that crashes prints no failure, only no total.
- After a change to the runtime's source, `LinuxRuntime.IsUpToDate` fails until the Linux runtime is rebuilt: `python tools/check.py --linux --quick`.
- A test that fails only now and then may depend on the order of a table: hashes have a new seed in each run. Set `BOB_HASH_SEED` to some numbers until one repeats it.
- Don't edit sources or CMake files while `check.py` runs.
- LLVM somewhere other than the presets' `D:/code`: set `BOB_LLVM_ROOT` and `BOB_LLVM_DEBUG_ROOT` (`building.md`). A Visual Studio that was already open doesn't see them; an untracked `CMakeUserPresets.json` that sets `BOB_LLVM_ROOT` works without a restart. LLVM has to be built with `clang;lld`, as `bobimport` needs libclang.
- `bobc --syntax-only` only parses. To see the analyzer's warnings without linking, use `bobc --dump-llvm`.
- For checks that work out values, comparing with the previous `bobc` on random expressions found two gaps and a false alarm that the written tests had missed. In TG-02 it found that enums were ordered by position instead of by value.
