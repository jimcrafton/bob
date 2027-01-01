# bob: a plan for security / robustness test tools — 2026-12-31

> **Status, checked against the code 2027-01-01.** The text below is as written.
> - **In the tree since 2026-12-31 (`7bd3ad3`), as files only:** `src/runtime/platform/common/debugHeap.cpp` and `mallocHeap.cpp`, `tests/runtimeFuzz/containerFuzz.cpp` and `tools/serveFuzz.py`. No CMake file builds the first three and `tools/check.py` runs none of the four. `fuzzStubs.cpp`, `build.sh` and a `tests/runtimeFuzz/CMakeLists.txt` aren't there. So P34-02 and P34-03 aren't built.
> - **Not built:** `tests/parserFuzz/` (the `.bobi`, metadata and `--serve` JSON fuzzers), `bobConcurrencyStress`, the soak suite and `check.py --soak`.
> - **`tests/threadSanitizer.sh` is a `tools/check.py` step on macOS** (MX-09, 2026-12-30), not in the Linux part.
> - `tools/check.py` has a macOS part as well, which the table below doesn't list.

Companion to `bob-security-review-2026-12-31.md`. It covers the three areas that review didn't reach —
tables & the heap allocator, tasks/locks/executors, and the untrusted-input parsers — by saying what
testing already exists, what each new tool is, whether it's C++ or Python and why, and how it all ties
into one suite run locally. Aligned with the decision not to use GitHub Actions: everything here is a
`tools/check.py` step and a pre-push hook, not CI.

## What already exists — use these, don't rebuild

| Tool | What it covers | What it does **not** cover |
|---|---|---|
| `tools/check.py` | The orchestrator. Windows build + gtest (`bobTests`, `bobToolingTests`), the Linux runtime via the `linux-*` presets + `ctest`, the `run` corpus through the analyzer, the tooling libraries under **ASan + UBSan**, 5 min of fuzzing, an old-glibc run in Docker. `--quick` skips sanitizers and fuzzing; the pre-push hook runs quick. | The sanitizers cover the **front end** (syntax/semantic/tooling), not `runtime/core`. No TSan step here. |
| `tests/fuzz/` (`bobFuzz`) | libFuzzer over `bob::tooling::Workspace` under ASan+UBSan: open / edit / diagnostics / complete / hover / definition / **rename** (with a metamorphic check that rename is reversible and preserves reference counts) across up to 4 linked documents. Seeds + `bob.dict`. | **Only the editor front end over source text.** It never reads a `.bobi`, never parses `winmd`/C headers, never exercises `--serve`'s JSON framing, and never runs generated code. These are the real external-input surfaces. |
| `tests/threadSanitizer.sh` | Builds every thread-using `run` program, instruments it via `opt`'s `tsan` passes, links against a **TSan-built runtime**, runs each N times. So generated concurrency code **and** the runtime are checked together under TSan. | A fixed set of friendly programs; no direct stress of the lock-free primitives, no adversarial schedules, not wired into `check.py`. |
| `src/runtime/linux/tests/` (`runtimeTests.cpp`, `program.cpp`) | End-to-end: runs a compiled program, checks output/stderr/exit, including interrupted writes and closed pipes. | Black-box; doesn't drive `tables.cpp` / `pageHeap.cpp` as units. |
| Python bindings (`bob.pyd`, `docs/python.md`) | The **semantic model**: types, messages, sends, fields, dispatch, blocks, diagnostics. | Analysis-level only — nothing about runtime memory or threads. Useful for front-end differential/metamorphic testing and for generating programs, not for memory testing. |
| The guard-page heap from this review (~50 lines) | A debug heap where every block ends at a `PROT_NONE` page and freed pages are never reused, so UAF / overrun faults at the instruction. Ran the whole corpus clean. | A prototype living outside the tree — it's essentially roadmap **P34-02** waiting to be adopted. |

**Net:** concurrency (area 2) is the best-covered already; containers/heap (area 1) have only end-to-end
coverage and no sanitizer build of the runtime; the external parsers (area 3) are the **least** covered and
the highest risk.

## Language choice, stated once

- **C++ for anything in-process.** Testing `tables.cpp`, `pageHeap.cpp` and the lock-free primitives means
  linking the runtime, building under ASan/UBSan/TSan or the guard heap, driving the C ABI directly, and
  spawning threads. That is C++. libFuzzer + the sanitizers are the right engine; bob already uses them.
- **Python for generation, orchestration and black-box.** `check.py` is already Python; corpus/coverage
  management, grammar-based program generation, and driving `bobc` / `bobc --serve` as subprocesses are all
  cleaner in Python. Python never touches runtime memory directly.

So: three C++ in-process harnesses (areas 1–3), one Python black-box tester (area 3), and a Python
whole-language generator on top. Each below says where it lives and when it's done.

## Tool 1 — containers & heap allocator (C++, new) → roadmap P34-02 + P34-03

A libFuzzer **operation-replay** target, `bobContainerFuzz`, built as its own CMake project like `tests/fuzz`.
It reads the input bytes as a script of typed operations and applies them to the real runtime C ABI:

- `array`: `bobArrayNew`, `bobArrayPush`, `bobArrayRemoveLast`, `bobArrayMakeUnique` (share then mutate →
  copy-on-write), `bobArrayIncludes`, retain/release to force the shared/unique branches.
- `dictionary`/`hashtable`/`set`: `bobTableAtPut`, `bobTableRemove`, `bobTableNext`/`KeyAt`/`ValueAt`, resize,
  the removed-slot (`hash==1`) reuse path, and the `used`-vs-`count` bookkeeping.
- element types driving both the plain-bytes and the string/`equals`+`hash` paths.

**Oracle (differential/metamorphic):** mirror every op into a `std::vector` / `std::map` and assert the
runtime agrees on count, membership, iteration multiset, and copy-on-write independence. A mismatch is a
finding even without a sanitizer tripping.

**Three build modes, same harness:**
1. **ASan + UBSan** over `runtime/core` + `pageHeap.cpp` — this is the host sanitizer build P34-03 asks for,
   finally covering the runtime the front-end fuzzer doesn't.
2. **Guard-page heap** (adopt the review prototype as `platform/common/debugHeap.cpp`, selected by a build
   flag) — catches the spatial / UAF errors ASan can also catch, but with exact fault location and with
   poison-on-free, and it's what P34-02 describes.
3. A thin **cross-thread** mode (hand an array/table built on one thread to another to release) to catch the
   `crossThreadFrees.bob` class of bug under TSan.

**Lives:** `tests/runtimeFuzz/`. **Done when:** it runs clean for a sustained fuzz session in all three
modes, and a deliberately planted off-by-one in `tables.cpp` resize is caught by each mode (the same way
P31-03 validated `check.py` with planted bugs).

## Tool 2 — tasks, locks, executors (C++, mostly extend what exists)

Keep `threadSanitizer.sh` as the end-to-end layer, but (a) wire it into `check.py` as a step, and (b) add a
**primitive stress harness**, `bobConcurrencyStress`, a C++ gtest/standalone binary built under TSan (and the
guard heap for the free paths) that pounds the lock-free code directly from many threads, which friendly
whole programs won't:

- the atomic refcount transitions in `objects.cpp` — `bobRetain`/`bobRelease` racing to the `0`→destroy edge,
  the `bobWeakLoad` CAS-above-zero loop, the weak-count `fetchOr`/`fetchAdd` limit transitions
  (`bobObjectWeakStuck`), and the "hold memory while destroying" window;
- the method-cache fill in `bobMsgSendLookup` (lock-free readers, single-writer flush) while resolving from
  several threads;
- `SpinLock` / `BobTurn` / `BobMutex` hand-off and the `platformWaitWhile` futex wait/wake;
- the class registry and `bobLinkClasses` when several images register at once.

Each test asserts an invariant (no object freed twice, final live count zero, no lost wakeup) and runs many
iterations with randomised interleaving (`times` arg, as the script already has).

**Lives:** `src/runtime/.../tests/` + a `check.py` step. **Done when:** clean under TSan across the corpus and
the stress harness, and a planted missing-barrier in the refcount path is caught.

## Tool 3 — untrusted-input parsers (C++ libFuzzer + Python black-box) — **highest priority**

This is the surface an attacker actually reaches: files and protocol input the toolchain reads. Three new
libFuzzer targets plus one Python property tester.

- **`.bobi` reader fuzzer** (C++). Feed random bytes as an interface file to `readInterfaceHeader` and the
  full `.bobi` import path (`metadataImporter` / `analyzerModules` consume it). A `.bobi` is trusted for
  facts safety depends on (finding S2 / review #2), so a malformed or hostile one must be a clean diagnostic,
  never a crash or an over-read.
- **Metadata-importer fuzzer** (C++). `metadataImporter.cpp` (≈2,000 lines) parses the ECMA-335 **winmd**
  binary format, and `headerImporter.cpp` drives libclang. Binary parsers of external files are where
  over-reads live. Fuzz with a real `Windows.Win32.winmd` as the seed, corrupted structurally.
- **`--serve` JSON fuzzer** (C++ or Python). The JSON-lines request path (`src/serve/json.cpp`,
  `server.cpp`) already had an integer-range bug (S10, fixed P33-08); fuzz the parser and the request
  dispatch for the next one — deep nesting, huge/overlong numbers, bad UTF-8, truncated frames.
- **Python serve-protocol property tester.** Drive the real `bobc --serve` as a subprocess over stdin/stdout,
  send generated-but-structurally-valid request streams interleaved with malformed ones, and assert the
  process never crashes, always answers framed JSON, and recovers after a bad message. This is the one piece
  that's genuinely nicer in Python, and it tests the actual shipped binary, not just the library.

**Lives:** `tests/parserFuzz/` (C++) and `tools/serveFuzz.py` (Python). **Done when:** each runs clean for a
sustained session and `docs/security.md` (P35-01) can state "the toolchain treats `.bobi`, metadata and
serve input as untrusted," backed by these.

## Capstone — a whole-language soak suite (Python generator + the C++ oracles above)

Once the three areas have harnesses, tie them together with a **grammar-based program generator** (Python,
reusing the `bob.dict` tokens and the `grammar_v2` structure): emit many small-but-valid bob programs,
compile and run each, and judge them with cheap, powerful oracles that need no expected output:

1. **Trap-not-crash.** Any failure must be a bob trap (exit 101 + message), never a `SIGSEGV`/`SIGABRT`. This
   is the oracle that would have flagged finding #1 directly, and it's the whole safety claim in one check.
2. **`-O0` vs `-O2` agree** (metamorphic). The same program must give the same observable result at every
   optimisation level; divergence is a codegen bug. I already ran a manual version of this over the corpus
   (196/205 agreed; the rest were Linux-unsupported-C compile failures, not divergences), so the oracle is
   known to work.
3. **Leak check.** Every program finishes with zero live objects (the corpus already requires this).
4. **Differential** against the Tool 1 reference model for container-heavy generated programs.

Run each generated program under the guard heap and under ASan. This is the "run the language through" suite
— a soak that keeps finding the long-tail bugs after the targeted harnesses are green.

## How it ties together (local, no Actions)

- Every harness above becomes a **`tools/check.py` step**, in the Linux/WSL part beside the existing
  sanitizer and fuzz steps. `--quick` skips the long fuzzing/soak; the pre-push hook stays quick.
- Seed corpora live under `tests/*/corpus/` and `tests/*/seeds/`, checked in, so fuzzing starts warm and a
  crash reproduces from a saved artifact (as `bobFuzz` already does via `-artifact_prefix`).
- A **nightly/long mode** (`check.py --soak <minutes>`) runs the generator and extended fuzzing; a laptop run
  stays short.
- Validate the suite the way P31-03 validated `check.py`: plant a bug in each area (a table off-by-one, a
  dropped refcount barrier, a parser over-read, a codegen divergence) behind a test-only switch and confirm
  each harness catches its own.

## Suggested build order

1. **Adopt the guard heap as `debugHeap.cpp` + the ASan/UBSan runtime build (P34-02/P34-03).** Smallest step,
   immediately covers area 1's runtime, and is the substrate the rest reuse. I can hand you the prototype.
2. **Tool 3's `.bobi` + serve fuzzers**, since the external surface is the highest real risk and the fuzz
   scaffolding already exists to copy.
3. **Tool 1** (`bobContainerFuzz`) with its reference-model oracle.
4. **Tool 2** (`bobConcurrencyStress`) + wiring `threadSanitizer.sh` into `check.py`.
5. **Tool 3's metadata/winmd fuzzer** (more involved; needs the winmd seed).
6. **The capstone soak suite.**

## Prototypes built and run — 2026-12-31

Three of these were built and run in-session against bob at `0bb4c7c` (files delivered in the chat; drop them
into the tree where noted). Everything is clean so far, and each was validated by a planted/negative control.

- **`debugHeap.cpp` + `mallocHeap.cpp`** (P34-02 / P34-03). Drop-in replacements for
  `platform/common/pageHeap.cpp` in a host/debug build: the guard-page heap (block flush against a `PROT_NONE`
  page, poison-on-free, no reuse) and a C-allocator heap so ASan redzones cover bob's blocks. ~120 lines total.
- **`bobContainerFuzz`** (`containerFuzz.cpp` + `fuzzStubs.cpp` + `build.sh`). libFuzzer over the `array` and
  `dictionary` C ABI with a `std::vector`/`std::map` reference-model oracle, int64 keys from a dense domain.
  **Result:** ~665k execs (malloc/ASan) and ~194k execs (guard heap) with **no finding** — the real containers
  matched the model for ~0.9M operations. **Validated:** a planted one-element-short array grow was caught
  immediately as `heap-buffer-overflow in bobArrayPush`, with a saved reproducer. Follow-on: string keys
  (refcounted element path), and an in-tree `tests/runtimeFuzz/CMakeLists.txt` linking the real `libbobrt`
  built with the chosen heap instead of recompiling core + stubs.
- **`serveFuzz.py`** (area 3). Black-box property tester over real `bobc --serve`: liveness (no signal death,
  exit 0), framing (every line valid JSON), answered (every request id replied), recovery (a valid request
  after garbage still answers). **Result:** 0 violations over 4 seeds (~3,300 id-bearing requests, ~1,100
  recovery checks). **Validated:** two negative controls — a silent server and one that crashes by signal —
  were both correctly flagged. Observed en route: `bobc --serve` already returns `serve.parse` on bad JSON and
  recovers, `serve.unknownMethod` on a bad method, and `serve.request` on an out-of-range `line`/`column`
  (P33-08), all with a clean exit.

**Still to build** (next, when back at P34): the `.bobi` and winmd/metadata libFuzzer targets (area 3,
highest remaining risk), `bobConcurrencyStress` + wiring `threadSanitizer.sh` into `check.py` (area 2), and
the capstone soak suite. The honest limit stands: no working exploits — these report findings as sanitizer
traces, oracle mismatches, or clean diagnostics, which is the form you want in the repo.
