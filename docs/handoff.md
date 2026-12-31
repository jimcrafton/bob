# Where the work stands

Written 2026-12-30 to carry on from another machine. The roadmap (`roadmap.md`), the tracker (`project-tracker.xlsx`) and `design.md` stay the record; this file holds only what they don't say. Update or delete it once it's out of date.

## State
- Nothing is half done.
- `linux-port` is merged into `main` (`19f5782`): the Linux port's steps 0 to 3, LX-01 to LX-11, are done.
- Phase 33 is under way. Done: P33-01 (`sema.unusedLocal`, `_ := …`), P33-10 (`--warnings-as-errors`), P33-02 (`sema.alwaysTraps`), P33-03 (a reference count stays at 2^31).
- Last checks (2026-12-30, with P33-03): bobTests has 1501 tests, debug and release. With QEMU and the bundled Python missing, 5 of them are skipped and the rest pass. bobToolingTests 157/157 on Windows and Linux. All of `tools/check.py` passes, sanitizers and fuzzing included, except the glibc 2.34 check, skipped as there was no Docker in WSL. `tests/threadSanitizer.sh`: 75 programs, once each, no reports.

## What comes next, in the user's order
Decided 2026-12-30. One task at a time; stop and report after each.

1. **P33-04**: a seed for table hashes.
2. **P33-07**: `Library load:` with a bare name.
3. **P33-08**: range checks in `bobc --serve`.
4. **P33-09**: the warning for a stored block that holds `self`.
5. **TD2 to TD6** of `bob-proposal-target-and-build-options.md`, with the user: one at a time, with a recommendation each. Nothing of TG is built before they're answered.
6. **TG-01, TG-02, TG-04, TG-06**, in that order. TG-06 replaces the Linux trap for `apartment:` (`semantics.md`, "the apartment traps") and the other Windows-only features that LD4 lists with `sema.notOnTarget`, through the one shared function.
7. **LX-12 to LX-14**: step 4 of the Linux port, C signatures with records by value.
8. **CS-03**: the fairer C++ benchmark: a `.cpp` for each class, the headers real code includes, more generics on bob's side. CS-04 isn't to be started unasked.

**Open, for the user to decide:** weak and unowned references are counted in the upper 24 bits of the header's `flags`, which wrap at 2^24. A safe program with 16,777,216 weak references to one object crashes; with 16,777,210 it doesn't. Found with P33-03, not fixed.

## Already decided for phase 33
In `design.md` §13, "Phase 33 decisions". What was found while preparing them:

- **P33-04.** No test depends on the order of iteration: all of them passed with two different temporary seeds. The hash functions are in `src/runtime/core/tables.cpp` (`hashKey`, `elementHash`, `hashBytes`), and code that `bobc` generates for `hash` calls `bobStringHash` too, so they need the same seed. `bob.md` already says not to save a `hash`. Still to write: tables have no fixed order, and `BOB_HASH_SEED=n`.
- **P33-09.** What a message keeps is worked out in `src/semantic/analyzerEscape.cpp` (`MessageInfo::paramEscapes`, `selfEscapes`) and written to interfaces as `@[keeps: "…"]`. Case (c) needs a new summary, "kept in the receiver", there and in the interface. `tests/programs/run/weakRefs.bob` shows `@[weak] me := self`.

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
- After a change to the runtime's source, `LinuxRuntime.IsUpToDate` fails until the Linux runtime is rebuilt: `python tools/check.py --linux --quick`. P33-04 will need that.
- Don't edit sources or CMake files while `check.py` runs.
- LLVM somewhere other than the presets' `D:/code`: set `BOB_LLVM_ROOT` and `BOB_LLVM_DEBUG_ROOT` (`building.md`). A Visual Studio that was already open doesn't see them; an untracked `CMakeUserPresets.json` that sets `BOB_LLVM_ROOT` works without a restart. LLVM has to be built with `clang;lld`, as `bobimport` needs libclang.
- `bobc --syntax-only` only parses. To see the analyzer's warnings without linking, use `bobc --dump-llvm`.
- For checks that work out values, comparing with the previous `bobc` on random expressions found two gaps and a false alarm that the written tests had missed.
