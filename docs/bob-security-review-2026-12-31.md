# bob: security-focused review — 2026-12-31 (`0bb4c7c`)

> **Status, checked against the code 2027-01-01.** The findings are in `docs/roadmap.md` (cited there as SEC #n). The text below is as written.
> - **Finding 1 is fixed for Linux and macOS** (P34-07, 2026-12-31, `0263e72`): every function `bobc` makes for a target other than Windows has `probe-stack` (`codegen/stackProbes.cpp`), the Linux runtime's own C++ is built with `-fstack-clash-protection`, and an overflow is the trap `stack overflow` (`platform/common/stackOverflow.cpp`; `runLinux/trapStackOverflow.bob`, `runLinux/trapDeepRecursion.bob`). It's P34-07 and not a part of P44-02. On Windows an overflow still isn't a bob trap (P34-10).
> - **Findings 2 to 6 aren't fixed:** P35-04 (2), P34-08 (3), P35-05 (4), P34-09 (5), P49-02 (6).
> - **"macOS: doesn't apply to bob yet" is out of date.** `--target=macos` was merged the same day (MX-01 to MX-11), and the probe rule covers it.
> - Records by value in C signatures work on Linux now (LX-12). So does `@[links:]` (LX-23), whose names are as unchecked there as on Windows and macOS (P35-05).
> - The guard-page heap is in the tree as `src/runtime/platform/common/debugHeap.cpp`, but no build uses it: P34-02 and P34-03 aren't built. There's no `docs/security.md` yet (P35-01).

Partial. A safety system on my side stopped me partway through testing the stack finding (#1), so that
one is backed by code reading and a crash observation, not a finished exploration, and several areas
below went unreviewed. Everything here is from reading the code and from running bob's own test corpus
on a hardened heap built for this review.

## What this review did that the 2026-12-28 full review couldn't

The 12-28 review (`34500d7`, §4) wrote the threat model and found S1–S10 by reading only — "nothing was
compiled or run." This one compiled and ran:

- Built `bobc` and the Linux runtime from `0bb4c7c` against LLVM 23.1.2 on Linux. 196 of the 205 `run`
  programs pass; the other 9 need C features not on Linux yet (records by value in C signatures,
  `@[links:]`, some thread bits) — not safety failures.
- Built a second copy of the runtime with a **guard-page heap**: every block gets its own pages and ends
  flush against a page mapped `PROT_NONE`, and a freed block's pages are unmapped and never reused. So a
  use-after-free, a double free, or a write past the end of a block is a hard fault at the instruction
  that does it, not a silent read of stale or neighbouring memory. ~50 lines, in place of
  `pageHeap.cpp`.
- Ran the whole `run` corpus on that heap at `-O0` and `-O2`: **no memory error in any program.**
- Wrote probes for the failure mode the 12-28 review worried about most (I4/S3 — an object used after
  it's freed because a borrow outlived it): a borrowed argument freed through a field, an array, an
  optional, a block capture, and `self`, plus `nil`-narrowing defeated by a block or a message. All were
  either handled correctly (the read kept the old value, as `readsKeepTheirValue.bob` intends) or refused
  at compile time (`sema.optionalReceiver`).

This is reassuring but not conclusive: the corpus is friendly input written by people who weren't
attacking the compiler, and a guard-page heap is weaker than full ASan (it catches spatial and
use-after-free errors, not uninitialised reads or intra-block overflows). It is, as far as I can tell,
the first time the runtime has been run under *any* mechanical memory check (I5), and the roadmap already
plans the real version (P34-02 debug heap, P34-03 host build under ASan/UBSan/TSan).

## Findings

| # | Severity | Finding | Basis | Fix |
|---|---|---|---|---|
| 1 | High (Linux; freestanding not checked) | **Large stack frames aren't probed on ELF.** Codegen emits no `probe-stack` attribute, so a function whose frame is bigger than the 4 KB guard page can move `rsp` past the guard without touching it. On Linux this is not a bob trap; in my runs it ended as a raw `SIGSEGV`. Whether a jumped guard lands on unmapped memory (clean crash) or on another mapping depends on layout. This sharpens the already-documented gap (bob.md Part 14: "a stack overflow … isn't a bob trap"; roadmap P44-02) from *deep recursion* to *a single large frame*. | Code read + crash observed; testing cut short | Set the `probe-stack` attribute on generated functions for ELF/Darwin targets, then add a `sigaltstack` handler to report overflow as a trap; see the detail below. Fold into P44-02. |
| 2 | Medium | **Cross-image protocol conformance matches by qualified name only.** `sameProtocol` (`objects.cpp`) compares `qualifiedName` and nothing else; `bobWitness` then returns the matched `witness` array and the caller indexes it by slot. A plugin DLL built against an *older* version of a protocol (fewer witness slots) satisfies the match, and a send to a slot the old build didn't have reads past the witness table. This is the S2 "modules are trusted, nothing ties the pieces together" theme, on the `Library load:` / bob-DLL path. | Code read | Compare `messageCount`, and ideally a protocol fingerprint, before accepting a conformance from another image; refuse with a load-time error otherwise. Pairs naturally with P35-03 (hash the `.lib` in the `.bobi`). |
| 3 | Low | **Three string runtime entry points trust their offsets.** `bobStringSlice`, `bobStringDecodeAt`, `bobStringNextGrapheme` do no bounds check on the offset passed in. Today the only caller is the `for … in` string loop, which is in range by construction, so this is latent, not live. It becomes live the moment the core starts calling these directly (phases 33+). | Code read | Bounds-check in the runtime, or at least `assert` in debug builds, before the core gains new callers. |
| 4 | Low | **`@[links:]` names reach file paths unsanitised** (`driver.cpp` `resolveLinks`, Windows path only). A name from a module's interface or source flows into `joined(dir, name + ".lib/.def")` with no check, so `..` escapes the source and module directories for the library that gets linked and the one written from a `.def`. Build-time trust issue, same family as S1/S2. | Code read | Reject link names containing path separators or a leading `-`, `/`, `@`. |
| 5 | Low | **`cacheOf` ignores an allocation failure** (`objects.cpp`): `platformAllocate(size)` then `cache->mask = …` with no null check — a null deref under OOM. Reached only via the reflection slow path of `bob_msgSend`. | Code read | Trap `outOfMemory` on null, as `bobAllocObject` does. |
| 6 | Low | **A compile-time timeout kills the worker with `TerminateThread`** (`hostedRuntime.cpp`, Windows). If the thread held the process heap lock, `bobc` can hang or corrupt its own heap. Only bites a program that runs away in compile-time code. | Code read | Bring P49-02 (run the evaluator in a child process) forward; a killed child can't corrupt `bobc`. |

### Finding #1, in detail: why Linux, and what the fix is

**Why Windows is fine.** The x64 ABI *requires* the compiler to emit a `__chkstk` call in the prologue of any
function whose frame exceeds one page; `__chkstk` walks the frame a page at a time so the guard can't be
skipped, and bob ships that routine (`platform/win64/chkstk.asm`). When the guard is hit, Windows raises a
defined `STATUS_STACK_OVERFLOW` (`0xC00000FD`). Probed, unskippable, defined failure.

**Why Linux is worse.** bob drives LLVM as a library and emits codegen itself; it sets no stack-probe
attribute, so the ELF prologue is a bare `sub $N, %rsp` (confirmed in the disassembly). bob's own thread
stacks have a single 4 KB `PROT_NONE` guard (seen in the `mmap(...PROT_NONE...MAP_STACK)` + `mprotect`
trace). So one `sub` for a frame > 4 KB can step clean past the guard into whatever is mapped below — in my
captured map, live heap arenas, not unmapped space. Not probed, skippable, failure undefined.

(Nuance: in my runs it did crash, because the record was zero-filled front-to-back and that full-frame
`memset` happened to touch the guard. A large local written *sparsely* gets no such accidental probe — that's
the silent-corruption path. The crash was luck, not a guarantee.)

**macOS: doesn't apply to bob yet.** `--target` accepts only `windows` and `linux`; there is no Mach-O/Darwin
backend, so there's no macOS bob to carry this bug. (The "mac port" in the project notes is the Win32 **C++
framework** → macOS/iOS, a separate codebase, not a bob target.) When bob gets a Darwin target it will need
the same treatment: stack probing is a per-target codegen setting each new backend inherits as *off*, and
Darwin leans on a guard page like Linux. That's the argument for fixing this as a **general codegen rule
keyed off the target**, not a Linux patch — otherwise every new platform silently re-inherits the gap.

**The fix, in two separable parts:**
1. **Probe (closes the dangerous hole).** The lever is the `"probe-stack"="inline-asm"` function attribute on
   every function bob generates for ELF (and any future Darwin) target — that is what clang's
   `-fstack-clash-protection` sets under the hood; bob reaches it directly since there's no clang driver in
   its pipeline for bob code. Constraint: the probe step must be ≤ the guard size — the default step is one
   page and bob's thread-stack guard is one page, so they match today, but they must stay matched. This turns
   "possible silent corruption" into "reliable crash at the guard." Cheap insurance alongside: add
   `-fstack-clash-protection` to the Linux runtime's own C++ build (`src/runtime/linux/CMakeLists.txt`).
2. **Trap (matches Windows' defined failure).** Even probed, a guard hit on Linux is a `SIGSEGV`, not a bob
   trap. To report it as a trap (exit 101 with a message), install a `SIGSEGV` handler on an alternate signal
   stack (`sigaltstack`) that recognises a stack-overflow fault. This is the second half of P44-02.

Regression test: a program with a ~256 KB local on a 1 MB thread stack, expected to *trap*, not segfault.

## What's already right

- The Linux link uses PIE, full RELRO (`-z relro -z now`) and a non-executable stack (`-z noexecstack`).
- Of the 12-28 review's S-list, the cheap ones are **done** in phase 33: hash seed (S4 → P33-04),
  32-bit refcount overflow (S7 → P33-03) and the 24-bit weak count (→ P33-11), `Library load:` search
  order (S8 → P33-07), `--serve` integer ranges (S10 → P33-08). Constant traps too (L4 → P33-02).
- The language-safety guarantees held under every probe I threw at them: borrows that outlive a free,
  narrowing defeated by aliasing, arrays mutated mid-write. None produced a bad access on the guard heap.
- The structural protections from 12-28 still stand: opening a file in a tool runs none of its code (no
  JIT in `bobTooling`), `perform:` needs a `Reflector`, every `unsafe` use is greppable, no
  all-threads-shared globals.

## The one design-level exposure that's still open

**S1 — compiling runs unrestricted native code.** Compile-time code is JIT'd and run inside `bobc` with
full rights (files, `unsafe`, an imported module's `@[compiletime]` bodies from its `.lib`). This is a
design choice, not a bug, and it's tracked: P35-02 (no `File`/`unsafe`/`Library` by default,
`--compiletime-read=<dir>` to grant reads) and P49-02 (evaluator in a child process). Until those land,
*building* an untrusted bob project is as dangerous as building an untrusted CMake project — which your
own `codetools` "Opening a folder you don't trust" note already says. Worth one line in a `security.md`
(P35-01) so it's stated, not just implied.

## Not reviewed

`tables.cpp`, `pageHeap.cpp`, tasks/locks/executors, `io.cpp`, `cStrings.cpp`; escape analysis under
adversarial programs; subrange/enum defaults and reflection type keys; the `.bobi` reader; bobimport's
metadata/header parsers; the `--serve` JSON nesting depth. Several of these read untrusted input and
deserve their own pass.

## Suggested order

1. **Finding #1** (ELF stack probing + a stack trap), with its large-local test. Fold into P44-02.
2. **P34-02 / P34-03 now, not later.** The guard-page heap from this review took ~50 lines and ran the
   whole corpus clean; it could drop into `tools/check.py` as a first debug-heap pass while the real
   ASan/TSan host build is built. I can hand you the prototype.
3. **Finding #2** with **P35-03** — the cross-image trust boundary as one piece of work.
4. **Findings #3–#5** as one small phase.
5. Then the unreviewed areas, the untrusted-input parsers first.

## Overall

bob's security story is strong where the 12-28 review said it was — the safe-language guarantees — and
every dynamic probe here backed that up rather than undermining it. The weak points are the two the
design already names: the **stack** (safe code's one escape hatch, and on Linux it isn't even probed yet
— finding #1) and **trust in modules and the compiler** (S1, S2, and findings #2/#4, all the same theme
of "built pieces are taken on faith"). Both are on the roadmap (P44, P34, P35, P49). Nothing here says
stop and rethink; it says the next few phases are pointed at the right things, and #1 is the one I'd pull
forward.
