# Where the work stands

Written 2026-12-30 to carry on from another machine, and brought up to date on 2027-01-01, after LX-23. The roadmap (`roadmap.md`), the tracker (`project-tracker.xlsx`) and `design.md` stay the record; this file holds only what they don't say. Update or delete it once it's out of date.

## State
- Nothing is half done.
- `linux-port` is merged into `main` (`19f5782`): the Linux port's steps 0 to 3, LX-01 to LX-11, are done.
- Phase 33 is done: P33-01 (`sema.unusedLocal`, `_ := …`), P33-10 (`--warnings-as-errors`), P33-02 (`sema.alwaysTraps`), P33-03 and P33-11 (the counts of strong and of weak references stop at a limit), P33-04 (the seed of the hashes), P33-07 (where `Library load:` looks for a bare name), P33-08 (the server's numbers), P33-09 (`sema.blockHoldsSelf`).
- **`mac-port` is merged into `main`** (`0f693b4`, 2026-12-31): MX-01 to MX-11, `bobc` and its programs on macOS arm64. The branch `mac-catchup` built and tested the merged tree on an M4 (2027-01-01), with Homebrew's LLVM 23.1.8. **Confirmed there,** besides what the tasks below say: the seed of the hashes (P33-04), and C calls after LX-12, where 10,000 generated signatures agree with clang. It fixed:
  - a signal that's sent to a program (`raise`, `kill`), which didn't end it: macOS gives it the code of a real fault, so `stackOverflow.cpp` goes by its address, which is 0;
  - `getpid`, which wasn't in `libSystem.tbd`. An `@[extern: "C"]` function of libSystem that isn't in that file links only with `@[links: "System"]`, which uses the SDK's;
  - tests that assumed Windows or Linux. `procFiles` runs only on Linux now (`onlyOnLinux` in `tests/runProgramTests.cpp`).
- **P33-07 is done on macOS too** (2027-01-01, branch `mac-p33-07`): `findLibrary` in `platform/macos/macosIo.cpp`, by the same rule as on Windows. What's left: a C library linked with a relative install name still has dyld look in the current folder for it (`semantics.md`, "Where a DLL is looked for").
- **P34-07 is done** (2026-12-31), which the user put before TG-01: stack probes and the `stack overflow` trap on Linux and macOS. Confirmed on macOS, on the first thread, on one that bob starts, and in a bob library. The other security findings (P34-08, P34-09, P35-04, P35-05) and P34-10, the same trap on Windows, have no place in the order yet.
- **TG-01 is done** (2026-12-31): the built-in name `Target` (`semantics.md`), with its Linux and macOS values already, so TG-06 had only `sema.notOnTarget` to add. Confirmed on macOS: LLVM 23.1.8 knows all the names used for arm64's features, and gives an M1 the eight that the tests expect.
- **TG-02 is done** (2026-12-31): conditions decided when compiling, and unused sides without code (`semantics.md`). A new "not on this target" error goes through `Analyzer::reportNotOnTarget`, or `requireSystem` for `sema.platformHosted`; that's how TG-06 follows the rule. The editor doesn't grey an unused side out yet: `SemanticModel::unusedSides` has what it would show. Confirmed on macOS.
- **TG-04 is done** (2026-12-31): platform folders (`semantics.md`). `sema::findModule` chooses for the analyzer, `--make` and the editor. Confirmed on macOS by hand: `platform/macos/` wins over `platform/apple/`, which wins over `platform/unix/`, and `--make` notices when one comes or goes. No test builds such a program: `PlatformFolders.MacosHasTwoFamilies` asks only the search.
- **TG-06 is done** (2026-12-31), for Linux and macOS: `ThreadOptions apartment:` is `sema.notOnTarget` there. It's the only Windows-only feature: native handles and refused priorities already work as LD4 says. A new one goes in `Analyzer::refuseWindowsOnly`.
- **TG-07 is done** (2026-12-31): `bobc --check-targets=windows,linux,macos` (`semantics.md`, "Checking for several systems"). `tools/check.py` runs it on the sample modules. Anything new that a caller can write, such as an attribute of a message, needs a line in `Surface` (`src/semantic/versionCompare.cpp`), or a difference in it goes unnoticed. `DriverOptions.MacosProgramsAreForAnM1` lists what an LLVM without arm64 answers with, and one with arm64 answers the same.
- **LX-12 is done** (2026-12-31): records by value and small integers to and from C on Linux (`semantics.md`, "ABI"; `cPassingSystemV`). GCC and clang pass some records differently, which `Analyzer::checkCTypes` refuses.
- **LX-13 is done** (2027-01-01): records with bit-fields are refused for good in C signatures on Linux and macOS, with one message for both (`reachedBitFields`). On a Mac, run `MacosTarget.CSignaturesThatCantAgreeAreRefused`: its messages changed.
- **LX-14 is done** (2027-01-01): `LinuxCSignatures` in `tests/cSignatureTests.cpp`. Its generator leaves out the records that bob refuses, and its C code can only call what's in the libc stub. The macOS test shares the generator and should make the same signatures as before, with identical files for 10,000 of them when compared on Windows; run `*AgreeWithClang*` on a Mac all the same.
- **LX-23 is done** (2027-01-01), and with it step 4 of the Linux port: `@[links:]` on Linux (`semantics.md`, "Import libraries"). The search in the system's own folders (`Toolchain::linuxLibraryFolders`) is untested, as `bobc` doesn't run on Linux yet: try it with LX-15.
- **P33-17 is done** (2027-01-02): programs of more modules than a command line takes, and the `-list` options (`building.md`, "Lists of files"). A new option that takes several files gets a `-list` form too; `readList` in `driver/driverOptions.cpp` reads it. What `bobc` starts gets its arguments in a `TemporaryFile`.
- **CS-03 is done** (2027-01-02): `tools/bench/compileBench.py --only=files` (`benchmarks.md`, "The files of real projects"). Look at its times for outliers before publishing them: other work on the machine gave some of three and eight times the usual.
- **`linux-debug` is merged into `main`** (`16135eb`, 2026-12-31): LX-18 to LX-20 and the rest of LX-07. MX-10 had done the same for macOS, so the two are one now: `codegen/debugInfo.h` asks the target, and `src/shared/bobDebug.py` serves gdb and lldb on both systems. Confirmed on macOS: all 15 tests of `tests/lldbTests.cpp` pass, debug and release.
- Last checks on Windows and Linux (2027-01-02, after step 1 of CS-07): bobTests has 1651 tests in release and 1635 in debug, where the C signature test has fewer batches. With gdb and lldb in WSL, 1631 and 1615 pass and 20 are skipped; without lldb, its 9 are skipped too. The 20: 5 for want of QEMU and the bundled Python, 15 that need macOS or an LLVM with arm64. bobToolingTests 159/159 on Windows and Linux. All of `tools/check.py` passes, sanitizers and fuzzing included, except the glibc 2.34 check, skipped as there was no Docker in WSL. `tests/threadSanitizer.sh`: 77 programs, once each, no reports.
- **Last checks on macOS** (2027-01-01, `mac-catchup`): bobTests has 1151 tests there, debug and release: 1127 pass and 24 are skipped. The 24: 8 need the freestanding runtime, 6 the Win32 metadata, 3 the Windows SDK, 3 the Linux runtime, 1 the bundled Python, and 3 are about Windows only. The 14 that are skipped elsewhere all pass. The runtime's 32 checks pass, debug and release, and bobToolingTests 159/159. All of `tools/check.py` passes, sanitizers and fuzzing included. `tests/threadSanitizer.sh`: 77 programs, once each, no reports.

## What comes next, in the user's order
Decided 2026-12-30; LX-23 was added on 2027-01-01, with LD6. One task at a time; stop and report after each.

TD2 to TD6 are decided (2026-12-31, `design.md` §13), and `mac-port` and `linux-debug` are merged, and TG-01, TG-02, TG-04, TG-06 and TG-07 are done. CS-03 is done too, and the user put CS-07 after it (2027-01-02).

Five steps were put before the rest on 2027-01-01, and all are done: step 1, the merged Mac branches checked on Windows and Linux; step 2, the messages that the documentation review found wrong (P33-12); step 3, a set of an enum with a member outside 0 to 63 is refused (P33-13); and, added the same day, `s: set;` whose element type comes from an enum's member (P33-14); step 4, an unqualified constant or enum that two imports declare is always `sema.ambiguousName` (P33-15); step 5, `tools/check.py` fails for a `.cpp` that no build names, unless it's on the list of files waiting for a task (P33-16). LX-23, which came after them, is done too.

1. **CS-07**, being built: compile only what depends on a change (`design.md` §11.5b, decided 2027-01-02). The user wants it impossible to miss a dependency, by design and not by care. Step 1 is done: `src/semantic/interfaceSelection.h` makes the selection, and nothing uses it yet. Step 2: the analyzer takes only what's selected, with the markers (a wrapper around `Type::classInfo` for classes that are only a name; names and messages left out answer by asking for more), and `bobc` starts over when one is reached. Then every test program must give the same code with and without. Step 3: the record and `--make`'s rule. Step 4: class identities, the random test, the benchmark. CS-04 isn't to be started unasked.

TG-08, `.def` files for Linux and macOS, has no place in the order yet.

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
