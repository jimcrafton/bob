# Where the work stands

Written 2026-12-30 to carry on from another machine. The roadmap (`roadmap.md`), the tracker (`project-tracker.xlsx`) and `design.md` stay the record; this file holds only what they don't say. Update or delete it once it's out of date.

## State
- Nothing is half done.
- `linux-port` is merged into `main` (`19f5782`): the Linux port's steps 0 to 3, LX-01 to LX-11, are done.
- Phase 33 is done: P33-01 (`sema.unusedLocal`, `_ := …`), P33-10 (`--warnings-as-errors`), P33-02 (`sema.alwaysTraps`), P33-03 and P33-11 (the counts of strong and of weak references stop at a limit), P33-04 (the seed of the hashes), P33-07 (where `Library load:` looks for a bare name), P33-08 (the server's numbers), P33-09 (`sema.blockHoldsSelf`).
- **`mac-port` is basically done** (user, 2026-12-31) and not merged. As of `0f693b4` its own roadmap has every step done, MX-01 to MX-11: `bobc` and its programs on macOS arm64. A trial merge into `main` conflicts in `bob.md`, `roadmap.md`, `semantics.md`, the tracker, `src/runtime/core/intrinsics.h` and `src/runtime/linux/tests/program.cpp`.
- **`linux-debug`** (`69b794f`) isn't merged either: LX-18 and LX-19, `-g` for Linux. `mac-port` has DWARF of its own (MX-10), so whichever is merged second has two versions to bring together.
- Last checks (2026-12-31, with P33-09; ThreadSanitizer with P33-04): bobTests has 1519 tests, debug and release. With QEMU and the bundled Python missing, 5 of them are skipped and the rest pass. bobToolingTests 157/157 on Windows and Linux. All of `tools/check.py` passes, sanitizers and fuzzing included, except the glibc 2.34 check, skipped as there was no Docker in WSL. `tests/threadSanitizer.sh`: 75 programs, once each, no reports.

## What comes next, in the user's order
Decided 2026-12-30. One task at a time; stop and report after each.

TD2 to TD6 are decided (2026-12-31, `design.md` §13), so nothing holds TG up but the merge.

1. **Merge `mac-port` into `main`** (added by the user 2026-12-31), so that `Target` is built once for all three systems.
2. **TG-01, TG-02, TG-04, TG-06, TG-07**, in that order (TG-07 added by the user 2026-12-31). TG-06 replaces the Linux trap for `apartment:` (`semantics.md`, "the apartment traps") and the other Windows-only features that LD4 lists with `sema.notOnTarget`, through the one shared function.
3. **LX-12 to LX-14**: step 4 of the Linux port, C signatures with records by value.
4. **CS-03**: the fairer C++ benchmark: a `.cpp` for each class, the headers real code includes, more generics on bob's side. CS-04 isn't to be started unasked.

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
- For checks that work out values, comparing with the previous `bobc` on random expressions found two gaps and a false alarm that the written tests had missed.
