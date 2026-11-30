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

**Objects** (2026-11-29, same setup, 9 runs). The objects are kept in an array so escape analysis can't put them on the stack. "Old heap" is the allocator before this round's rewrite.

| benchmark | what | bob old heap (ms) | bob now (ms) | C++ (ms) | bob now / C++ | peak MB: old heap / now / C++ |
|---|---|---:|---:|---:|---:|---:|
| objectsSmall | 5 × 1M one-field (`int64`) objects in an array, summed, dropped | 181.8 | 120.0 | 192.7 `unique_ptr`, 292.2 `shared_ptr` | 0.62x, 0.41x | 73.5 / 42.9 / 26.5, 49.4 |
| objectsLarge | 5 × 10k objects of about 5 KB in an array, summed, dropped | 150.7 | 28.5 | 90.5 `unique_ptr` | 0.31x | 83.2 / 52.4 / 52.7 |
| objectsThreads | 8 tasks at once, each 4 × 250k one-field objects in an array, summed, dropped | 4042.4 | 55.5 | 82.7 `unique_ptr`, 129.2 `shared_ptr` | 0.67x, 0.43x | 80.7 / 85.1 / 54.3, 99.9 |

On 24 logical processors. `objectsThreads` was 50× slower than C++ with one global heap lock: every allocation and free fought for it, and for the leak report's two global atomic counters. With a heap per thread and per-thread counts it's ahead of `new`/`delete`. Dropping the global atomics also helped single-threaded code (`stringConcat` 91 → 86 ms min).

**Floating point** (2026-11-29, same setup, 5 runs). `nbody` is the benchmarks game's n-body program: the Sun and the four gas giants, 5,000,000 steps of 0.01, energy before and after. The checksum is both energies to nine decimals, as the game prints them, so all three must agree on every digit.

| benchmark | what | bob (ms) | C++ (ms) | bob / C++ |
|---|---|---:|---:|---:|
| nbody | 5M steps of the 5-body system | 206.4 | 215.8 scalar, 191.1 SSE | 0.96x, 1.08x |
| nbody, bob simd (2026-11-29, 5 runs, after P12-24) | the same with `real64x2` | 200.2 | 214.4 scalar, 190.3 SSE | 0.93x, 1.05x |

- **bob** (`bench/programs/nbody.bob`): a `Body` record in a fixed array indexed by `0 to: 4`, so `at:` has no bounds check, and `x sqrt` (one `sqrtsd`). Each body is read into a local, updated and written back with `at:put:`, since a record in an array can't be changed in place. At -O2 LLVM keeps those copies in registers.
- **bob simd** (`nbody.simd.bob`, P12-23): a line-by-line port of the SSE program, with the same loops (`for j in i + 1 to: 4`, one running pair index `k`), with vector types in place of intrinsics. Each pair of squared distances gets `reciprocalSqrtEstimate` (one `rsqrtps`) and two Newton steps, then `dt / squared * distance`. The compiled vector loop is the same instructions MSVC gives the intrinsics (`mulpd`, `addpd`, `cvtpd2ps`, `rsqrtps`, `cvtps2pd`, `divpd`), with the same checksum. The runner times `bench/programs/<name>.<variant>.bob` as "bob <variant>" next to `<name>.bob`.
- **What the 5% to C++ SSE is.** Before P12-24 the SIMD version took 215 ms, 13% behind. Adding bob's guarantees to scratch copies of `nbody.sse.cpp` (9 runs each) showed where that went. Zeroing `r` and `mag` added about 5 ms, range checks like bob's on `j` and `k` about 14 more, and bob then trailed that C++ by about 5 ms. Making C++ save and restore the six extra XMM registers bob's prologue saves changed nothing measurable. The checks can never fail, since the loop bounds keep the values in range, and neither compiler removed them. P12-24 ([Proven ranges](semantics.md#proven-ranges-p12-24)) drops the overflow test on `k + 1` (k is in `0 to: 10`). With that gone LLVM counts the loops and drops the `0 to: 10` checks too, which leaves `advance:` with no checks at all: 215 → 200 ms. The zeroing is mostly gone too: with constant indexes LLVM sees that `rx`, `ry` and `rz` are overwritten and drops their zeroing. Only `magnitudes` keeps a 88-byte `memset`, and deleting it by hand from the IR changed nothing measurable (195.2 → 195.0 ms). With `--cpu=v3` (AVX2) it's 199 ms (208 before P12-24). An earlier version that paired the deltas with a toggle and visited all 25 `(i, j)` with `if j > i` took 224 ms; it had 31 branches in `advance:` against MSVC's 8.
- **Other benchmarks after P12-24:** the same within noise. `objectsLarge` runs at about 35 ms against the 28.5 in the objects table above. Turning the proven-range shortcuts or the alignment cap off doesn't change it, so it comes from somewhere before this session; not investigated yet.
- **C++ scalar** (`nbody.scalar.cpp`): the same algorithm with `std::sqrt`.
- **C++ SSE** (`nbody.sse.cpp`): the game's g++ #3, ported to MSVC (`_mm_*_pd` calls in place of GCC's vector operators). It computes two pairs at a time and replaces the square root and division with `rsqrtps` plus two Newton steps.

## The object heap
How a heap object is laid out and allocated (`platform/common/pageHeap.cpp`, `core/objects.cpp`; rewritten 2026-11-29):
- **Every object has a 16-byte header:** class pointer, 32-bit reference count, 32-bit flags (immortal, weak count, destroyed). This is the price of type-checked dispatch, reflection, weak references and the leak report, and it stays. Unlike C and C++, the runtime always knows what a block holds.
- **Small and medium blocks (up to 256 KB) have no block header of their own.**
  - **Size classes** are 16-byte steps up to 128 bytes, then four per power of two (160, 192, 224, 256, 320 …) up to 256 KB, 52 classes in all. A block wastes under a fifth of itself (the jemalloc/mimalloc scheme).
  - **Chunks:** each class carves its blocks from chunks made of whole 64 KB slots (one slot, or enough for four blocks). Chunks are cut from 64 KB-aligned regions of 1 MB, growing to 16 MB as the program does.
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
None of these is a limit of the design.
- **The call boundary.** bob's containers live in the separately compiled runtime, so every `add:` or table operation is a call, with the element size and hash/equality functions read from a runtime descriptor. `std::vector<int64_t>::push_back` is inlined into the loop with the size as a constant. Fixes:
  - (a) codegen emits the fast path inline: unique and spare capacity → store and `count + 1`, otherwise call;
  - (b) more generally, build the runtime as LLVM bitcode and link it into each program before optimisation, so LLVM inlines and specialises it per element type like a template. Swift does the equivalent with `@inlinable`.
- **Safety checks C++ doesn't make.**
  - **Bounds:** `at:` checks (already ahead of the checked `at()`).
  - **Overflow:** `total + b` traps on overflow. That also stops LLVM from vectorising summing loops (`stringBytes`); `@[overflow: wrap]` opts out.
  - **Copy-on-write:** one uniqueness check per mutation.

  Once the code is visible to LLVM (above), checks in counted loops can be hoisted or removed.
- **Small strings: closed 2026-11-29 (16-byte strings, up to 15 bytes inline).** Every string used to be a heap object with an atomic reference count, so the `stringConcat` loop allocated twice per iteration (`printString` and the result) and C++ allocated nothing. Now both of them fit inline:

  | benchmark | bob before | bob now | C++ |
  |---|---:|---:|---:|
  | stringConcat | 90.0 | 43.4 | 51.7 |
  | dictionary | 103.4 (83.9 min) | 68.7 (64.9 min) | 61.1 `unordered_map` |
  | stringBytes | 17.0 | 12.4 | 16.6 |

  The rest of the table is unchanged within noise. The dictionary's keys are now inline, so its remaining gap is the table call boundary below.
- **`stringCompare`:** MSVC's `memcmp` compares 16 bytes at a time with SSE2; bob's loop compares 8.
- **Hash tables already win:** `std::unordered_map` must be node-based with chaining, because the standard requires stable element addresses and buckets. bob's open-addressed table isn't bound by that.

**File I/O.** Both bob and `fread` are thin layers over `ReadFile`/`WriteFile`, so they're close. The `fstream` variant reads whole files with `istreambuf_iterator`, the common idiom, which goes through the stream buffer one character at a time.
- bob's peak memory (131 MB vs 67 MB) comes from `whole := File readBytes: path` inside a loop. The previous iteration's 64 MB array is released when the variable is reassigned, after the new one is read, not at the end of the iteration. Releasing loop-body locals at the end of each iteration would fix it.

Not measured yet: ARC traffic on its own, closures, and dynamic sends. (Object allocation: see "The object heap".)
