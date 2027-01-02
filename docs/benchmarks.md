# Benchmarks: bob vs C++

`bench/` holds pairs of programs that do the same work in bob and in C++. Each one returns a checksum as its exit code, so the work can't be optimised away and both sides are checked to compute the same thing.

```text
cmake --build --preset x64-release
out\build\x64-release\bin\bobBench.exe                    # all benchmarks, 5 runs each
out\build\x64-release\bin\bobBench.exe --runs=11 dictionary hashtable
out\build\x64-release\bin\bobBench.exe --markdown=results.md
```

- `bobBench` compiles every `bench/programs/<name>.bob`, and each `<name>.<variant>.bob` beside it, with `bobc -O2`. It then runs the bob programs and every `bench/cpp/<name>.<variant>.exe`: one warm-up run, then N timed runs, taking turns.
- It prints median and minimum wall-clock time, `bob time / this` (above 1 means bob is slower), peak working set and the checksum. If the checksums differ it says so and exits 1.
- Times are for the whole process, start-up included. `empty` shows what start-up costs on each side.
- The C++ side is always built `/O2 /Ob2` with the static release CRT and `_ITERATOR_DEBUG_LEVEL=0`, in every preset. Use the release preset so `bobrt.lib` is optimised too; a Debug `bobBench` warns about this.
- It isn't part of `bobTests`, because timing assertions would be flaky. Nothing here goes into the app.
- It's built on Windows only (CMake's `BOB_BUILD_BENCHMARKS`, off elsewhere): the runner uses the Windows API, and the C++ side MSVC's options.

**Adding a benchmark:** write `bench/programs/<name>.bob` with a `# bench: <what it does>` line, and one or more `bench/cpp/<name>.<variant>.cpp` (or `<name>.cpp`). Re-run CMake (the C++ files are globbed) and build. A program with a `# bench-input: json` line gets the path of a generated 20 MB file as its argument, the same bytes on every run (`bench/runner/jsonInput.h`).

## Results

2026-11-28, x64-release, MSVC 19.50 `/O2 /Ob2` vs `bobc -O2` (LLVM 23.1.2), Windows 11, 9 runs. "First run" is the same benchmark before this round's runtime work.

| benchmark | what | bob first run (ms) | bob now (ms) | bob 2026-12-29 (ms) | C++ (ms) | bob now / C++ | C++ 2026-12-29 (ms) | bob / C++ 2026-12-29 |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| empty | process start and exit | 2.6 | 2.3 | 2.9 | 2.6 | 0.91x | 3.2 | 0.93x |
| arrayPush | 20M `add:` to an empty int64 array, then sum | 198.9 | 108.1 | 110.1 | 96.9 vector | 1.12x | 103.7 | 1.06x |
| arrayIndex | 100M strided `at:` reads (bounds-checked) | 132.4 | 122.7 | 122.6 | 117.2 `[]`, 159.7 `at()` | 1.05x, 0.77x | 117.8, 166.2 | 1.04x, 0.74x |
| hashtable | 1M int64 inserts, 5 lookup passes | 444.4 | 277.0 | 317.4 | 456.9 unordered_map, 791.4 map | 0.61x, 0.35x | 525.4, 854.6 | 0.60x, 0.37x |
| dictionary | 200k `"key<n>"` string keys, 10 lookup passes | 123.8 | 76.8 | 61.4 | 60.2 unordered_map, 217.2 map | 1.28x, 0.35x | 72.4, 227.0 | 0.85x, 0.27x |
| stringAppend | `s := s + "ab"` ×50,000 | 550.3 | 3.3 | 3.9 | 3.3 `+=`, 82.2 `s = s + "ab"` | 1.00x, 0.04x | 3.9, 83.5 | 1.01x, 0.05x |
| stringBytes | walk a 1.5 MB string's bytes ×20 | 51.6 | 19.8 | 12.6 | 16.3 | 1.21x | 16.1 | 0.78x |
| stringCompare | 4M `=` on strings with a 40-byte common prefix | 55.7 | 23.4 | 23.8 | 13.0 | 1.80x | 13.4 | 1.78x |
| stringConcat | 2M `"item " + n printString + ";"` | 210.9 | 89.7 | 45.9 | 54.1 | 1.66x | 52.1 | 0.88x |
| fileIo | write 64 MB in 64 KB chunks, read it back in chunks, then `readBytes:` it whole ×4 | — | 86.0 | 92.8 | 93.1 `fopen`/`fread`, 888.4 `fstream` | 0.92x, 0.10x | 99.2, 923.2 | 0.94x, 0.10x |

Peak memory is within a few MB of C++ on every row.

**The 2026-12-29 columns** (here and in the next two tables): 5 runs, median, the same machine and flags. The C++ programs are the same binaries as before, so their change shows how much the machine itself moved. See [What moved since November](#what-moved-since-november).

**Objects** (2026-11-29, same setup, 9 runs). The objects are kept in an array so escape analysis can't put them on the stack. "Old heap" is the allocator before this round's rewrite.

| benchmark | what | bob old heap (ms) | bob now (ms) | bob 2026-12-29 (ms) | C++ (ms) | bob now / C++ | C++ 2026-12-29 (ms) | bob / C++ 2026-12-29 | peak MB: old heap / now / C++ |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| objectsSmall | 5 × 1M one-field (`int64`) objects in an array, summed, dropped | 181.8 | 120.0 | 135.3 | 192.7 `unique_ptr`, 292.2 `shared_ptr` | 0.62x, 0.41x | 191.8, 299.5 | 0.71x, 0.45x | 73.5 / 42.9 / 26.5, 49.4 |
| objectsLarge | 5 × 10k objects of about 5 KB in an array, summed, dropped | 150.7 | 28.5 | 34.6 | 90.5 `unique_ptr` | 0.31x | 94.0 | 0.37x | 83.2 / 52.4 / 52.7 |
| objectsThreads | 8 tasks at once, each 4 × 250k one-field objects in an array, summed, dropped | 4042.4 | 55.5 | 72.9 | 82.7 `unique_ptr`, 129.2 `shared_ptr` | 0.67x, 0.43x | 79.8, 127.6 | 0.91x, 0.57x | 80.7 / 85.1 / 54.3, 99.9 |

On 24 logical processors. `objectsThreads` was 50× slower than C++ with one global heap lock: every allocation and free fought for it, and for the leak report's two global atomic counters. With a heap per thread and per-thread counts it's ahead of `new`/`delete`. Dropping the global atomics also helped single-threaded code (`stringConcat` 91 → 86 ms min).

**Floating point** (2026-11-29, same setup, 5 runs). `nbody` is the benchmarks game's n-body program: the Sun and the four gas giants, 5,000,000 steps of 0.01, energy before and after. The checksum is both energies to nine decimals, as the game prints them, so all three must agree on every digit.

| benchmark | what | bob (ms) | bob 2026-12-29 (ms) | C++ (ms) | bob / C++ | C++ 2026-12-29 (ms) | bob / C++ 2026-12-29 |
|---|---|---:|---:|---:|---:|---:|---:|
| nbody | 5M steps of the 5-body system | 206.4 | 207.4 | 215.8 scalar, 191.1 SSE | 0.96x, 1.08x | 217.5, 192.3 | 0.95x, 1.08x |
| nbody, bob simd (2026-11-29, 5 runs, after P12-24) | the same with `real64x2` | 200.2 | 205.5 | 214.4 scalar, 190.3 SSE | 0.93x, 1.05x | 217.5, 192.3 | 0.94x, 1.07x |

- **bob** (`bench/programs/nbody.bob`): a `Body` record in a fixed array indexed by `0 to: 4`, so `at:` has no bounds check, and `x sqrt` (one `sqrtsd`). Each body is read into a local, updated and written back with `at:put:`. In a fixed array a record can also be changed in place, as in `(bodies at: 2).mass := 5.0`, but the benchmark doesn't. At -O2 LLVM keeps those copies in registers.
- **bob simd** (`nbody.simd.bob`, P12-23): a line-by-line port of the SSE program, with the same loops (`for j in i + 1 to: 4`, one running pair index `k`), with vector types in place of intrinsics. Each pair of squared distances gets `reciprocalSqrtEstimate` (one `rsqrtps`) and two Newton steps, then `dt / squared * distance`. The compiled vector loop is the same instructions MSVC gives the intrinsics (`mulpd`, `addpd`, `cvtpd2ps`, `rsqrtps`, `cvtps2pd`, `divpd`), with the same checksum. The runner times `bench/programs/<name>.<variant>.bob` as "bob <variant>" next to `<name>.bob`.
- **What the 5% to C++ SSE is.** Before P12-24 the SIMD version took 215 ms, 13% behind. Adding bob's guarantees to scratch copies of `nbody.sse.cpp` (9 runs each) showed where that went. Zeroing `r` and `mag` added about 5 ms, range checks like bob's on `j` and `k` about 14 more, and bob then trailed that C++ by about 5 ms. Making C++ save and restore the six extra XMM registers bob's prologue saves changed nothing measurable. The checks can never fail, since the loop bounds keep the values in range, and neither compiler removed them. P12-24 ([Proven ranges](semantics.md#proven-ranges-p12-24)) drops the overflow test on `k + 1` (k is in `0 to: 10`). With that gone LLVM counts the loops and drops the `0 to: 10` checks too, which leaves `advance:` with no checks at all: 215 → 200 ms. The zeroing is mostly gone too: with constant indexes LLVM sees that `rx`, `ry` and `rz` are overwritten and drops their zeroing. Only `magnitudes` keeps a 88-byte `memset`, and deleting it by hand from the IR changed nothing measurable (195.2 → 195.0 ms). With `--cpu=v3` (AVX2) it's 199 ms (208 before P12-24). An earlier version that paired the deltas with a toggle and visited all 25 `(i, j)` with `if j > i` took 224 ms; it had 31 branches in `advance:` against MSVC's 8.
- **Other benchmarks after P12-24:** the same within noise. `objectsLarge` runs at about 35 ms against the 28.5 in the objects table above. Turning the proven-range shortcuts or the alignment cap off doesn't change it, so it comes from somewhere before this session: giving memory back ([What moved since November](#what-moved-since-november)).
- **C++ scalar** (`nbody.scalar.cpp`): the same algorithm with `std::sqrt`.
- **C++ SSE** (`nbody.sse.cpp`): the game's g++ #3, ported to MSVC (`_mm_*_pd` calls in place of GCC's vector operators). It computes two pairs at a time and replaces the square root and division with `rsqrtps` plus two Newton steps.

## Dispatch, blocks, errors, text, sorting, tasks and a parser
2026-12-29, 5 runs, median; bobc with [the fixes this table led to](#what-this-table-led-to) (P12-52 to P12-54). The column 2026-12-28 is bob before them (P12-51). MSVC 19.51 `/O2 /Ob2`, and the same Ryzen 9 7900X. Every pair gives the same checksum. The runner takes the versions of a benchmark in turns, so a busy moment can't fall on one of them.

| benchmark | what | bob 2026-12-28 (ms) | bob (ms) | C++ (ms) | bob / C++ |
|---|---|---:|---:|---:|---:|
| dispatchProtocol | 100M sends through a protocol to 1,000 objects of three classes | 753.3 | 585.3 | 475.5 virtual | 1.23x |
| dispatchClassSide | 100M class-side sends, each using the last result | 247.4 | 249.8 | 288.2 static function | 0.87x |
| dispatchAccessor | 100M reads of a field whose getter a subclass overrides | 562.3 | 375.5 | 410.3 virtual getter | 0.92x |
| blockCalls | a block with a captured variable, run 100M times by the message it's passed to | 364.2 | 368.3 | 422.0 `std::function`, 280.1 template | 0.87x, 1.31x |
| genericArray | the largest of 1M elements, by a generic `extends array of: T` message, ×50 for int64 and for real64 | 60.9 | 63.2 | 194.9 template | 0.32x |
| errorsRare | 20M messages of which 1% fail, through one that passes the failure on, with `ifFailed` | 26.5 | 26.6 | 246.5 exceptions, 31.0 `std::expected` | 0.11x, 0.86x |
| errorsOften | 2M of which 50% fail | 6.1 | 5.6 | 1102.1 exceptions, 6.6 `std::expected` | 0.01x, 0.85x |
| printInts | `printString` of 20M int64s | 444.5 | 446.8 | 222.8 `to_chars`, 1008.8 `format` | 2.01x, 0.44x |
| printReals | `printString` of 5M real64s with up to three decimals | 317.2 | 322.1 | 191.5 `to_chars`, 356.0 `format` | 1.68x, 0.90x |
| splitJoin | `split:` a 1.4 MB line into 200k fields and `join:` them, ×20 | 89.0 | 90.9 | 80.6 `string_view` loop | 1.13x |
| sortInts | sort 1M int64s | 137.8 | 54.6 | 59.9 `std::sort`, 56.2 the same quicksort | 0.91x, 0.97x |
| sortStrings | sort 200k strings of 10 to 22 bytes | 92.0 | 56.9 | 56.3 `std::sort`, 50.4 the same quicksort | 1.01x, 1.13x |
| tasksSmall | 100k small tasks on a `TaskPool` of 8 threads | 242.9 | 78.9 | 118.6 `std::async`, 191.3 thread pool | 0.67x, 0.41x |
| executorRoundTrip | 100k times: send an `@[runsOn:, async]` message, wait for its answer | 911.7 | 30.0 | 122.2 queue and thread | 0.25x |
| jsonParse | read 20 MB of JSON, tokenize and parse it into a tree, walk the tree | 317.9 | 238.1 | 870.0 `variant` and `unordered_map` | 0.27x |

Peak memory is within a few MB of C++ or below it, and half of it for `jsonParse` (185 MB against 377).

**Where bob is slower, and why.** The costs weren't measured one by one, except where a number says so.
- **`sortStrings`:** bob had no sort of its own then (now `sort` is [built in](#sorting)), so both sort rows are a generic quicksort written in bob, as a `@[mutating]` message on `array of: T`. They were 1.27x and 1.20x `std::sort` before the fixes in [Sorting](#sorting), which also times a port of `std::sort` itself. These two rows are from the run after those fixes, before the built-in `swap:with:`; with it, and P12-63, the quicksort takes 54.2 and 49.1 ms.
- **`dispatchProtocol`:** the class's table for the protocol is found by comparing addresses, one compare for the first protocol a class implements. C++ reads its table pointer from the object.
  - A class with more protocols pays more. Finding the table takes about 15% of the time for the second one, 20% for the fourth and 28% for the eighth. For the fourth it was 48% when the names were compared first.
  - There's no cache for each send: this benchmark wouldn't gain, and a cache would make every protocol send write to memory that threads share.
- **`printInts`, `printReals`** against `to_chars`: that writes into a buffer of the caller's; `printString` answers a string. `std::format`, which also answers a string, is slower than bob.
- **`blockCalls`** against the template: both are inlined, and what's left are the checks for overflow and for dividing by zero.

**Where bob is faster, and whether that's bob:**
- **`executorRoundTrip`, `tasksSmall`** are bob's runtime: a task has no kernel object of its own, and a waiting thread spins for up to 5 µs before it sleeps. The C++ queue waits with `condition_variable`, which puts the thread to sleep.
- **`genericArray`** is the compiler, not the language: the same C++ built with clang-cl 23.1.2, bob's LLVM, takes 53 ms.
- **`jsonParse`** isn't: with clang-cl the C++ takes as long as with MSVC (844 ms). `std::unordered_map` allocates a node for every member, and bob's table doesn't.
- **Errors** are ordinary results in bob, as with `std::expected`. A C++ exception costs about a microsecond each time it's thrown.

**What bob couldn't say directly:** there was no sort (there is now), and there's no way to take part of a string (a `string` from a range of bytes), so the parser collects each string's bytes in an array first.

### What this table led to
Three things the first run showed, all fixed 2026-12-28:
- **Writes that read the same container copied it (P12-52).** `self at: a put: (self at: b)` in a `@[mutating]` message held a reference to the array when the write asked whether the array was shared, so it copied all of it. Fields and captured variables did the same. 2,000 such writes to 200,000 int64s took 494 ms and take 2 µs. `sortInts` and `sortStrings` no longer read into a variable first.
  - Appending to a string field also copied the whole string: 80,000 lines took 7.0 s and take about 1 ms.
- **Loops and protocols (P12-53).** `for x in xs` no longer retains and releases each element, since the loop already keeps the container alive. That is most of the change in `dispatchProtocol` and `dispatchAccessor`. `jsonParse` and `stringCompare` are faster since these fixes too (`stringCompare` 17.1 ms and 1.21x C++, from 23.8 and 1.78x); which one did it wasn't measured.
- **Waits stay in user mode (P12-54).** Each task had a Windows event and each queue a semaphore. Now tasks, pools, executors and locks wait on a 32-bit word, spin briefly and sleep with `WaitOnAddress` ([semantics.md](semantics.md)).

The other rows of the first three tables, run again with this build, are within about 10% of their 2026-12-29 columns, except `dictionary` (73.8 ms, but the C++ side also moved, so the ratio is 0.91x against 0.85x).

## Sorting
2026-12-29 (P12-60). MSVC's `std::sort` ported to bob line by line (`_Sort_unchecked` and what it calls: median of three or nine, partition, insertion sort up to 32 elements, heap sort when the depth limit is reached), as a generic `@[mutating]` message on `array of: T`: then `bench/programs/sortInts.introsort.bob` and `sortStrings.introsort.bob`. Both files went with P33-05: the port is now the core's `sort` (below), which `sortInts.core.bob` and `sortStrings.core.bob` time. Same input and checksum as the other versions. Whole program, in ms: the minimum of 31 runs for `std::sort` and for bob after the fixes, of 11 for the others.

| version | 1M int64s | 200k strings |
|---|---:|---:|
| `std::sort` | 59.3 | 55.9 |
| the port, before the fixes below | 96.4 | 90.0 |
| the port, after them | 69.8 | 69.9 |
| the port, with the built-in `swap:with:` | 70.3 (1.19x) | 57.3 (1.03x) |
| **with a branchless partition (P12-64)** | 28.4 (0.48x) | 43.5 (0.81x) |
| the quicksort in C++ | 55.8 | 46.4 |
| the quicksort in bob (`sortInts.bob`), before | 70 | 63 |
| the quicksort in bob, after them | 53.6 | 55.9 |
| the quicksort in bob, with `swap:with:` | 56.3 (0.95x) | 49.3 (0.88x) |
| **and with P12-63 below** | 54.2 (0.92x) | 49.1 (0.88x) |

Making the array and checking the result, without sorting, is 7.9 ms of the first column and 20.3 of the second.

**Where the difference went.** The port's IR was edited by hand, one thing at a time, before any fix:

| taken out | int64s: saved (ms) | strings: saved (ms) |
|---|---:|---:|
| the check that the array isn't shared, on each `at:put:` | 26 | 5 |
| bounds checks | 4.5 | 3.5, with overflow |
| overflow checks on indexes | nothing measurable | |
| retain and release of strings that are only compared | | 22 |
| retain and release of strings that are moved | | 10 |
| all of them | 31 (65.1 left) | 36 (53.7 left) |

So without its checks the port is as fast as `std::sort` for strings, and 10% behind for int64s. That last part wasn't looked into.

**What was fixed in bobc.** No check was dropped where it can fail:
- **The sharing check** is made inline, and once for as long as nothing can share the array, so a loop that only reads and writes elements checks on its first pass ([semantics.md](semantics.md)). `tests/programs/run/arraySharedWhileWriting.bob` shares an array in the middle of such loops in each way we could think of.
- **LLVM knows that writing an element doesn't change the array's variable or its count**, so it needn't read them again after each write.
- **Strings that are only compared aren't retained**, when nothing changes the place they're read from before the comparison.
- **`swap:with:` is built in (P12-62)** for arrays and fixed arrays. The array holds both elements before and after, so no count changes. That saves 12.6 ms for strings in the port and 6.6 in the quicksort. For int64s, where there was nothing to save, the quicksort got 2.7 ms slower than with a swap written in bob.
- **The array stays in a register (P12-63).** That was why. A write copies the array first if it's shared, and then the variable holds another array. LLVM therefore read the variable again after each exchange, though the copy almost never happens. The variable is now read again only after a copy. That gives back about 2.5 of the 2.7 ms.

**What's left:**
- **Bounds checks** (about 4 ms) stay. Proven ranges (P12-24) cover loop variables with known limits. Here the indexes are moved by comparisons of elements, and a wrong `<` can move them past the end, so the check can fail.
- **Moving a string** other than by an exchange, as insertion sort does, still retains it at its new place and releases it at the old one.

**A partition without branches (P12-64).** On random input a partition's comparisons can't be predicted, and each wrong guess costs more than the comparison. The port now adds the comparison's result, 0 or 1, to an index and exchanges every element (Lomuto's partition), so no jump depends on it. The rest of the port is unchanged: how the pivot is chosen, the insertion sort and the heap sort. `std::sort` has a partition with branches, so this compares two algorithms, not two compilers.

Whole program, minimum of 5 runs, in ms. 1M int64s except the last row, whose objects have a `<` of their own:

| input | quicksort in bob | the port, before | the port, now |
|---|---:|---:|---:|
| random | 56.4 | 71.8 | 29.4 |
| sorted | 17.0 | 18.6 | 17.5 |
| reversed | 17.5 | 20.4 | 26.4 |
| ten different values | 30.0 | 21.0 | 14.4 |
| all equal | 21.6 | 11.4 | 11.2 |
| rising, then falling | 45.4 | 38.5 | 26.4 |
| sorted, but 1% of it random | 28.0 | 29.2 | 24.6 |
| rising from 0 to 999, again and again | 33.9 | 29.7 | 19.2 |
| 200k objects | 34.7 | 52.4 | 32.8 |

- **Reversed input is slower**, 26.4 ms against 20.4. Its comparisons can be predicted, and every element is moved.
- **pdqsort's partition** collects the elements to exchange in blocks. It was tried too: 37.7 ms for random int64s, within 1 ms for strings, better only on reversed input (21.9). It's also three times as long.

**Now in the core (P33-05).** The port, with this partition, is bob's built-in `sort` and `sort:` ([semantics.md](semantics.md#sorting-arrays-p33-05)). It never takes quadratic time, as the quicksort can. Whole program, minimum of 15 runs, in ms (`sortInts.core.bob`, `sortStrings.core.bob`):

| version | 1M int64s | 200k strings |
|---|---:|---:|
| `std::sort` | 61.3 | 59.1 |
| **`items sort`** | 29.6 (0.48x) | 44.4 (0.75x) |
| the quicksort in bob | 56.4 | 50.6 |

- **`items sort: { [a, b] return a < b; }`** takes 33.2 ms for the int64s against 29.4 for `sort`, and 57.4 for the strings against 46.0 (minimum of 21). A string is retained for each call of the block, which might change the array.
- **Large records** were the open question, since this partition moves every element. 300k records sorted by a block, minimum of 11 runs, in ms:

| record size (bytes) | the port's partition with branches | this one |
|---:|---:|---:|
| 8 | 23.0 | 13.0 |
| 24 | 26.3 | 16.6 |
| 64 | 35.1 | 27.9 |
| 128 | 54.8 | 55.1 |
| 256 | 102.3 | 109.9 |

- **Compile time:** reading the second core file adds 0.8 ms to every compile. Each element type that's sorted adds code of its own: `sortInts.core.bob` takes 112 ms at `-O2` and `sortInts.bob`, with its shorter quicksort, 56; at `-O0` 26 and 23.
- **Fixed arrays and slices (P33-06).** The sort now works on a slice, and an array sorts a view of its elements. So it asks only once, at the start, whether the array is shared. Minimum of 21 runs, in ms:

| version | 1M int64s | 200k strings |
|---|---:|---:|
| `items sort`, before | 28.9 | 44.2 |
| `items sort`, now | 27.3 | 41.6 |
| `items sort: { [a, b] return a < b; }`, before | 32.7 | 51.7 |
| the same, now | 27.4 | 50.4 |

Filling and sorting 100,000 int64s ten times takes 20.8 ms in a fixed array and 23.8 in an array, whose filling is slower too. `sortInts.core.bob` compiles in 76.8 ms at `-O2` instead of 94.5, and in 25.1 at `-O0` instead of 23.0.

## Compile time
2026-12-29 (P12-55 to P12-61). `python tools/bench/compileBench.py` generates the programs, compiles them, checks that all three compilers' programs give the same result, and prints every table below. It takes about an hour and a half, an hour of it for the 100,000 lines of [The files of real projects](#the-files-of-real-projects); `--sizes=1000,10000 --runs=2` takes about a quarter of an hour, and `--only=` picks sections.

- bobc 0.1.0 (front end c7fbdbb9c14dacf8; 48428f994fc9feaa for the two tables of modules)
- clang version 23.1.2 (https://github.com/llvm/llvm-project.git 85ac560262434c9ccfc0c183ec22d4138ed647fb)
- Microsoft (R) C/C++ Optimizing Compiler Version 19.51.36263 for x64
- 3 runs and one uncounted, median; seed 20261228
- The same machine as above. C++ flags: `/c /EHsc /permissive- /std:c++latest /MT /DNDEBUG /bigobj`, with `/Od` for -O0 and `/O2` for -O2. No precompiled headers and no C++ modules.
- The generated programs (`tools/bench/generateSources.py`, a fixed seed) are classes with fields and messages that call each other, and use strings and arrays. C++ needs about 1.55 lines for each line of bob, because of its declarations, so compare the totals rather than the times per line.

**In short:**
- **bobc is far ahead on small units**, and at -O0 ahead of clang-cl at every size (0.10x to 0.78x). Against MSVC at -O0 it's ahead up to 10,000 lines (0.95x) and takes twice as long for 100,000 in one unit. bob has no headers to read: the standard library's headers cost clang-cl 0.6 s for every source file, and bob's core costs 1.5 ms. The 30 programs of `bench/` take 0.6 s in all at -O0, against 18.5 for clang-cl and 9.7 for MSVC.
- **Builds of modules are faster than both** when most modules can be compiled at once: 0.20x to 0.52x clang-cl for a clean build of 10,000 and 100,000 lines, and 0.36x to 0.87x MSVC. When each module imports the one before, 94 of them take 0.58x (-O0) and 0.63x (-O2) clang-cl, and 1.00x and 0.87x MSVC.
- **At -O2 a large unit takes as long as with clang-cl.** 97% of bobc's time is LLVM's optimizer and code generator, and clang spends nearly as long there on the same program (57 s against 54 for 100,000 lines).
- **MSVC is 4.4 to 7 times faster than both at -O2** on 10,000 lines and more in one unit. That is LLVM against MSVC's back end.

**Where bobc is slower, and why:**
- **100,000 lines in one unit at -O0: 2.04x MSVC.** 70% of it is LLVM making machine code.
- **After a change to one body at -O2: 1.04x to 1.22x MSVC**, the back end again.
- **The link of 100,000 lines: 227 ms against 53.** bob's program is twice the size of clang's ([Code size](#code-size)).
- **Memory:** 536 MB for 100,000 lines at -O0, 1.9x clang-cl ([below](#memory)).

Times of small module builds vary by up to 20% from one run to the next. The tables are from the build with the changes below, except the two for generics and for `bench/`, which weren't run again and are from before them.

### What made it faster
2026-12-29, after the first run of these tables (P12-56 to P12-61). Before is ae80c9a, measured the same way; its rows for the chain were timed by hand, one build each for 94 modules.

| what | before (ms) | now (ms) |
|---|---:|---:|
| analysis, 10,000 lines | 63.6 | 27.3 |
| analysis, 100,000 lines | 2,377 | 368 |
| code generation, 10,000 lines | 49.0 | 39.4 |
| code generation, 100,000 lines | 968 | 526 |
| compile 100,000 lines, -O0 | 7,226 | 4,682 |
| open 100,000 lines in an editor | 2,682 | 699 |
| clean build, 11 modules, -O2 | 2,486 | 812 |
| clean build, 94 modules, -O2 | 6,235 | 4,299 |
| one body changed, 94 modules, -O0 | 601 | 268 |
| chain of 11 modules, -O2 | 5,500 | 835 |
| chain of 94 modules, -O0 | 18,800 | 3,538 |
| chain of 94 modules, -O2 | 62,200 | 5,982 |

- **Analysis (P12-56).** `checkLongChains` linked every use of a name to every message of that name; it now links them through the name. `declarationsNamed` looks a name up in an index built once. The model's tables, keyed by syntax node, became arrays indexed by the node's number, and nodes are allocated in chunks.
  - 100,000 lines now take 13.5 times as long as 10,000, not the 10 aimed for. From 25,000 lines up the growth is linear; the rest is the cost of a program that no longer fits the processor's cache.
- **Code generation (P12-56).** The superlinear part was a search through all of the program's stack objects for each message. They're now kept by message.
- **Interfaces first (P12-57).** A module's `.bobi` is written as soon as it's analyzed, and `bobc --make` starts its importers then.
- **Only what changed (P12-58).** An importer, the program included, isn't compiled again when the interfaces it reads are the same; the program's object is kept and linked again ([Make mode](building.md#make-mode)).

- **Long chains (P12-61).** 7,736 ms at -O0 after P12-57, now 3,538. Every module read the interfaces of all modules before it, in a new process each time. When only one module can start, `bobc --make` now works out its interface itself and keeps the interfaces it has read ([building.md](building.md) "Make mode"). Messages that come with an import also cost the analysis less.
  - A module's interface still takes longer the more modules come before it, because their declarations are entered again for each: about 45 ms near the 60th, against 15 near the 5th.

### Code size
The program of 100,000 lines in one unit, against clang's from the same classes. Sections in KB, before these changes:

| section | bob -O0 | clang-cl -O0 | MSVC -O0 | bob -O2 | clang-cl -O2 | MSVC -O2 |
|---|---:|---:|---:|---:|---:|---:|
| .text (code) | 6,321 | 3,278 | 2,719 | 5,717 | 4,709 | 2,280 |
| .rdata (constants) | 1,513 | 321 | 290 | 1,508 | 287 | 125 |
| .data | 290 | 3 | 3 | | | |
| .pdata (unwind) | 241 | 245 | 224 | | | |
| .reloc | 199 | 2 | | | | |

- **Code at -O0** was twice clang's. The largest functions were those that make stack objects, which zero, fill and destroy them inline.
  - Fixed (P12-59): checks that can never fail aren't emitted (dividing by a constant), neither is the test whether a stack object was built before outside a loop, and traps sit at the end of their function. The object's code went from 6,309 to 5,363 KB (−15%), and the program from 8,567 to 7,620 KB. At -O2 LLVM did most of this already (5,706 → 5,685).
- **Metadata** is most of `.rdata`: 1,331 KB, of which the messages' names and argument types, for reflection, are 1,040. `--reflect-max=none` leaves it all out.
- **`.data` and `.reloc`** are the class objects: they hold pointers, which Windows has to adjust when it loads the program.
- **Unwind data** is the same size as clang's.

### IR for each line
2026-12-30 (CS-01). `python tools/bench/irBench.py` counts the LLVM instructions each compiler makes at -O0 for the generated classes, by what they're there for, in about 3 seconds. These tables are for 10,048 lines of bob; the numbers for each line are the same for 100,000. `--show=rename` prints a message of one class with the kind of every instruction. The totals are the ones LLVM counts itself (`opt -passes='print<func-properties>'`).

**bob has 1.79x clang's instructions: 8.85 for each line of bob, against 4.94.** In machine code it's 1.56x (`.text` of the object for 100,000 lines: 5,363 KB against 3,445), because many of bob's extra instructions become little or no code.

| instructions for | bob | clang | bob, each bob line | clang, each bob line | of the difference |
|---|---:|---:|---:|---:|---:|
| variables and parameters | 20,381 | 17,233 | 2.03 | 1.72 | +8% |
| fields, elements, strings | 10,169 | 6,658 | 1.01 | 0.66 | +9% |
| calls and returns | 4,082 | 5,746 | 0.41 | 0.57 | -4% |
| arithmetic and comparisons | 7,059 | 5,389 | 0.70 | 0.54 | +4% |
| branches and phis | 3,144 | 3,512 | 0.31 | 0.35 | -1% |
| overflow checks | 8,361 | 0 | 0.83 | 0.00 | +21% |
| traps | 6,316 | 0 | 0.63 | 0.00 | +16% |
| bounds checks | 740 | 0 | 0.07 | 0.00 | +2% |
| other checks | 1 | 0 | 0.00 | 0.00 | +0% |
| array lengths: nil test and load | 4,440 | 0 | 0.44 | 0.00 | +11% |
| stack objects: making and destroying | 12,166 | 2,954 | 1.21 | 0.29 | +23% |
| retain and release | 4,810 | 0 | 0.48 | 0.00 | +12% |
| `new`, `copy`, fields, destroying | 7,215 | 4,070 | 0.72 | 0.41 | +8% |
| cleaning up after an exception | 0 | 2,214 | 0.00 | 0.22 | -6% |
| library templates | 0 | 1,895 | 0.00 | 0.19 | -5% |
| **all** | 88,884 | 49,671 | 8.85 | 4.94 | 100% |

- An overflow check is the two `extractvalue` and the branch after the operation; the operation itself is arithmetic. "Traps" are the blocks the checks branch to.
- clang calls a library function where bob has the code in place: a vector's `size()` and `[]`, against an array's length and element. The library's templates are there once for each type, so they weigh less in a larger program: 28% of clang's instructions at 1,000 lines, 4% at 10,000 and 0.4% at 100,000.
- Cleaning up after an exception is 4% of clang's IR. bob has none.

| function | bob | clang | bob, each | clang, each | bob / clang |
|---|---:|---:|---:|---:|---:|
| `run…`, which makes the objects | 20,699 | 7,423 | 2070 | 742 | 2.79x |
| largest | 13,135 | 6,105 | 71 | 33 | 2.15x |
| rename | 9,250 | 2,590 | 50 | 14 | 3.57x |
| add | 9,620 | 5,550 | 52 | 30 | 1.73x |
| `new`, `copy`, fields, destroying | 7,215 | 4,070 | 39 | 22 | 1.77x |
| sum | 8,880 | 6,105 | 48 | 33 | 1.45x |
| fill | 7,010 | 4,995 | 38 | 27 | 1.40x |
| combine | 9,568 | 8,096 | 52 | 44 | 1.18x |
| grow | 3,330 | 2,775 | 18 | 15 | 1.20x |
| main | 177 | 67 | 88 | 34 | 2.64x |
| library templates | 0 | 1,895 | 0 | 1895 | 0.00x |

**How much of it can go: about a quarter of bob's instructions, which would leave 1.32x.** Counted in the same IR, for CS-04. It's an upper limit: each is a pattern in this program, and no saving has been built.

| bob's instructions that could go | instructions | of bob's |
|---|---:|---:|
| one trap block for each reason in a function | 4,074 | 4.6% |
| no flag for an object that is always built | 3,871 | 4.4% |
| the runtime tells small strings apart | 3,700 | 4.2% |
| array lengths without the nil test | 2,960 | 3.3% |
| `self` loaded once | 2,773 | 3.1% |
| no second destroy at the function's end | 2,212 | 2.5% |
| an object's header as one constant | 1,106 | 1.2% |
| no pointer variable beside a stack object | 1,106 | 1.2% |
| no retain that the same block releases | 740 | 0.8% |
| fields and `init` in one call | 553 | 0.6% |
| **all** | 23,095 | 26.0% |

- **Stack objects** are the largest group, 10% in four rows. A stack object is destroyed at the end of its scope, and the function's end then tests its flag and destroys it again. Neither the test nor the flag is needed when nothing leaves the function early and the object isn't made in a loop.
- **One trap block for each reason** loses the line of the trap: with `-g` the debugger finds it from the block's address. So it's either for builds without `-g` only, or not done.
- **Array lengths** need the test because an empty array is nil. Without it, every empty array would have to point at a shared empty one.
- **What stays** is the checks themselves (9,102 instructions, 10%), one trap block for each reason, and making the objects.

| constants and tables (KB) | bob | clang |
|---|---:|---:|
| reflection: messages, fields, argument lists | 82.3 | 0.0 |
| class objects | 27.5 | 0.0 |
| message tables | 23.1 | 0.0 |
| selectors | 0.1 | 0.0 |
| C++ run-time type information and vtables | 0.0 | 0.4 |
| strings of the program and names for reflection | 23.5 | 0.9 |
| other | 0.0 | 0.2 |
| **all** | 156.5 | 1.4 |

The reflection tables are data, not instructions: 53% of bob's constants, and all of them can be left out with `--reflect-max=none`.

### Memory
Peak for 100,000 lines at -O0, by stopping after each step:

| up to | before (MB) | now (MB) |
|---|---:|---:|
| analysis | 128 | 123 |
| LLVM IR (and its text) | 438 | 399 |
| the object | 580 | 536 |

Most of it is LLVM's: the whole unit's IR is in memory at once, then the object is built next to it. clang-cl works the same way but has about half the code at -O0 (281 MB). Splitting the program into modules avoids it, since each is a process of its own.

### One unit, compile only (ms)

| lines (bob / C++) | level | bobc | clang-cl | MSVC | bob / clang-cl | bob / MSVC | bobc per 1k lines | clang-cl per 1k lines | MSVC per 1k lines | bobc peak MB | clang-cl peak MB | MSVC peak MB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1,030 / 1,601 | -O0 | 65.1 | 671 | 333 | 0.10x | 0.20x | 63.2 | 418.9 | 208.1 | 31 | 80 | 73 |
| 1,030 / 1,601 | -O2 | 585 | 1,175 | 556 | 0.50x | 1.05x | 567.9 | 733.8 | 347.5 | 48 | 80 | 77 |
| 10,048 / 15,608 | -O0 | 445 | 1,139 | 467 | 0.39x | 0.95x | 44.2 | 73.0 | 29.9 | 79 | 96 | 80 |
| 10,048 / 15,608 | -O2 | 5,622 | 5,908 | 1,271 | 0.95x | 4.42x | 559.5 | 378.5 | 81.4 | 107 | 115 | 222 |
| 100,564 / 156,217 | -O0 | 4,682 | 6,020 | 2,295 | 0.78x | 2.04x | 46.6 | 38.5 | 14.7 | 536 | 281 | 193 |
| 100,564 / 156,217 | -O2 | 58,405 | 55,107 | 8,357 | 1.06x | 6.99x | 580.8 | 352.8 | 53.5 | 675 | 507 | 333 |

### The link (ms)

| bob lines | level | bobc (lld-link) | clang-cl (lld-link) | MSVC (link) | bob KB | clang-cl KB | MSVC KB |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1,030 | -O0 | 22.1 | 41.9 | 42.1 | 116 | 162 | 162 |
| 1,030 | -O2 | 24.7 | 39.7 | 42.9 | 116 | 165 | 148 |
| 10,048 | -O0 | 38.6 | 40.7 | 45.9 | 794 | 496 | 441 |
| 10,048 | -O2 | 49.0 | 44.2 | 47.1 | 814 | 613 | 363 |
| 100,564 | -O0 | 226.8 | 52.5 | 85.9 | 7,620 | 3,853 | 3,240 |
| 100,564 | -O2 | 361.6 | 59.5 | 99.9 | 7,806 | 5,118 | 2,453 |

### Where bobc's time goes, link included (ms)

| phase | 1,000 -O0 | 1,000 -O2 | 10,000 -O0 | 10,000 -O2 | 100,000 -O0 | 100,000 -O2 |
|---|---:|---:|---:|---:|---:|---:|
| parsing | 1.9 | 2.3 | 12.3 | 12.9 | 113.5 | 112.9 |
| the core | 1.5 | 1.7 | 1.1 | 1.2 | 1.2 | 1.3 |
| analysis | 3.2 | 3.6 | 27.3 | 27.0 | 368.0 | 376.2 |
| compile-time code | 0.3 | 0.3 | 0.3 | 0.4 | 0.3 | 0.4 |
| code generation | 5.7 | 5.5 | 39.4 | 42.1 | 526.4 | 530.8 |
| checking the IR | 1.2 | 1.4 | 11.7 | 14.5 | 178.8 | 180.4 |
| LLVM optimization | 0.0 | 260.3 | 0.0 | 2587.6 | 0.0 | 27300.2 |
| machine code | 36.9 | 304.4 | 321.8 | 2906.2 | 3270.3 | 29385.4 |
| writing the object | 0.4 | 0.7 | 0.8 | 1.2 | 3.3 | 3.4 |
| link | 22.1 | 24.7 | 38.6 | 49.0 | 226.8 | 361.6 |
| process start and end | 11.8 | 13.8 | 11.6 | 14.4 | 14.3 | 16.3 |
| total | 84.6 | 617.4 | 465.2 | 5651.4 | 4703.5 | 58268.8 |

Since CS-02 (2026-12-29) an ordinary release `bobc` skips "checking the IR", so that row is 0 unless `--verify-ir` is given: 181 ms less for 100,000 lines at -O0, 3.9% of about 4.7 s. The object files are the same byte for byte.

### Where clang-cl's time goes, without a link (`-ftime-trace`, ms)

| phase | 1,000 -O0 | 1,000 -O2 | 10,000 -O0 | 10,000 -O2 | 100,000 -O0 | 100,000 -O2 |
|---|---:|---:|---:|---:|---:|---:|
| standard headers | 588.3 | 587.5 | 588.4 | 584.3 | 597.2 | 596.4 |
| the rest of the front end, with IR generation | 60.1 | 62.1 | 338.2 | 347.3 | 3103.1 | 3186.5 |
| LLVM optimization | 0.6 | 293.7 | 6.1 | 2668.7 | 86.8 | 28561.9 |
| machine code | 38.1 | 264.2 | 266.0 | 2538.5 | 2613.6 | 25678.1 |
| process start and end, the trace | 24.4 | 27.8 | 28.2 | 37.7 | 58.9 | 144.7 |
| total | 710.1 | 1235.6 | 1225.5 | 6173.7 | 6447.5 | 58167.6 |

### Modules, link included, 24 at once (ms, and units compiled)

| lines, units | level | build | bobc | clang-cl | MSVC | bob / clang-cl | bob / MSVC |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1,000 in 2 | -O0 | everything | 114 (2) | 749 (2) | 397 (2) | 0.15x | 0.29x |
| 1,000 in 2 | -O0 | one body changed | 105 (1) | 720 (1) | 391 (1) | 0.15x | 0.27x |
| 1,000 in 2 | -O0 | one interface changed | 116 (2) | 744 (2) | 395 (2) | 0.16x | 0.29x |
| 1,000 in 2 | -O2 | everything | 651 (2) | 1,244 (2) | 628 (2) | 0.52x | 1.04x |
| 1,000 in 2 | -O2 | one body changed | 639 (1) | 1,226 (1) | 616 (1) | 0.52x | 1.04x |
| 1,000 in 2 | -O2 | one interface changed | 657 (2) | 1,241 (2) | 627 (2) | 0.53x | 1.05x |
| 10,000 in 11 | -O0 | everything | 226 (11) | 956 (11) | 512 (11) | 0.24x | 0.44x |
| 10,000 in 11 | -O0 | one body changed | 130 (1) | 730 (1) | 399 (1) | 0.18x | 0.32x |
| 10,000 in 11 | -O0 | one interface changed | 231 (11) | 956 (11) | 508 (11) | 0.24x | 0.45x |
| 10,000 in 11 | -O2 | everything | 812 (11) | 1,557 (11) | 938 (11) | 0.52x | 0.87x |
| 10,000 in 11 | -O2 | one body changed | 702 (1) | 1,254 (1) | 628 (1) | 0.56x | 1.12x |
| 10,000 in 11 | -O2 | one interface changed | 832 (11) | 1,554 (11) | 961 (11) | 0.54x | 0.87x |
| 100,000 in 94 | -O0 | everything | 1,124 (94) | 5,512 (94) | 3,097 (94) | 0.20x | 0.36x |
| 100,000 in 94 | -O0 | one body changed | 268 (1) | 758 (1) | 450 (1) | 0.35x | 0.60x |
| 100,000 in 94 | -O0 | one interface changed | 1,137 (94) | 5,527 (94) | 3,107 (94) | 0.21x | 0.37x |
| 100,000 in 94 | -O2 | everything | 4,299 (94) | 8,827 (94) | 6,300 (94) | 0.49x | 0.68x |
| 100,000 in 94 | -O2 | one body changed | 843 (1) | 1,290 (1) | 693 (1) | 0.65x | 1.22x |
| 100,000 in 94 | -O2 | one interface changed | 4,327 (94) | 8,832 (94) | 6,316 (94) | 0.49x | 0.69x |

### Modules that each import the one before, everything built (ms)

| lines, units | level | bobc | clang-cl | MSVC | bob / clang-cl | bob / MSVC |
|---|---:|---:|---:|---:|---:|---:|
| 1,000 in 2 | -O0 | 116 | 735 | 402 | 0.16x | 0.29x |
| 1,000 in 2 | -O2 | 653 | 1,247 | 622 | 0.52x | 1.05x |
| 10,000 in 11 | -O0 | 261 | 961 | 528 | 0.27x | 0.49x |
| 10,000 in 11 | -O2 | 835 | 1,548 | 955 | 0.54x | 0.88x |
| 100,000 in 94 | -O0 | 3,538 | 6,138 | 3,532 | 0.58x | 1.00x |
| 100,000 in 94 | -O2 | 5,982 | 9,558 | 6,846 | 0.63x | 0.87x |

### The files of real projects
2027-01-02 (CS-03). The tables above are kind to both sides in different ways: their C++ has 20 classes in each source file and includes three headers. `compileBench.py --only=files` compiles one program in the files that real projects have:

- **bob, 20 classes a module**, and **a module for each class**.
- **C++, 20 classes a file**, and **a file for each class**, with a header of its own. Each source includes only what it uses; one in four classes calls Windows, so it includes `<windows.h>`.
- **The same, a common header:** every source includes `common.h` first, with `<algorithm>`, `<functional>`, `<memory>`, `<string>`, `<unordered_map>`, `<vector>` and `<windows.h>` (`WIN32_LEAN_AND_MEAN`).
- **The same, precompiled:** that header is compiled once, as large Windows projects do.

Each class has one more message than above, of four kinds: a generic queue of the class's own record, a sort with a block, a hash table, or a generic message that takes a block and two calls to Windows. C++ uses templates, `std::sort`, `std::unordered_map` and `std::function`. All the programs give the same result.

- bobc 0.1.0 (front end 9abecd71208706fb), clang version 23.1.2, MSVC 19.52.37029. 3 runs and one uncounted, median.
- **Another machine than above:** an AMD Ryzen AI Max+ 395, 32 threads, 64 GB. Don't compare these times with the other tables'.

**In short:**
- **Building everything, bob is ahead in every layout that matches.** With a unit for each class, 100,000 lines at -O0 take bob 15.0 s, against 97.8 (clang-cl) and 74.0 (MSVC) with the common header, and 24.0 and 25.4 with it precompiled. With 20 classes in each they take 1.4 s, against 8.7 and 5.5.
- **Precompiled headers are worth three to four times** on C++'s full builds. Without them most of the time is headers.
- **After one changed body, precompiled C++ is about level with bob, or ahead.** At 10,000 lines and -O0: 217 and 262 ms, against 182 and 237. At 100,000 clang-cl takes 528 ms, against 382 with 20 classes a module and 907 with a module for each class. At -O2 a module of 20 classes takes longer than one class: 1,225 ms against 419.
- **After one changed interface, a module for each class is slow: 9.3 s for 100,000 lines**, against 2.1 and 3.0 for precompiled C++. bob compiles 616 modules again, and C++ 118 files. A module is out of date when any interface it reaches has changed, also through other imports; in C++ a forward declaration is enough for most of those. CS-07 is to change that ([design.md](design.md) §11.5b).

**1,000 lines**, link included, 32 at once (ms, and units compiled):

| layout | lines | everything -O0 | one body -O0 | one interface -O0 | everything -O2 | one body -O2 | one interface -O2 |
|---|---:|---:|---:|---:|---:|---:|---:|
| bob, 20 classes a module: bobc | 933 | 198 (3) | 179 (1) | 191 (2) | 809 (3) | 781 (1) | 809 (2) |
| bob, a module for each class: bobc | 1,053 | 293 (17) | 136 (1) | 166 (3) | 328 (17) | 179 (1) | 198 (3) |
| C++, 20 classes a file: clang-cl | 1,469 | 1,259 (2) | 1,178 (1) | 1,133 (1) | 1,742 (2) | 1,754 (1) | 1,757 (1) |
| C++, 20 classes a file: MSVC | 1,469 | 887 (2) | 876 (1) | 878 (1) | 1,179 (2) | 1,176 (1) | 1,178 (1) |
| C++, a file for each class: clang-cl | 1,637 | 1,246 (16) | 642 (1) | 644 (2) | 1,287 (16) | 676 (1) | 702 (2) |
| C++, a file for each class: MSVC | 1,637 | 932 (16) | 513 (1) | 525 (2) | 1,040 (16) | 548 (1) | 582 (2) |
| the same, a common header: clang-cl | 1,665 | 1,533 (16) | 897 (1) | 898 (2) | 1,552 (16) | 911 (1) | 927 (2) |
| the same, a common header: MSVC | 1,665 | 1,172 (16) | 712 (1) | 731 (2) | 1,338 (16) | 714 (1) | 813 (2) |
| the same, precompiled: clang-cl | 1,665 | 1,514 (17) | 181 (1) | 187 (2) | 1,464 (17) | 250 (1) | 249 (2) |
| the same, precompiled: MSVC | 1,665 | 1,002 (17) | 169 (1) | 172 (2) | 1,162 (17) | 228 (1) | 299 (2) |

**10,000 lines:**

| layout | lines | everything -O0 | one body -O0 | one interface -O0 | everything -O2 | one body -O2 | one interface -O2 |
|---|---:|---:|---:|---:|---:|---:|---:|
| bob, 20 classes a module: bobc | 9,319 | 415 (10) | 237 (1) | 400 (9) | 1,252 (10) | 1,059 (1) | 1,266 (9) |
| bob, a module for each class: bobc | 10,699 | 1,962 (155) | 182 (1) | 701 (42) | 2,301 (155) | 213 (1) | 843 (42) |
| C++, 20 classes a file: clang-cl | 14,923 | 1,576 (9) | 1,163 (1) | 1,559 (8) | 2,626 (9) | 2,155 (1) | 2,724 (8) |
| C++, 20 classes a file: MSVC | 14,923 | 1,191 (9) | 918 (1) | 1,167 (8) | 2,367 (9) | 1,382 (1) | 2,400 (8) |
| C++, a file for each class: clang-cl | 16,790 | 8,294 (154) | 763 (1) | 1,326 (17) | 8,945 (154) | 786 (1) | 1,407 (17) |
| C++, a file for each class: MSVC | 16,790 | 6,324 (154) | 660 (1) | 1,087 (17) | 7,672 (154) | 727 (1) | 1,271 (17) |
| the same, a common header: clang-cl | 16,956 | 10,364 (154) | 894 (1) | 1,648 (17) | 11,150 (154) | 927 (1) | 1,827 (17) |
| the same, a common header: MSVC | 16,956 | 8,576 (154) | 773 (1) | 1,340 (17) | 9,733 (154) | 824 (1) | 1,643 (17) |
| the same, precompiled: clang-cl | 16,956 | 3,939 (155) | 217 (1) | 429 (17) | 4,947 (155) | 256 (1) | 678 (17) |
| the same, precompiled: MSVC | 16,956 | 3,576 (155) | 262 (1) | 514 (17) | 4,967 (155) | 323 (1) | 796 (17) |

**100,000 lines:**

| layout | lines | everything -O0 | one body -O0 | one interface -O0 | everything -O2 | one body -O2 | one interface -O2 |
|---|---:|---:|---:|---:|---:|---:|---:|
| bob, 20 classes a module: bobc | 92,767 | 1,414 (75) | 382 (1) | 1,420 (74) | 5,242 (75) | 1,225 (1) | 5,340 (74) |
| bob, a module for each class: bobc | 106,882 | 14,952 (1524) | 907 (1) | 9,317 (616) | 18,828 (1524) | 908 (1) | 8,944 (616) |
| C++, 20 classes a file: clang-cl | 148,981 | 8,720 (74) | 1,385 (1) | 7,177 (73) | 12,717 (74) | 2,215 (1) | 11,759 (73) |
| C++, 20 classes a file: MSVC | 148,981 | 5,522 (74) | 1,403 (1) | 5,628 (73) | 14,577 (74) | 1,676 (1) | 14,024 (73) |
| C++, a file for each class: clang-cl | 167,806 | 71,364 (1523) | 1,067 (1) | 5,939 (118) | 83,072 (1523) | 957 (1) | 6,764 (118) |
| C++, a file for each class: MSVC | 167,806 | 54,489 (1523) | 1,647 (1) | 5,342 (118) | 69,066 (1523) | 1,548 (1) | 6,541 (118) |
| the same, a common header: clang-cl | 169,341 | 97,768 (1523) | 1,195 (1) | 8,054 (118) | 110,784 (1523) | 1,104 (1) | 9,067 (118) |
| the same, a common header: MSVC | 169,341 | 74,015 (1523) | 1,765 (1) | 7,057 (118) | 91,589 (1523) | 1,631 (1) | 8,498 (118) |
| the same, precompiled: clang-cl | 169,341 | 23,952 (1524) | 528 (1) | 2,098 (118) | 42,841 (1524) | 419 (1) | 3,776 (118) |
| the same, precompiled: MSVC | 169,341 | 25,431 (1524) | 1,254 (1) | 2,953 (118) | 42,781 (1524) | 1,070 (1) | 4,395 (118) |

- The lines are those of each layout's own files, so C++'s have its declarations twice and its includes.
- Times at 10,000 lines varied by up to 25% between three measurements, more than the others; the table is the last one.
- On this machine `bobc.exe` runs slower from the build folder, where these times are from, than a copy of it elsewhere: 2.0 s against 1.3 for the 155 modules. Why isn't known.
- The first measurement of 100,000 lines found that `bobc` couldn't link 1,524 modules: P33-17.

### A generic container with 50 element types, compile only (ms; 594 lines of bob, 703 of C++)

| level | bobc | clang-cl | MSVC | bob / clang-cl | bob / MSVC | bobc peak MB | clang-cl peak MB | MSVC peak MB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| -O0 | 191 | 1,637 | 857 | 0.12x | 0.22x | 42 | 161 | 122 |
| -O2 | 1,049 | 2,597 | 1,191 | 0.40x | 0.88x | 62 | 163 | 123 |

### The programs of bench/, compile only (ms)

| bob / C++ | bobc -O0 | clang-cl -O0 | MSVC -O0 | bobc -O2 | clang-cl -O2 | MSVC -O2 |
|---|---:|---:|---:|---:|---:|---:|
| arrayIndex / arrayIndex.vector | 17.6 | 542 | 240 | 28.7 | 568 | 264 |
| arrayPush / arrayPush.vector | 17.1 | 552 | 239 | 27.1 | 579 | 263 |
| blockCalls / blockCalls.function | 20.0 | 619 | 282 | 27.6 | 612 | 290 |
| dictionary / dictionary.map | 19.5 | 682 | 357 | 33.8 | 738 | 452 |
| dispatchAccessor / dispatchAccessor.virtualGetter | 19.0 | 607 | 288 | 34.0 | 653 | 324 |
| dispatchClassSide / dispatchClassSide.staticFunction | 18.3 | 22.3 | 33.8 | 24.0 | 28.9 | 36.6 |
| dispatchProtocol / dispatchProtocol.virtual | 20.1 | 622 | 296 | 36.8 | 668 | 335 |
| empty / empty | 16.5 | 18.5 | 32.5 | 19.0 | 21.0 | 33.5 |
| errorsOften / errorsOften.exceptions | 19.1 | 25.6 | 34.8 | 27.8 | 30.2 | 38.8 |
| errorsRare / errorsRare.exceptions | 18.7 | 24.9 | 35.0 | 28.2 | 30.1 | 40.3 |
| executorRoundTrip / executorRoundTrip.queueThread | 19.9 | 1,088 | 687 | 27.9 | 1,134 | 750 |
| fileIo / fileIo.fstream | 20.9 | 820 | 442 | 41.6 | 981 | 569 |
| genericArray / genericArray.template | 19.7 | 575 | 252 | 41.1 | 600 | 279 |
| hashtable / hashtable.map | 17.3 | 555 | 254 | 33.1 | 605 | 295 |
| jsonParse / jsonParse.variant | 34.3 | 1,097 | 695 | 72.9 | 1,412 | 917 |
| nbody / nbody.scalar | 43.4 | 522 | 200 | 63.1 | 540 | 220 |
| nbody.simd / nbody.scalar | 47.6 | 497 | 194 | 78.4 | 527 | 214 |
| objectsLarge / objectsLarge.uniquePtr | 19.4 | 602 | 279 | 30.0 | 635 | 309 |
| objectsSmall / objectsSmall.sharedPtr | 19.1 | 601 | 277 | 29.5 | 629 | 307 |
| objectsThreads / objectsThreads.sharedPtr | 19.6 | 649 | 323 | 36.7 | 708 | 380 |
| printInts / printInts.format | 18.2 | 1,111 | 628 | 26.5 | 1,897 | 853 |
| printReals / printReals.format | 18.7 | 1,111 | 626 | 29.1 | 1,894 | 860 |
| sortInts / sortInts.quicksort | 20.7 | 697 | 384 | 46.4 | 730 | 401 |
| sortStrings / sortStrings.quicksort | 25.2 | 714 | 394 | 60.5 | 789 | 515 |
| splitJoin / splitJoin.stringView | 18.7 | 624 | 315 | 32.0 | 685 | 380 |
| stringAppend / stringAppend | 17.8 | 578 | 284 | 31.0 | 610 | 319 |
| stringBytes / stringBytes | 18.0 | 616 | 311 | 29.8 | 691 | 376 |
| stringCompare / stringCompare | 18.5 | 615 | 311 | 31.9 | 667 | 369 |
| stringConcat / stringConcat | 17.8 | 582 | 289 | 25.6 | 613 | 331 |
| tasksSmall / tasksSmall.async | 18.8 | 1,080 | 676 | 31.7 | 1,284 | 788 |
| **all** | 640 | 18,451 | 9,660 | 1,086 | 21,560 | 11,508 |

### In an editor: from a file's text to its problems (ms)

| lines (bob / C++) | opened: bob::tooling | opened: libclang | bob / libclang | after an edit: bob::tooling | after an edit: libclang | bob / libclang | bob peak MB | libclang peak MB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 1,030 / 1,601 | 8.9 | 563 | 0.02x | 6.4 | 75.3 | 0.09x | 16 | 151 |
| 10,048 / 15,608 | 56.5 | 714 | 0.08x | 58.0 | 246 | 0.24x | 45 | 159 |
| 100,564 / 156,217 | 699 | 2,294 | 0.30x | 733 | 1,974 | 0.37x | 325 | 250 |

## What moved since November
bobc f8c2dfb (LLVM 23.1.2), MSVC 19.51.36263, AMD Ryzen 9 7900X, Windows 11. To tell a change in bob from a change in the machine, five versions of bob were built from git with that compiler and LLVM, and timed in alternating rounds with the C++ programs: b48c840 (the first table), a7616d1 (the new heap and 16-byte strings), aa7022b (giving memory back), 00464fb (P12-24) and today's.

- **Nothing after 29 November changed a time.** Between 00464fb and today every row's median is within 7%, and the few larger differences in the minimum are under 1 ms. That covers phases 12 to 30, generics and the core.
- **Rows that moved by more than 10%** all moved on 28 and 29 November, or with the machine (medians of 7 runs, in ms):

  | benchmark | first table → 2026-12-29 | b48c840 | a7616d1 | aa7022b | today | why |
  |---|---|---:|---:|---:|---:|---|
  | dictionary | −20% | 76.6 | 59.6 | 62.6 | 64.5 | 16-byte strings: the keys are inline |
  | stringBytes | −36% | 22.3 | 14.8 | 14.4 | 14.6 | came with 16-byte strings |
  | stringConcat | −49% | 92.3 | 46.7 | 47.3 | 48.2 | 16-byte strings: neither string allocates |
  | hashtable | +15% | 289.8 | 325.5 | 331.2 | 329.8 | slower key hashing, below |
  | objectsSmall | +13% | — | 123.9 | 138.2 | 142.2 | giving memory back (P11-13): pages are faulted in again |
  | objectsLarge | +21% | — | 32.5 | 39.1 | 38.8 | the same |
  | objectsThreads | +31% | — | 58.3 | 74.4 | 74.0 | the same |
  | empty, stringAppend | +26%, +18% (0.6 ms each) | 4.2, — | 4.4, — | 4.0, — | 4.2, — | the machine: the same C++ binaries moved +23% and +18% |

- **`hashtable`: a few instructions, now fixed (P12-50).** Inserts cost the same as before; each lookup cost about 8 ns more. The table is 76 MB, far more than the cache, so a loop of lookups is fast only because the processor overlaps their cache misses. Every extra instruction between two misses lets it overlap fewer.
  - `elementHash` handled every kind of key in one function. When strings became 16 bytes, the path for integers got a few more instructions (a register saved and loaded again).
  - 4- and 8-byte keys now take a short path of their own at its start, with the same hash values. With 20 lookup passes: 894 ms for b48c840, 1033 before the fix, 884 after. The 2026-12-29 column is from before the fix; after it, `hashtable` takes 274.8 ms (0.59x `unordered_map`).
- **`fileIo` peaks at 68 MB, not 131.** The time is the same. A loop's variables are now released at the end of each pass (phase 18), so two 64 MB arrays are no longer alive at once.

## The object heap
How a heap object is laid out and allocated (`platform/common/pageHeap.cpp`, `core/objects.cpp`; rewritten 2026-11-29):
- **Every object has a 16-byte header:** class pointer, 32-bit reference count, 32-bit flags (immortal, weak count, destroyed). This is the price of type-checked dispatch, reflection, weak references and the leak report, and it stays. Unlike C and C++, the runtime always knows what a block holds.
- **Small and medium blocks (up to 256 KB) have no block header of their own.**
  - **Size classes** are 16-byte steps up to 128 bytes, then four per power of two (160, 192, 224, 256, 320 …) up to 256 KB, 52 classes in all. A block wastes under a fifth of itself (the jemalloc/mimalloc scheme).
  - **Chunks:** each class carves its blocks from chunks made of whole 64 KB slots (256 KB on macOS, whose pages are 16 KB; one slot, or enough for four blocks). Chunks are cut from 64 KB-aligned regions of 1 MB, growing to 16 MB as the program does.
  - **The slot map:** one byte per 64 KB slot (per 4 GB window of addresses, a 64 KB table) says which class a slot's blocks belong to. Freeing a block, or asking its size, looks its class up there; no header is read.
  - **Fast paths:** a class hands out freed blocks first (a free list), then fresh ones from its current chunk (a bump pointer, so untouched memory stays untouched).
- **Large blocks (over 256 KB)** are page runs of their own with a 16-byte header, straight from the page source. They grow in place where it can (`HeapReAlloc`).
- **Every block is zeroed before it's handed out**, a deliberate safety measure: a new object never sees an old one's data. Reused blocks are cleared; fresh ones are already zero from the page source.
- **A block's size** (`platformBlockSize`) is what it can hold, its class size. A string's append uses that spare room, and the leak report counts the same size on allocate and free.
- **Objects that don't escape go on the stack.** Escape analysis puts them there up to 4 KB (any size with `@[stack]`), so they're never heap-allocated at all. C++ only does that when the programmer writes a local.
- **A heap per thread** (mimalloc's model). Each thread allocates from its own free lists and chunks, and frees its own blocks onto them, with no lock and no atomic.
  - **Frees from other threads:** the slot map entry names the owning heap as well as the class, so a block freed by another thread goes onto the owner's remote list for that class, in one lock-free push. The owner takes the whole list when its own runs out.
  - **Ended threads:** a thread that ends hands its heap to the next thread that starts, so heaps never outnumber the threads running at once. Blocks still in use elsewhere stay valid.
  - **Shared state:** regions, the slot map and the heap registry sit behind one lock, taken at most once per 64 KB chunk.
- **Bookkeeping:** the leak report's object and byte counts are plain per-thread numbers in the thread's state, summed when the report runs. Reference counts are atomic.

Why the numbers look like this:
- **Small objects:** a one-field `Node` is 16 (object header) + 8 = 24 bytes, so it takes a 32-byte slot. With the old heap's 16-byte block header and power-of-two classes it took 64. The remaining gap to `unique_ptr` (26.5 MB) is the object header: C++'s `new Node` is an 8-byte request in a 16-byte slot. `shared_ptr`, which also counts references, uses more than bob.
- **Large objects:** a 5 KB object is now a 5,120-byte block in a medium class, recycled through its free list. It used to be two whole pages and a `HeapAlloc`/`HeapFree` each time.

**Giving memory back** (2026-11-29, P11-13). This matters for long-running programs (servers, GUI apps) whose memory peaks and then falls: without it, their working set would stay at the peak.
- **What others do:**
  - **Windows heap (MSVC `new`/`malloc`):** frees big blocks (about 512 KB and up, which it gets from `VirtualAlloc` directly) at once, and decommits free pages within its segments past a threshold.
  - **glibc:** returns blocks over 128 KB (its `mmap` threshold) at once, and trims the top of the heap, with a trim threshold that rises when freed memory is needed again.
  - **mimalloc and jemalloc:** purge the pages of empty spans after a short delay (decay), so a burst doesn't pay for freeing and refaulting.
- **What bob does:**
  - **Per-chunk bookkeeping:** each chunk keeps its own free list, its remote list and a count of live blocks.
  - **Empty chunks:** a chunk whose last block is freed leaves its heap for a shared pool, where any size class or thread can reuse it.
  - **The pool limit:** up to `poolKeep` bytes of pooled chunks stay committed. Past that, a chunk's pages, all but the first (which holds its header), are decommitted: the memory goes back to Windows, the addresses stay, and the pages come back zeroed when the chunk is reused.
  - **An adaptive limit**, like glibc's: `poolKeep` starts at 4 MB and grows by every chunk that has to be recommitted (up to 256 MB). A program that frees and moves on gives its memory back. One whose memory falls and rises in cycles pays the page faults once, then keeps what it keeps reusing.
  - **Large blocks** (over 256 KB) go back to the OS as soon as they're freed.
  - **Ending threads:** a thread that ends collects what other threads freed into its heap, and pools its empty chunks.
- **The page source is now `VirtualAlloc`** (it was the process heap), so pages can be decommitted. Each run reserves twice its size uncommitted, so a large block (an array's or a table's buffer) usually grows in place with no copy, as it did with `HeapReAlloc`. That made `arrayPush` faster: 120 → 102 ms, against 99 ms for C++.
- **Measured** by `Memory.FreedChunksGoBackToTheOS` (`tests/memoryTests.cpp`). `returnMemory.bob` peaks at 93 MB committed; after its frees, 15 MB stays committed (the pool, the chunks' header pages and the program's own), and the working set falls from 82 MB to 12 MB. With the previous heap, 81 MB stayed committed.
- **The cost** is in programs that free everything and allocate it all again at once. The first cycle refaults its pages:

  | benchmark | before | now | C++ `unique_ptr` |
  |---|---:|---:|---:|
  | objectsSmall | 123.8 | 149.5 (118.7 min) | 199.0 |
  | objectsLarge | 29.4 | 37.7 | 94.0 |
  | objectsThreads | 55.4 | 70.3 | 81.8 |

  Measured side by side with the previous heap in the same session, `objectsSmall`'s minimum went from 108.7 to 118.7 ms. Every row is still faster than C++.
- **Not done:** freestanding programs keep their pages, because the `Platform` hooks have no decommit, though they still reuse empty chunks across classes. A decommitted chunk's first page stays committed for its header, about 6% of a 64 KB chunk.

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
Written in November 2026, brought up to date 2026-12-29. The [dispatch table](#dispatch-blocks-errors-text-sorting-tasks-and-a-parser) explains its own rows. None of these is a limit of the design.
- **The call boundary.** bob's containers live in the separately compiled runtime, so every `add:` or table operation is a call (reading and writing an element with `at:` and `at:put:` is inline), with the element size and hash/equality functions read from a runtime descriptor. `std::vector<int64_t>::push_back` is inlined into the loop with the size as a constant. Fixes:
  - (a) codegen emits the fast path inline: unique and spare capacity → store and `count + 1`, otherwise call;
  - (b) more generally, build the runtime as LLVM bitcode and link it into each program before optimisation, so LLVM inlines and specialises it per element type like a template. Swift does the equivalent with `@inlinable`.
- **Safety checks C++ doesn't make.**
  - **Bounds:** `at:` checks (already ahead of the checked `at()`).
  - **Overflow:** `total + b` traps on overflow. That also stops LLVM from vectorising summing loops; `@[overflow: wrap]` opts out.
  - **Copy-on-write:** a write asks whether the array is shared. Since P12-60 that's once for as long as nothing can share it, not once for each write.

  Once the code is visible to LLVM (above), checks in counted loops can be hoisted or removed.
- **Small strings: closed 2026-11-29 (16-byte strings, up to 15 bytes inline).** Every string used to be a heap object with an atomic reference count, so the `stringConcat` loop allocated twice per iteration (`printString` and the result) and C++ allocated nothing. Now both of them fit inline:

  | benchmark | bob before | bob now | C++ |
  |---|---:|---:|---:|
  | stringConcat | 90.0 | 43.4 | 51.7 |
  | dictionary | 103.4 (83.9 min) | 68.7 (64.9 min) | 61.1 `unordered_map` |
  | stringBytes | 17.0 | 12.4 | 16.6 |

  The rest of the table is unchanged within noise. The dictionary's keys are now inline, and it has been ahead of `unordered_map` since (0.85x, or 0.91x in the later run).
- **`stringCompare`:** MSVC's `memcmp` compares 16 bytes at a time with SSE2; bob's loop compares 8. It's 1.21x since the fixes of P12-52 to P12-54, from 1.78x.
- **Hash tables already win:** `std::unordered_map` must be node-based with chaining, because the standard requires stable element addresses and buckets. bob's open-addressed table isn't bound by that.

**File I/O.** Both bob and `fread` are thin layers over `ReadFile`/`WriteFile`, so they're close. The `fstream` variant reads whole files with `istreambuf_iterator`, the common idiom, which goes through the stream buffer one character at a time.
- bob's peak memory was 131 MB against 67 MB for C++, because `whole := File readBytes: path` in a loop kept the previous pass's 64 MB array until the new one was read. Since phase 18 a loop's variables are released at the end of each pass, and the peak is 68 MB.

Not measured yet: ARC traffic on its own, and dynamic sends (`perform:`). (Object allocation: see "The object heap".)
