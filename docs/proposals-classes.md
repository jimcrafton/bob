# bob — proposals: classes, inheritance, fields, the core types, and future features

Status: proposals from a design discussion on 2026-12-09, reviewed against `main` at `5d86b46` (2026-12-19). Code was read, not built or run. Each phase should start by re-checking its references and the "likely bug" findings with a test.

**Phase numbers live in `roadmap.md`.** This document no longer has its own phase plan; the status table names the roadmap task that builds each item. As of 2026-12-28 everything scheduled is built (phases 14–29); the table says where. Code examples use the phase 19 syntax (`label: (name: Type)`, `unsafe`, `ifFailed { }`).

Conventions:
- **Decided (user)** marks the user's calls. Copy them into `design.md` as `[Decided]` when the phase that builds them starts.
- **Recommended** marks proposals awaiting the user's decision.
- **Open** marks questions still to settle.

Related: Phase 13 (proposals.md §3, enums with payloads) is built. How it settled the overlaps with this document is listed below.

## Decisions and status

| § | Topic | Status |
|---|---|---|
| 1.1 | Subclassing across modules | Keep closed by default; `@[open]` per class and message. **Decided (D15, 2026-12-27)**; built (P28-01 to P28-03) |
| 1.2 | `@[override]` mandatory | **Built in P24-02** as the attribute (D14) |
| 1.3 | Class-side messages inherited | **Decided (user):** yes, it was an oversight. **Built in P24-01** |
| 1.4 | `@[final]` | **Dropped (user, D12, 2026-12-27).** It stays `sema.unknownAttribute` |
| 1.5 | `destroy` (proposed as `deinit`) | **Decided (user):** named `destroy`. **Built in phase 18** (2026-12-11), with scope-exit release and `defer` |
| 1.6 | Two protocols with the same default | **Fixed in P14-08** (`sema.conflictingDefaults`) |
| 1.7, 1.8, 1.10 | `super` to protocol defaults, overrides during `init`, covariant results | Open; not scheduled |
| 1.9 | Abstract messages in a concrete class | **Built in P27-03**: a message without a body |
| 1.11 | Interface diffing for built importers | **Built 2026-12-27, P28-03:** `sema.breakingChange` |
| 2.1 | Outside code reaches fields only through messages | Recommended: keep |
| 2.2 | Private fields: any instance of the declaring class, subclasses only on `self` | **Decided (user).** **Built in P27-01** |
| 2.3 | Private messages follow the same rule | **Built in P27-01**; on a `@[shareable]` object only `self` |
| 2.4 | Read-only public fields | **Decided (user, D12):** `readable { }`. **Built in P27-02** |
| 2.5 | Accessor shadowed by a subclass message | **Fixed in P24-03**: accessors can be overridden |
| 2.6 | Keyword setter `p count: 5` | **Decided (user):** removed. **Built in phase 15** (`p count := 5`, `bobc --fix` migrated the repository) |
| 2.7 | `+=` family | **Decided (user):** none |
| 3 | Sends the static type doesn't declare | `supports:` (**name decided, user**). Implicit dynamic fallback **rejected (user)**. **Built in P25-01** |
| 3.1 | Testing for a concrete class | Recommended: a complete `case` over the closed hierarchy, and `supports:` accepting classes. No unchecked downcast. **Built in P25-02** |
| 4 | Built-in types defined in bob, loaded into the compiler; `@[mutating]` messages; `incr`/`decr` as ordinary messages | **Direction decided (user).** **Built:** `@[mutating]` and `incr`/`decr` in P23, the core for the scalar types in P29 |
| 6.1–6.5 | Capabilities, proving no traps, record/replay, compiler explanations, units of measure | **Of interest (user)**; backlog. `--explain-effects` (part of 6.4) built in phase 16 |
| 6.6 | Signed, verifiable bob modules | **Wanted (user)**; backlog, reproducible builds first (`/Brepro` still not passed) |
| 6.7 | Live editing | **Not planned.** Only acceptable with no executable produced |

## Interactions with decisions taken since (review of 2026-12-19)
The roadmap's decisions D1–D16 were taken after this document was written. These affect it:
1. **D8.2 (`ifFailed { }`):** a colon means a message part, and a bare word before `{` means a language form. So the explicit dynamic send in Part 3 is `a bark ifNotSupported { … }`, not `ifNotSupported:`.
2. **D4 (every block is a function; a block answers a value only through `return`):** `ifSupports:do:` is dropped from Part 3. `if a supports: Barker { a bark; }` narrows already, so one form is enough. In a class `case` (3.1), `return` in an arm leaves the message, as in any statement body.
3. **D16 (a send with no declared result answers its receiver):** P23 must say what a no-result `@[mutating]` message answers. Recommended: the receiver's updated value, so `x := i incr` gives the new value. Alternatively, add `@[mutating]` to D16's exceptions next to `init` and `destroy`. Decide before P23.
4. **P28 needs 1.11.** P28-03 lets a new DLL version add overrides. The `.bobi` diff check (1.11) is what catches a changed exported hierarchy shipped without a version bump. **[Built 2026-12-27.]**
5. **P20-04 picks the error idiom before P25 builds the class `case`.** Decide the idiom with 3.1 in mind, or revisit it in P25-03. **Picked 2026-12-21** (bob.md, "What should a message fail with?"): an enum, an enum with payloads, then a class for a family handled as its base; wrap errors in the module's own enum at its edge. Class row revisited in P25-03 (2026-12-26): a class for a family most callers treat alike; `case` tells its members apart.
6. **Phase 16 built `@[noalloc]`.** Core messages (Part 4) can carry it now, and `--explain-effects` (6.4) exists.
7. **Phase 18 built more than 1.5 proposed:** every local is released and every stack object destroyed at scope exit, and `defer { }` / `defer ifFailed { }` exist.

## How Phase 13 settled the overlaps
Phase 13 built tagged unions as **enums with payloads** (proposals.md §3, decided with the user 2026-12-09).
1. **No `union` keyword:** "union" stays with `@[union] record` C overlays. Resolved.
2. **Payloads are read-only:** a `case` binding is a read-only copy; queries (`t number` → `int64?`) are getters; a payload changes only by building a new value. This is consistent with 2.6 (no setters on payload queries). Resolved.
3. **`is:` is the member test:** `t is: Token open` and `t is: Token number` give `bool`; the argument must be a bare member. Keep `is:` for enum members only, and `supports:` (Part 3) for type and protocol questions. Don't extend `is:` to classes.
4. **`case` binding:** built for payload enums only (`checkPayloadEnumCase` and `bindCasePayload` in `analyzerTypes.cpp`); `sema.invalidCaseBinding` stays for every other subject. A class `case` (3.1) is a sibling: a `checkClassCase` that resolves labels as classes, checks completeness over the closed hierarchy, and narrows the bound parameter to the label's class. It can reuse the multi-label rule (every label must give the same bound type).

**Related to 3.1 (errors).** Payload enums are error types since **P20-01a** (D9, 2026-12-21), so many error families can be a payload enum (`enum NetError { timeout: Duration; refused; }`) matched with the `case` binding that already exists, with no class test needed. Class `case` (3.1) is still needed for errors that are objects, for equality, and for class hierarchies such as syntax trees. The guide's idiom for errors is **P20-04** (see interaction 5 above).

---

# Part 1: Inheritance

### Where bob stands, compared with other languages
| | **bob** | **Swift** | **C++** | **Object Pascal (Delphi)** |
|---|---|---|---|---|
| Inheritance | Single, plus protocols | Single, plus protocols | Multiple, with virtual bases | Single, plus interfaces |
| Overriding | Any instance message; calls made direct where only one implementation exists | Unless `final` | `virtual` only | `virtual`/`dynamic` only |
| Override marker | None | `override` required | `override` optional | `override` required |
| Override signature | Exact (types, async-ness, visibility) | Covariant return allowed | Covariant pointer return allowed | Exact |
| Overloading | None: the selector is the identity | Yes | Yes, with name hiding | `overload`/`reintroduce` |
| Subclassing across modules | Never (`sema.closedClass`) | Only if `open` | Unless `final` | Always |
| Abstract | No; use a protocol | No; use protocols | Pure virtual | `abstract` |
| Construction | Generated field-keyword constructor, then automatic `init` chain | Designated/convenience `init`, two-phase | Constructors, member-init lists | Named, virtual constructors, manual `inherited` |
| Virtual call during construction | Reaches the subclass override | Not allowed until phase 1 is done | Reaches the base's version | Reaches the subclass override |
| Destruction | No user hook | `deinit` (bob: `destroy`) | Virtual destructor | Virtual `Destroy` |
| Class-side polymorphism | None (not even inherited, see 1.3) | `class func`, metatypes | None | Virtual class methods, `class of T` |

Construction (`codeGenerator.cpp`, lines 443–505):
1. allocate the object with its real class, zero-filled;
2. run every field initializer, superclass first (they can't use `self`);
3. run every `init`, superclass first.

## 1.1 Subclassing across modules
**Today.** A concrete class can only be subclassed in its own module (`analyzer.cpp:690`). There's no `@[open]`, and protocols are the extension point between modules. **[Built 2026-12-27, P28-02: `@[open]` classes can be inherited from other modules.]**

**What the closed hierarchy buys:**
- direct calls and module-private vtable layout;
- escape summaries, computed over every implementation a send can reach;
- failure inference ("one type per family");
- inherited contracts compiled in the same unit;
- the shareable subclass rules;
- no fragile base class problem, of either the layout kind or the behavioural kind.

**Long-term costs:**
- **No framework base classes across modules** (the VCL, UIKit and Qt pattern). The alternative, protocols plus composition, is verbose today.
- **Module boundaries become architecture.** Hierarchies can't span modules.
- **Tests can't subclass a concrete class** to stub it out.
- **bob DLLs:** importers bake in "one implementation, call directly", so adding an override in a new DLL version breaks programs built against the old one. This is true today.
- **`@[open]` later** needs a stable vtable layout, declared failure types and escape summaries, exported contracts, and an `init` chain that crosses modules.

**Trend.** Most languages are now closed by default with an opt-in: Kotlin (`open`), Swift (`open`), C# (seal guidance), Java (`sealed`), Dart 3 (class modifiers). Few forbid it outright.

**Recommendation.** Keep closed by default. Plan `@[open]` the Swift way, per class *and* per message. Meanwhile make composition cheaper:
- forwarding sugar (`delegates Drawable to painter`);
- protocol requirements a public field can satisfy (2.6 gives setters for this);
- class-side messages in protocols;
- a `--test-of=module` build that gives tests same-module rights.

**Roadmap:** P28 builds `@[open]` (D15). The composition helpers (P28-04) are left for later. Protocol requirements satisfied by public fields were built in phase 15.

## 1.2 `@[override]`: mandatory (recommended)
Require it whenever a selector already exists in a supertype: an instance message, a protocol message (required or default), an inherited class-side message, or a generated accessor or setter (2.5, 2.6). A marker with nothing to override is an error.

Why:
- a misspelled override silently declares a new message, because bob has no overloading;
- adding a base message silently overrides any matching subclass message;
- an override inherits contracts, its failure family and its async-ness, so readers need to see it.

Swift, Kotlin and Delphi require it. It doesn't apply to `init`, `destroy` or `copy`. A fix-it migrates existing code.

**Decided 2026-12-26:** the attribute `@[override] msg`, required for superclass messages and protocol defaults but not for a protocol's required messages, where a misspelt one is already an error. **Built the same day** (P24-02; semantics.md, "`@[override]`").

**Spelling (D14).** The roadmap recommended the attribute, `@[override] msg`. Phase 19 made `unsafe` a contextual keyword (`unsafe msg`, D5), which is precedent for `override msg`. Either works.

## 1.3 Class-side inheritance (decided: implement)
**Built 2026-12-26 (P24-01; semantics.md, "Class-side messages").** Differences from the proposal below:
- A class-side message whose parameter or result types differ from the inherited one's *replaces* it instead of being an error. The strict rule made factories typed to their own class impossible (`D2D1Brush owning: (handle: ID2D1Brush) -> D2D1Brush`, in every COM class `bobimport` writes). It's still an error when inherited code sends the message to `self`.
- Rule 1.3a: the inherited message wins.

**Before that**, `checkClassSideSend` looked only in the receiver's own `classMethods`, so `Dog named:` doesn't find `Animal`'s.

**Proposal:**
- lookup walks the superclass chain;
- overrides follow the instance-message rules;
- dispatch stays static, because the receiver is always a named class, or `self`/`super`.

**`self` in an inherited class-side message is the receiving class** (Smalltalk, Delphi, Swift). So `Dog named: "Rex"` builds a `Dog`. **Decided 2026-12-26:** it's compiled once, with the receiving class as a hidden argument (class values, P24-04, need that anyway), and a class-side `-> Self` types the result as the receiving class. A missing required field in `Dog` becomes a compile error at the send. The rejected alternative, `self` = the declaring class, makes inherited factories quietly return an `Animal`.

**Rule needed (1.3a).** Today a user `@[static]` message beats the generated constructor with the same selector. Once inherited, `Animal`'s `@[static] msg name:` would shadow `Dog`'s generated `name:`. Recommend that the inherited message wins and, with `self` = the receiver, builds a `Dog`. Either way, state the rule.

**Polymorphic class values** (Delphi's `class of T`), which need a class-side vtable, are **P24-04** (added 2026-12-21): `cls := Counter; cls hello;`. **Built 2026-12-26** as `Class of: Counter` (semantics.md, "Class values").

**Later:** class-side messages in protocols.

## 1.4 `@[final]` (dropped)
**Done (P14-08):** `sema.unknownAttribute` rejects attributes nothing reads, so `@[final]` is an error today. design.md says so.

**Decided (D12, 2026-12-27): dropped.** `@[override]` already prevents overriding by accident, and with `@[open]` (P28) whatever isn't marked open is closed to other modules. The options were:
- **Implement:** subclassing a final class is `sema.finalClass`, and overriding a final message is `sema.finalMessage`. About 20 lines, written into interfaces. It matters most once `@[open]` (P28) exists: a final message in an open class can't be overridden from another module.
- **Or drop** it from design.md, since class-hierarchy analysis already knows which messages are overridden.

## 1.5 `destroy` (decided; built in phase 18)
**Named `destroy` (the user, 2026-12-11).** Proposed as Swift's `deinit`. `deinit` describes the pairing with `init`, not what happens. `release` was rejected because ARC and COM already use it for a count decrement that bob code sends (`target release`). `dispose`, `finalize` and `dealloc` were rejected for their .NET, garbage-collector and memory-freeing connotations. `destroy` says what happens (Delphi's destructor is `Destroy`). The cost is that the unary selector `destroy` is reserved: nothing can send it, so a wrapper around `DestroyWindow` names its message differently (`close`).

```
class DmaBuffer {
    private { address: uint64; pages: uint64; }
    msg destroy { unsafe (Pages free: address count: pages); }
}
```

**As built in phase 18 (P18-01 to P18-05; semantics.md is the spec):**
- **Shape:** no arguments, no result, at most one per class, can't be sent (`sema.destroyNotSendable`), can't fail out (`sema.entryCantFail`), can't keep `self` (`sema.destroyKeepsSelf`). Not in protocols or in extensions of other types (`sema.invalidDestroy`, `sema.cannotExtend`). Written to interfaces.
- **Order:** subclass first, then each superclass, then the fields are released.
- **Runtime:** `bobRetain`/`bobRelease` ignore a destroyed object, so a `destroy` that touches `self` can't revive it or destroy it twice.
- **Copy rule:** a class whose chain has a `destroy` gets no generated `copy` (`sema.noCopy`). Copying one through a base class traps (`bobDestroyCopyTrap`).
- **Beyond the proposal:** every local is released, and every stack object destroyed, when its scope ends, by any exit. `defer { }` and `defer ifFailed { [e] }` run on scope exit (D3).
- **Deviation:** `File`'s close stays its built-in destroy, because `File` is synthesized by the compiler rather than written in bob. It can move into a bob `destroy` once the core (Part 4) defines `File` in bob.
- **Tests:** `run/destroy.bob`, `run/deferCleanup.bob`, `run/scopeExit.bob`, `run/trapDestroyCopy.bob`, `Semantic.Destroy`, `Semantic.Defer`, and `Modules.DestroyCrossModules` (a static module and a bob DLL).

## 1.6 Two protocols with the same default (fixed in P14-08)
`completeClass` used to adopt the first default it met, and never compared a second protocol's default with a different signature. The witness slot then pointed at a function with the wrong types. Now a class that gets one selector's default from two unrelated protocols is `sema.conflictingDefaults`, and must define the message itself to choose (Java's rule).

## 1.7 Extending a protocol default
`super` reaches only the superclass, so an override can't call the protocol default it replaces. Proposal: `super(Shape) describe` (Java has `P.super.m()`).

## 1.8 Overrides reached during construction
A base `init` that sends `self foo` reaches the subclass override before the subclass's `init` has run. Recommend a warning on sends to `self` of overridden messages inside `init`. (Delphi allows this; Swift forbids it.)

## 1.9 Abstract messages in a concrete class (built in P27-03)
**Built 2026-12-27** (semantics.md, "Abstract messages"), without an attribute. Not built: abstract class-side messages.

A bodiless message (or `@[abstract]`) in a class makes it non-constructible. The closed hierarchy lets the compiler check that every constructible subclass defines it. It's for bases with fields, where a protocol can't help.

## 1.10 Covariant results
Overrides must match exactly. Low priority; a `-> Self` result type covers the common case.

## 1.11 Hierarchy changes and built importers
Adding a subclass or override to an exported hierarchy changes the interface. A `bobc` check that diffs the new `.bobi` against the previous one would catch the unbumped versions that break DLL users. **[Built 2026-12-27, P28-03]** (semantics.md, "New versions of a bob DLL"): new versions can add overrides, and `sema.breakingChange` reports what breaks programs already built.

---

# Part 2: Fields, accessors and setters

**Today:**
- From outside a class, a public field is reached through generated accessors, which compile to plain loads and stores. `p.x` from outside is `sema.privateField` (`analyzer.cpp:3311`). Outside code writes a public field with its setter, `p x := 5` (phase 15), except on `@[shareable]` objects.
- Inside, `.` works on any instance whenever the current class `isKindOf:` the field's owner (`canAccessField`, `analyzer.cpp:1195`). So `Dog` code can read `cat.name` when `name` is private in `Animal`. P27-01 changed that: `.` on another instance now needs the class that declares the field.
- Private messages could be sent only to `self` or `super`, until P27-01.

## 2.1 Outside code goes through messages (recommended: keep)
This is the uniform access principle (Eiffel, Smalltalk, Ruby; Swift and C# properties), at zero run-time cost.
- The representation can change without touching callers.
- There's one place for rules. `@[shareable]` turns already depend on it; setter invariants, change notification and lock checks can attach later.
- `.` keeps one meaning: raw storage, used only by its owner. Records are the type for direct `.` access.

## 2.2 Private fields (built in P27-01)
`.` on another instance is allowed for fields the *current class declares*. Inherited fields are reached only on `self`, by bare name. Another instance's inherited public fields go through accessors. This keeps `other.x` in `Point plus:` working and removes sibling access.

## 2.3 Private messages: the same rule (built in P27-01)
A private message can be sent to any instance of the declaring class from that class's code, and from subclasses only to `self`. Then "private" means one thing for fields and messages, and comparison code (`other privateKey`) works.

## 2.4 Read-only public fields (built in P27-02 as `readable { }`)
Today "public" includes a public setter. Options: a `readable { }` section that generates only the getter, or `@[readonly]` in `public { }`.

## 2.5 An accessor shadowed by a message (fixed)
**Built 2026-12-26 (P24-03; semantics.md, "Fields").** Before that, sends looked up messages before fields: with a public field `name` in `Animal` and `msg name` in `Dog`, a `Dog` held as an `Animal` answers from the field, but held as a `Dog` it answers from the message.

**Fix:** generated accessors (and setters, 2.6) become real messages in the override model. They're overridable with `@[override]`, and still a plain load or store where nothing overrides them. A class replacing its *own* generated accessor stays allowed (a custom getter over a backing field).

## 2.6 Setters: `p count := 5` (built in phase 15)
**The keyword setter `p count: 5` goes.** It looks like any keyword message and like a constructor keyword, and `p count: p count + 1` reads as two unrelated sends.
```
p count := 5;
p count := p count + 1;
```
- **Grammar:** an assignment target may also be a unary send (P15-01; grammar.md).
- **Meaning:** `r sel := v` sends `r` its setter for `sel`, with `r` evaluated once. It's still a message, under the normal lookup, visibility, override and `@[shareable]` rules.
- **Setters have their own selector,** `count:=`, so they never collide with an ordinary `count:` message. Reflection lists `count:=`.
- **Generated** for public fields; none for read-only fields (2.4).
- **Custom setters** are declared the way they're used:
  ```
  msg count := (n: int64) {
      check that: n >= 0;
      count := n;
  }
  ```
  One parameter, no result. It replaces the generated setter. A setter with no field behind it is a computed property.
- **Protocols** can require setters (`msg frame := (r: Rect);`), and a public field of exactly that type satisfies them (semantics.md lists the conditions).
- **Pointers and ports:** `p contents := v`. `@[atomic]` operations (`add:`, `compare:swap:`) stay messages.
- **Migration:** `p count: 5` is `sema.setterSyntax` with a fix-it; `bobc --fix` migrated the repository.
- **Inside the class** nothing changes: `count := 5` and `other.count := 5` are field stores.

## 2.7 No `+=` family (decided)
`+=` can't be a message to the value. `p count` answers a copy, and a message to a copy can't change where it came from; that's why Smalltalk has none. Increment and decrement are ordinary `@[mutating]` messages instead (Part 4): `i incr;` and `p count incr: 5;`. Other updates use `:=`: `p scale := p scale * 2`.

---

# Part 3: Sends the static type doesn't declare

**Today.** `a bark` with `a: Animal` is `sema.unknownMessage` (`analyzer.cpp:3525`). The dynamic path (`bob_msgSend`, then the `doesNotUnderstand` trap, `objects.cpp:290`) is reachable only through `perform:`, which needs a `Reflector` and the `invoke` reflection level.

Much depends on knowing the implementations at compile time:
- escape summaries, failure inference and inherited contracts;
- noalloc and interrupt checks, and `@[shareable]` turns;
- the type of the send's result.

**Decisions and recommendation:**
- **Polymorphism first.** Most type questions go away when the message is put on the base class or a protocol.
- **`supports:` (recommended; name decided by the user).** A runtime protocol test with flow narrowing:
  ```
  if a supports: Barker { a bark; }
  ```
  There's no block form (`ifSupports:do:`): under D4 the `if` form is enough (interaction 2). It asks about messages, not classes. After the test the send is checked statically and goes through the itable. It uses the conformance lookup the runtime already has, needs no reflection level, and can't fail at the send. The multi-way form is `case a of { Barker: … }`, which takes protocols and classes (3.1).
- **Explicit dynamic send (only if needed).** `a bark ifNotSupported { … }` (no colon: a language form, by the D8.2 rule) compiled to `bob_msgSend`, for plugins or scripting. Its cost: method tables in the image, and less precise analysis where it's used.
- **Implicit Smalltalk-style fallback: rejected (user).** Typos would become runtime traps that collect in rarely run code, as the user has seen with Python at work.

## 3.1 Testing for a concrete class (recommended)
**Should bob let code ask "is it a Dog?"** Yes, but only as a narrowing question, never as a cast.

**Why it makes sense in bob.** The usual objection comes from open-world languages: a class test hard-codes knowledge that a later subclass can invalidate. bob's hierarchies are closed, so the compiler knows every subclass that can exist. A class test can be **checked for completeness**, and adding a subclass turns every incomplete test into a compile error. This is the reasoning behind Kotlin's and Java's sealed classes with pattern matching, and Rust's enums.

**Why it's needed:**
- **Errors.** Two error classes fail as their nearest common superclass (`TimeoutError` and `RefusedError` fail as `NetworkError`, semantics.md "Failures"). A handler receives `e: NetworkError` and can't ask which one it got. `tests/programs/run/errorHandling.bob` works around this with a `code` field on the base class that handlers read (`e code`), which is a hand-rolled class tag. A subclass's own data (say, `retryAfter` on `TimeoutError`) is unreachable from the handler.
- **Equality and comparison.** `msg sameAs: (other: Shape)` (not `=`, which is always identity) must know whether `other` is the same class before it can compare fields. The private-field rule (2.2) only applies once `other` is typed as the declaring class.
- **Data-shaped hierarchies.** Syntax trees, messages and commands are processed "for each kind, do this". Putting every operation on the classes scatters it across the hierarchy.

Routing these through one protocol per class would only simulate a class test, with more ceremony.

**Proposal:**
- **The main form is a complete `case`,** extending the `case e of` that bob already uses for enum errors:
  ```
  error { [e]
      case e of {
          TimeoutError: { [t] return t retryAfter; }
          RefusedError: { [r] return -1; }
      }
  }
  ```
  - The branches must cover the closed hierarchy below the static type, or have an `else`. A missing class is an error.
  - Each branch narrows its parameter to that class, so the class's own messages and fields can be used.
  - A branch for a class also catches its subclasses, unless a more specific branch comes first. A branch that can never be reached is an error.
- **The single test is `supports:` with a class as well as a protocol:** `if other supports: Point { … }`, with flow narrowing as for protocols. It's one question, "does it support this type's messages?", whether the type named is a protocol or a class.
- **No unchecked downcast** (C++ `static_cast`). Every class test narrows inside a branch where it's known to hold.
- **Reflection-free.** Kind tests walk the `isa` chain, so they don't need a reflection level. This differs from today's `Class isKindOf:`, which needs `identity`.
- **Error classes can drop their hand-made `code` tags** once this exists. `errorHandling.bob` shows the idiom (P25-03).
- **Under D4,** `return` in an arm leaves the message, as in every statement body. If `case` becomes an expression (D17), its arms need the value rule that D17 settles.

---

# Part 4: Built-in types defined in bob, loaded into the compiler

## The idea (user)
The basic types (`int*`, `uint*`, `real*`, `bool`, `char`, …) start with almost no behaviour. Their messages (`+`, `-`, `succ`, `incr`, `decr`, …) are declared in a bob-coded core that the **compiler** loads before it processes user code. Sends to them resolve statically and are inlined. Much of the core can run at compile time. The same declarations show users how to give their own types behaviour.

Smalltalk loads its image at run time and can change it live. bob loads the equivalent into the compiler and keeps it fixed.

**Precedent:**
- Swift's `Int` is a standard-library struct over compiler builtins, with `+` as a declared, inlined function;
- Rust's `core` uses lang items;
- Zig (`comptime`) and D (compile-time function evaluation) run library code in the compiler;
- Self and Smalltalk define arithmetic as methods.

Nim is the closest precedent: its `system` module declares `+` on `int` with the `magic` pragma, and it runs code at compile time in a VM (see Part 5). bob already has the enabling piece: compile-time code is ordinary bob that `bobc` JIT-compiles and runs inside the compiler (ORC; `src/compiler/compiletime/evaluator.cpp`).

## What the compiler keeps natively (the floor)
- **Representations:** size, alignment, signedness and ABI class of each primitive.
- **The intrinsic set:** `add`, `sub`, compares, float operations, conversions, atomics. Bodiless core messages bind to these with `@[intrinsic:]`.
- **Literal typing** (`5`, `2.5`, `'c'`, `"s"`) and context typing.
- **`bool` for conditions.**
- **Statements:** `:=` on variables and fields, `return`, `fail`, blocks, control forms.
- **The analyses:** ARC, escape, overflow modes, subrange checks, noalloc and interrupt checks, `@[shareable]`. Core messages describe themselves to the analyses through attributes (`@[intrinsic:]`, `@[inline]`, `@[mutating]`, and `@[noalloc]`, built in phase 16; `@[pure]` later). The scalar core is allocation-free, so its messages are `@[noalloc]` and `--explain-effects` reports them.

Every *message* a primitive understands comes from the core.

## `:=` on a variable stays primitive
Mutating messages are written with it (`self := self + 1`), so making it a message would go round in circles. For classes, `x := y` rebinds a reference; it isn't a message to an object. Swift doesn't allow overloading `=` either, and C++'s `operator=` causes trouble.

`:=` on an accessor send *is* a message (the setter, 2.6). So: assignment to a variable or field is primitive, and everything else is a message.

## Mutating messages
**Built 2026-12-26 (phase 23; semantics.md, "Messages that change a value"):** variables and fields, accessors and value setters, and `incr`/`decr`, which are built into the compiler until phase 29.

**Today.** Inside a value-type extension, `self` is a copy. Built-in containers already have mutating sends (`a add: x`, `a at: i put: v`), whose receiver must be a variable or field (`sema.notAssignable`, `analyzerContainers.cpp:160`). Users can't declare such messages.

**Proposal:** `@[mutating]` messages receive their receiver as a place (Swift's `mutating`, Pascal's `var self`).
```
extends int64 {
    @[mutating] msg incr { self := self + 1; }
    @[mutating] msg incr: (n: int64) { self := self + n; }
}

i incr;
p count incr: 5;
```
- **The receiver must be a place:** a variable, field or accessor send. Through an accessor it's get, run on a temporary, set, with `p` evaluated once.
- **`self` is passed by address.** Inlined, `i incr` is one `add`.
- **Classes don't need it,** and `@[mutating]` on a class message is an error. **Records do,** which lifts "self is a copy" where the author asks.
- **Special cases:**
  - on `@[atomic]` fields, `incr` maps to the atomic add;
  - from outside a `@[shareable]` object it's refused (two turns);
  - enums and subranges check their bounds, as `succ` does.
- **What a no-result mutating message answers (D16).** D16 says a send with no declared result answers its receiver. Recommended for P23: a `@[mutating]` message answers the receiver's **updated value**, so `x := i incr` gives the new value. The alternative is to add `@[mutating]` to D16's exceptions (`init`, `destroy`, C and interrupt messages). Decide before P23. **Decided 2026-12-26: the updated value.**
- **`incr`/`decr` are ordinary messages,** not keywords or contextual words, and users can declare their own. With an amount, the syntax is `x incr: 5`, because a unary message can't take an argument.

## The core
```
extends int64 {
    @[intrinsic: "add"]  msg + (other: int64) -> int64;
    @[intrinsic: "sub"]  msg - (other: int64) -> int64;
    @[inline] msg succ -> int64 { return self + 1; }
    @[mutating, inline] msg incr { self := self + 1; }
    …
}
```
- **Bootstrapping:** the core uses only intrinsics and the kernel, so there's no cycle.
- **Running at compile time:**
  - intrinsics fold directly;
  - core messages with bodies run in the existing compile-time JIT;
  - later, the analyzer could call core code for rules (ranges, type rules) instead of hard-coding them.
- **Speed: a saved image.** At first, a precompiled `.bobi` plus a cached object file for the compile-time JIT, keyed by compiler version. Later, a serialized snapshot of the analyzed core, like Swift's module cache.
- **Fixed:** users can add messages to core types but not redefine them (`sema.extensionClash` already enforces this). So `+` on `int64` means the same in every program.
- **Layers by profile:**
  - `core.scalar` (numbers, `bool`, `char`, pointers, ports): allocation-free, always loaded;
  - `core.text`, `core.containers`, `core.io`: loaded as the profile allows. The kernel and UEFI programs use only the scalar layer.
- **One version:** the core ships with the compiler and is versioned with it.
- **Tooling:** go-to-definition on `+` or `incr`, hover documentation, and reflection all see real declarations. Diagnostics stay user-facing ("int64 has no message 'foo'").
- **Costs:**
  - caching is required;
  - overflow, subrange and literal rules stay compiler-aware;
  - a large refactor of the analyzer's built-in handling. Do it one family at a time, checking that generated code is identical before deleting each special case.

---

# Part 5: What this makes bob, and a guiding principle

## What's distinctive and what isn't
**Catch-up, not unique:** `destroy`, `@[override]`, class-side inheritance, abstract messages, setters as messages and `@[mutating]`, and closed-by-default hierarchies. Swift, Delphi, C++, Kotlin and Dart all have equivalents.

**Uncommon, and worth presenting in the Book of Bob:**
1. **Built-in types defined in bob, loaded into the compiler and executable there.** This isn't a first. Nim already declares `+` on `int` in its `system` module, bound to a compiler built-in (the `magic` pragma, like `@[intrinsic:]`), and runs code at compile time in a VM. bob's addition is the Smalltalk framing: primitives are receivers with declared messages, the same model as user classes.
2. **Run-time type questions are always narrowing questions,** answered by `supports:` and a `case` that's checked for completeness, never by unchecked casts. Most of them ask about protocols, that is about messages rather than classes.
3. **A Smalltalk-shaped language whose static guarantees reach kernel code.** Every operation is written as a message, but the closed hierarchy gives the compiler every implementation. That feeds:
   - stack allocation;
   - failure types;
   - inherited contracts;
   - the allocation-free and interrupt-safety checks.
   
   Strongtalk was a typed Smalltalk, but on a dynamic VM.
4. **One message model from `int64 incr` to plugins:** the same DLL file loads under Windows and in a bob kernel, and nothing is dynamic unless asked for.

The honest claim: bob is a Smalltalk-shaped language built so the compiler can prove things about it, down to the kernel.

## Principle: practicality over Smalltalk purity (user)
Smalltalk ran real systems, for example JPMorgan's Kapital and OOCL's cargo system. Its message model reached Mac applications through Objective-C and Cocoa. But it never produced a Photoshop- or Maya-class desktop tool. (Photoshop began in Object Pascal on Apple's MacApp framework.) The reasons were:
- image-plus-VM deployment;
- dynamic dispatch and garbage collection on the hardware of the time;
- weak OS integration;
- cost.

bob keeps the syntax and the message model and drops those causes. It compiles to native code, resolves sends at compile time, and interoperates with C. **When Smalltalk's ideals and practical needs conflict, bob chooses the practical.** Class tests (3.1) are one example, and statement-level `:=` (Part 4) is another.

---

# Part 6: Future features

Each builds on something bob already has. Order within the part is not priority.

## 6.1 Capability-checked modules, plugins and drivers
**Idea.** Extend the `Reflector` pattern to every powerful ability. `main:` declares the capabilities the program uses:
- hosted: `FileSystem`, `Network`, `Clock`, `Threads`, `Library`;
- kernel: `Ports`, MMIO ranges, `Interrupts`.

Code can use an ability only if it was handed the capability. The compiler works out which capabilities each module needs and writes them into its `.bobi`. `Library load:` / `loadImage:` refuses a DLL whose needs exceed what the caller grants: "this plugin can't touch the network" is checked at load time, not trusted.

**Builds on:** the `Reflector` on `main` (`sema.reflectorRequired`, with `reflector: "needed"` already recorded in interfaces), `.bobi` interfaces, and `Library load:` with `classesImplementing:`.

**Prior art:** object-capability languages: E, Newspeak (modules as objects), Pony. Also WebAssembly's component model.

**First step:**
- infer and record per-module capability use for `File` and `Library`, which are already built-ins;
- report it with an `--explain-capabilities` flag;
- then make `Library load:` take a granted set.

**Cost:** medium. The inference reuses the whole-program summaries. The design questions are how capabilities are passed (parameters, or a context object) and how fine-grained they are.

## 6.2 Proving the absence of runtime traps
**Idea.** A `--prove` mode, or an attribute on a module or message, that discharges every runtime check statically:
- integer overflow;
- subrange and index bounds;
- division by zero;
- contracts (`pre`, `post`, `check that:`).

Checks that are proven can be dropped. Unprovable ones are reported, with the path that might fail.

**Builds on:** subranges, the existing range tracking, contracts, the closed hierarchy (every implementation is known), and the "not yet" item "proving divisors non-zero".

**Prior art:** SPARK Ada (avionics, some kernels), Dafny, Frama-C.

**First step:** integers only, inside `@[interrupt]` handlers and `@[noalloc]` code, using an SMT solver (Z3) on the analyzer's existing representation. The scope is small and the code is critical.

**Cost:** high. It's worth it even if limited to small, critical code.

## 6.3 Deterministic record and replay of concurrency
**Idea.** In a debug run, record every scheduling decision the runtime makes:
- task starts and `wait`s;
- the order of `@[shareable]` turns;
- pool queue order;
- semaphore and lock acquisition.

A failing run can then be replayed exactly, as often as needed, under a debugger.

**Builds on:** the bob runtime owns every scheduling point (`core/tasks.cpp`, the turn machinery, the platform layer's thread and event functions). Language-level recording is far cheaper than OS-level tools.

**Prior art:** `rr`, Hermit, and Microsoft's Time Travel Debugging. These work at the OS or instruction level and are heavier.

**First step:** record and replay with a single-worker pool (no real parallelism), then add threads by serializing the recorded order.

**Cost:** medium-high. Recording must cover every source of nondeterminism: time, I/O results, and C calls.

## 6.4 "Why?" from the compiler
**Idea.** Every whole-program decision can explain itself, with the chain of reasons:
- why this send is direct, vtable or itable dispatch;
- why this object is on the heap;
- why this send can fail, and with what;
- why this handler isn't interrupt-safe;
- why this override must be `@[async]`.

It's available on the command line and on hover in an editor.

**Builds on:** `--explain-dispatch`, `--explain-effects` (built in phase 16, with `allocationReason` chains `a → b what`), and the query API (`src/semantic/query.h`, with the `bob` Python module).

**Prior art:** Rust's borrow-checker explanations, Swift's optimization remarks, Clang's `-Rpass`.

**First step:** attach a "because" chain to allocation and failure decisions, and expose it through the query API.

**Cost:** low-medium, and incremental. Mostly it records reasons the analyses already compute.

## 6.5 Units of measure
**Idea.** Unit-checked arithmetic at compile time:
- `distance / time` has type `m/s`;
- adding `Pixels` to `Points` is an error;
- conversions are explicit messages.

It uses no run-time representation: values are plain numbers.

**Builds on:** distinct types (`Meters fromValue:`), the bob-coded core (Part 4) and compile-time execution. Unit algebra can be written as compile-time messages in the core, rather than as special compiler code.

**Prior art:** F# units of measure.

**Use:** physics and simulation, and graphics and UI code, where mixing device pixels, logical pixels and points is a classic source of high-DPI bugs.

**First step:** a `with arithmetic` option for distinct types (the earlier syntax review's suggestion), then products and quotients of units.

**Cost:** medium, after the core exists.

## 6.6 Signed, verifiable bob modules
**Motivation (user).** Developers dislike code-signing certificates: they cost a lot for little benefit. Can bob support authenticating who wrote a program, perhaps with a blockchain?

**Two problems, kept apart:**
- **Trust by the operating system** (Windows SmartScreen, macOS Gatekeeper). Only signatures that chain to the OS vendor's approved authorities count, and bob can't change that. The landscape as of late 2026:
  - Microsoft's Azure Artifact Signing (formerly Trusted Signing) is about $9.99 a month, against $150–300 a year for a CA certificate;
  - individual developers can use it only in the USA and Canada;
  - SmartScreen reputation still builds slowly, so early warnings are expected;
  - certificates issued since 1 March 2026 are limited to 460 days (CA/B Forum ballot CSC-31).
  
  bob's role here is just to make signing a one-step part of `bobc` (calling `signtool` or Artifact Signing).
- **Trust inside bob's world.** This covers every image bob loads itself: `Library load:`, the kernel's `loadImage:`, and the bootloader loading the kernel. bob's runtime decides these, with no CA involved. This is where bob can do something real.

**No blockchain: a transparency log.** What's useful about a blockchain here is an append-only public record that can't be quietly rewritten. A transparency log gives that without consensus, mining or tokens: a signed Merkle tree, as in Certificate Transparency and Go's checksum database. Sigstore runs a free one for software (Rekor). Its "keyless" signing ties a short-lived (10-minute) certificate to an OpenID Connect identity such as GitHub or Google, and logs every signature. npm, PyPI, Maven Central and CPython releases already rely on it. bob should use Sigstore (or run its own Rekor) rather than invent a chain.

**Design:**
1. **Reproducible builds.** The same sources and the same `bobc` must produce a byte-identical file, so anyone can rebuild a published binary and check it. That answers "what is this?", which is often worth more than "who signed it?".
   - Today (still true at `5d86b46`): `linker.cpp` doesn't pass `/Brepro`, so lld-link probably stamps the link time into the PE header. Diagnostics may embed absolute paths. `bobc` emits no debug information yet (no PDB), so there's nothing there to normalise; when CodeView arrives (the debugging proposal), its paths and the PDB GUID must be deterministic too.
   - Needed: `/Brepro` (or a fixed timestamp), path normalisation, and a deterministic order for anything collected in hash tables (class registries, export lists).
   - Test: build twice, in different directories, and compare the bytes.
2. **A provenance manifest in every image** (a `.bobprov` section, and in the `.bobi`):
   - the hash of each source file and each dependency;
   - the `bobc` version and options;
   - the capabilities the module uses (6.1);
   - the module's name and version.
   
   This is small, readable by tools, and covered by the signature.
3. **Free signatures:** `bobc sign`, with either
   - an Ed25519 key the developer generates (no CA, no cost), or
   - Sigstore keyless signing with an existing identity.
   
   The signature covers the image hash and the manifest. It ships alongside the file, or inside it as a Sigstore bundle carrying its transparency-log inclusion proof, so it can be checked offline.
4. **Checks at load time, by policy.**
   - `Library load:` / `loadImage:` take a trust policy: accepted keys or identities, whether a log inclusion proof is required, and the capabilities granted.
   - Example: "plugins signed by these keys, logged, and asking only for `FileSystem` read".
   - Signing (who) plus capabilities (what it can do) is what users actually need.
   - A failed check is an `IoError`-style failure that names the reason.
5. **Key pinning for small publishers (as in SSH).** The first install remembers the publisher's key. An update signed with a different key gets a loud refusal or warning, unless it carries a rotation statement signed by the old key. This is free and catches hijacked updates, the most damaging case.
6. **A chain of trust for the kernel.**
   - `bootLoader.bob` checks `kernel.efi` against a compiled-in public key before jumping to it.
   - The kernel checks each DLL before `loadImage:`.
   - Log proofs travel with the files, so no network is needed.
   
   This works alongside UEFI Secure Boot (which checks the loader itself), not in place of it.
7. **Monitoring.** A small `bob-monitor` tool, or Sigstore's `rekor-monitor`, watches the log for signatures made under a publisher's identity. A stolen identity can't sign quietly.

**What it doesn't do.** A signature proves who signed, not that the code is safe; malware can be signed too. The log makes misuse visible and lets trust be revoked, the capability limits cap the damage, and reproducible builds let anyone check the binary against its source.

**First step:** reproducible builds (item 1). It's useful by itself, needs no cryptography, and everything else builds on it. Then the manifest, then `bobc sign` and verification in `Library load:` with Ed25519 keys, then Sigstore and transparency logs.

**Cost:** low for item 1, medium overall. The cryptography is standard (Ed25519, SHA-256). The freestanding runtime needs a small, allocation-free implementation of both for the kernel path.

## 6.7 Live editing: considered, constrained (user is very cautious)
**Concern (user).** Accepting new code into a running program is code execution by design. Debug executables leak all the time: in bug reports, on test machines, from CI jobs pointed at the wrong configuration. So any design where an `.exe` carries the ability to accept code will eventually be somewhere it shouldn't.

**The only acceptable form.** `bob run --live` runs the program *inside the compiler's own JIT* (the same mechanism as compile-time code). It writes no executable, DLL or file, so there is nothing to ship or leak, and the ability ends with the session. Normal `bobc` builds have no live mode at all, not even behind a flag.
- Swaps are allowed only when the interface diff (1.11) proves them safe.
- Swaps are checked against the granted capabilities (6.1).
- Hosted programs only, never kernels or UEFI.

**Alternative.** A very fast edit-build-restart loop, possibly with saving and restoring program state, gives much of the benefit with no new attack surface.

**Status:** not planned. Revisit only in the in-compiler form.
