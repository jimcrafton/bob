# Benchmarks: bob vs C++

`bench/` holds pairs of programs that do the same work in bob and in C++. Each one returns a checksum as its exit code, so the work can't be optimised away and both sides are checked to compute the same thing.

```
cmake --build --preset x64-release
out\build\x64-Release\bin\bobBench.exe                    # all benchmarks, 5 runs each
out\build\x64-Release\bin\bobBench.exe --runs=11 dictionary hashtable
out\build\x64-Release\bin\bobBench.exe --markdown=results.md
```

- `bobBench` compiles every `bench/programs/<name>.bob` with `bobc -O2`. It then runs the bob program and every `bench/cpp/<name>.<variant>.exe`: one warm-up run, then N timed runs.
- It prints median and minimum wall-clock time, `bob time / this` (above 1 means bob is slower), peak working set and the checksum. If the checksums differ it says so and exits 1.
- Times are for the whole process, start-up included. `empty` shows what start-up costs on each side.
- The C++ side is always built `/O2 /Ob2` with the static release CRT and `_ITERATOR_DEBUG_LEVEL=0`, in every preset. Use the release preset so `bobrt.lib` is optimised too; a Debug `bobBench` warns about this.
- It isn't part of `bobTests`, because timing assertions would be flaky. Nothing here goes into the app.

**Adding a benchmark:** write `bench/programs/<name>.bob` with a `# bench: <what it does>` line, and one or more `bench/cpp/<name>.<variant>.cpp` (or `<name>.cpp`). Re-run CMake (the C++ files are globbed) and build.

## Results

2026-11-28, x64-release, MSVC 19.50 `/O2 /Ob2` vs `bobc -O2` (LLVM 23.1.2), Windows 11, 9 runs. "First run" is the same benchmark before this round's runtime work.

| benchmark | what | bob first run (ms) | bob now (ms) | C++ (ms) | bob now / C++ |
|---|---|---:|---:|---:|---:|
| empty | process start and exit | 2.6 | 2.3 | 2.6 | 0.91x |
| arrayPush | 20M `add:` to an empty int64 array, then sum | 198.9 | 108.1 | 96.9 vector | 1.12x |
| arrayIndex | 100M strided `at:` reads (bounds-checked) | 132.4 | 122.7 | 117.2 `[]`, 159.7 `at()` | 1.05x, 0.77x |
| hashtable | 1M int64 inserts, 5 lookup passes | 444.4 | 277.0 | 456.9 unordered_map, 791.4 map | 0.61x, 0.35x |
| dictionary | 200k `"key<n>"` string keys, 10 lookup passes | 123.8 | 76.8 | 60.2 unordered_map, 217.2 map | 1.28x, 0.35x |
| stringAppend | `s := s + "ab"` ×50,000 | 550.3 | 3.3 | 3.3 `+=`, 82.2 `s = s + "ab"` | 1.00x, 0.04x |
| stringBytes | walk a 1.5 MB string's bytes ×20 | 51.6 | 19.8 | 16.3 | 1.21x |
| stringCompare | 4M `=` on strings with a 40-byte common prefix | 55.7 | 23.4 | 13.0 | 1.80x |
| stringConcat | 2M `"item " + n printString + ";"` | 210.9 | 89.7 | 54.1 | 1.66x |
| fileIo | write 64 MB in 64 KB chunks, read it back in chunks, then `readBytes:` it whole ×4 | — | 86.0 | 93.1 `fopen`/`fread`, 888.4 `fstream` | 0.92x, 0.10x |

Peak memory is within a few MB of C++ on every row.

## What changed
- **Runtime build:** the release preset is `RelWithDebInfo`, whose `/Ob1` only inlines functions marked `inline`, so `bobrt` got four calls per `add:`. The runtime (and, for fairness, the C++ benchmarks) now build with `/Ob2`.
- **Arrays:** `bobArrayPush` skips the copy-on-write call when the array is already unique, and copies 1-, 2-, 4- and 8-byte elements as one word.
- **Allocator:** hosted programs now use the same size-class allocator as freestanding ones (`platform/common/pageHeap.cpp`, design §6.2), with the process heap as its page source. Small objects come from free lists instead of a `HeapAlloc`/`HeapFree` each.
  - Large blocks grow in place with `HeapReAlloc`.
  - Fresh pages arrive zeroed, so `pageHeap` zeroes only what it reuses.
  - This sped up every row that allocates.
  - `bobrtHosted` (compile-time code, which runs on worker threads) stays on the locked process heap.
- **Strings** (no change to the string layout):
  - `s := s + …` appends in place when the variable holds the only reference, so loops are linear (value semantics kept; `tests/programs/run/stringAppend.bob`).
  - Every `a + b + c …` chain is one allocation.
  - `bytes count`, `bytes at:` and `for b in s bytes` read the buffer inline.
  - Copy, compare and equality work 8 bytes at a time, and equality checks lengths first.
- **Hashing:** a word-at-a-time hash (multiply-xorshift, MurmurHash3's fmix64 finalizer) replaces byte-wise FNV-1a, for every key type.

## Where the remaining gaps come from
None of these is a limit of the design.
- **The call boundary.** bob's containers live in the separately compiled runtime, so every `add:` or table operation is a call, with the element size and hash/equality functions read from a runtime descriptor. `std::vector<int64_t>::push_back` is inlined into the loop with the size as a constant. Fixes:
  - (a) codegen emits the fast path inline: unique and spare capacity → store and `count + 1`, otherwise call;
  - (b) more generally, build the runtime as LLVM bitcode and link it into each program before optimisation, so LLVM inlines and specialises it per element type like a template. Swift does the equivalent with `@inlinable`.
- **Safety checks C++ doesn't make.**
  - **Bounds:** `at:` checks (already ahead of the checked `at()`).
  - **Overflow:** `total + b` traps on overflow. That also stops LLVM from vectorising summing loops (`stringBytes`); `@[overflow: wrap]` opts out.
  - **Copy-on-write:** one uniqueness check per mutation.

  Once the code is visible to LLVM (above), checks in counted loops can be hoisted or removed.
- **Small strings (`stringConcat`, `dictionary`).** Every bob string is a heap object with an atomic reference count. MSVC's `std::string` keeps up to 15 bytes inside the object, so the `stringConcat` loop allocates nothing in C++ and twice per iteration in bob (`printString` and the result). The same goes for the 200k dictionary keys. Closing this means changing the string layout (an inline small-string form), which is a design decision.
- **`stringCompare`:** MSVC's `memcmp` compares 16 bytes at a time with SSE2; bob's loop compares 8.
- **Hash tables already win:** `std::unordered_map` must be node-based with chaining, because the standard requires stable element addresses and buckets. bob's open-addressed table isn't bound by that.

**File I/O.** Both bob and `fread` are thin layers over `ReadFile`/`WriteFile`, so they're close. The `fstream` variant reads whole files with `istreambuf_iterator`, the common idiom, which goes through the stream buffer one character at a time.
- bob's peak memory (131 MB vs 67 MB) comes from `whole := File readBytes: path` inside a loop. The previous iteration's 64 MB array is released when the variable is reassigned, after the new one is read, not at the end of the iteration. Releasing loop-body locals at the end of each iteration would fix it.

Not measured yet: object allocation and ARC traffic, closures, and dynamic sends.
