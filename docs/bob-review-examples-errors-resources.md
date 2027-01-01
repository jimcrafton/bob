# bob review: examples and test programs — error handling, resources, constants

> **2027-01-01.** `docs/roadmap.md` took this review's recommendations, cited there as ER §n, into phases 14 (the fixes and the missing tests), 18 (`destroy` and `defer`), 20 (errors), 21 (owned COM objects and handles) and 22 (the freestanding programs). All five are built. Task cancellation (§4.5) is in the roadmap's backlog, not built. The text below is as written.

First reviewed at `0c5d08e` (2026-12-09, "phase gap 4 done"). **Re-checked at `f02dcf8` (2026-12-10, "phase 13 part 5-6 done").** Checked against `docs/semantics.md` as it now stands: phase 12 failures (`fail`, `ifFailed:`, `error { }` sections, async failures, contract failures), P12-19 COM via bobimport, P12-20 bob DLLs, and phase 13 payload enums.

**What changed since `0c5d08e`:** phase 13 (payload enums, parts 1–6) landed. None of the reviewed files changed: `examples/`, `src/import`, `boot/`, `uefi/`, `io/`, `traces/` and the `run/` programs cited below are identical. So every finding below still stands as written. Phase 13 adds three things to the review, each marked **[new at f02dcf8]**:
- payload enums as error types (§2.5);
- a payload-carrying `LoadError` for the boot loader (§3.1);
- a test gap for leaving a `case` entry that holds a managed payload binding (§4, item 7).

`docs/semantics.md` says plainly "payload enums aren't error types" yet. The repo's own `docs/bob-syntax-review-f19daf8.md` already plans `defer`/`ensure:` after compile-time generic containers and tuples (§2.1). No `deinit` or task cancellation has landed.

Scope: `examples/win32`, `examples/direct2d`, and `tests/programs` (mainly `run/errorHandling`, `run/asyncFailures`, `io/io`, `traces/traces`, `boot/*`, `uefi/*`, `run/externC`, `run/cStrings`, `run/opaqueHandles`, `run/handleBases`, `run/tasks`, `run/locks`, `run/taskGroups`). I didn't review the parse-only `syntax/scratch` corpus.

---

## TL;DR: what to fix first

1. **`examples/direct2d/text.bob` leaks COM objects on every failure path.** The `error { }` section can't see the body's locals, so it has nothing to release. Every early `return status` after the first factory leaks too. (§1.1)
2. **Both examples hang forever if `CreateWindowExW` fails.** No window means no `WM_DESTROY`, so `PostQuitMessage` is never called and `GetMessageW` blocks forever. (§1.2)
3. **`bootLoader.bob read:` leaks UEFI file handles and pages, writes through an unchecked allocation, and can report success on a read that never happened.** (§3.1)
4. **The language lacks scoped cleanup.** `ifFailed:` plus `error { }` cover *reporting* a failure but not *undoing* acquisitions. The codegen already runs "on every exit" cleanup for `use:` locks and `Tasks run:` groups. Exposing that as `defer` or `ensure:` is the general fix. Owned COM and RAIIFree handles, once `deinit` lands, are the bob-native fix. (§2)
5. **No test covers a failure that leaves a `use:` lock, a `@[mutex]` message, a semaphore `use:` or a `Tasks run:` group.** The docs say codegen handles these exits, but nothing checks it, and the leak report would catch a regression. (§4)

---

## 1. `examples/`

### 1.1 `direct2d/text.bob` — `draw:` leaks on failure

The body acquires five COM objects. Three of the acquisitions go through bobimport's *failing* wrappers, which fail with the HRESULT. Those failures jump to `error { [e] return e; }`. Per semantics.md, the section "sees the parameters, `self` and fields, not the body's locals". So it can't release anything, even if it wanted to.

| Failure point | Leaked |
|---|---|
| `DWriteCreateFactory` < 0 (`return status`) | the D2D factory (still a raw `factoryBits`, never wrapped or released) |
| `factory = nil` / `writer = nil` (`return -2147467261`) | whichever of the two did come back |
| `createHwndRenderTarget:` fails → section | factory, writer |
| `createSolidColorBrush:` fails → section | factory, writer, target |
| `createTextFormat:` fails → section | factory, writer, target, ink |

Only the success path reaches the five `release` sends. ARC can't help here, because COM interfaces are opaque handles (plain data) and "COM objects aren't reference counted by bob" (bobimport.md).

Smaller issues in the same message:
- `format setTextAlignment:` and `setParagraphAlignment:` return HRESULTs that are silently dropped. These are the non-failing wrapper kind, "for the caller to check".
- The `factory = nil` / `writer = nil` checks are effectively dead. `fromValue:` is only nil for 0 bits, and a success with null is exactly what the generated wrappers turn into `E_POINTER`. If both factory functions had failing wrappers (§2.3), these checks and the magic number would go away.

**What it could look like with today's bob.** `ifFailed:` blocks are inlined, so they *do* see locals. Splitting ownership across messages means each level releases only what it made:

```
# Makes the D2D factory, failing with the HRESULT (what a generated wrapper would do, §2.3).
@[static, unsafe] msg d2dFactory -> ID2D1Factory {
    bits: uint64 := 0;
    id := ID2D1Factory iid;
    status := D2d1 D2D1CreateFactory: D2D1_FACTORY_TYPE_SINGLE_THREADED riid: id address factoryOptions: nil ppIFactory: bits address;
    if status < 0 { fail status; }
    (ID2D1Factory fromValue: bits) ifNotNil: { [f] return f; };
    fail E_POINTER;
}
# (writeFactory is the same shape)

# Owns the two factories; everything below borrows them.
@[static, unsafe] msg draw: window:HWND -> int32 {
    factory := text d2dFactory ifFailed: { [e] return e; };
    writer := text writeFactory ifFailed: { [e] factory release; return e; };
    status := text draw: window factory: factory writer: writer;
    writer release;
    factory release;
    return status;
}

# Owns the render target; the brush and format live one level further down the same way.
@[static, unsafe] msg draw: window:HWND factory: factory:ID2D1Factory writer: writer:IDWriteFactory -> int32 {
    ...
    target := factory createHwndRenderTarget: properties hwndRenderTargetProperties: windowProperties ifFailed: { [e] return e; };
    status := text paint: target writer: writer;
    target release;
    return status;
}
```

This works, but it takes one message per resource. Doing it linearly in one message gives a release chain that grows with each line (`{ [e] ink release; target release; writer release; factory release; return e; }`). That's the C `goto cleanup` pattern, and the reason for §2.1/§2.2. As the example everyone copies for COM, it should show the leak-free version.

### 1.2 Both examples: a failed `CreateWindowExW` hangs

- `hello.bob` ignores the `CreateWindowExW` result. `text.bob` checks it with `ifNotNil:` but still falls through to the loop.
- With no window, no `WM_DESTROY` arrives, `PostQuitMessage` is never called, and `GetMessageW` waits forever.
- `examples/direct2d` is built and run unattended by `importTests`, so this case hangs the test run instead of failing it. Both examples say they're meant to run unattended.
- `RegisterClassExW`'s result (an `ATOM`, 0 on failure) is also unchecked, and a failure there is the usual way `CreateWindowExW` ends up failing.
- **Fix:** return early, before the loop, when registration or creation fails. Use a distinct exit code, or `HRESULT_FROM_WIN32(GetLastError())` if you bind `GetLastError`.
- `GetMessageW` answers -1 on error. `> 0` does stop the loop, but nothing reports why. `hello.bob` then judges success by "did any message arrive" (`messages > 0`), which is an indirect test. The window procedure saw `WM_PAINT` is the thing to check.

### 1.3 Hard-coded constants in the examples

| Constant | Where | Why it's there | Better |
|---|---|---|---|
| `windowClass.cbSize := 80` | both | `sizeof(WNDCLASSEXW)` on x64 | `WNDCLASSEXW meta size asUInt32`. `meta size` already works on records and runs at compile time. |
| `-2147467261` | `text.bob` ×2, and `pointerError` in `metadataImporter.cpp` | `E_POINTER` | Add `constant E_POINTER` to `direct2d.bobimport`: it's an `Apis` constant in the metadata, and `bindConstants` already handles those. Better still, have bobimport emit `E_POINTER` into every module that has failing wrappers, and write `fail E_POINTER;` in the generated code instead of the literal. |
| `nameBuffer: array of: uint16 by: [0 to: 63]` + `wide:into:` | both | `WNDCLASSEXW.lpszClassName` is a raw pointer (bobimport "Not yet": `LPCWSTR` record fields) | See below. |
| `480`/`200`, `560`/`200`, colours, `28.0` | both | presentation | Fine as literals. Possibly named for readability. |

`wide:into:` is a hazard as written:
- It writes through a raw pointer with **no bound**: a class name of 64+ characters overruns the stack buffer.
- It copies UTF-8 **bytes** to UTF-16 units, so any non-ASCII name is silently corrupted.
- It's duplicated, identical, in both programs.

Better options, in rising order of effort:
- Take a `slice of: uint16` (`(nameBuffer address asPointer) slice: 64`) and index the slice, so an overrun traps instead of corrupting memory.
- Add a built-in such as `s copyUtf16Into: aSlice -> int64` (bounds-checked, real transcoding, NUL-terminated), or `s utf16Array` answering an owned `array of: uint16`. The encoder already exists for `strings: utf16` call arguments.
- Close the bobimport gap: let a record hold an owned UTF-16 copy, or generate a helper that fills the record field from a buffer the caller keeps alive.

---

## 2. Language and tool changes the examples point to

### 2.1 Scoped cleanup: `defer` (and an error-only form), or `ensure:`

bob now has good *reporting* (`fail`, `ifFailed:`, sections, traces) but no way to say "undo this on every exit". The pieces are already there:
- Codegen already does "what `return` does" on every exit: pending temporaries, `Tasks run:` groups and locks the code leaves, for `return`, `fail` and `break`/`continue`.
- `s use: { … }` is inlined and "releases on every exit".

Exposing that path to user code would fix §1.1 in one line per resource:

```
target := factory createHwndRenderTarget: …;
defer target release;                     # runs on return, fail, break: after later defers, in reverse
```

Options and their trade-offs:
- **`defer stmt;`** (Swift, Go, Zig). Linear, no nesting, and matches Swift-style ARC.
- **An error-only form, like Zig's `errdefer`.** Runs only when the message is failing. This is what a constructor-like message wants: release the half-built thing on failure, hand it over on success. `d2dFactory` above has exactly this need.
- **`{ … } ensure: { … }` / `ifCurtailed:`.** Inlined like `ifFailed:`, so it's true to the Smalltalk roots. But each resource nests one level deeper.

Rules to settle:
- `defer` can't contain `return` or `fail`.
- Whether `defer` may itself contain a failing send. It should need `ifFailed:`, like code inside a section.
- It should run before ARC releases the locals it mentions.

The repo's own syntax review (`docs/bob-syntax-review-f19daf8.md`) already lists `defer`/`ensure:` as the third "next feature", after compile-time generic containers and tuples. The COM example argues for moving it earlier: it's the first program where a missing cleanup form causes a real leak rather than an inconvenience.

Smaller relaxation, if `defer` is too much for now: let the section see body locals that are *definitely assigned at every failing site that reaches the section*. That analysis is fiddly. I'd prefer `defer`.

### 2.2 Owned COM pointers and RAIIFree handles (ties into `deinit`)

The bob-native answer is to make ownership ARC's job, as `File` already does. ("Its last release closes the handle, so files close deterministically, like RAII".) Once the planned user destructor (`deinit`) exists:
- **COM.** bobimport generates, or the runtime provides, an owning class around an interface handle, e.g. `ComRef of: T` or one class per bound interface:
  - Its `deinit` calls `Release`.
  - Failing wrappers that hand back an object answer the owned form.
  - Copying shares bob's count, so there's no `AddRef` traffic. Borrowing the raw handle for calls stays possible.
  - A `fail` "returns a zero result through the normal exit, which releases the locals", so every failure path releases correctly with no extra code. §1.1 disappears.
- **Win32 handles.** The metadata annotates handles with `RAIIFreeAttribute`, naming the free function (`HFONT` → `DeleteObject`, `HANDLE` → `CloseHandle`). `metadataImporter.cpp:536` already reads the attribute, but only to decide that a type is a handle. The function name is right there to generate an owning wrapper from.
- Keep the raw handle types as they are, for borrowed handles (a `WNDPROC`'s `HWND`, `BeginPaint`'s `HDC`).

### 2.3 bobimport: failing wrappers for COM factory *functions*

Methods that hand back an interface become `answer + fail HRESULT`. The free functions that do the same don't: `D2D1CreateFactory`, `DWriteCreateFactory`, `CoCreateInstance`. Their metadata has `riid` + `[ComOutPtr] void**` (with `iid_is`), so the importer can generate the equivalent:

```
ID2D1Factory create: D2D1_FACTORY_TYPE_SINGLE_THREADED options: nil    # -> ID2D1Factory, fails with HRESULT
```

That removes `factoryBits`, the `iid address` dance, `fromValue:`, the nil checks and the magic `E_POINTER` from user code.

### 2.4 Sugar for pass-through sections

`error { [e] fail e; }` appears in `io.bob`, `traces.bob`, `asyncFailures.bob` and the contract tests. A message that only passes failures on could say so more briefly: a `try`-style prefix on the send, or an attribute such as `@[passesFailures]`. It's purely ergonomic and the trace semantics ("passes it on") stay as they are. It's worth having before the Book of Bob teaches the long form.

### 2.5 Payload enums as error types **[new at f02dcf8]**

Phase 13 ends with "Not yet: payload enums aren't error types". Removing that limit is the natural next step for the code reviewed here:
- **Why it matters.** Today an error carries *either* a reason (a plain enum) *or* a code (`HRESULT`, `EFI_STATUS`), not both.
  - `text.bob` fails with a bare HRESULT, so the caller can't tell whether the render target, the brush or the text format failed.
  - `bootLoader read:` (§3.1) has the same problem with EFI statuses.
  - The alternative is an object error, which allocates. That's awkward in the freestanding programs, and it allocates on the failure path, which is exactly where you least want to.
- **With payload enums as errors:**
  ```
  enum D2dError { factory: HRESULT; writeFactory: HRESULT; renderTarget: HRESULT; brush: HRESULT; textFormat: HRESULT; }
  enum LoadError { noFileSystem; noVolume: EfiStatus; notFound: EfiStatus; outOfMemory; shortRead: uint64; }
  ```
  - A plain-data payload enum is no-alloc and shareable.
  - It has `case`/`is:`, and with an `else`-free `case` the section is exhaustive.
  - It prints in source form (`LoadError notFound: 14`), which is exactly what a trace or `abort:` message wants.
- **What has to be settled:**
  - How "one error type per message" (design.md §5.6, item 4, decision 2) treats a payload enum versus its members.
  - Whether `fail D2dError renderTarget: hr` needs parentheses.
  - How managed payloads (a `string` message) interact with the trace's own copy of the error.
  - That the async path (`Task` failures) retains and releases the payload like any other managed value.

---

## 3. `tests/programs/boot` and `uefi` (freestanding)

These are tests, but they're also bob's showcase for systems code, so they'll be copied.

### 3.1 `bootLoader.bob` — `read:from:using:size:`

- **Unchecked allocation:** `text := self pages: 1 at: 0 using: using;` is never compared with 0. If it fails, the name is written at address 0 upward.
- **Bogus success:** `got := length` is set before the read, so if `handle.read` is nil the read never happens and `got = length` still reports success. Start `got` at 0, and check the `EFI_STATUS` the read returns.
- **Leaks:**
  - The volume handle from `OpenVolume` (`root`) is never closed: once per call, three calls per boot.
  - On `file = 0` the name page leaks.
  - On `buffer = 0` the **open file** leaks: the early return comes before `handle.close`.
  - On a short read the buffer pages leak.
  - The name page always leaks, because `freePages` is a bare `uint64` slot in `BootServices` and never bound.
- **Errors are flattened to 0:**
  - The caller can only say "can't read kernel.efi". It can't distinguish no file-system protocol, the volume not opening, the file missing, out of memory, or a short read.
  - These are ordinary bob messages, not entry points, so they can `fail` with an enum (`LoadError { noFileSystem; noVolume; notFound; outOfMemory; shortRead; }`) or with the `EFI_STATUS`. Then `start:` turns each one into a precise `abort:` message, and traces work under QEMU.
  - `status` is assigned in every `ifNotNil:` block and never read.
  - **[new at f02dcf8]** With payload enums, the error can carry the status that caused it: `LoadError notFound: status`, `LoadError shortRead: got`. That has to wait until payload enums are error types (§2.5). Until then, a plain `LoadError` enum is still a big improvement over 0.
- With `defer` (§2.1) this message becomes `root`/`file`/page acquisitions, each with its matching `defer`.

### 3.2 `bootLoader.bob` — `load:` (PE loader)

- **No bounds checks against the file size:**
  - `e_lfanew`, the section table, `rawOffset + rawSize` and `virtualAddress + rawSize` against `imageSize` are all trusted.
  - Copying `rawSize` instead of `min(rawSize, virtualSize)` can spill into the next section.
  - A truncated or hostile `kernel.efi` corrupts memory. `read:` already returns the size, so pass it in.
- **Missing format checks:**
  - It never checks for the PE32+ magic (0x20B) or the machine type (0x8664).
  - If the image has no relocations (`relocSize = 0`, or `IMAGE_FILE_RELOCS_STRIPPED`) but `base ≠ preferred`, it silently runs unrelocated code. That should be a failure.
- Pages from `self pages:` leak on every `return 0` after `base` is allocated.
- **Magic offsets:** `0x3C, 6, 20, 24, 16, 56, 60, 152, 156, 40, 12, 16, 20`, `kind = 10`, `0x5A4D`, `0x4550`. The comment says "PE fields aren't all aligned", which is why `Bytes at:width:` exists. But bob has `@[packed]` records, so the better way is:
  - declare `DosHeader`, `FileHeader`, `OptionalHeader64`, `DataDirectory`, `SectionHeader` and `BaseRelocationBlock` as `@[packed]` records;
  - read them through pointers;
  - use `SectionHeader meta size` instead of `40`;
  - add named constants (`imageDosSignature`, `imageNtSignature`, `relBasedDir64`, …).
  - The runtime's own freestanding `loadImage:` PE loader (C++) parses the same fields, so the names and layouts could be shared conceptually.

### 3.3 `bootLoader.bob` — `start:`

- **The memory map is fixed at 8 pages:**
  - A firmware with a larger map gets `EFI_BUFFER_TOO_SMALL` on both attempts and aborts ("ExitBootServices failed", which is misleading).
  - Standard practice: call `GetMemoryMap` with size 0 to learn the size, allocate that plus a few descriptors of slack, then loop. The map key changes when you allocate.
- **Module table:** `modules := infoPage + 512` with `16`-byte entries has no capacity check. `16` should be `Module meta size`. A missing DLL is skipped silently, and the kernel only notices later (`moduleCount <> 2`).
- **`abort:code:`** writes the isa-debug-exit port and then *returns* to firmware:
  - On real hardware the port does nothing.
  - After `ExitBootServices` (the "kernel returned" case, code 8) there is no firmware to return to.
  - Halt in a loop instead, as `Faults stop:` does in the kernel.
- **GUIDs** are spelled as two little-endian `uint64` halves (`0x11D26459964E5B22 / 0x3B7269C9A000398E`), which nobody can check by eye. Better:
  - name them (`simpleFileSystemProtocol`, `loadedImageProtocol`);
  - build them at compile time from the canonical text (`Guid parse: "964e5b22-6459-11d2-8e39-00a0c969723b"` as a `@[compiletime]` message);
  - or use bobimport's `GUID` record layout (`data1…data5`) so all bob code spells GUIDs one way.
- **`EntrySlot`:** a record is used to turn a `uint64` into a `cFunction`, by writing through `slot address`. That's a workaround for a missing language feature. Add `KernelEntry fromValue: address` (unsafe, answering `KernelEntry?`), mirroring opaque handles' `fromValue:`.

### 3.4 `kernel.bob`

- **Bad magic:** it checks `info.magic` and then carries on trusting every other field. On a bad magic it should stop at once, because everything after that is a wild pointer.
- **Divide by zero:** `count := info.mapSize / info.descriptorSize` traps if `descriptorSize` is 0. Check that before dividing.
- **APIC:**
  - `Apic base` executes `rdmsr` on every register write, `endOfInterrupt` included, which runs in the ISR. Read it once at start.
  - The mask `0xFFFFF000` drops physical address bits above 4 GiB. Bits 12 up to the CPU's physical-address width are the base.
- **Unnamed constants:**
  - APIC registers (`0xF0, 0x3E0, 0x320, 0x380, 0xB0`), MSR `0x1B`, PIC ports `0x21/0xA1`, and `descriptor.kind = 7` (EfiConventionalMemory). Each has a comment explaining it, so they're readable but not checkable.
  - The IDT size appears as `511` (8-byte words) and `4095` (limit). They agree only by accident of arithmetic. Use `@[constant] idtGates := 256`, `gateSize := 16`, and derive both.
- **Error codes:** `loadModules:` throws away the `IoError` from `Library loadImage:` (`ifFailed: { [e] return 7; }`). Print `e` first. That's the point of the failure value.

### 3.5 Across all four freestanding programs

- **Copy-pasted code.** `Serial` (COM1 at `0x3F8`, LSR at `+5`, THRE bit `0x20`), the bump-allocator `allocatePages:`, the isa-debug-exit port `0xF4`, and the UEFI `TableHeader`/`SystemTable`/`BootServices` records are each copied into `bootLoader`, `kernel`, `uefiHello` and `uefiInterrupts`.
- **Duplicated layout.** `BootInfo`, `Module`, `bootMagic` and the kernel heap address `0x8000000` are declared in *both* `bootLoader.bob` and `kernel.bob` ("kernel.bob declares the same record"). That's a silent layout-drift bug waiting to happen.
- **Fix:** the kernel already imports a static module (`pluginApi`). Put the shared contract in a `bootInfo` module, and the hardware helpers in a `pcBoot` / `qemuDebug` module. `extends Platform` must stay in the program unit, but the hooks can delegate in one line to module code. The inferred `platformUnsafe` check follows static calls, so the checking still holds.
- **Constant inconsistency:** `uefiHello` writes `allocate value: 2 value: 2` ("AllocateAddress (2) of EfiLoaderData (2)"), while `bootLoader` already names them `atAddress` and `loaderData`. The shared module fixes this too.
- **No `freePages:count:` hook anywhere.** Per semantics.md the runtime then drops pages it gives back, so every large block freed in the kernel is lost for good. That's fine for a test that runs for 5 ticks, but it's a real leak for anything long-running. Even a simple free list in the bump allocator would show the right pattern.
- **`allocatePages:` page size.** `count * 4096` is repeated in every copy. Overflow traps (the default `@[overflow:]`), which is acceptable inside the hook, but `pageSize` should be one named constant.

---

## 4. Test coverage gaps for errors and resources

`errorHandling.bob` is thorough on the *semantics* of failures. Nothing exercises the *cleanup* that codegen promises on failure paths. Suggested additions, each run under the leak report:

1. A `fail` (or a failing send that goes to the section) from inside:
   - `s use: { … }` (semaphore), a `@[spinLock]`/`@[mutex]` field's `use:`, a `@[mutex]` message, and a `Tasks run:` group.
   - Afterwards, check that the lock is free (a second `use:` doesn't deadlock or trap with `lockReentry`) and the group's tasks were waited on.
2. A failure in the middle of a loop that holds class-typed locals declared in the loop body, with `break`/`continue` in the handler.
3. A `File` held in a local when a later send fails into the section. Check that the file is closed, e.g. reopen it for exclusive write, as `io.bob` id 15 does.
4. An object error passed through two sections (`fail e` twice) and then dropped. Check for no leak: today only one level is checked (`ignored := p strict: 500 ifFailed: { 0 }`).
5. **Orphaned tasks.** In `asyncFailures.bob sumOf:with:`, if `x wait` fails, `y` is never waited on and keeps running. Its task is released with the locals. That's correct per the docs ("released with the task"), but there's no cancellation (design §10.4: "to be designed later"). The leak report is skipped when a task is still running at exit, so a leak can hide behind an orphan. Do one of:
   - add a test that pins this behaviour down;
   - use a `Tasks run:` group in the example, so every exit waits;
   - move cancellation up the list.
6. A COM-shaped leak test that doesn't need Windows: a fake "interface" handle whose `release` decrements a counter. Fail at each acquisition step and assert the counter returns to 0. That would have caught §1.1, and it becomes the regression test for `defer`/`deinit` (§2).
7. **[new at f02dcf8]** **Leaving a `case` entry that holds a managed payload binding.** semantics.md says a binding "retains its copy and releases it at the end of the entry".
   - `payloadEnumsManaged.bob` and the new end-to-end tests cover a `return` from inside a binding entry.
   - Nothing covers a `fail`, a failing send handled by the section, or `break`/`continue` from inside one (e.g. `case c of { Conn named: { [n] if n = "" { fail Bad empty; } … } }`, or the same inside a `for` loop with `break`).
   - These are the same "on every exit" paths as item 1. A missed release here shows up as a leaked string, object or container.

---

## 5. Hard-coded constants in tests: why, and whether there's a better way

| Constant | Where | Why | Better |
|---|---|---|---|
| `first.line = 9` | `traces.bob` | asserts the `fail` site's line | Brittle: any edit above line 9 breaks it. Match by `message`/`kind` only, or add a compile-time `compiler line` (the `compiler` object already exists). |
| `e bytes count = 38` | `asyncFailures.bob` | checks the string error came back | Compare the string: `e = "insufficient funds for this withdrawal"`. |
| `1700000000000000000` | `io.bob` | "the wall clock is after Nov 2023" | Name it (`@[constant] someTimeIn2023 := …`). The check itself is fine. |
| `dir + "\\notes.txt"` | `io.bob` | Windows separator | Fine for a Windows-only test. A `File join:`/path API would help porting (docs/porting.md). |
| `4294967284`, count `6`, manual byte copy | `externC.bob` | `STD_ERROR_HANDLE` (-12 as `DWORD`), and the text length | `@[constant] stdErrorHandle: uint32 := 0xFFFFFFF4` (or bind it with bobimport). Use `"bob->C" bytes count`. Check for `INVALID_HANDLE_VALUE`. |
| `160000`, `8000`, `44000`, `25000`, `500500 + 2001000`, … | `locks`, `shareable`, `taskGroups` | expected totals = workers × iterations | Declare `workers`/`perWorker` constants and assert `workers * perWorker`, so changing one number can't desynchronise the expected value. |
| `sumTo: 300000000` then `wait: 0 nanoseconds = nil` | `tasks.bob` | "long enough that it isn't done yet" | A timing assumption. The `% 1000000007` keeps LLVM from folding it, but on a loaded CI machine the opposite race is possible. A task blocked on a `Semaphore` that the test releases afterwards makes "not done yet" deterministic. |
| `results = "doubler, made in a DLL 42 242;"`, `moduleCount <> 2` | `kernel.bob` | end-to-end expected output | Fine for a test. Keep the module list and the count in the shared boot module (§3.5) so they can't disagree. |

---

## Priority order

1. Fix the hang in §1.2. It's small and it affects unattended test runs.
2. Fix the unchecked allocation, the bogus success and the open-file leak in `bootLoader read:` (§3.1).
3. Rewrite `text.bob draw:` leak-free with today's bob (§1.1). Use `WNDCLASSEXW meta size`, and bind `E_POINTER` (§1.3).
4. Add the cleanup-on-failure tests in §4, especially 1, 3, 6 and 7. Item 7 is cheap to add while phase 13 is fresh.
5. Make the language decision: `defer` + an error-only form, and/or owned COM and RAIIFree handles riding on `deinit` (§2.1–2.2). Add failing factory-function wrappers in bobimport (§2.3).
5a. **[new at f02dcf8]** Make payload enums error types (§2.5). It's a natural follow-on to phase 13, and it gives §1.1 and §3.1 errors that say *which* step failed and *why*.
6. Do the shared freestanding module (`bootInfo`, `Serial`, debug-exit, UEFI tables) and PE records with `@[packed]` + `meta size` (§3.2, §3.5).
