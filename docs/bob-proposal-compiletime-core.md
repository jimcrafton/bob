# bob: the compile-time core — detailed design

> **Renumbered 2026-12-29.** §12's phases from 31 on are this document's own numbers. `docs/roadmap.md` has them as:
>
> | Here | Roadmap |
> |---|---|
> | 29 | Phase 29, built; `roles.bob` is P37-03 |
> | 31 `core.streams`, `core.text` | Phases 37 (`@[runtime:]`) and 38 |
> | 32 `core.containers` | Phase 39, with `=` and `hash` from phase 36 |
> | 33 `core.time`, `core.machine.x64`, `core.console`, `core.tasks`; timers | Phase 41 |
> | 34 literal and constant hooks | Phase 42 |
> | 35 the library `io` | Phase 43 |
> | "later": derived messages | P40-05 |
> | "later": the rest | The backlog (roadmap §4) |

Written 2026-12-12 against `main` at `73302ee` (P19-05, D7 built). This takes PC Part 4 and roadmap phase 29 further, from the scalars to **every built-in type and core class**. Code uses the D7 parameter syntax and D16 (a send with no declared result answers its receiver).

**Status 2026-12-26 (`4678a92`):** the core itself isn't built; phase 29 hasn't started. What has changed underneath it:
- **Phase 23 is done,** so `@[mutating]` and write-back through accessors exist. `incr`/`decr` are built into the compiler until phase 29 moves them here.
- **D4 is built:** `return` in a block leaves the block. So §5.3's second condition ("lexical `return`") won't be met, and `if` is a statement and an expression instead. The `ifTrue:` family and `not` are gone (`isFalse`), and blocks run with `run:`, not `value:`.
- **`for … in` over a class's own `do:`** exists (D19), with a block that answers `bool`. The `do:` hook in §6.2 has to match that.
- **Generics have been decided** (`bob-proposal-generics.md`). They replace design §4.5's type-returning messages, which §5.6, §13 (C2) and §14 refer to. Generic `extends array of: T` may also make `Element`/`Key`/`Value` unnecessary: revisit C2 before phase 32.

**Revised 2026-12-12 (user's call): no generics of any kind in the core.** The first draft proposed type families (`extends integer`) with a core-only `Self` type. Those are dropped. The core writes each primitive type's messages out explicitly, as user code would, and a check in the core build keeps the copies consistent (§5.1, §10). Hooks are found by selector and shape, not through protocols that would need a `Self` type (§6.2).

**Revised 2026-12-14:** a rule for what goes in the core and what goes in an explicitly imported standard library (§2.3); the layers revised accordingly (`core.time`, `core.machine.*`, `core.streams`, `core.console`; `File` moves to the library `io`); timers placed after phase 30 (§5.9). Streams have their own proposal, `bob-proposal-streams.md`.

---

## 0. In one paragraph
The core is a set of ordinary bob modules that ship with `bobc`. The compiler loads them before any user unit. Each module declares the messages of built-in types and core classes with `extends …` and `class …`. Each message's body is one of three kinds: a compiler **intrinsic**, a function in the **runtime**, or **bob code**. Some core messages are **compile-time hooks**. The analyzer calls them during compilation to settle questions it now answers in C++, such as how a literal converts, what `for … in` means on a type, how a value prints, or whether a constant is valid. The core is precompiled once into a cached **image**. That image holds the interface, a host object for the compile-time JIT, and a target library per profile. The compiler keeps only what can't be expressed as a message: representations, the intrinsic set, statements, resolution and the analyses.

---

## 1. What the core contains
Three kinds of thing, kept apart:

| | What | Who uses it | Example |
|---|---|---|---|
| **Declarations** | selectors, parameter and result types, attributes | the analyzer, tools, reflection, `.bobi` | `msg + (other: int32) -> int32` |
| **Bodies** | how a message runs: an intrinsic, a runtime function, or bob | codegen, and the compile-time evaluator | `succ { return self + 1; }` |
| **Hooks** | messages with an agreed selector that the compiler relies on for a role | the analyzer, and code it generates | `fromIntegerLiteral:`, `do:` for `for … in` |

Declarations and bodies are what phase 29 already plans for scalars. Hooks are new here. They are what makes the core *compile-time* and not just a library written in bob.

---

## 2. Source layout and loading

### 2.1 Files
```
src/core/
  scalar/     integers.bob reals.bob bool.bob char.bob enums.bob pointers.bob
  time/       duration.bob clock.bob
  machine/
    x64/      cpu.bob ports.bob             # one directory per architecture
  streams/    streams.bob fixedStream.bob   # protocols, IoError, the allocation-free stream
  text/       string.bob views.bob stringStream.bob byteBuffer.bob
  containers/ array.bob dictionary.bob hashtable.bob set.bob slice.bob optional.bob tuple.bob
  console/    console.bob
  tasks/      task.bob pool.bob mutex.bob semaphore.bob atomic.bob
  roles.bob                 # the role table (§6)

lib/                        # the standard library (§2.3): explicit import, no privileges
  io/         file.bob fileStreams.bob paths.bob directories.bob
```
- **Readable files in the repository** (this settles phase 29's open question). Go-to-definition opens them. The Book of Bob quotes them. The test suite compiles them.
- Each directory is one **layer**, a module or group of modules:

| Layer | Depends on | Allocation | Profiles |
|---|---|---|---|
| `core.scalar` | — | none (`@[noalloc]` checked) | all, always loaded |
| `core.time` | scalar | none | all (freestanding: the `Platform nanoseconds` hook, or the timestamp counter) |
| `core.machine.<arch>` | scalar | none | all; the **target** picks the directory |
| `core.streams` | scalar | none | all |
| `core.text` | scalar, streams | heap | hosted; freestanding with a heap |
| `core.containers` | scalar, text | heap | as text |
| `core.console` | streams, text | none for writing | all (freestanding: through the `write:` hook, as today) |
| `core.tasks` | scalar, time, containers | heap | hosted; kernel profile later |

- The **profile** picks the layers, and the **target** picks `core.machine`. A UEFI program that uses a string builder gets `sema.unknownMessage` with a note ("StringStream is in core.text, which the uefi profile doesn't load"), not an unresolved symbol at link time.
- An ARM port adds `core/machine/arm64/` with its own `Cpu`. There's no conditional compilation inside one file: the architecture is a choice of layer.

### 2.2 Loading
1. The driver reads the profile and target, then looks up the cached image (§8) for that key.
2. Cache hit: the analyzer loads the core's semantic model from the image, as it loads an imported `.bobi` today. Miss: it compiles the layers in dependency order, then writes the image.
3. The core's declarations are in scope in every unit with no `import`. Core module names never appear in user code.
4. User units are analysed next. `extends int64 { … }` in user code adds to the core's declarations. It can't replace them (`sema.extensionClash`, unchanged).

### 2.3 Core or library: the rule
Something belongs in the core only if at least one of these holds:
1. it needs a core privilege (§4): an intrinsic, a `@[runtime:]` binding, or a role;
2. one of the compiler's analyses knows about it (tasks, `@[shareable]`, interrupts, noalloc, locks, the unsafe checks);
3. a hook refers to it (`printOn:` takes a `WriteStream`, so that protocol is in the core).

Everything else goes in the **standard library**: ordinary bob modules in `lib/`, shipped and versioned with `bobc` but **imported explicitly** (`import io;`), with **no privileges**. They're written exactly as a user's library would be, binding to native code through `@[extern:]` and unsafe regions where they must. That makes the library a second worked example, of writing a library over a platform, next to the core's example of giving types behaviour.

This is the Object Pascal split the unit model already follows (design §11.5): Delphi's `System` unit is implicit and tied to the compiler; `SysUtils` and `Classes` are units you `uses`. Rust's `core` / `alloc` / `std` is the same idea. Smalltalk put everything in the image, which is what the rule avoids.

| Thing | Where | Rule |
|---|---|---|
| Numbers, `bool`, `char`, pointers | `core.scalar` | 1, 2 |
| `Duration`, `Clock` | `core.time` | 2 (`Task wait:`, lock timeouts) |
| `Cpu`, ports | `core.machine.<arch>` | 1, 2 (unsafe, interrupts) |
| `WriteStream`, `ReadStream`, `IoError`, `FixedStream` | `core.streams` | 3 |
| `string`, views, `StringStream`, `ByteBuffer` | `core.text` | 1, 3 |
| Containers | `core.containers` | 1, 2 |
| `Console` | `core.console` | 2 (traps, `writeTrace`, collected compile-time output) |
| `Task`, `Pool`, locks, atomics; timers after phase 30 | `core.tasks` | 2 |
| `File`, file streams, paths, directories | library `io` | none |
| Environment, arguments, processes; sockets; formatting; JSON | library, later | none |
| Kernel timers (APIC), serial ports, page tables | the kernel's own code | none: ordinary bob over `Cpu` and `@[interrupt]` |

---

## 3. Bodies: three kinds of binding

| Binding | Written | Runs at compile time by | Runs in the program as |
|---|---|---|---|
| **Intrinsic** | `@[intrinsic: "int.add"] msg + (other: int32) -> int32;` | the analyzer's constant folder (no JIT) | inline LLVM instructions |
| **Runtime** | `@[runtime: "bobStringSplit"] msg split: (sep: string) -> array of: string;` | calling `bobrtHosted`, already linked into `bobc` | a call into `bobrt` |
| **bob** | `@[inline] msg succ -> int32 { return self + 1; }` | the persistent core JIT (§7) | ordinary code, usually inlined |

- **`@[runtime:]` is new and core-only.** It is *not* `@[extern: "C"]`. It needs no unsafe region, isn't reached through a stub, and works at compile time, because the hosted runtime is linked into the compiler. It's the safe, typed declaration of a runtime entry point that today is reached only from codegen special cases.
- **Over time, runtime bindings become bob.** Many runtime functions (string predicates, `split:`, `join:`, printing integers) can be rewritten in bob once the core exists. That moves code out of C++ and makes it noalloc-checkable. It's optional, one function at a time, and the IR or benchmark has to stay the same.
- **Intrinsic names are namespaced:** `int.*`, `uint.*`, `real.*`, `bool.*`, `ptr.*`, `port.*`, `atomic.*`, `vec.*`, `conv.*`, `control.*`. The compiler's intrinsic table is the contract between `bobc` and the core. A core that names an intrinsic the compiler doesn't have is `core.unknownIntrinsic`. A version mismatch can't happen, because the core ships with the compiler (one version).

### 3.1 How overflow modes meet intrinsics
`+` on integers has to keep following `@[overflow: trap|wrap|saturate]` at the **send site**, and `sema::cannotOverflow` has to keep dropping checks it can prove unnecessary.
- `int.add` is **mode-polymorphic**. The intrinsic means "add under the mode in force where this send is written". Codegen picks `add nsw`+check, `add`, or the saturating intrinsic, exactly as `SendKind::arithmetic` does today.
- **Inlined bob bodies are transparent to the mode.** `succ { return self + 1; }`, sent inside `@[overflow: wrap]`, wraps. A core body never sets a mode of its own unless it says so (`@[overflow: wrap] msg hashStep: …`).
- **Explicit forms** are separate intrinsics with fixed modes, for code that needs one whatever the context: `int.add.wrap`, `int.add.sat`, `int.add.trap`. They're exposed as `wrappingAdd:`, `saturatingAdd:`, `checkedAdd:` (the last answers an optional of the receiver's type, `int32?` on an `int32`).
- **Range analysis** looks at the intrinsic, not the selector. So a user extension's `self + 1` gets the same proof as `succ`.

---

## 4. Core privileges, kept short
The core is meant to be the model for user types, so it should need as little that users can't do as possible. What it needs:

1. **`@[intrinsic:]` and `@[runtime:]`** bindings.
2. **Extending types users can't extend:** containers, optionals, pointers, slices, blocks, tuples (`sema.cannotExtend` for users stays).
3. **Binary operators in extensions** (users declare operators only on their own classes and records; extensions can't, today).
4. **`Element`, `Key`, `Value` inside container extensions** (§5.6). These are *names for a container's own element type*, the static equivalent of `a meta elementType`. They are not type parameters: nobody instantiates them, and users can't declare new ones. This is the one place the core needs a name it can't spell, because the built-in containers already have inferred element types. Decision C2.
5. **`@[role:]`** (§6).

There are no type families and no `Self` type. Every primitive type is extended by name.

**Everything else is open to users.** That includes `@[mutating]`, `@[inline]`, `@[pure]`, `@[noalloc]` and the hooks (§6.2), so the core really is the example. The privileges apply to modules compiled with `--core`, which only the build of `bobc` uses. They are checked (`core.privileged` elsewhere), so a user can't turn them on.

---

## 5. Declaring each type

### 5.1 Integers: written out per type
Each integer type gets its own `extends`, written as a user would write one. The file is grouped by type, with a short header per group:
```
module core.scalar, 1.0.0
{
    # ---- int32 ------------------------------------------------------------
    extends int32 {
        @[intrinsic: "int.add"]      msg + (other: int32) -> int32;
        @[intrinsic: "int.sub"]      msg - (other: int32) -> int32;
        @[intrinsic: "int.mul"]      msg * (other: int32) -> int32;
        @[intrinsic: "int.div"]      msg / (other: int32) -> int32;     # traps on zero and MIN / -1
        @[intrinsic: "int.lt"]       msg < (other: int32) -> bool;
        @[intrinsic: "int.neg"]      msg negated -> int32;
        @[intrinsic: "int.add.wrap"] msg wrappingAdd: (other: int32) -> int32;

        @[inline, pure] msg succ -> int32 { return self + 1; }
        @[inline, pure] msg pred -> int32 { return self - 1; }
        @[mutating, inline] msg incr { self := self + 1; }
        @[mutating, inline] msg incr: (n: int32) { self := self + n; }
        @[inline, pure] msg max: (other: int32) -> int32 { if (self > other) { return self; } return other; }
        @[inline, pure] msg abs -> int32 { if (self < 0) { return self negated; } return self; }
        @[inline, pure] msg gcd: (other: int32) -> int32 { return (self asInt64 gcd: other asInt64) asInt32; }
    }

    # ---- int64 ------------------------------------------------------------
    extends int64 {
        …the same declarations with int64…
        @[pure] msg gcd: (other: int64) -> int64 { … the one real implementation … }
    }

    # ---- uint8 ------------------------------------------------------------
    extends uint8 {
        …the same, minus negated and abs…
        @[inline, pure] msg isAscii -> bool { return self < 128; }
    }
    …
}
```
- **Repetition is accepted.** Most lines are one-line intrinsic declarations, so ten copies are long but plain, and each reads exactly like user code. That's the point of the core: it's the worked example of giving a type behaviour.
- **Larger bodies are written once.** Anything with real logic (`gcd:`, printing, parsing) is implemented on the widest type of its signedness (`int64`, `uint64`). Narrower types call through with conversions, which inlining removes. So a bug is fixed in one place.
- **Mixed widths** (`int32 + int64`) are settled by the existing lossless-widening conversions *before* lookup, so each type only declares operators with its own type. The conversion table stays in the compiler with literal typing.
- **Type-specific messages** (`isAscii` on `uint8`, `negated` and `abs` only on signed types) go in that type's group.
- **Copies are checked, not trusted:** the core build verifies that types meant to match answer the same selectors with matching shapes (§10). A message added to `int32` but forgotten on `int16` fails the build of `bobc`.

### 5.2 Reals, `char`, conversions
- Reals: `extends real32` and `extends real64`, written out the same way, with `real.*` intrinsics. `sqrt` is the `real.sqrt` intrinsic (today's `squareRoot` kind).
- Conversions are messages declared on each source type: `asInt64`, `asReal64`, `asUInt8` … through `conv.*` intrinsics with their range traps. The checked, explicit-only rule (design §7.3) stays exactly as it is. The core just declares it.

### 5.3 `bool` and the control forms
```
extends bool {
    @[intrinsic: "bool.not"] msg not -> bool;
    @[intrinsic: "control.and"] msg and: (rest: { -> bool }) -> bool;   # short-circuit
    @[intrinsic: "control.if"]  msg ifTrue: (yes: { }) ifFalse: (no: { });
}
```
- **At first** the control forms stay intrinsics (`inlineIf`, `inlineToDo`, `inlineTimesRepeat`, `inlineIfNil` today). They're *declared* in the core so tools and reflection see them, but codegen is unchanged.
- **Later** they can be real bob bodies, but that needs two things the language doesn't have yet:
  1. **Guaranteed inlining with non-escaping block parameters** (`@[inline]` plus `@[noescape]` on the parameter), so `ifTrue:` costs nothing and its block never becomes a closure.
  2. **Lexical `return` from a block** (a priority in the 4531dab syntax review), so `return` inside `ifTrue: { … }` leaves the user's message, not `ifTrue:`.

  When both exist, `ifTrue:ifFalse:` becomes `{ if (self) { yes value; } else { no value; } }`. That's the Smalltalk ideal, and a good showcase for the Book.

### 5.4 Enums, subranges, distinct types, opaque handles
These types are declared by users, one at a time, so the core can't write their messages out in advance: there's no `extends Color` in the core. Their messages (`value`, `ordinal`, `succ`, `pred`, `name`, `fromValue:`) **stay generated by the compiler** for each declaration, as today (`enumSucc`, `enumName`, `subrangeFromValue`, `distinctValue` …).
- The core *documents* them in a comment block in `enums.bob`, so go-to-definition lands on a description, but they aren't bob declarations.
- Payload enums and tuples generate `bob.equals.N`, `bob.hash.N` and `bob.print.N` per type today. They keep doing so. If compile-time splicing arrives (§6.3), these could become generated bob instead of generated IR. That isn't needed for anything here.

### 5.5 Strings
`extends string` declares the 15 string kinds: `+`, comparisons, `isEmpty`, `startsWith:`, `split:`, `join:`, `toUtf8`, `fromUtf8:` and the views. Most are `@[runtime:]` at first. Predicates and views (`bytes`, `codepoints`, `graphemes`) are good first candidates to become bob.

### 5.6 Containers: `Element`, `Key`, `Value`
`array`, `dictionary`, `hashtable` and `set` already have inferred element types (design §4.5), so their messages need a way to say "this container's element type". The core uses `Element`, `Key` and `Value` for that, and nothing else:
```
extends array {
    @[intrinsic: "array.count"]          msg count -> int64;
    @[intrinsic: "array.at", pure]       msg at: (i: int64) -> Element;          # traps out of range
    @[mutating, runtime: "bobArrayAppend"] msg add: (e: Element);
    @[mutating, intrinsic: "array.atPut"] msg at: (i: int64) put: (e: Element);
    @[inline] msg isEmpty -> bool { return self count = 0; }
    @[inline] msg do: (body: { Element }) { for e in self { body value: e; } }
    @[inline] msg inject: (start: Element) into: (f: { Element, Element -> Element }) -> Element { … }
}
extends hashtable {
    @[runtime: "bobTableAt"] msg at: (k: Key) -> Value?;
    @[mutating, runtime: "bobTablePut"] msg at: (k: Key) put: (v: Value);
}
```
- **What `Element` is and isn't.** It names the element type of the receiver, the way `a meta elementType` does. It isn't a type parameter: there's no `of: T` to fill in, no constraint syntax, and users can't introduce one. The compiler already specialises container code per element type; `Element` is just how the core's declarations refer to it.
- **The fallback if even this is too much (C2):** keep container messages declared by the compiler, not in bob, and document them in `array.bob` as for enums. The core then covers scalars, strings and the core classes only.
- **`@[mutating]` replaces the analyzer's special case** for container mutators (`analyzerContainers.cpp:165`, `sema.notAssignable`). That was the reason for doing phase 23 first.
- **Requirements on keys** (a `hashtable` key or `set` element must answer `=` and `hash`, §6.2) are checked by the same selector rule as everything else, replacing `payloadComparable` and descriptor-kind checks with one rule users can read.
- `optional` (`ifNil:`, `ifNil:ifNotNil:`, `?`), `slice`, `tuple` and pointers follow the same pattern.

### 5.7 Core classes
`Console`, `Clock`, `Cpu`, `Task`, `Pool`, `Mutex`, `Semaphore` and the atomics become **ordinary bob classes** in their layers. Today they're names the analyzer recognises (`analyzerIo.cpp`, `analyzerHardware.cpp`, `analyzerTasks.cpp`):
```
class Console {
    @[static, runtime: "bobConsolePrintLine"] msg printLine: (s: string);
    @[static, runtime: "bobConsoleOut"]       msg out -> WriteStream;     # see the streams proposal
    …
}
class Cpu {                                    # core/machine/x64/cpu.bob
    @[static, intrinsic: "cpu.pause"]     msg pause;
    @[static, intrinsic: "cpu.timestamp"] msg timestamp -> uint64;
    @[static, intrinsic: "cpu.halt"]      unsafe msg halt;          # privileged: needs an unsafe region
    @[static, intrinsic: "cpu.cpuid"]     msg cpuid: (leaf: uint32) -> CpuidResult;
    …
}
```
- They're declared the way a user would write a class over a C library. The difference is that the bindings are safe `@[runtime:]` or intrinsics, not `unsafe @[extern:]`. Privileged instructions stay `unsafe msg`, so the existing `sema.unsafeRequired` rule is just the ordinary unsafe rule.
- `CpuidResult` becomes a nameable record in `cpu.bob` (today it can't be named).
- `Task`'s structured-concurrency rules, `@[shareable]` turns and lock analyses **stay in the compiler**. They're analyses, not messages (§9). The core declares the messages those analyses check.

### 5.8 `File` moves to the library
`File`, `FileMode` and the file streams go to `lib/io`, imported with `import io;`. They need no privilege and no analysis knows about them, so by §2.3 they aren't core.
- **A small breaking change.** Today `File` appears the first time a unit uses it. Afterwards a unit without `import io;` gets "unknown name 'File'; it's in the io library (`import io;`)", with a fix-it, like D6 and D7's migrations.
- It also replaces `sema.platformHosted` on freestanding profiles with something plainer: `io` declares that it needs a hosted profile, and importing it into a freestanding program is the error.
- `IoError` stays in the core (`core.streams`), because stream failures use it.
- The library binds to the runtime's existing `bobFile*` functions through `@[extern: "C"]` inside unsafe regions, as any user library would. If that turns out to cost a measurable amount over today's direct calls, that's a reason to look at the binding, not to move `File` back into the core.

### 5.9 Timers, after phase 30
A timer ("run this in 200 ms", "every second") is a scheduling question: *which thread runs the callback*. newui needs UI-thread timers, which is exactly `@[runsOn: ui]`. So timers go in `core.tasks` **after** phase 30's executors, not before:
```
t := Timer after: 200 milliseconds do: { self blink };            # runs on the current executor
t := Timer every: 1 seconds do: { self tick };
t cancel;
```
- The callback runs on the executor that created the timer, by default, so a UI object's timer fires on the UI thread with no locking.
- What's available now stays: `Task wait: d`, `wait:ifTimedOut:`, `Clock`, and the runtime's sleeps.
- Kernel timers are **not** this. They're `@[interrupt]` handlers on the local APIC, written in the kernel's own bob, and stay there.

---

## 6. Hooks: the compile-time half of the core

### 6.1 What a hook is
A hook is a message with an agreed selector that plays a **role**. When the analyzer meets the situation the role names, it uses the hook instead of running C++ special-case code. There are two kinds:
- **Compile-time hooks** (`fromIntegerLiteral:`, `fromStringLiteral:`, `checkConstant`) are `@[compiletime]` and the analyzer *calls* them while compiling. They run in the persistent core JIT (§7) and must be `@[pure]`: no I/O, no `compiler readFile:`, deterministic, so results can be cached per argument.
- **Run-time hooks** (`do:`, `printOn:`, `=`, `hash`) are ordinary messages. The analyzer *sends* them in the code it generates: `for x in c` becomes `c do: { [x] … }`, interpolation becomes `printOn:`. They can still run at compile time like any other message.

Hooks are limited to *checking, converting and describing*. They never create types, change how a send resolves, or rewrite code. That's the same leash as type-returning messages (design §4.5): no second language growing inside the first.

### 6.2 Hooks are found by selector (open to users)
A hook is an ordinary message with an agreed selector and shape. If a type answers it, the compiler uses it. That's Smalltalk's own convention (a class that answers `printOn:` prints; one that answers `do:` can be iterated), and it needs no protocol with a `Self` type. Any user type that answers the selector gets the same treatment as a core type, so "the core is the model for user types" holds for hooks too.

| Hook (`T` is the type being written, e.g. `Meters`) | Role | Called when | Replaces | User example |
|---|---|---|---|---|
| `@[compiletime, static] msg fromIntegerLiteral: (n: int64) -> T?` | literal conversion | an integer literal is typed as `T` | `sema.literalOutOfRange` special cases for subranges, bit fields | `Meters`, `Percent` |
| `@[compiletime, static] msg fromStringLiteral: (s: string) -> T?` | literal conversion | a string literal is used where `T` is expected | — | `Guid` from its canonical text (ER §3.3), `IPv4`, `Regex` checked at compile time |
| `msg do: (body: { E })` | `for … in` | `for x in c { … }`; `x` has type `E`, the block's parameter type | the per-type `for` cases (enum ranges, views, containers) | user iterators (a backlog item) for free |
| `msg printOn: (s: WriteStream)` | interpolation, `printString` | `"\(x)"`, `x printString` | `isPrintable`, `bob.print.N` | every user record |
| `msg = (other: T) -> bool`, `msg hash -> uint64` | keys, `includes:`, `case` | a `T` is a hashtable key, set element or compared | `payloadComparable`, descriptor kinds | user keys |
| `@[compiletime] msg checkConstant -> string?` | constant validation | a `@[constant]` of type `T` is evaluated | — | "this GUID is all zero", "port number above 0xFFFF" |

- Each hook is written with the type's own name (`-> Meters?`), so nothing needs a `Self` type. The compiler checks the shape where the message is declared: a `fromIntegerLiteral:` that isn't compile-time and class-side, or doesn't answer `T?`, is `sema.invalidHook` at its declaration, not a surprise at a literal.
- A `nil` result from a literal hook is a compile error reported **at the literal**, with the hook's message if it gave one (`compiler error:` inside a hook reports at the user's send site, not at the core line).
- A protocol (`Printable`, `Hashable`) can still be declared for code that wants to *require* a hook, for example a parameter typed as `Printable`. The compiler doesn't need it to find the hook.
- The literal hook takes the value as an `int64`. Literals above `int64`'s range (large `uint64` values) need either a `uint64` variant or the literal's text. Decision C6.

### 6.3 Derived messages (later, needs §8.1 synthesis)
`derive: printOn:`, `derive: =`, `derive: hash` on a record or payload enum. The core would supply one compile-time implementation per hook, looping over `meta fields` with the planned unrolling. It's the only hook kind that produces code, so it waits for compile-time splicing (semantics.md lists it as "not yet"), and nothing in this design depends on it.

### 6.4 Roles (the lang-item table)
Some core declarations play a part the compiler must recognise by identity, not by name. `roles.bob` names them in one place:
```
@[role: "condition"]       bool
@[role: "stringLiteral"]   string
@[role: "iteration"]       do:                     # the selector the compiler looks for
@[role: "interpolation"]   printOn:
@[role: "failure"]         Error
@[role: "trap"]            core.trap:              # what `trap:` inside a core body calls
```
- These are Rust's lang items or Nim's magics. Keeping them in one file means the full set of compiler–core couplings is readable on one page.
- A missing role is `core.missingRole` while the core is being built. It never shows up in user builds.

---

## 7. Running the core at compile time

### 7.1 Three tiers
1. **Fold.** An intrinsic with constant arguments is folded by the analyzer's constant folder. No JIT. That's how `@[constant] K := 3 + 4;` stays as fast as today's bare-literal shortcut.
2. **Persistent core JIT.** The core's host object (from the image) is loaded **once per compiler process** into a long-lived ORC session. Calling `gcd:`, `succ`, `fromStringLiteral:` or any hook is then a plain function call, a few nanoseconds instead of a JIT per item.
3. **Per-item user JIT,** as today, for user compile-time code. Its JIT links against the persistent core dylib and doesn't recompile the core.

This changes semantics.md's "each item gets its own JIT, which compiles the whole unit". The core is never recompiled per item. Later, the same persistence could hold each user unit's own compiled code across its constants.

It keeps design §8.2's rule: **one implementation**. There's no interpreter. Folding covers intrinsics only, whose meaning is defined by the same LLVM operations codegen emits.

### 7.2 Host and target
- Compile-time code runs on the host. The core's host object is built for the host. Intrinsics fold with the **target's** widths, which are fixed per type anyway.
- Anything target-dependent goes through the built-in `Target` (`pointerSize`, endianness; `bob-proposal-target-and-build-options.md`), which replaces design §8.2's `compiler target`. Core bodies must not use host-only facts. A differential test (§10) checks that.

### 7.3 What may run at compile time
- Everything in `core.scalar`, `core.text` and `core.containers`.
- `core.streams`, `core.time` and `core.console` (console output is collected, as now). `Clock` reads the host's clock at compile time, which is fine for measuring but makes a constant non-reproducible; reading it in a `@[constant]` is a warning.
- `core.machine`: the user-mode instructions (`cpuid:`, `timestamp`) run on the host, as semantics.md already says. Privileged ones can't run at compile time.
- The library `io`: `File` is `@[runtimeOnly]`. Calling it from compile-time code is `sema.runtimeOnly` (the mirror of `sema.compileTimeOnly`), reported at compile time and not as a `linkedLater` trap. Compile-time code reads files through `compiler readFile:`, which records the build dependency.
- `core.tasks`: allowed, as semantics.md already says for user-mode primitives.

---

## 8. The image: building and caching

### 8.1 Contents
| Artifact | Used for |
|---|---|
| `core.bobi` (plus later a serialized semantic model) | declarations, for the analyzer and tools |
| `core-host.o` | the persistent compile-time JIT |
| `bobcore-<target>-<profile>.lib` | non-inlined core bodies linked into programs, next to `bobrt.lib` |

### 8.2 Key and location
- Key: the compiler build hash, target triple and profile. The core source is part of the compiler build, so its hash is in the compiler hash.
- **Built at `bobc` build time** for the host and the default targets and profiles (a CMake step running `bobc --core`). Others are built on first use into a per-user cache directory, then reused.
- No user configuration and no separate install. `--core-rebuild` forces a rebuild, and `--core-source=dir` points at a core checkout, for people working on the core itself.

### 8.3 Bootstrapping
The core is compiled by the compiler it ships with. It uses only the kernel and intrinsics, so there's no cycle. Layers compile bottom-up (scalar first). A core that fails to compile is a build failure of `bobc`, never something a user sees.

---

## 9. What stays in the compiler
| Stays | Why |
|---|---|
| Representations, ABI, layout | needed before any message exists |
| The intrinsic table | the contract (§3) |
| Literal typing and lossless widening | runs before lookup; hooks refine it |
| Statements: `:=` on variables and fields, `return`, `fail`, `if`/`while`/`case`/`for` | `:=` is what mutating messages are written with |
| **Resolution outcomes** (`staticCall`, `directMethodCall`, `vtableCall`, `dynamicSend`, `superCall`, `fieldGet`/`fieldSet`, `newObject`, `constructObject`, `blockInvoke`, `constant`, `deferredSend` …) | they describe *how a send was resolved*, not what a type can do |
| The analyses: ARC, escape, overflow and ranges, noalloc, interrupts, `@[shareable]`, locks, tasks, failures | the core describes itself to them with attributes; the analyses don't move |

`SendKind` has **136** kinds today. Roughly 15–20 are resolution outcomes. **About 115** are messages on built-in types (16 `class*`, 15 `string*`, 8 `pointer*`, 8 `bitSet*`, 6 `port*`, enums, arithmetic, conversions …), and those are what the core takes over. A useful progress measure: the number of kinds left, and the analyzer's line count (15.7k in `analyzer*.cpp` today).

---

## 10. Testing
- **Selector consistency.** The core build checks groups of types that should match: all integer types, the signed ones, the unsigned ones, the two reals. Each group must answer the same selectors, with parameter and result types that differ only by the type itself. A missing or mismatched copy fails the build of `bobc`, with a message naming the type and selector. This is what makes writing the code out per type safe.
- **IR-identical gate** (P29-03), per group of messages: compile the test programs before and after moving a group into the core. The IR must match before the analyzer's special case is deleted.
- **Core self-tests in bob:** `tests/core/*.bob` using `@[compiletime] { … compiler error: … }` assertions, so the core tests itself through the compile-time path, and the same files run as programs for the runtime path.
- **Compile time vs run time:** for every `@[pure]` core message, a generated test evaluates it at compile time and at run time on the same inputs (including boundaries and traps) and compares. That catches host/target leaks and fold-versus-codegen drift.
- **Compile speed:** benchmark the hello-world and the win32 bindings build (hundreds of constants) with and without the core. The core is only worth it if a cache hit costs about as much as loading one `.bobi`.

---

## 11. Diagnostics and tools
- Errors stay phrased from the user's side: "int64 has no message 'foo'". The core appears only as a note ("declared in core.scalar"), never as the primary location.
- Hooks report at the user's literal or send (§6.2).
- Go-to-definition, hover (the core's doc comments), `--explain-dispatch` and reflection (`T meta messages`, `c messages`) list core messages like any others. A primitive's messages stop being invisible.
- The Python query API (`src/semantic/query.h`) needs no special case: the core is just another loaded module.

---

## 12. Plan
Phase 29 as planned covers scalars. This design adds:

| Step | Content | Needs |
|---|---|---|
| **29** (as planned) | `core.scalar`, `@[intrinsic:]`, image and caching; integers written out per type with the **selector-consistency check**, the **persistent core JIT**, and `roles.bob` with `condition` | 23 |
| **31** | `core.streams` and `core.text`: `@[runtime:]`, strings and views, the stream protocols and `StringStream`/`FixedStream` (streams proposal), the `printOn:` hook for interpolation | 29 |
| **32** | `core.containers`: `Element`/`Key`/`Value` (if C2 keeps them), `@[mutating]` container mutators, the `do:` hook (user iterators), the `=`/`hash` hooks | 29, 31 |
| **33** | `core.time`, `core.machine.x64`, `core.console` and `core.tasks` as bob classes | 31, 32 |
| **35** | The library `io`: `File` and file streams move to `lib/io`, `import io;` with a fix-it migration; `@[runtimeOnly]` | 31, 33 |
| after 30 | Timers in `core.tasks` (§5.9) | 30, 33 |
| **34** | Literal and constant hooks (`fromIntegerLiteral:`, `fromStringLiteral:`, `checkConstant`) | 29 |
| later | Control forms as bob bodies (needs `@[noescape]` and lexical `return`); derived messages (needs splicing); the analyzer taking range rules from the core | — |

Phase 34 is independent of 31–33 and is the most visible user feature (compile-time-checked `Guid`, `IPv4`, units). It could go straight after 29 if wanted.

newui's port starts after phase 30. Phases 31–35 aren't blockers for it. They do give it the `do:` hook for its collections, streams for its text output, and in `lib/io` a model for a library over native APIs. Its timers need §5.9.

---

## 13. Decisions needed
| ID | Question | Recommendation |
|---|---|---|
| C1 | Is the core readable source in the repo, opened by go-to-definition? | Yes (§2.1) |
| C2 | **Settled for scalars (user, 2026-12-12):** no type families, no `Self`; each type written out, checked for consistency. **Still open for containers:** keep `Element`/`Key`/`Value` as names for a container's element type (§5.6), or leave container messages declared by the compiler? | Keep the three names, as long as they stay names for the existing element type and never become parameters |
| C3 | `@[runtime:]` as a separate binding from `@[extern:]` | Yes: safe, typed, callable at compile time |
| C4 | `int.add` follows the send site's overflow mode, and inlined core bodies are transparent to it | Yes (§3.1) |
| C5 | Hooks found by selector and shape, open to users; protocols optional | Yes; no `Self` type needed, and it's the Smalltalk convention |
| C6 | Literal hook parameter: `int64` only, a separate `uint64` variant, or the literal's text | `int64` plus a `fromUnsignedLiteral: (n: uint64)` variant |
| C7 | Control forms: declared as intrinsics now, bob bodies later | Yes; don't block 29 on lexical `return` |
| C8 | Persistent core JIT replacing per-item core compilation | Yes; measure in P29-02 |
| C9 | `File` at compile time: `@[runtimeOnly]`, with reads only through `compiler readFile:` | Yes |
| C10 | The core-or-library rule (§2.3) | Yes |
| C11 | `File` moves to an explicitly imported library `io` (§5.8), a small breaking change with a fix-it | Yes |
| C12 | `Cpu` and ports in a per-architecture layer chosen by the target (§2.1) | Yes |
| C13 | Timers only after phase 30, as executor-bound objects (§5.9) | Yes |

## 14. Risks
- **Compile speed.** A missed cache, or hooks called per literal through a slow path, would be felt on every build. Mitigation: folding first, the persistent JIT, measurement in P29-02 before going further.
- **Two sources of truth during migration.** While a group of messages is half-moved, the analyzer's special case and the core declaration could disagree. Mitigation: one group at a time, the IR gate, and the special case deleted in the same change that turns on the core declaration.
- **Privilege creep.** Every new core-only feature weakens "the core is the model". Keep §4's list closed, and require a decision to add to it. In particular, `Element`/`Key`/`Value` must not grow into type parameters; if a need appears for that, it goes through §4.5's type-returning messages instead.
- **Generics by the back door.** bob keeps one generic-like mechanism, §4.5's type-returning messages for user containers, with its rules as the brake. The core adds none.
- **Drift between copies** of per-type code. Mitigation: the selector-consistency check (§10), and real logic written once on the widest type.
- **Hooks becoming a macro system.** §6.1's leash (check, convert, describe; no type creation, no rewriting) is what stops it.
