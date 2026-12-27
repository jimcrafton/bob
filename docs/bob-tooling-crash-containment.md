# Crash containment for bob's analysis and libclang in codetools

Written 2026-12-25. Two parts: an addendum to bob's `docs/bob-proposal-tooling.md` (bob's side), and a prompt for
codetools (quarantine for libclang and bob, and `BobService`'s crash handling).

**Status, checked 2026-12-26 at bob `4678a92`:** bob's side (§1) is **built** (P12-31, P12-35): `InternalError` and
`BOB_INVARIANT`, the contract in `docs/tooling.md`, and the fuzz target in `tests/fuzz`. `bobTooling` exists, so part B
of the codetools prompt (§2) no longer waits for anything. Whether codetools has done part A or B wasn't checked. Give the
calling thread 8 MB of stack, as part B says: the default 1 MB overflowed on bob's own deeply nested test files.

The model is LLVM's: the main protection is a process boundary (clangd, VS's IntelliSense), and in-process recovery
(`llvm::CrashRecoveryContext`, `CXError_Crashed`) is a best effort that must throw away all state the crashed code
touched. Here the in-process path is the normal one and `bobc --serve` is the fallback.

## 1. Addendum to bob-proposal-tooling.md

Add to §3's contract ("Errors"):

- **No crash on bad input, by design.** Nothing in `bobSyntax`, `bobSemantic` or `bobTooling` calls `abort`, `exit`,
  `std::terminate` or a raw `assert` on input it was given. In the tooling build, invariant checks use a
  `BOB_INVARIANT(cond, "what")` macro that throws `bob::tooling::InternalError` (derived from `std::logic_error`, with
  the file and line) instead of aborting. In `bobc` it may still abort, so a compiler bug stays loud.
- **No `noexcept` on paths that can throw,** since a throw through `noexcept` calls `std::terminate`. Check the
  analyzer's and query's `noexcept` functions once.
- **After any exception, the workspace is still usable** (already in the contract). Add: the document whose request
  threw is left in a state where the next `change` re-analyzes it from scratch.
- **Out of memory** is `std::bad_alloc` like any other exception; no custom new handler that exits.

Add to §6's tests:

| Test | Checks |
|---|---|
| Invariants throw | A test hook that trips a `BOB_INVARIANT` inside analysis: `diagnostics()` throws `InternalError`, and the next request on another document works. |
| No abort | A build check (a grep in the test, or a CMake check) that the three libraries' sources call no `abort(`, `exit(`, `std::terminate(` or bare `assert(`. |
| Fuzz | A libFuzzer target (clang-cl `-fsanitize=fuzzer,address`, optional, not in the default build) over `Workspace::open` + `diagnostics` + `classes` + `outline` + `complete` at random positions, seeded with `tests/programs`. Run it for a fixed time before release and keep the crashes it finds as regression tests. |

Add to §7 ("Not part of this"): catching hardware faults is the client's job (codetools' `BobService`, below); bob only
promises that its own code throws rather than aborts.

## 2. Prompt for codetools

```
Crash containment for in-process analysis: libclang now (part A), bob's Workspace when bobTooling lands (part B).
Background: docs (scratchlang project) bob-tooling-crash-containment.md; LLVM's model: libclang runs parse, reparse,
completion and indexing under llvm::CrashRecoveryContext and returns CXError_Crashed; the unit must then be disposed.

Part A: libclang quarantine (now)
1. Where Session::update, CompletionSession and the project index parse or reparse, distinguish CXError_Crashed (and a
   reparse that fails) from an ordinary failed parse. Today a crashed unit is reset and parsed fresh, so a file that
   crashes clang crashes it again on every pass.
2. Quarantine: after a crash, don't parse that file again (diagnostics, completion, index) until its text or its flags
   change. Keep a hash of the text and the flags with the quarantine entry. A second crash on changed text quarantines
   again.
3. Say so: the tab shows "C++ analysis stopped for this file: libclang crashed" (one line, where the diagnostics status
   is), Problems gets one note for the file, and the log says which call crashed with the file and flags. Offer
   "Try again" on the tab line.
4. Cursor walks (clang_visitChildren and the like) aren't covered by libclang's recovery. Don't wrap them now; note
   in docs/ide-mcp-security.md (or wherever robustness is documented) that a crash there ends the IDE, and that moving
   C++ analysis out of process would be the fix if it happens.
Tests: a fake libclang call that reports CXError_Crashed (a seam in clangunit.cpp): the file is quarantined, the tab
shows the line, a text change lifts it, "Try again" lifts it, other files are unaffected.

Part B: bob's BobService (when bobTooling exists; see bob's docs/tooling.md)
1. One BobService per window: a worker thread with an 8 MB stack that owns one bob::tooling::Workspace holding the
   folder's .bob files, tabs' unsaved text over the disk's. The editor (LanguageController's bob paths) and the class
   view (the bob provider from CL-6a) ask it instead of starting bobc --serve. Keep an interface so the bobc --serve
   client can stand in for it.
2. Each request in try/catch: a std::exception (InternalError included) marks that document "not analyzed" with the
   message, as part A does, and quarantines it until its text changes. The workspace stays.
3. The thread's entry runs under an SEH filter (__try/__except around the request loop) for hardware faults:
   EXCEPTION_STACK_OVERFLOW, EXCEPTION_ACCESS_VIOLATION, EXCEPTION_ILLEGAL_INSTRUCTION, EXCEPTION_INT_DIVIDE_BY_ZERO,
   EXCEPTION_ARRAY_BOUNDS_EXCEEDED (anything else: let it crash). On one:
   - write a minidump (MiniDumpWriteDump, MiniDumpWithIndirectlyReferencedMemory) under the workspace's private folder,
     with the document being analyzed and the request in a small text file beside it;
   - never touch that Workspace again: leak it rather than destroy it (its destructors could fault too);
   - after a stack overflow, _resetstkoflw before the thread runs anything else; simplest is to end the thread and start
     a new one;
   - quarantine the document that was being analyzed;
   - switch this window's bob analysis to the bobc --serve client for the rest of the session, re-opening the open
     documents there, and say so once in the status bar and the log ("bob analysis moved to a separate process after a
     crash; dump in …"). Unsaved work and the rest of the IDE are untouched.
   Requests on the thread must not hold locks other threads take, and answers must be plain values (bob's contract
   says they are), so leaking the workspace leaves nothing else waiting or pointing into it.
4. Options: "bob analysis: in process / separate process" (default in process); a separate-process choice skips 1-3.
Tests: a test hook in BobService that throws InternalError (document quarantined, others fine), one that dereferences
null on the worker (dump written, fallback to bobc --serve, the open documents analyzed there, IDE still running), and
one that recurses until the stack overflows (same). Run them in a guitest process, not the main test binary.

Don't commit or push; I do all commits.
```
