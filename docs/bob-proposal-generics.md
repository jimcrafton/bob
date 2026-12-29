# bob: proposal — generics

Written 2026-12-26 against `a1969e4`. **All 11 steps are built and on `main`** (`14b74b3`), and the user decided on 2026-12-28 to keep generics. GN9, and generic records and enums, were built the same day, and so were GN11–GN13; GN10 isn't built yet. What was built is in `semantics.md` § Generics, which is current where the two differ; `bob.md` Part 8 explains it. The list of filled-in classes with their sizes (§3.5 rule 3) is `bobc --explain-generics`. Reviews: `bob-generics-branch-review-2026-12-27.md` (steps 1–3) and `bob-generics-branch-review-2026-12-28.md` (steps 4–10, and the merge in §5). This turned `bob-review-generics.md` into rules and steps. "Checked" means run through the parser and analyzer of `a1969e4`, so §4 describes bob before this work: array bounds from constants and extending built-in containers work now.

Block types are written `block { … }` here and tuple types `tuple [ … ]`, as decided in `bob-proposal-block-types.md` and built 2026-12-28.

## 1. In one example
```
generic [T: type] {
    requires T {
        msg < (rhs: T) -> bool;
    }

    class SortedList {
        private { items: array of: T; }

        msg add: (v: T) { … }
        msg first -> T? { … }
    }
}

dates: SortedList of: Date;
dates add: today;
```
- `generic [T: type]` names the blank.
- `requires T` says what a type must already have.
- The class inside is ordinary bob.
- `SortedList of: Date` fills in the blank.

`generic` and `requires` are the only new words.

## 2. Decisions
| ID | Decision | Status |
|---|---|---|
| GN1 | A `generic [ … ] { … }` block, with parameters written name first | Decided |
| GN2 | Parameters are types, or values of a stated type: `[T: type, size: int32]`. Values are whole numbers, `bool` or enums | Decided |
| GN3 | `requires T { … }` lists messages `T` must have. `extends` keeps its one meaning: adding messages | Decided |
| GN4 | The class header doesn't repeat the parameters | Decided |
| GN5 | `of:` fills in the blanks | Decided |
| GN6 | No standalone generic messages. A message belongs to a class, a protocol or an extension | Decided |
| GN7 | Compile time only. Nothing generic is left in the running program | Decided |
| GN8 | Every blank must be clear at the place of use, or it's an error (§3.4) | Decided |
| GN9 | Inside a generic block, nothing else may be declared with a blank's name, and a blank can't have the name of an existing type | Decided and built 2026-12-28 |
| GN10 | A blank is a hash table key when `requires` asks for `=` and `hash`. Types that can be keys get a `hash` message | Decided 2026-12-28, not built |
| GN11 | `requires M: View { … }`: `M` is a `View` or inherits from it, and has the listed messages. Never without messages | Decided and built 2026-12-28 |
| GN12 | `@[weak]` and `@[unowned]` on a blank are accepted, and checked where it's filled in | Decided and built 2026-12-28 |
| GN13 | A record's field meets a requirement for a message with no arguments, the same name and a fitting type. Reading only | Decided and built 2026-12-28 |

GN9 is explained in `bob-generics-branch-review-2026-12-28.md` §3, and GN10–GN13 in `bob-generics-newui-trial-2026-12-28.md` §2.

This replaces two parts of `design.md` §4.5: "there are no user-defined generics", with its planned type-returning messages, and per-element specialisation of `nums: array`, which was never built.

## 3. Rules

### 3.1 The block
1. A `generic` block goes at unit level or in a module's `interface` or `implementation` section.
2. It holds at most one `requires` for each type parameter, then classes and `extends` blocks.
3. A `msg` directly in the block is an error (GN6).
4. A requirement covers the whole block. Classes that need less go in another block.
5. When only one message needs something extra, it takes a block: `msg sort: (before: block { T, T -> bool })`.

### 3.2 Filling in the blanks
```
v: Vector of: int32;                              # one parameter
r: RingBuffer of: [Packet, 64];                   # several, in order
c: Cache of: [Key: string, Value: int32];         # or by name: all or none
onMoved: Event of: tuple [x: int32, y: int32];    # one parameter, filled with a tuple
```
1. `of:` fills in all the block's parameters.
2. **Brackets after `of:` are always a list, one item for each parameter.** To fill a parameter with a tuple, write `tuple [ … ]`. (Changed by the user, and built, 2026-12-28.)
3. Values must be compile-time constants of the parameter's type.
4. `type DateList := SortedList of: Date;` names one.
5. Inside the block, the class's bare name means "with the same blanks".

### 3.3 Requirements
1. A type fits if it understands the listed messages with those types. It doesn't declare anything, and numbers and records can fit too.
2. The body may use `T` only for what `requires` lists, plus storing, copying, passing and returning it, `T?`, and containers of `T`.
3. **The body is checked once, on its own,** against rule 2. So a class that compiles works for every type that fits.
4. A type that doesn't fit is reported at the use: "`SortedList` needs `<`, and `Packet` doesn't have it".
5. `x: T;` with no value is an error, since not every type has a default.
6. A blank can't be named after a type, and nothing else in its block can have its name (GN9).

### 3.4 Extensions (GN8)
```
generic [T: type] {
    requires T { msg < (rhs: T) -> bool; }
    extends array of: T {
        msg largest -> T { … }
    }
}

generic [T: type, R: type] {
    extends array of: T {
        msg map: (change: block { T -> R }) -> array of: R { … }
    }
}

best := dates largest;                                  # T from dates
names := dates map: { [d] return d printString; };      # R from the block
```
1. Each blank comes from the receiver, or from an argument.
2. The compiler doesn't look at how the result is used afterwards. A blank that nothing fills in is an error.
3. A blank that couldn't be filled in by any use is an error at the declaration.

### 3.5 Compile time only
1. Each different set of values makes one ordinary class: `Vector of: Date` and `Vector of: int32` are unrelated types.
2. A running program can use the ones that were compiled in. It can't make new ones, through reflection or otherwise.
3. Each one adds code. The compiler can list them with their sizes.

## 4. What bob needs first
| Need | Today (checked) | For |
|---|---|---|
| Array bounds from constants | `[0 to: SIZE - 1]` is a syntax error | Value parameters |
| Extending built-in containers | `extends array` is `sema.cannotExtend`; `extends array of: int32` is a syntax error | `largest`, `map:` |
| `<` and `=` on records | A record can't declare `<`, and comparing two is `sema.unsupported` | Records in `SortedList` |
| `block { … }` types | Not built | The spelling used here |

**Since then (2026-12-28):** the first, second and last are built. Comparing records still isn't.

None of these blocks the first steps below.

## 5. How it's built
**Each filled-in generic becomes an ordinary class early in analysis.** Memory management, escape analysis, contracts and code generation then need nothing new. A hand-written `VectorOfPacket`, including `for … in`, passes the analyzer today.

| Step | Content | Size |
|---|---|---|
| 1 | Parse `generic`, `requires`, and `of:` with values. `generic` and `requires` are special only at the start of a declaration, so both stay usable as names | S |
| 2 | Copy a class body with its blanks filled in. Results are stored by node id in 20 tables, so each copy needs its own ids | M |
| 3 | One class per set of values, a stable name, a limit on endless nesting | M |
| **Check 1** | **Vector, ring buffer and event class run leak-free in one program, debug and release. Decide whether to go on** | |
| 4 | `requires`, and checking the body once on its own | **L** |
| 5 | Errors at the use, never inside a copy | M |
| 6 | Value parameters, with constant array bounds | M |
| 7 | Modules: the interface file carries the generic's source, and its fingerprint covers it. Duplicate copies are merged by the linker | **L** |
| 8 | `extends array of: T`, with blanks from the receiver | M |
| 9 | Blanks from arguments (`map:`) | M |
| 10 | Tools: hover, completion, rename, references, reflection and debugger names | M |
| 11 | `bob.md`, `grammar.md`, `semantics.md`, `design.md` §4.5 | M |

- Check 1 comes before the expensive parts on purpose. Its ring buffer has a fixed size written as a literal, since value parameters come in step 6.
- Until block types change, the code on this branch writes them the current way, `{ T -> bool }`.
- **bob DLLs:** at first, a filled-in generic can't be part of a DLL's interface, because each DLL would have its own copy of the class.
- **Merge `main` into the branch often.** The analyzer is changing quickly.

## 6. Not included
- Special versions for particular types, or code that depends on what `T` is.
- Default parameters.
- Generic protocols. (Records and enums are built, 2026-12-28.)
- Generic messages required by a protocol.
- Requirements on anything but messages.
- Naming a set of requirements for reuse.

## 7. The test set
| Example | Tests |
|---|---|
| `Vector` | One blank, nothing required |
| `RingBuffer` | A type and a value |
| `Event` | A `tuple [ … ]` as the one parameter, and the error for a bare list |
| `SortedList` | `requires`, and the error when a type doesn't fit |
| `Cache` | Two types, filled in by name |
| `largest` | Extending a built-in container |
| `map:` | A blank from an argument |

Each runs for a number, a string, a record and a class where it fits, in debug and release, with the leak check. Each also has a program that must fail, with the exact error.
