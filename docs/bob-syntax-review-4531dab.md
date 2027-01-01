# bob: syntax review of `tests/programs/run` and `examples` (2026-12-10)

> **2027-01-01.** `docs/roadmap.md` took this review's recommendations, cited there as SR §n, into phases 17 (tuples), 19 (the syntax revisions), 20 (errors) and 21 (bobimport ownership). All four are built, so the syntax shown below is older than today's. Compound assignment (`+=`) was decided against. Atomics as values and the rest of integer widening are in the roadmap's backlog. The text below is as written.

Repo state reviewed: `main` at `4531dab` ("bob phase 13 part 3 done"). That covers 90 test programs (about 5,560 lines) and the two examples, `examples/win32/hello.bob` and `examples/direct2d/text.bob`, with their `.bobimport` files. This is a fresh review of the code as it stands. I checked some rules in `docs/` and `docs/bobimport.md`. Nothing was compiled. Counts come from searching the source.

## Overall
The language has become noticeably easier to read:
- `->` return types
- `check that:` as a general assertion
- `"\(x)"` interpolation
- nil-narrowing after a check
- enums that carry values

The test programs now read like specifications instead of harness code. The remaining problems cluster in four places:
- what `return` means inside a block
- how parameters and types are declared
- scaffolding and `unsafe` noise
- cleanup on the failure path, which the Direct2D example shows clearly

---

## 1. Clarity and readability

### What works
- **`->` for results** removes the old collision between block parameters and result types. `{ int32 -> int32 }`, `{ -> int32 }?` and `msg curried: a:int32 -> { int32 -> Transform }` read clearly.
- **`check that: cond`** works anywhere and reports the message, file and line (`trapCheck.bob`). The test programs dropped all their numbered check lines, and `because: "…"` documents intent.
- **Interpolation**: `"(\(x), \(y))"` and `"sum \(n + 1) twice \(self twice: n)"`. It nests and escapes sensibly. This is the Swift form, so it's familiar.
- **Narrowing**: `while cursor <> nil { total := total + cursor value; cursor := cursor next; }` and `if list = nil { return -1; } return list value;`. It works for classes, pointers, value optionals and records (`p.x := p.x + 10` on a `Point?`).
- **Enums with values (payloads)**: `case t of { Token number, Token count2: { [n] return n * 2; } … }`. The binding uses the same `[n]` as block parameters, so there's nothing new to learn.
- **Namespaces**: `use net.http { Request };` and `use wire := net.tcp;` are short and clear.
- **COM through the error model**: `target := factory createHwndRenderTarget: … ` fails on a negative HRESULT, and one `error { [e] return e; }` handles every call. That's a good reuse of an existing feature.

### Problems

**1. What `return` does depends on whether a block is inlined.** This is now the biggest readability hazard. `blockReturn.bob` documents it: in `ifTrue:` and `to:do:`, `return` leaves the *message*; in a stored or passed block it leaves the *block*.
```
1 to: 100 do: { [i] (i * i > limit) ifTrue: { return i; }; };   # leaves firstAbove:
check := { [v: int32] if v > limit { return true; } false };     # leaves only the block
self upTo: 4 each: { [k] … return …; };                          # user message: leaves the block
```
Nothing in the source shows which case applies. Whether a block is inlined is an optimisation detail, and it now changes meaning. A user-written `each:` and the built-in `to:do:` look identical but behave differently.

*Options:*
- (a) `return` always leaves the nearest block, and you leave the message through the `if`/`for`/`while` statements, which already exist.
- (b) A distinct mark for leaving the message, such as `^` or `exit`, allowed only where the compiler can prove the frame is live.

Either option makes the rule lexical.

**2. A parameter's label and its name still look alike.** `msg check: n:int32`, `msg main: args:array reflector: r:Reflector`, `msg firstOver: limit:int32 among: values:[array of: int32]`. In generated bindings it gets harder: `User32 GetMessageW: message address wnd: nil msgFilterMin: 0 msgFilterMax: 0`. You can't read the selector off the declaration without knowing the rename-versus-compact rule. *Suggestion:* parenthesised bindings, `msg firstOver: (limit: int32) among: (values: array of: int32)`.

**3. Brackets around types depend on position.**
```
items: array of: P by: [0 to: 2]                         # field: no brackets
values:[array of: int32]                                  # parameter: brackets
v:[array of: int32 by: [0 to: 3]]                         # parameter, nested
many: array of: [Task of: int32 fails: ParseError];       # element type: brackets
record Table { twice: [Twice]?; }                         # a plain name, bracketed before ?
```
With `->` in place, a single rule could work everywhere: a type that's a message (`array of: T`) is bracketed whenever it's followed by something else, and never otherwise.

**4. Asynchrony is invisible at the call site.** In `asyncFailures.bob`, `x := self digit: a;` gives a `Task`, and so does `first := account withdraw: 20;`, while `account deposit: 50` on the same object runs synchronously. Readers have to know which messages are `@[async]`. A call-site mark would fix this: an `async` suffix, or just using `{ … } start`.

**5. `ifFailed:` sits on top of real selectors.** `(self digit: 50) wait: 10 seconds ifTimedOut: { 0 } ifFailed: { [e] 9 }`: `wait:ifTimedOut:` is a real message and `ifFailed:` is a compiler form attached to it. There are 51 uses. A different spelling would show the boundary (`… else: { }`, or `catch: { }`).

**6. Generated bindings mix naming conventions.** C functions keep their names as the first keyword (`User32 CreateWindowExW:`, `D2d1 D2D1CreateFactory:`), COM methods are camel-cased (`createSolidColorBrush:`), and later keywords copy C parameter names (`ppIFactory:`, `c:`, `tag2:`, `lpszClassName`). Consider a consistent lower-camel first keyword and renaming of Hungarian-notation parameters in bobimport (`factory:`, `count:`).

**7. Two keywords bring names in.** `import win32;` brings in a module and `use geo;` opens a namespace. That's a sensible split, but the two words are near-synonyms in other languages. A one-line rule in the docs, or `open geo;`, would help.

**8. Small inconsistencies.**
- `if (s <> nil) and (…)` next to `if list = nil`.
- `}` then `else {` on a new line next to `} else {`.
- `self half:`, `hello wide:`, `cStrings units:` and `compileTimeRuntime half:` all reach the program class.

---

## 2. Verbosity

### Too verbose
- **Scaffolding.** All 90 programs and both examples wrap their code in `extends <program> { … }`, and `@[static]` appears 208 times. `compileTimeRuntime.bob` even opens the program's `extends` twice, so it can put a constant between the two. Allowing `msg` (implicitly static) and `main:` at unit level would remove most of this.
- **`unsafe` noise.** There are 21 `@[unsafe] ( … )` expression wrappers. In both examples, the window procedure is a block *inside* an `@[unsafe] { }` region but still repeats `@[unsafe] (User32 PostQuitMessage: 0)`, because the block compiles to its own function. A block written lexically inside an unsafe region should inherit it. `unsafe` as a keyword (`unsafe { }`, `unsafe msg`) would also help.
- **`x := x + n`** appears 153 times. Compound assignment (`+=` or `+:=`) is the most common small win left.
- **Integer widths.** There are 49 `asInt*`/`asReal*` conversions and 41 literal suffixes (`0i64` as a window-procedure result, `(client.right - client.left) asUInt32`). Implicit *lossless* widening would remove most of them.
- **The examples show library gaps that the syntax gets blamed for.**
  - Both examples carry the same 9-line `wide:into:` helper to build a lasting UTF-16 string. A `string toUtf16Buffer` (or `withUtf16: { [p] … }`) belongs in the core library.
  - `windowClass.cbSize := 80;` is a magic number: `WNDCLASSEXW meta size` already exists, so the example should use it.
  - `return -2147467261;` should be `E_POINTER`.
  - COM factory creation takes about 6 lines each: a `uint64` out-parameter, its `address`, `fromValue:`, then a nil check. bobimport could wrap `D2D1CreateFactory`/`DWriteCreateFactory`/`CoCreateInstance` the way it already wraps COM methods: return the object and fail on HRESULT.
- **Passing a failure on** still takes `error { [e] fail e; }`.

### About right
- `check that: … because: "…"`, `wait: 10 seconds ifTimedOut:`, `Token number: 21`, `real64x4 x: … y: … z: … w: …`.
- Payload `case` arms are compact.

### Too terse
Very little. `t is: Token number` and the payload accessors that return optionals (`t number`) are compact but clear.

---

## 3. Elegance and expressiveness

### Strong
- **Blocks and keyword messages** remain the unifying idea: tasks, groups, pools, locks (`use:`, `waitUntil:then:`), iteration, optionals and failure.
- **Low-level layout as attributes on records:** `@[bits: 3]`, `@[union] record`, `@[packed]`, `@[align: 16]`, with `@[compiletime] { if Quad meta size <> 8 { compiler error: … } }` as layout assertions. This is a very good fit for drivers.
- **Enums with values** that are reference counted correctly, cross to C (`@[extern: "C"] msg bobGrow: b:Big -> Big`), and also offer optional accessors.
- **SIMD vectors as values:** `p.position + p.velocity * dt` with `real64x4`, and lane-checked access (`trapVectorLane`).
- **Paths that write in place:** `(a at: Slot b).inner.v := 7`, and `(h.items at: Slot c).x := 11`.
- **Handle hierarchies:** `type HBRUSH := opaque inherits HGDIOBJ;` with extension messages on the base. This models Win32 and COM well.

### Inconsistent or awkward
- **Cleanup on failure.** In `text.bob`'s `draw:`, if `createSolidColorBrush:` fails, the error section returns and `factory`, `writer` and `target` are never released, because `release` is manual (`bobimport.md`: "COM objects aren't reference counted by bob"). The language has scoped cleanup only through specific messages (`use:`, `Tasks run:`). It needs a general form: `defer { factory release; }`, `[ … ] ensure: [ … ]`, or, better, COM handles that are released automatically.
- **Nested `ifTrue:ifFalse:` as the window procedure.** It's three levels deep because `case` is a statement and can't be a block's value. Making `case … of` an expression (`case message of { WM_PAINT: { … } WM_DESTROY: { … } } else { … }` as the block's result) would fix it.
- **Failure types are half-visible.** `[Task of: int32 fails: ParseError]` puts the failure type in a *type*, but an ordinary message still can't say `@[fails: ParseError]`; only protocol messages can. Errors are still untyped values: `fail "insufficient funds…"`, `fail n` and `fail Where line: 0 column: 4` all appear.
- **Field access has three styles.** Records and pointers use `r.x`, classes use `p x` / `p x: 5` from outside, and a whole pointee uses `p contents:`. `(target advancedBy: i) contents: b asUInt16` is clumsy next to `q.mode := 1`.
- **Atomics are both values and cells.** This is unchanged: `hits` reads as an `int64`, while `hits add: 1` treats it as a cell.

---

## 4. Features and functionality

### Covered
A broad systems toolkit:
- classes, records and unions
- enums with values, bit fields, vectors, subranges and distinct types
- handles with inheritance
- namespaces and modules
- interpolation and narrowing
- errors, contracts and asserts
- tasks, pools, groups, async messages with failures, actor-style `@[shareable]` classes, atomics, mutexes and semaphores
- pointers, slices and ports
- C import and export with string conversion (`strings: utf16`), C function types, and COM through generated wrappers
- compile-time evaluation and reflection
- 33 trap programs that pin down failure behaviour

The two examples prove bob can drive real Win32 and Direct2D code end to end.

### Missing or not shown
| Feature | Notes |
|---|---|
| General cleanup (`defer` / `ensure:`) or automatic COM release | Shown to be needed by `text.bob` |
| `case` as an expression | Would flatten window procedures and payload-enum code |
| Compound assignment | 153 `x := x op …` sites |
| User-defined generic containers | Still planned (`RingBuffer of: T`), not in any sample |
| Tuples or multiple returns | In the design, not used; would also clean up C out-parameters |
| Implementing a COM interface or callback object in bob | `bobimport.md` lists it as not done; needed for window procedures with state, `IDWriteTextRenderer` and the like |
| Library: wide-string buffers, `Console` beyond `printLine:` | Both examples hand-roll UTF-16 |
| Declaring `@[fails:]` on any message | Only protocols can |
| Nested patterns or guards in `case` | Payload binding only one level deep |
| User iterators for `for … in` | Not shown |

---

## Priority recommendations
1. **Make `return` lexical.** One rule for every block, with a separate mark if leaving the message from a block stays.
2. **Cleanup on the failure path:** `defer` or `ensure:`, and reference-counted COM handles generated by bobimport.
3. **Scaffolding and `unsafe`:** unit-level `msg`, `unsafe` keyword, and blocks inheriting an enclosing unsafe region.
4. **Declaration syntax:** parenthesised parameter bindings, and one bracket rule for types.
5. **Visibility:** mark async sends at the call site, allow `@[fails:]` on any message, and spell the failure handler differently from ordinary selectors.
6. **Small wins:** `+=`, `case` as an expression, lossless integer widening, a UTF-16 buffer helper, and `meta size` and named constants in the examples.

## Caveats
Not compiled or run. Counts come from searching `tests/programs/run` and `examples` at `4531dab`. The COM reference-counting claim comes from `docs/bobimport.md`. The behaviour of `return` comes from the comments in `blockReturn.bob`.
