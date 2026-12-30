# bob: generics review — 2026-12-23

Written against `fae264e`. Generics are built since (2026-12-28), as `semantics.md` § Generics describes. "Checked" means run through the parser and analyzer (built on Linux). Code generation claims come from reading the source.

**The user has decided to build generics. The current design and its decisions are in `bob-proposal-generics.md` (2026-12-26). This document is the background.**

## 0. Update, 2026-12-23 (later the same day)
Discussed from first principles with the user. This section replaces §4.1 and G2 where they differ.

- **Chosen shape (user):** a `generic` block. Its list names the parameters, name first, like every other bob parameter. Ordinary declarations go inside, and the class header doesn't repeat the parameters:
  ```
  generic [T: type] {
      class Vector {                          # any type
          msg sort: (before: block { T, T -> bool }) { … }
      }
  }

  generic [T: type] {
      requires T {
          msg < (rhs: T) -> bool;             # T must already have this
      }
      class SortedList { … }
  }
  ```
- **Block types:** `block { T, T -> bool }` above is a block's type, not code. The user accepted this spelling on 2026-12-24 (`bob-proposal-block-types.md`). It isn't built yet (2026-12-26); until then bob writes it `{ T, T -> bool }`.
- **`requires`, not `extends`, for what `T` must have.** `extends` keeps its one meaning, adding messages. The user first sketched `extends T` and accepted the reason for a separate word.
- **Proposed, not decided:**
  - A requirement covers everything in its block, so use `requires` only when the whole class needs it. When one message needs something, it takes a block, as `sort:` does above.
  - No reopening a generic class with `extends` in a second block. That was suggested for `sort`, and the user found it confusing.
  - The blanks are always filled in with `of:`, in list order: `Vector of: int32`, `RingBuffer of: [Packet, 64]`. This is the rule for `run:`. Names are allowed: `Cache of: [Key: string, Value: int32]`.
- **Turned down:** `for any T` (`for` is a loop), `any T`, `template` (suggests C++ templates), `[type T]`.
- **No standalone generic messages (user, 2026-12-26).** A message always belongs to something: it extends an existing type or class, or is part of a class or protocol. A free-standing `largest:` is "a plain old function".
  - An algorithm goes on the type it works on: `extends array of: T { msg largest -> T { … } }`, sent as `dates largest`. `T` comes from the receiver, so nothing is worked out from arguments.
  - This needs users to be able to extend the built-in containers, which bob refuses today.
  - **A message that needs two types uses a generic block with two types (user):** `generic [T: type, R: type] { extends array of: T { msg map: (change: block { T -> R }) -> array of: R { … } } }`.
- **Generics are compile-time only (user, 2026-12-26).** Every blank is filled in while compiling, and nothing is left for run time.
  - Each set of types becomes an ordinary class or message in the program. There is no shared version that works on unknown types, and no fallback to one.
  - A running program can't make a new combination, for example through reflection. It can use those that were compiled in.
  - Value parameters must be constants.
  - A module that exports a generic must supply its source to importers, because the code is made where it's used.
- **Proposed, not decided:** every blank is filled in by `of:`, by the receiver, or by the arguments (`R` above comes from the block's result). If one isn't, it's an error. How the result is used later is never considered. Build the argument case last.
- **Value parameters (user):** allowed beside types, as in C++: `generic [T: type, size: int32]`. The value must be known at compile time. Whole numbers, `bool` and enums only; other compile-time values are possible but not judged useful. This replaces §4.3's "number parameters" point.
- **Needed first:** array bounds must accept constants and arithmetic. Today `[0 to: SIZE]` is `sema.invalidSubrange` and `[0 to: SIZE - 1]` is a syntax error (checked). Useful without generics too.
- **Dropped:** `needs` (§4.2), and a fixed set of requirement words such as `ordered`. `requires` replaces both and settles G3 and G7. A type still fits by understanding the messages, with nothing to declare.

## 1. Recommendation
Add **one narrow form: generic classes**, declared the way they are used, compiled to ordinary classes, with requirements written out and checked at the definition. Add nothing else in the first version.

```
class RingBuffer of: (T: type) {
    private { items: array of: T; head: int32; }
    msg push: (v: T) { … }
    msg pop -> T? { … }
}

packets: RingBuffer of: Packet;
```

This keeps the 2026 decision against C++-style generics. It replaces the *spelling* planned in design §4.5, and tightens two of its rules. Build it after phase 29 and before the newui port (it is that plan's P31).

## 2. Is it needed?
| Need | Today | Verdict |
|---|---|---|
| Lists, maps, sets | Built-in containers, already typed | No need |
| Optional, result | `T?`, `fail` | No need |
| Code over many classes | Protocols | No need |
| Kernel and driver containers: ring buffers, pools, intrusive lists | Copy per type, or raw pointers | **Real need** |
| newui events: 117 uses, 98 signatures of `Delegate<Sender, Args…>` | A class per signature | **The strongest need** |
| Wrappers that own what they guard | Copy per type | Useful |

Most of what other languages use generics for is already covered. That is why a narrow form is enough.

## 3. What other languages teach
| Language | Lesson | For bob |
|---|---|---|
| **C++** | Templates are checked when used, not when written. Concepts were added later as a [lighter design that constrains uses, not definitions](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2013/n3701.pdf). | Check the definition from day one. It can't be added later without breaking code. |
| **Zig** | Types are ordinary compile-time values: a very small feature. Users report that [requirements are hard to see](https://ziggit.dev/t/an-alternative-to-anytype-duck-typing/7814), in errors and in tools. | Keep the simplicity, but write the requirements down. |
| **Rust** | A copy per type gives fast code. The project's own [2026 goals](https://goals.rust-lang.org/2026/polymorphization.html) call it a significant part of slow full builds. | Report how many instances a build makes. |
| **Swift** | Generic code compiled separately works across modules, but [runs slowly when the compiler can't see the body](https://forums.swift.org/t/performance-of-generic-protocol-extension-30x-slower-swift-4-2/18582/2). | Put the body in the `.bobi`. |
| **Go** | Shipped a small version first. Left out generic methods in 1.18 and [added them in 1.27](https://go.dev/blog/generic-methods), but still not on interfaces. | Start small, expect pressure for generic messages, and never allow them on protocols. |
| **Java, C#** (general knowledge) | Erasing types keeps one copy but boxes numbers. C# keeps real types at run time, which needs a JIT. | Neither suits a systems language. |

The common pattern: the readable parts are declaring and using a generic *type*. The unreadable parts are constraints on constraints, associated types, specialisation and clever inference.

## 4. Proposed syntax

### 4.1 Declare it as you use it
Design §4.5 plans a compile-time message whose whole body is `return class { … };`. Since rule 1 allows nothing else there, the wrapper says nothing. The class form uses the parameter syntax bob already has (D7), so the declaration mirrors the use, as with messages.

| Planned in §4.5 | Proposed |
|---|---|
| `@[compiletime] msg RingBuffer of: (T: type) -> type { return class { … }; }` | `class RingBuffer of: (T: type) { … }` |

- Several parameters are keyword parts: `class Cache keys: (K: type) values: (V: type)`.
- A long name gets an alias: `type PacketQueue := RingBuffer of: Packet;`.
- `class X of:` is a syntax error today, so no existing code changes. The type position already parses `RingBuffer of: int32`; only the analyzer refuses it. Both checked.

### 4.2 Requirements name the messages
```
class SortedList of: (T: type)
    needs T { msg < (other: T) -> bool; }
{
    …
}
```
- **Any type with that message fits**, built in or not. Nothing has to declare that it conforms. This matches decision C5: hooks are found by selector and shape.
- **No `Self` type is needed**, because `T` has a name here. You ruled `Self` out for the core.
- Without a `needs`, the body may only store, copy, pass and return a `T`, and use `T?` and containers of `T`.

**§4.5's rule 3 doesn't work as written.** It expresses requirements only through protocols. Today only classes can implement protocols: `extends int32 implements Ranked` and the same on a record are both `sema.cannotExtend` (checked). So a protocol requirement would shut out numbers and records, the types kernels most want. A protocol also can't say "comparable with its own type" without `Self`.

**A gap this exposes:** records can't declare `<` or be compared yet (checked). P32 plans record `=`. Until operators on records exist, a record would need a keyword requirement such as `isBefore:`.

### 4.3 Two things bob doesn't need to add
- **Variable-length parameter lists.** A tuple is one type, so one event class covers every signature:
  ```
  class Event of: (A: type) { … }
  onMoved: Event of: [x: int32, y: int32];
  ```
  A hand-written version passing a tuple through an array of blocks passes the analyzer.
- **Number parameters** (`capacity: 64`). Pass the index range as a type, as fixed arrays already do: `class FixedRing of: (T: type) by: (I: type)`, used as `FixedRing of: Packet by: [0 to: 63]`. This needs a requirement that `I` is a range, so it can wait for a second step.

## 5. What it takes
**The idea that keeps this affordable:** `RingBuffer of: Packet` becomes an ordinary class before the later analyses run. ARC, escape analysis, `@[noalloc]`, contracts, vtables and code generation then see nothing new. A ring buffer written by hand for one record type, including `for … in`, passes the analyzer today.

| Part | Work | Size |
|---|---|---|
| Parser, AST, grammar | Parameters and `needs` on `class` | S |
| Copying a class body | The model stores results by node id (16 tables), so each instance needs its own copy of the tree with fresh ids. Nothing copies trees today | M |
| Instances | One per set of types, a stable name, a limit on nesting, recursive types | M |
| **Checking the definition** | Analyze the body once with `T` as an unknown type that has only its `needs` | **L** |
| Error messages | At the use: "`Packet` has no `<`, which `SortedList` needs". Never a trail through the body | M |
| **Modules** | `.bobi` files hold no bodies today; a generic class must carry its own. Its body then counts in the fingerprint, so changing it recompiles importers | **L** |
| Linking | Duplicate instances merged by the linker. Codegen already does this for descriptors | S |
| bob DLLs | Each image would get its own copy of an instance, and so its own class identity. First version: refuse them across a DLL boundary | S to refuse, L to support |
| Tools | `--serve`, hover, reflection names, debugger names, Python API | M |
| Docs and tests | Guide, `semantics.md`, module and leak tests | M |

Two parts carry most of the risk: checking definitions, and bodies in interfaces.

**Try it first.** A spike with copying, instances and one module, no `needs`, would show the real cost. Keep it if a ring buffer and an event class run leak-free at `-O0` and `-O2`.

## 6. For and against
**For**
- Removes copied container and event classes, before newui multiplies them.
- Keeps user containers as fast and as safe as the built-in ones.
- Uses syntax bob already has. `needs` is the only new word.

**Against**
- It is a large feature that touches modules, the most delicate part of the build.
- Every instance is more code to compile and link.
- A change inside a generic body recompiles its users, which weakens "implementation changes don't spread".
- Pressure to extend it will come. Go shows that even a firm "no" may not hold.

**If you decide against it:** write the five or so commonest event classes by hand, as the port plan already suggests, and generate the rest with a script. That is workable for newui. It does nothing for library authors.

## 7. Rules that keep it readable
1. Only classes in version 1. Records can follow.
2. No specialisation, no overloading by type, no conditions on `T`, no `T meta`.
3. No defaults for type parameters and no inference: the type is always written.
4. No generic messages, and never on protocols.
5. `needs` lists messages only. No nesting and no named groups.
6. Errors point at the use, or at the definition, never inside an instance.
7. The compiler can list every instance and its code size.

Also **drop the other half-planned mechanism.** §4.5 still promises that `msg sum: (nums: array)` is compiled once per element type. It isn't built (`sema.cannotInferElement` says it is planned). It would be a second, invisible form of generics with no stated requirements.

## 8. A problem to settle before phase 31
The port plan describes `connect: target do: { [me, sender, …] … }` with a weakly held target. `me` has a different type at each call, so **`connect:do:` is itself a generic message**, which rule 4 excludes. Options:

| Option | Effect |
|---|---|
| **a. The block holds its target weakly** (recommended) | `connect:` takes a plain block that captures a `@[weak]` variable. No generic message. The handler checks for nil, and isn't removed automatically |
| b. One fixed base type, such as `Component` | Simple, but every handler has to narrow `me` |
| c. Allow type parameters on messages that aren't in protocols | Solves this and `map:`-style messages, and widens the feature a lot |

Start with (a). Use the event class in the spike to see whether it's good enough.

## 9. Decisions
| ID | Question | Recommendation |
|---|---|---|
| G1 | Have generic classes at all? | Yes, narrow, after phase 29 |
| G2 | Class form or type-returning message? | Class form (§4.1) |
| G3 | Requirements by message or by protocol? | By message, `needs` (§4.2) |
| G4 | Check definitions in version 1? | Yes |
| G5 | Event targets: a, b or c? | (a) (§8) |
| G6 | Drop per-element message specialisation? | Yes |
| G7 | Spelling of `needs` | Open. It mustn't be confused with `pre` contracts |
| G8 | What does `x: T;` with no value mean? | Not allowed at first, since some types have no default |
