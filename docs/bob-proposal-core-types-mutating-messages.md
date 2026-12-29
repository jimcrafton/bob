# bob: built-in types as bob classes, and mutating messages

> **Superseded.** Merged into `bob-classes-and-core-types.md`; the core's detailed design is `bob-proposal-compiletime-core.md`. As of 2026-12-28, `@[mutating]` and `incr`/`decr` are built (phase 23, "Order" step 1), and so is the bob-coded core for the scalar types (phase 29; `semantics.md`, "The core"). Kept for the reasoning.

Written 2026-12-09 against `main` at `1ac0fe8`. Captures the user's original intent for primitives, and what it takes to get there. Nothing compiled.

## The idea (user, 2026-12-09)
The bob runtime defines the built-in types (`int*`, `uint*`, `real*`, `bool`, `char`, …) as classes written in bob. Each declares the messages it accepts: `+`, `-`, `incr`, `decr`, and so on. Sends to them are resolved and inlined at compile time wherever possible, so they're never dynamic. The same declarations show users how to give their own types behaviour, including any dynamic behaviour added later.

**Refined by the user, 2026-12-09: the core is loaded into the compiler.** The basic types start with almost no behaviour. Their behaviour arrives when the compiler loads the bob-coded core before it processes the user's code. Smalltalk loads its image at run time. bob loads the equivalent into the *compiler*, so the compiler can resolve sends against it and run much of it at compile time.

## Precedent
- **Swift:** `Int` is a struct in the standard library, written in Swift over compiler builtins. `+` and `+=` are ordinary declared functions, and the optimizer inlines them to single instructions.
- **Self and Smalltalk** define arithmetic as methods on number classes, with the VM inlining the common cases. Their image is loaded and mutable at run time.
- **Rust:** the `core` library defines operators through traits marked as "lang items".
- **Zig** (`comptime`) and **D** (compile-time function evaluation) run ordinary library code inside the compiler.
- **Lisp/Racket:** the compiler loads language definitions before expanding user code.

What's new for bob is the combination: the library defines the language's types, the compiler loads it before user code, and it can execute it. bob already has the last piece. Compile-time code is ordinary bob that `bobc` compiles and runs in an LLVM ORC JIT inside the compiler, against a build of the runtime (semantics.md, "Compile time"; `src/compiler/compiletime/evaluator.cpp`).

## The compiler image: what loading the core into the compiler means
- **The kernel the compiler keeps.** "Virtually no functionality" has a floor. The compiler still has to know, natively:
  - **representations:** each primitive's size, alignment, signedness and ABI class (`int64` is a 64-bit two's-complement integer passed in a register);
  - **the intrinsic set:** the named machine operations (`add`, `sub`, `icmp`, `fadd`, conversions, atomics) that bodiless core messages bind to with `@[intrinsic:]`;
  - **literals:** what type `5`, `2.5`, `'c'` and `"s"` get, and context typing. Untyped literals are typed before any message is looked up;
  - **`bool` in conditions:** `if`, `while` and `case` need a truth value. They can still be written as messages (`ifTrue:` on `bool` in the core), but the compiler has to recognise `bool`;
  - **statements:** `:=` on variables and fields, `return`, `fail`, blocks, and the control forms;
  - **the analyses:** ARC, escape, overflow modes, subrange checks, noalloc/interrupt checks, `@[shareable]`. Core messages tell the analyses about themselves through attributes (`@[intrinsic:]`, `@[inline]`, `@[mutating]`, and later `@[pure]`/`@[noalloc]`). The analyses themselves stay in the compiler.

  Everything else, every *message* a primitive understands, comes from the core.
- **Bootstrapping.** The core is compiled by the same compiler. It uses only intrinsics and the kernel, so there's no cycle. `int64 +` is a bodiless intrinsic, and `int64 succ` is bob written with `+`.
- **Executing at compile time:**
  - **Intrinsics fold directly,** through LLVM constant folding or the evaluator, at no JIT cost.
  - **Core messages with bodies** (`succ`, `gcd:`, `printString`) run in the existing compile-time JIT, so a constant such as `@[constant] TABLE := self crc32Table;` can use them like any other bob.
  - **Possible later:** the analyzer itself asks the core. Examples: a range check (`x incr` on a subrange) or a type rule (which `+` applies to `Meters`) answered by calling core code at compile time instead of being hard-coded. This is where the "image in the compiler" idea goes furthest. It should wait until the first two work.
- **Speed: a saved image, not a re-parse.**
  - Loading the core on every compile means parsing and analysing it every time. Smalltalk's answer was the saved image, and bob's equivalent is a precompiled core.
  - A first version: the core's `.bobi` interface plus a cached object file for its compile-time JIT, keyed by compiler version.
  - Later: a serialized snapshot of the analyzed core (the semantic model), like Swift's module cache or precompiled headers.
- **Fixed, unlike Smalltalk's image.** User code can *add* messages to core types (`extends int64 { … }`) but can't replace or redefine them. `sema.extensionClash` already enforces this. So `+` on `int64` means the same in every program. That's the trade against Smalltalk: no live redefinition, in exchange for static guarantees.
- **Profiles choose layers.** Freestanding and UEFI programs can't use the heap-backed parts (`string` building, containers, `Console`). Split the core into layers:
  - `core.scalar`: numbers, `bool`, `char`, pointers, ports. Allocation-free, always loaded.
  - `core.text`, `core.containers`, `core.io`: loaded by profile.
  
  The noalloc checks then apply to the core like any other code.
- **One version.** The core ships with the compiler and is versioned with it, because the intrinsic set and the core must agree. It's not a separately installed library.
- **Tooling gains.**
  - "Go to definition" on `+` or `incr` lands on a real declaration.
  - Hover shows the message's documentation.
  - Reflection lists primitive messages like any others.
  
  Diagnostics should still be phrased from the user's side: "int64 has no message 'foo'", not a pointer into the core file.

## Where bob is today
- Primitive messages are compiler intrinsics (design.md §2: "Messages on primitives are intrinsics", tier 0). They aren't declared anywhere in bob source. Their rules live in analyzer code (`analyzerContainers.cpp`, `analyzerTypes.cpp` and others).
- Users can already add messages to primitives with `extends int32 { msg squared … }`. But inside a value type's extension `self` is a copy (semantics.md, Extensions), so such a message can't change its receiver.
- **Mutating sends already exist, for built-ins only.** `a add: x` and `a at: i put: v` on a copy-on-write array change the variable's value. The receiver must be a variable or field (`sema.notAssignable`, `analyzerContainers.cpp:165`). So the mechanism bob needs is there, but users can't declare such a message.
- Compile-time execution exists (ORC JIT, `@[constant]`, `@[compiletime]`, `meta`, the `compiler` object).

## What's missing: mutating messages
A message on a value type that receives its receiver *as a place* (Swift's `mutating`, Pascal's `var self`):
```
extends int64 {
    @[mutating] msg incr { self := self + 1; }
    @[mutating] msg incr: n:int64 { self := self + n; }
}

i incr;
p count incr: 5;
```
- **Calls.** The receiver must be a place: a variable, a field, or an accessor send. Anything else is `sema.notAssignable`, as for `add:` today.
- **An accessor send as receiver** gets Swift-style write-back: get, run the message on a temporary, then set. `p` is evaluated once.
- **Code generation.** The message takes `self` by address. Inlined, `i incr` is one `add` instruction.
- **Classes don't need it.** Their messages already change the shared object, and `@[mutating]` on a class message is an error.
- **Records** get it too: `@[mutating] msg moveBy: d:Point { x := x + d.x; … }`. This lifts today's "self is a copy" restriction where the author asks for it.
- **Special cases:**
  - on an `@[atomic]` field, the runtime type's `incr` can map to the atomic add;
  - from outside a `@[shareable]` object it's refused (two turns), as for setters;
  - subranges and enums check their bounds in their own `incr`, as `succ` does.

This replaces the `incr`/`decr` statement form in `bob-inheritance-further-issues.md` 3e. `incr` becomes an ordinary message declared on the number types. It isn't a keyword or contextual word, and users can declare their own. The spelling with an amount is message syntax: `x incr: 5`, not `x incr 5`.

## What stays primitive: `:=` on a variable
`:=` is what mutating messages are *written with* (`self := self + 1`), so it can't itself be a user-defined message without a regress. For class types, `x := y` rebinds a reference; it isn't a message to either object. Swift doesn't allow overloading `=` either, and C++'s overloadable `operator=` is a well-known source of trouble.

`:=` **on an accessor send** is already a message: the setter, `count:=` (3e). So the line is: assignment to a variable or field is primitive, and everything else is a message.

## The bob-coded core (`bob.core`)
```
extends int64 {
    @[intrinsic: "add"]  msg + other:int64 -> int64;
    @[intrinsic: "sub"]  msg - other:int64 -> int64;
    @[inline] msg succ -> int64 { return self + 1; }
    @[mutating, inline] msg incr { self := self + 1; }
    …
}
```
- `@[intrinsic: name]` binds a bodiless message to an LLVM operation, the role of Swift's `Builtin`. Tier 0 dispatch stays: same instructions, same speed.
- **Gains:**
  - one model for built-in and user types;
  - users read real examples of how a type defines its behaviour;
  - operators, `succ`/`pred`, conversions and printing live in bob rather than in analyzer special cases;
  - the analyzer shrinks as special cases become declarations.
- **Costs and risks:**
  - the compile-time image needs caching (above);
  - overflow modes, subrange checks and literal typing stay compiler-aware;
  - a large refactor of the analyzer's built-in handling, so it has to be done gradually.
- **Migration:** declare the existing intrinsics in `bob.core` one family at a time, checking that the generated code is identical before deleting the analyzer's special case. Start with `incr`/`decr`/`succ`/`pred`, which are pure bob over `+`/`-`.

## Order
1. `@[mutating]` on value-type extensions, including write-back through accessor sends. `incr`/`decr` can then be added as plain bob in a user extension to prove it.
2. `@[intrinsic:]` and an implicitly loaded `core.scalar` with the integer family, precompiled and cached.
3. Move the remaining primitive messages over (reals, `bool`, `char`), then the heap layers (strings, containers, I/O) by profile. The container mutators become `@[mutating]` declarations instead of analyzer special cases.
4. Later: let the analyzer call core code at compile time for rules (ranges, type rules) instead of hard-coding them.
