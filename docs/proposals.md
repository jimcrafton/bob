# bob — proposals: `@[noalloc]`, itable dispatch, enums with payloads

Status: draft for discussion, written against the phase 7 tree (`docs/design.md`, `docs/semantics.md`, `src/semantic`, `src/compiler/codegen`, `src/shared/objectModel.h`). Everything here is **[Proposed]** unless marked **[Open]**. Code references were read, not run: I couldn't build the backend, so each proposal lists what to verify first.

**Updated 2026-11-27 for phase 8 part 1.** Since this was written:
- escaping closures, boxed captures and `@[weak]`/`@[unowned]` were built;
- inferred unions were removed (a mixed literal needs a common type or a shared class or protocol);
- `case` entries no longer bind values;
- block types are written in braces (`{ int32, int32 -> bool }`);
- `&`, `|` and `^` were replaced by `and`, `or` and `xor`.

The sections below are corrected to match. **§2 is being built first**, before phase 8's reflection levels, because reflection (`perform:`, the Reflector) is what will keep `bob_msgSend` once protocol sends move to itables (§2.3).

| § | Proposal | Touches | Needs | Size |
|---|---|---|---|---|
| 1 | `@[noalloc]` | new analyzer pass, `.bobi`, small codegen "borrow mode" | nothing (protocol contracts are nicer after §2) | medium (about the size of `analyzerEscape.cpp`) |
| 2 | Itable dispatch for protocols | `objectModel.h`, class emission, one call site in codegen, runtime | nothing | small |
| 3 | Enums with payloads (tagged unions), phase 13 | types, layout, ARC glue, `case`, `.bobi` | nothing | large |

**Recommended build order: §2, §1, §3.** Smallest and most independent first. (Errors, once §3.3 here, were built differently in phase 11, without unions: `design.md` §5.6.) §2 goes into phase 8, ahead of the reflection levels. §1 and §3 are new phases after phase 8.

---

## 1. `@[noalloc]`

### 1.1 Goal
`design.md` §1 requires "no ARC traffic or allocation inside an interrupt handler unless explicitly allowed" and §6.4 plans `@[callconv: interrupt]`, but nothing enforces it. scratch-lang had a `nogc` annotation for this. `@[noalloc]` is the checked version: a promise the compiler verifies, with a call-path explanation when it fails.

Non-goals: a general effect system, lock-freedom or real-time guarantees (`@[nolock]` could reuse the same machinery later), or proving stack depth.

### 1.2 The guarantee
Executing a `@[noalloc]` message, including everything it calls, **never calls the allocator to allocate or free, and performs no retain or release on a heap object.**

The second half matters: a `release` that reaches zero frees, so any owned heap reference that is dropped is a possible `free`. The rule is therefore about ownership, not only about `new`.

### 1.3 Rules inside a `@[noalloc]` body

**R1 — no creation.** No heap object, string or dynamic container is created.

**R2 — borrowed references only.** Values of class, string, dynamic-container and protocol type may be read and passed on, but never *owned*:
- allowed sources: `self`, parameters, field reads, `ifNotNil:` bindings, immortal constants (string literals, constant tables);
- forbidden: storing into a managed-typed field or into a managed-typed local after its declaration (the old value is released); sends whose result is a managed type (results are +1, owned, and released at end of statement), except synthesized field accessors, which are treated as borrowed field reads;
- a managed-typed local initialised from a borrowed expression and never reassigned is an *alias*, not an owner. The generator emits no retain or release for it.

Why borrowing is sound here: nothing in the transitive noalloc call tree can overwrite a managed field (R2 forbids it), so a +0 read cannot be invalidated mid-call. This is the "+0 field reads proven safe" optimisation `design.md` §6.1 already lists as future work, enabled only inside noalloc code.

**R3 — calls must be known noalloc** (table below).

Per operation (names are `SendKind`s from `semanticModel.h`):

| Operation | In `@[noalloc]` |
|---|---|
| arithmetic, comparison, casts, enum / subrange / bit-set ops, fixed arrays (`containerAt`, `containerAtPut` on `array of: T by: E`), records, `case`, loops, inlined blocks (`ifTrue:` family, `to:do:`, `timesRepeat:`, `ifNil:` family, `inlineDo`) | allowed |
| `constantValue`, `metaInfo`, immortal string literals, enum `name` / `printString` | allowed |
| `stringCompare`, `stringView`, `stringViewCount`, `stringByteAt`, `stringIsEmpty`, `stringPredicate`, `charValue` | allowed (borrowed receiver) |
| `newObject` / `constructObject` / `x: C;` **placed on the stack** (the analysis already records these in `model.stackObjects`) | allowed |
| the same, placed on the heap; `copy` | error `sema.noalloc.heapObject`; the note says why it escaped, or suggests `@[stack]` |
| `stringConcat`, `stringSplit`, `stringJoin`, `stringFromUtf8*`, `stringToUtf8`, `stringFromChar`, `printString` on non-enums, `dictionaryKeys`, `dictionaryValues`, non-constant `arrayLiteral` / `setLiteral` | error `sema.noalloc.allocates` |
| `containerAdd`, `containerRemove`, `arrayRemoveLast`, and `containerAtPut` on dynamic arrays, dictionaries, hashtables and sets (may grow, copy on write, or free an element) | error `sema.noalloc.allocates` |
| `directMethodCall`, `superCall`, `classStaticCall`, `vtableCall` | allowed iff **every** implementation the call can reach is noalloc (declared or inferred, see 1.5). The set is already computed for dispatch |
| `dynamicSend` (protocol) | allowed iff the **protocol message** is declared `@[noalloc]` (a contract, see 1.4) |
| `value:` on a block parameter | error `sema.noalloc.unknownTarget` in v1 (the block's effect is unknown). Locally defined blocks are fine: their body is known |
| a block literal with a stack environment (`model.stackBlocks`) | allowed: the environment is a stack record |
| a block literal that becomes a heap closure, or a variable it boxes (`model.boxedLocals`) | error `sema.noalloc.allocates`: the closure and each box are heap objects. The note gives the escape reason from `model.blockEscapes` |
| reading a `@[weak]` or `@[unowned]` field or variable | error under R2: `bobWeakLoad`/`bobUnownedLoad` return a retained (+1) reference. **[Open]** a borrowed weak read that is valid only while nothing can destroy the object |
| `@[extern: "C"]` and `@[unsafe]` messages | must carry an explicit `@[noalloc]`; it is then trusted, not checked. This is the one escape hatch |

### 1.4 Contracts on protocol messages
```
@[protocol] class IrqHandler {
    @[noalloc] msg handle: vector:uint8;
}
```
A message declared `@[noalloc]` in a protocol (or in a superclass) requires every implementation and override to be noalloc, in the same way a signature must match (`sema.overrideMismatch`). Checking is local to the implementer's module, so no whole-program step is needed. This is what makes interrupt vector tables type-safe, and it composes with itables (§2): the witness slot's call site can be proven allocation-free without knowing the target.

### 1.5 Attachment, inference and the interface
- Attachable to a message, a class (all its messages), or a module (default). Innermost wins, as with `@[overflow:]`. `@[allocates]` opts a message out of a class- or module-level default.
- `@[callconv: interrupt]` (phase 9) implies `@[noalloc]`; it is an error to opt out.
- The analyzer computes `mayAlloc` for **every** message with a fixed point over `MessageInfo::calls`, exactly like the escape summaries (`analyzerEscape.cpp`). Declared `@[noalloc]` is then a *requirement*: if the computed effect says "may allocate", report the path.
- **Only declared `@[noalloc]` goes into `.bobi`**, not the inferred effect. Writing the inferred effect would change the fingerprint every time an implementation changed. A declared attribute is sound because it was verified when its own module compiled. Adding the attribute changes the interface (it's in the body text); removing it is a breaking change.

### 1.6 Diagnostics
```
error[sema.noalloc.allocates]: Uart>>handle: is @[noalloc] but may allocate
  uart.bob:31   rx add: b            array 'add:' may grow its buffer
  note: reached via Uart>>handle: -> Uart>>store:
  note: use a fixed array (array of: uint8 by: [0 to: 255]) or make 'rx' a RingBuffer
```
`bobc --explain-effects` (like `--explain-dispatch`) lists every message's computed effect.

### 1.7 Example
```
enum Reg : uint8 { data; status; control; }

class Uart {
    private {
        rx:   array of: uint8 by: [0 to: 255];
        head: uint8;
    }

    @[noalloc] msg onInterrupt {
        b := self readReg: Reg data;       # direct call, must be noalloc
        rx at: head put: b;                # fixed array: no allocation
        head := head wrapAdd: 1u8;
    }
}
```

### 1.8 Implementation steps
1. `analyzerEffects.cpp`: the operation table above keyed by `SendKind`, plus the message-level fixed point. Reuse `calls`, the closed-hierarchy implementation sets, `stackObjects`, `stackBlocks` and `boxedLocals`.
2. R2 checks (managed stores, owned results) and the alias rule.
3. Codegen "borrow mode": skip retain/release for aliases and +0 field reads inside noalloc messages. `stackOnlyLocals` already shows the pattern.
4. Protocol contracts and `override` checks; `.bobi` read and write of the attribute; `--explain-effects`.
5. Optional debug aid: a `--check-noalloc` build wraps every `@[noalloc]` entry in a per-CPU counter and traps in the allocator if it is non-zero. This validates trusted `@[unsafe]` code.

Tests: `tests/programs/run/noalloc*.bob` (positive, including a stack object and a fixed-array ring), `semanticTests.cpp` negative cases for each diagnostic code, a two-module test for the `.bobi` round trip.

### 1.9 Open
- **[Open]** Borrowed *returns*: `@[borrowed] msg current -> Part` (result aliases `self` or a parameter) would let more code qualify. v1 allows only synthesized accessors.
- **[Decided 2026-12-11, D2 in `roadmap.md`]** Blocks and `@[noalloc]`, after a look at Clang's `nonallocating`, D's `@nogc`, Nim's `effectsOf` and Swift's `rethrows`:
  - **Block parameters are pass-through.** In a message declared `@[noalloc]`, calling a block-typed parameter is allowed, and every caller must pass a noalloc block: a literal whose body checks, or a value of a noalloc block type. It's sound because a noalloc body can't store the block. The declared `@[noalloc]` in `.bobi` carries this across modules, so no new syntax is needed. Inside a module, the same per-parameter summary is inferred for undeclared messages, as `paramEscapes` is.
  - **Stored blocks need a noalloc block type.** `@[noalloc]` is an attribute on the block type: named (`@[noalloc] type ByteHandler := { uint8 };`, the recommended form) or inline (`f:[@[noalloc] { uint8 }]`). A noalloc block converts to a plain one, never the reverse. A noalloc block type is stricter than its shape, so it isn't a pure alias. It's written to `.bobi`.
  - **Every other call through a block is an error inside noalloc code**: a block field, or a local or result of plain block type (`sema.noalloc.unknownTarget`).
  - The same pattern serves `@[fails: E]` on block types (phase 20): a failing-block parameter is then like Swift's `rethrows`.
- **[Open]** Whether non-atomic refcounts for single-core early boot belong here or as a separate per-module attribute.
- **[Open]** The allocator guard build of §1.8 step 5. It's a separate build of the runtime and can't be a `--check-*` flag (the repository keeps test code out of the app).
- **[Open]** Reading a `@[weak]` reference without retaining what it finds. For now it's an allocation in noalloc code.

### 1.10 As built (phase 16, 2026-12-11)
`semantics.md` § `@[noalloc]` is the spec. It differs from the sections above in these ways:
- **`@[unsafe]` bodies are checked too.** Only declarations are trusted: a C import or an imported message declared `@[noalloc]`. An unsafe body can say so by calling such a declaration.
- **Interrupt handlers lost two old rules:** sending through a vtable is fine when every implementation in the unit is clean, and string literals, stack objects and stack blocks are fine. C imports in handlers now need `@[noalloc]` like everywhere else.
- **Borrow mode covers every clean message, declared or inferred, that runs none of its block parameters.** A pass-through message keeps its retains, because ordinary callers may hand it a block that drops what it reads. "Clean" includes no owned results, so every value in a borrowed function is a +0 alias, and the step 3 alias rule needed no separate analysis.
- A built-in send whose result is a new reference counts as an allocation unless it's on the short list of sends that answer an existing one (`at:`, `first`, the string views…). The first version missed runtime results such as `File readText:` and leaked them in borrowed functions.

## 2. Itable dispatch for protocols

**Status 2026-11-27: Stages 1 and 2 built** (all of §2.6). **Stage 2:**
- instance messages are `(self, args…)`;
- each method-table entry points at a thunk `<symbol>.msgSend(self, selector, args…)` that drops the selector and tail-calls the message;
- `tests/reflectionTests.cpp` JITs a class and calls it through `bob_msgSend`, for its own message and for an adopted protocol default.

Thunks are emitted only for classes at reflection level `invoke` (design §9). Below that, the method table lists selectors without implementations (`identity`, `introspect`) or is empty (`none`).

**Stage 1:** Every protocol send uses an itable, and the record-return restriction is lifted. `tests/programs/run/itables.bob` covers:
- a protocol message returning a record;
- a refinement upcast;
- defaults calling defaults;
- conformance through a superclass, with an override;
- an array of a protocol type.

The modules test covers dispatch across modules.

What changed from the draft:
- `BobProtocol` is `{name, messageCount}`: the conformance list holds the whole transitive set, so the lookup never needs `parents`.
- The conformance list is unsorted, and `conformanceCount` reuses the old `reserved` field. `cache` stays at offset 48, so `msgSend.asm` is unchanged. `conformances` is at 56 and the vtable moves to 64.
- §2.2 said LLVM could hoist the lookup out of loops; as first built, it didn't. The call in the loop body could change memory, so LLVM reloaded `isa` and called the lookup again on every iteration. The fix:
  - the `isa` and witness-table loads carry `!invariant.load` (a class never changes and tables are constant);
  - each send inlines a check of the class's **first** conformance entry. A protocol-send receiver always has one, so the read is always valid;
  - any other entry goes to the runtime `bobWitness`, declared `memory(none) willreturn nounwind`, which scans the list and traps on "not found".

**Microbenchmark** (300M sends, `-O2`, best of 5, against the committed tree's `bob_msgSend`):

| | itable | `bob_msgSend` | vtable (tier 1v) |
|---|---|---|---|
| one receiver in a loop | 288–290 ms | 352 ms | 287–291 ms |
| two classes alternating, protocol first or second in each list | 1183–1213 ms | 1206–1210 ms | — |

The gate in §2.6 passes:
- with one receiver, an itable send costs the same as a vtable send, and about 18% less than `bob_msgSend`;
- with polymorphic receivers it's a tie (the spread is run-to-run noise, before and after Stage 2). The scheme without invariant loads and without the inline first-entry check measured 711 ms on the first row.

### 2.1 What exists today
A send through a protocol-typed value is `SendKind::dynamicSend`, lowered to `bob_msgSend(self, selector, args…)` (`codeGenerator.cpp` around the `msgSendFunction_` call). The MASM routine probes a per-class `BobMethodCache`, and on a miss calls `bobMsgSendLookup`, which walks `methods` up the superclass chain and fills the cache. Every instance message takes `(self, selector, params…)`.

Costs, in order of importance for a kernel language:
1. **Mutable dispatch state.** The cache is written at run time, lazily, and the miss path walks tables. That is a problem in interrupt handlers and on multiple cores.
2. **It is on the hot path of the cross-module extension point.** Protocols are how modules extend each other (`design.md` §5.4).
3. **MASM, Win64-only,** sits in that path.
4. **A restriction nobody wants:** `analyzer.cpp` (`analyzeInstanceSend`, the `info->isProtocol` branch) reports "a protocol message that returns a record" as unsupported for every protocol send. My reading, not verified: on Win64 a hidden struct-return pointer takes RCX, displacing `self` from where the tail-jumping `bob_msgSend` expects it.
5. The selector argument is passed to every method but dispatch is static elsewhere. **Checked 2026-11-27:** no generated body reads it, so dropping it (§2.4) is safe.

Static typing makes dynamic selector lookup unnecessary here: the conformance set of every class is known when its module compiles.

### 2.2 Design
**Protocol descriptor**, one per protocol, `linkonce_odr`, identity by address (the same trick selectors already use):
```c
struct BobProtocol {
    const char*              name;
    uint32_t                 messageCount;   // including inherited protocols' messages, which come first
    uint32_t                 parentCount;
    const BobProtocol* const* parents;
};
```
**Witness table**, one per (class, protocol) pair, read-only data: an array of `messageCount` function pointers in the protocol's canonical slot order.

**Conformance list** in the class:
```c
struct BobConformance { const BobProtocol* protocol; void* const* witness; };
// BobClass gains:  const BobConformance* conformances;  uint32_t conformanceCount;  (sorted by protocol address)
```
`classVtableOffset` in `abi.h` moves from 56 to match (or reuse the `cache` slot once nothing else needs it). The value stays a **thin pointer**: protocol-typed references remain one pointer, so fields, optionals (nullable pointer), `BobElementType` and ARC are untouched.

**Call site** (replaces the `dynamicSend` branch only):
```
%isa = load ptr, ptr %self
%w   = call ptr @bob.witness(ptr %isa, ptr @protocol.Shape)   ; readonly, nounwind, speculatable
%fn  = load ptr, ptr (gep %w, slot*8)
%r   = call %fn(ptr %self, args...)                            ; typed indirect call
```
`bob.witness` scans `conformances` linearly for small counts and binary-searches larger ones; "not found" traps and cannot happen in well-typed code. Because it is a pure read of immutable data, LLVM can hoist it out of loops.

### 2.3 Rules
- **Slot order:** parent protocols' messages first, then the protocol's own in declaration order. Adding or reordering required messages changes the protocol's interface and fingerprint, so importers recompile. That is the existing Pascal-style rule.
- **Defaults:** a class that doesn't override gets the protocol default (`bob.<Protocol>.<selector>`, which already exists) in its slot. Defaults that send to `self` use the itable again.
- **Inheritance:** a subclass gets its own witness table per protocol in its transitive conformance set, resolved to its own overrides. (Tables are small and in `.rdata`.)
- **Refinement:** `Scalable inherits Shape` has Shape's slots as a prefix, so a Scalable-typed value sends Shape messages through Scalable's table. A class conforming to Scalable also lists Shape, aliasing the same array.
- **Cross-module:** a class conforms through its own module's `implements`, so the list is complete when that module compiles. Retroactive conformance from another module is already unsupported (`extends` on imported classes). **[Open]** the future hook is a link-section registry (`.bobconf$…`) consulted only when a class's own list misses.
- **Reflection:** `bob_msgSend` and the method table stay for `perform:` and dynamic loading (design §9). With `@[reflect:]` at "none", the selector table need not be emitted at all, which matches the "metadata that isn't emitted doesn't exist" rule. Phase 8's reflection levels are designed on top of this, so they come after §2.
- **`--explain-dispatch`:** report `tier 2 (itable Shape slot 0)`; `perform:` is `tier 3`.

### 2.4 Optional follow-up: drop the selector parameter
Stage 2 of the migration removes `selector` from instance-message signatures (smaller code, one register back) and gives reflection small generated thunks `(self, sel, args) -> direct(self, args)`, emitted only for classes whose reflection level needs them.

### 2.5 What this unlocks
- Protocol messages that return records (remove the `unsupported` at `analyzer.cpp` ~line 807, after verifying the sret theory with a test).
- No mutable state in dispatch, so it is safe from interrupt handlers and SMP.
- Tables are read-only, so a kernel can place them in ROM or protect them.
- `@[noalloc]` contracts (§1.4) can be proven across a protocol call.
- MASM leaves the hot path, so the dispatch core becomes portable LLVM IR.

### 2.6 Implementation steps and tests
1. Runtime/ABI: `BobProtocol`, `BobConformance`, `bob.witness`, offsets in `abi.h`.
2. Codegen: emit descriptors and per-class witness tables where the class info is emitted; replace the `dynamicSend` branch. Keep ABI `(self, selector, …)` in this step so it is a drop-in change.
3. Lift the record-return restriction; add tests.
4. (Stage 2) drop `selector`, add reflection thunks.

Tests: existing `polymorphism.bob` unchanged and passing; new run programs for a protocol returning a record, refinement upcast, defaults calling defaults, an array of a protocol type, and a two-module implementation (`tests/programs/modules`). Gate: every run program leak-free at `-O0` and `-O2`. Add a small microbenchmark (protocol send in a loop, old versus new) before committing to the claim that it is no slower.

### 2.7 Alternatives considered
- **Fat pointers** (`{object, witness}`, as in Swift, Go and Rust): fastest call, no lookup. But every protocol-typed field, element, optional and ARC operation changes shape. Defer; the thin-pointer scheme can be upgraded later without changing the language.
- **Global dense protocol ids assigned at link time:** gives O(1) tables but needs whole-program knowledge, which separate compilation lacks.
- **Keep the cache and make it thread-safe:** still needs allocation and a slow path in interrupt context.

---

## 3. Enums with payloads (tagged unions), phase 13

**[Decided 2026-12-09]**, question by question with the user. Errors were once part of this section (`throws` / `try`); phase 11 built error handling differently and without unions (`design.md` §5.6), so that part is gone.

### 3.1 Why
Inferred unions were removed on 2026-11-27 (`design.md` §4.5): the type appeared unasked and couldn't be written down. `@[union] record` (P12-04) is an untagged C overlay: it doesn't know which field is live, so reads need `unsafe`, and it holds plain data only. Data that is "one of several shapes" (driver request queues, IPC messages, device events, state machines whose states carry data, tokens and AST nodes) therefore has no safe form: a kind enum plus an `@[union] record` is unchecked, a record with every field wastes space, and a class hierarchy allocates, dispatches dynamically and isn't exhaustive. A payload enum gives safe access through `case`, exhaustiveness, managed payloads, and value semantics with no allocation.

### 3.2 Declaration and construction
An enum member may carry one payload. There's no `union` keyword: "union" stays with C overlays.
```
enum Token {
    number: int64;
    word:   string;
    open;
    close;
}
enum Request : uint8 { read: IoArgs; write: IoArgs; flush; eject: string; }   # `: T` stores the tag

t := Token number: 42;           # an untyped literal adopts the payload type
u := Token open;
```
- At most one payload per member; several values go in a record.
- **An enum with any payload member isn't an ordinal type:** no `:= value`, `succ`/`pred`, `value`, `ordinal`, `fromValue:`, `first`/`last`, `set of:`, enum-indexed arrays or `for c in`. Each is one diagnostic naming the payload member. `count`, `name` and `case` stay.
- `extends` works as for other enums; `self` is the value.

### 3.3 Matching
`case` with its exhaustiveness rule. An entry's block may bind the payload:
```
case t of {
    Token number: { [n] total := total + n; }
    Token word:   { [w] names add: w; }
    Token open, Token close: { depth := depth + 1; }
}
```
- The parameter is optional.
- A multi-label entry binds only when every label has the same payload type; otherwise an error names the labels. Payload-less labels share entries freely. `else` never binds.
- The binding is a read-only copy. A payload changes only by building a new value.
- A record payload is read through its fields (`a.sector`); there are no destructuring patterns.
- `sema.invalidCaseBinding` stays for every other subject.

### 3.4 Queries
- `t is: Token open` and `t is: Token number` give `bool`. The argument-less member form (`Token number`) is valid only as a `case` label and as the argument of `is:`.
- Each payload member gets a generated query: `t number` gives `int64?`, nil when `t` is another member, so `(t word) ifNotNil: { [w] … }` works. Payload-less members get none.
- A payload member named like a message every payload enum answers (`name`, `printString`, `count`, …) is `sema.memberNameClash`.

### 3.5 Payload types
- **Anything a local variable can hold:** objects, strings, containers, optionals, records, blocks, other payload enums.
- The compiler generates copy (retain by tag) and destroy (release by tag) per enum; containers use the existing `BobElementType` callbacks. Built in this phase, not as a later step.
- The rules for the places that hold it apply **transitively**, as for optionals: a record may hold a payload enum only if no payload is a reference (`sema.referenceInRecord`, naming the member); it's shareable between tasks only if every payload is; C signatures and `@[union] record` fields take it only if every payload is plain data; compile-time constants when every payload is embeddable (built 2026-12-10, so strings and containers too).

### 3.6 Recursion
An enum that contains itself by value (directly, through an optional, a record or a fixed array) is `sema.recursiveEnum`; the message names the path (`Expr → negate → Expr`) and suggests a class or a container. Through a class field, a container or a block it's fine. There's no automatic boxing and no `@[indirect]`: like C, C++ and Rust, a self-containing value type is refused and the reference is written explicitly.

### 3.7 Default value
A payload enum with no initializer is its **first declared member with a zero payload** (tag 0, zeroed bytes, which is what the zeroing allocator gives). When that payload has no zero value (an object or a block):
- a local needs an initializer (`sema.missingInitializer`, hint: put a payload-less member first);
- a class field becomes a required constructor argument;
- a fixed array or record field of it is an error, as for those types today.
The guide's convention: declare the "nothing yet" member first (`idle`, `none`).

### 3.8 Equality, printing, reflection, interfaces
- `=` / `<>`: same member and equal payloads, only when every payload type has `=` (numbers, `bool`, `char`, enums, strings, optionals of those, objects by identity, payload enums that qualify). Otherwise `sema.notComparable`, naming the member. Records gain this when records get `=`. No ordering.
- A hashtable key, set element and `includes:` argument when `=` can compare it (added 2026-12-10 with generated hash functions).
- `printString` gives the source form (`Token number: 42`, `Token word: "hi"`, `Token open`) when every payload is printable, else `sema.notPrintable`; interpolation follows. `t name` always works and gives the member name without allocating.
- Layout `{ tag, payload }`: the tag first (the smallest unsigned type that fits, or the declared one), the payload at the largest member alignment and size. `meta size`, `meta alignment` and `layout.cpp` get the case.
- Interfaces write the declaration as written.
- `T?` stays built in. A mixed literal stays `sema.mixedElementTypes`; it never infers a payload enum.

### 3.9 Rejected alternatives
- **A `union` keyword:** two "unions" (safe tagged and unsafe `@[union] record`) that behave oppositely.
- **Plain-data-only first version:** rules out `word: string`, the most natural payload.
- **Record rules for payloads (no objects):** rules out `connected: Socket`, sending state machines back to class hierarchies.
- **Automatic boxing or `@[indirect]` for recursion:** C, C++ and Rust refuse self-containing value types too; the reference stays explicit.
- **Destructuring patterns in labels:** more syntax for little gain; can come later if real code needs it.
- **Case only, no queries:** one-member tests become `case` statements with `else`.

### 3.10 Build steps
1. **P13-01** Declaration, construction, the non-ordinal rule, layout and `meta`, `.bobi`; plain-data payloads. **[Built 2026-12-09]**, with the recursion check moved up from step 4 so layout can't loop.
2. **P13-02** `case` with binding, exhaustiveness and the multi-label rule; `is:` and the payload queries. **[Built 2026-12-09]**, with `sema.memberNameClash`.
3. **P13-03** Managed payloads: copy and destroy by tag, containers, optionals, class fields; the transitive record, sharing and C rules; defaults and required fields. **[Built 2026-12-09]**; compile-time constants of payload enums stay unsupported (the compile-time evaluator doesn't build them yet).
4. **P13-04** `=` / `<>`, `printString` and interpolation, `name`, recursion check, `extends`. **[Built 2026-12-10]**; the recursion check was built in step 1 and `extends` already worked. Bit sets, pointers and handles also count as comparable payloads; string payloads print quoted but unescaped.
5. **P13-05** Docs (`semantics.md`, `grammar.md` if the parser changes, `bob.md`), run programs leak-free at `-O0` and `-O2`, a payload enum across a module boundary. **[Built 2026-12-10]**, together with keys, sets, `includes:` and compile-time constants of payload enums; the module test runs a static module and a bob DLL.

Tuples (`[int32, string]` results, still `unsupported`) are separate work.

---

## 4. Not verified
- No backend build or test run; claims about current behaviour come from reading the code and docs.
- The Win64 sret explanation in §2.1 is my inference; step 3 of §2.6 should start with a test that reproduces the restriction.
- I did not read the parser's case-label code in detail for §3.2, only the grammar document.
- The performance comparison in §2.6 is a gate, not a measurement.
