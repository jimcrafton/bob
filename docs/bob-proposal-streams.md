# bob: streams

> **Renumbered 2026-12-29.** §7 uses the core proposal's phase numbers. `docs/roadmap.md` has them as:
>
> | Here | Roadmap |
> |---|---|
> | Phase 31, steps 1, 2 and 4 | Phase 38: P38-01 to P38-04 |
> | Phase 31, step 3 (`Console out`, `error`) | P41-01 |
> | Phase 35 (`FileWriter`, `FileReader`, the `close` lint) | P43-03 |

Written 2026-12-14 against `main` at `7599f71` (P19-06). A companion to `bob-proposal-compiletime-core.md`, which places the stream protocols in the core (`core.streams`, §2.3 there) because the `printOn:` hook takes one. Code uses the D7 parameter syntax. Nothing is built (still true 2026-12-28). Since then, blocks run with `run:`, `ifFailed` lost its colon (`ifFailed { … }`), and there's no `new` for ordinary objects, so the examples need those changes.

---

## 1. Why bob needs this, and what it must not become
- **The `printOn:` hook needs a target.** The design has used `printOn: s:Stream` in examples since §8.3, but no `Stream` exists. Today printing is `printString` (a new string each time) and interpolation (also a new string), with per-type code generated in the compiler (`bob.print.N`).
- **Output goes to several places that should look alike:** a string being built, a fixed buffer, the console, a file, a kernel's serial port. Today each has its own messages (`Console printLine:`, `File write:`, `f write:`), and a kernel copies its own `Serial` class into every program (ER §3.5).
- **Kernels need allocation-free formatting.** `printString` allocates. A kernel or interrupt handler that wants to print a number has nowhere to write it but a hand-rolled buffer.

**What to avoid:** Java's tower of decorators (`new BufferedReader(new InputStreamReader(new FileInputStream(f), UTF_8))`) and C++ iostreams (formatting state, locales, `failbit`/`badbit`/`eofbit`, manipulators). The proposal is two protocols, one error type, and five implementations.

---

## 2. The two protocols
Both are in `core.streams`, which allocates nothing and is loaded in every profile.

```
@[protocol] class WriteStream {
    msg writeBytes: (bytes: slice of: uint8);         # required: the only one an implementer must write
    msg error -> IoError?;                            # required: the first failure, or nil

    msg write: (s: string)    { self writeBytes: s bytes; }          # defaults, built on writeBytes:
    msg write: (c: char)      { … the UTF-8 bytes of c … }
    msg newLine               { self writeBytes: [10]; }
    msg writeLine: (s: string) { self write: s; self newLine; }
    @[fails: IoError] msg flush { if (self error <> nil) { fail self error; } }
}

@[protocol] class ReadStream {
    @[fails: IoError] msg readInto: (target: slice of: uint8) -> int64;   # required: bytes read, 0 at the end
    @[fails: IoError] msg skip: (n: int64) { … reads into a small buffer and discards … }
}
```

### 2.1 Writing doesn't fail; the error is kept (decision S1)
`writeBytes:` has no failure. A stream that can fail (a file, the console when stdout is closed) **remembers the first failure**, ignores later writes, and reports it from `error`, `flush` and `close`.

Why:
- **`printOn:` stays simple.** Every `printOn:` would otherwise need an `ifFailed` on every write, or be a failing message itself. Then `printString`, which writes into memory and can't fail, would still have to handle `IoError`.
- **It's what working I/O code does anyway:** check once at the end, not after each line. Go's `bufio.Writer` and Java's `PrintWriter` both work this way, as does C's `ferror` after a run of `fprintf`s.
- **Reading is different.** A reader must act on a failure at once, since the data it expected isn't there. So `readInto:` fails, as `File readInto:` does today.

The cost: a failed write is noticed late, at `flush` or `close`. Code that needs each write checked uses `File write:` directly, which keeps failing per call (§4.1).

### 2.2 Bytes underneath, UTF-8 text on top
- A stream carries bytes. `write: (s: string)` writes the string's UTF-8 bytes, which is what a bob `string` holds already, so it copies nothing extra.
- There are no encodings or locales. UTF-16 for Windows APIs stays in the string conversions (`strings: utf16`), not in streams.

### 2.3 `IoError`
`IoError` moves from a compiler built-in to `core.streams`, unchanged (`notFound accessDenied alreadyExists invalidUtf8 closed other`), plus **`full`** for a fixed-size stream that ran out of room (§3.2).

### 2.4 Dispatch
Protocols take class references (design §4.4), so a send through a `WriteStream` parameter is itable dispatch (tier 2). When the concrete stream is known, as in `printString` and interpolation, sends are static and inline (§5). That keeps the common paths as fast as today's generated code.

---

## 3. Implementations
Five, each a plain class:

| Class | Layer | What it is |
|---|---|---|
| `FixedStream` | `core.streams` | writes into a caller's buffer; allocation-free |
| `StringStream` | `core.text` | builds a `string`; `contents -> string` |
| `ByteBuffer` | `core.text` | a growable byte buffer that is both a `WriteStream` and a `ReadStream` |
| `Console out`, `Console error` | `core.console` | stdout and stderr as `WriteStream`s |
| `FileWriter`, `FileReader` | library `io` | buffered streams over a `File` |

### 3.1 `StringStream`
```
s := StringStream new;
p printOn: s;
s write: " at ";
s write: Clock nanoseconds printString;
text := s contents;          # string
```
`printString` becomes ordinary core bob: `{ s := StringStream new; self printOn: s; return s contents; }`.

### 3.2 `FixedStream`: printing without a heap
```
buffer: array of: uint8 by: [0 to: 127];
out := FixedStream on: buffer;          # a slice of the caller's storage
out write: "irq ";
vector printOn: out;
serial writeBytes: out written;         # slice of what was written
```
- It allocates nothing. It's in `core.streams`, so it's available to kernels, UEFI programs and `@[interrupt]` handlers, and the noalloc check applies to it.
- When the buffer is full, it keeps what fits, sets `error` to `IoError full`, and drops the rest. It never traps.
- With `printOn:` on the numeric types written in the core without allocation (digits into the stream, not into a `string`), a kernel can format numbers. That's the gap ER §3.5 found.

### 3.3 `Console out`
`Console printLine:` and the other existing messages stay as they are. `Console out` and `Console error` answer the same destinations as `WriteStream`s, so any `printOn:` can print straight to the console. Freestanding, they write through the `Platform write:` hook, as `Console` does today.

### 3.4 Files (library `io`)
```
import io;
f := File open: path mode: FileMode write ifFailed { [e] return 2; };
w := FileWriter on: f;                  # buffered; 64 KiB by default
for p in points { p printOn: w; w newLine; }
w close ifFailed { [e] return 3; };     # flushes; reports the first failure, if any

input := File open: path mode: FileMode read ifFailed { [e] return 4; };
lines := LineReader on: (FileReader on: input);
line := lines next ifFailed { [e] return 5; };
while (line <> nil) {
    …
    line := lines next ifFailed { [e] return 5; };
}
```
- **`File` keeps its current messages.** `f write:` still fails per call, for code that wants each write checked. `FileWriter` is the buffered, keep-the-error view on top of it.
- **`LineReader`** is the one wrapper: it buffers a `ReadStream` and answers `next -> string?` (nil at the end), with `\n` and `\r\n` removed and invalid UTF-8 failing with `invalidUtf8`. It's in `core.text`, because it builds strings, and works on any `ReadStream`: a file, a `ByteBuffer`, or a user's socket.
- **Closing.** `FileWriter`'s `destroy` (phase 18) flushes when the last reference goes. A failure *there* has nowhere to go and is lost, as with C++'s `ofstream` destructor. So `close` is the reliable way, and the compiler can warn when a `FileWriter` reaches the end of its scope without a `close` or `flush` in any path (a lint, not an error).

### 3.5 User streams
Any class can be a stream by implementing one required message (and `error`):
```
class Serial implements WriteStream {          # a kernel's COM1, once, in a shared module
    msg writeBytes: (bytes: slice of: uint8) {
        for b in bytes { self waitReady; … write b to port 0x3F8 in an unsafe region … }
    }
    msg error -> IoError? { return nil; }
}
```
After that, `x printOn: Serial new` prints anything printable to the serial port, and the four copies of `Serial` in the freestanding examples can become one.

---

## 4. Printing and interpolation
### 4.1 `printOn:` is the one printing hook
- The core gives every core type `printOn: (s: WriteStream)`. Numbers write their digits directly to the stream, with no intermediate string.
- `printString` is defined once, in the core, on top of `printOn:` (§3.1).
- **User types** print by answering `printOn:` (the hook in the core proposal, §6.2). Records and payload enums keep their compiler-generated printing until derived messages exist. That printing is then reached through `printOn:`, so there's one path.

### 4.2 Interpolation written to a stream allocates nothing
Today `"n = \(n)"` builds a `string`. When an interpolated string is the direct argument of `write:` or `writeLine:` on a `WriteStream`, the compiler sends `printOn:` for each piece straight to the stream:
```
out writeLine: "irq \(vector) at \(Cpu timestamp)";
# compiles to: out write: "irq "; vector printOn: out; out write: " at "; Cpu timestamp printOn: out; out newLine;
```
- Same text, no heap. So it works with `FixedStream` in a kernel, and `@[noalloc]` accepts it.
- It's a lowering rule for one argument position, not a new feature. Interpolation anywhere else still answers a `string`, as now. Decision S3.

---

## 5. Performance
- **`printString` and interpolation** stay as fast as today's generated code. The stream's concrete type is known (`StringStream`), so every `write:` is a static, inlinable send. Check with the existing benchmarks before deleting `bob.print.N`.
- **Through a protocol** (`printOn: (s: WriteStream)` called with a `FileWriter`), each write is one itable call into a buffer. That's cheap next to the I/O it buffers.
- **`FileWriter`** must match or beat today's `File write:` loop in `docs/benchmarks.md` (the `fstream`/`fwrite` comparison).

---

## 6. Not included
- **Streams over collections** (Smalltalk's `ReadStream on: #(1 2 3)` with `next`/`peek`/`atEnd`). They'd need element-typed streams, which is generics again. Iteration is the `do:` hook, and parsing works on string views and slices.
- **Seeking** isn't in the protocol. `File seek:` stays on `File`.
- **Async streams and sockets.** Later, with the concurrency work and a library `net`.
- **Formatting options** (width, padding, hex, precision). Leave them for a small follow-up of ordinary messages on numbers (`n printOn: s base: 16 width: 8`), not stream state. C++ iostreams' formatting state is exactly what to avoid.
- **Readers for text** beyond `LineReader`. Codepoint readers and the like can come later if a real use needs them.

---

## 7. Plan
In the core proposal's phase 31:
1. `core.streams`: the protocols, `IoError` moved, `FixedStream`.
2. `core.text`: `StringStream`, `ByteBuffer`, `LineReader`; `printOn:` on the core types; `printString` rewritten on top; the IR and benchmark check, then `bob.print.N` reached through `printOn:`.
3. `core.console`: `Console out`/`error`.
4. Interpolation into `write:`/`writeLine:` (§4.2).

In phase 35 (library `io`): `FileWriter`, `FileReader`, the `close` lint.

The freestanding showcase (phase 22, done 2026-12-25) already shares one `Serial`, in `pcBoot`. It can adopt `FixedStream` as soon as step 1 exists.

---

## 8. Decisions needed
| ID | Question | Recommendation |
|---|---|---|
| S1 | Writes don't fail; the first failure is kept and reported by `error`, `flush` and `close` (§2.1) | Yes |
| S2 | Names: `WriteStream`/`ReadStream` (Smalltalk's), or `Writer`/`Reader`, or one `Stream` | `WriteStream`/`ReadStream`: Smalltalk's names, and two directions can't be confused |
| S3 | Interpolation as the argument of `write:`/`writeLine:` lowers to `printOn:` per piece (§4.2) | Yes |
| S4 | `IoError` moves to `core.streams` and gains `full` | Yes |
| S5 | A lint for a `FileWriter` that may reach the end of its scope without `close`/`flush` | Yes, as a warning |
