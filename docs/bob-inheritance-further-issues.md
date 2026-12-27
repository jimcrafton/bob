# bob: further inheritance issues

> **Superseded.** Merged into `bob-classes-and-core-types.md`, which has the current status. As of 2026-12-26, issues 1, 2, 3d, 3e and 7 and `supports:` (4B) are done. Privacy (3a–3c) and abstract messages (8) are phase 27. Kept for the reasoning.

Companion to `bob-proposal-inheritance.md`. Written 2026-12-09 against `main` at `1ac0fe8`. Found by reading the code; nothing was compiled, so the "likely bug" items need a test to confirm.

## Likely bugs

### 1. Two protocols with the same default message
`completeClass` (`analyzer.cpp`, the protocol loop) adopts a protocol default only when the class doesn't already have one. When two protocols a class implements both have a default for the same selector, the first one processed wins silently. The order is the reverse of the `implements` list, because the loop pops from the back.

If the two defaults have **different signatures**, the second protocol's signature is never compared. `emitConformances` (`codeGenerator.cpp:260`) then fills that protocol's witness slot with `info->lookup(selector)`, which is the other protocol's default. A send through the second protocol calls a function with the wrong parameter and result types.

**Fix:**
- compare each protocol's declaration against whatever the class ends up with, including adopted defaults;
- when two adopted defaults clash, require the class to define the message itself (Java's rule).

Tests: the same signature (must now be an error or a defined order), and different signatures (must be an error).

### 2. Generated `copy` + `deinit` = double release
Every class gets a shallow `copy`. Once `deinit` exists, copying an object that owns a resource (a handle, pages) gives two objects whose `deinit`s both free it.

**Rule:** a class whose chain has a `deinit` gets no generated `copy`. It declares its own `copy`, or copying it is an error (`sema.noCopy`). This is C++'s rule of three, decided by the compiler. It should go in with `deinit`.

## Design gaps

### 3. Field access and privacy (revised 2026-12-09)

**What the code does today:**
- **From outside the class,** a public field is reached only through its generated accessor messages: `p x` and `p x: 5`. These compile to a plain load or store. `p.x` from outside is `sema.privateField` ("use the accessor 'x' instead", `analyzer.cpp:3044`). A public field is writable from outside unless the class is `@[shareable]`, where outside writes are an error.
- **Inside a class,** `.` works on any instance whenever the current class `isKindOf:` the field's owner (`canAccessField`, `analyzer.cpp:1042`). So code in `Dog` can read `cat.name` from a `Cat` when `name` is private in `Animal`.
- **Private messages** can be sent only to `self` or `super`.

**Decided (user, 2026-12-09):** a private field can be reached on any instance of the class that declares it, and from a subclass only through `self`. This keeps `other.x` in `Point plus:` working and removes the sibling access.

**Recommendation: keep "outside goes through messages".** This is the uniform access principle (Eiffel, Smalltalk, Self, Ruby; Swift and C# properties). It costs nothing at run time, because accessors are plain loads.
- **The representation can change without touching callers.** A stored field can become a computed message, and the reverse. Delphi added `property`, and C++ grew getter/setter boilerplate, to get this back.
- **There's one place to attach rules.** `@[shareable]` already depends on it (outside reads take a turn, outside writes are refused). Invariants or contracts on setters, change notification for UI bindings, and `@[mutex]` checks can attach there later.
- **`.` keeps one meaning:** raw storage, used only by the code that owns it. Records are the type for data reached directly with `.`.
- **What it costs is syntax.** `p count: p count + 1` is clunky. Assignment to accessors and `incr`/`decr` fix it. See 3e.

**Refinements this implies:**
- **(3a) The privacy rule above, for fields.** `.` on another instance is allowed only for fields the current class declares. Inherited fields are reached by bare name on `self` only. Another instance's inherited public fields go through accessors.
- **(3b) The same rule for private messages.** A private message can be sent to any instance of the declaring class from that class's code, and from subclasses only to `self`. Then "private" means one thing for fields and messages, and comparison and equality code (`other privateKey`) works. Today's receiver-only rule for messages is Ruby's. The aligned rule is closer to C++, Java and Swift.
- **(3c) Read-only public fields.** Today, public means public setter too, so "readable but owned by me" needs a private field plus a hand-written getter. Options:
  - a third section, `readable { count: int64 := 0; }`, which generates only the getter;
  - `@[readonly]` on a field in `public { }`.
- **(3d) An accessor shadowed by a message (likely bug).** Instance sends look up messages before fields (`analyzer.cpp:1135–1160`). If `Animal` has a public field `name` and `Dog` declares `msg name`:
  - `d name` with `d: Dog` calls the message;
  - `a name` with `a: Animal` holding a `Dog` reads the field directly.
  
  The same object answers differently depending on the static type, which defeats the point of uniform access. Fix, either:
  - **(i)** make generated accessors real messages in the override model: overridable, needing `@[override]`, and still a plain load wherever class-hierarchy analysis sees no override; or
  - **(ii)** forbid a message whose selector matches an inherited field's accessor.
  
  Recommend (i): it's what uniform access promises. A class replacing its *own* generated accessor with a `msg x` (a custom getter over a backing field) stays allowed, like a user `@[static]` replacing a generated constructor.
- **(3e) Setters and compound assignment (revised 2026-12-09, user decision).**

  **Decided: the keyword setter `p count: 5` goes.** The user finds it extremely confusing, and it is:
  - it looks like any other keyword message;
  - it looks like a constructor keyword (`Point x: 1 y: 2`);
  - `p count: p count + 1` reads as two unrelated sends.

  **Replacement: assignment to an accessor send.**
  ```
  p count := 5;
  p count := p count + 1;
  p count incr: 1;              # a @[mutating] message (see below)
  ```
  - **Grammar.** An assignment target may be an identifier, a field access, or a *unary send* (`receiver selector`). Today `parseExpressionStatement` (`parser.cpp:1027`) accepts only the first two (`parse.invalidAssignmentTarget`). The change is to accept `NodeKind::unarySend` there, then resolve it in sema.
  - **Meaning.** `r sel := v` sends `r` the setter for `sel`, evaluating `r` once. It's still a message: it goes through the same lookup, visibility, override and `@[shareable]` rules as any send. It's only spelled as an assignment.
  - **Setters are their own kind of message.** Internally the selector is `count:=`, not `count:`, so a setter never collides with an ordinary one-argument keyword message named `count:`. Reflection lists it as `count:=`.
  - **Generated setters:** every public field gets one, as today. A read-only public field (3c) gets none, so `p count := 5` is an error that says the field is read-only.
  - **Custom setters** are declared with the same shape they're used with:
    ```
    msg count := n:int64 {
        check that: n >= 0;
        count := n;
    }
    ```
    One parameter, no result. Declaring one replaces the generated setter for that field (as a custom getter replaces the generated getter). A setter with no field behind it is allowed: a computed property, paired with a getter message.
  - **Overrides:** setters follow 3d. They're overridable, need `@[override]`, and stay a plain store wherever nothing overrides them.
  - **Protocols** can require setters (`msg frame := r:Rect;`), and a class's public field satisfies the requirement. That also gives protocols "requirements backed by fields", which the cross-module discussion asked for.
  - **`p count: 5` after the change:** `sema.setterSyntax`, "'count:' isn't a message; assign with 'p count := 5'". It comes with a fix-it, so a formatter pass migrates existing code.
  - **Built-in setter-like messages follow the same rule.** The main one is the pointer's `p contents: v` (semantics.md, pointers and ports), which becomes `p contents := v`, so `p contents := p contents + 1` works too. `@[atomic]` operations (`add:`, `compare:swap:`) are real operations, not setters, and stay messages.
  - **Inside the class** nothing changes: `count := 5` and `other.count := 5` are field stores.

  **Increment and decrement: superseded 2026-12-09.** The earlier drafts here (a reserved word, then a contextual statement form) are replaced by `bob-proposal-core-types-mutating-messages.md`. `incr`/`decr` become ordinary `@[mutating]` messages declared in bob on the number types: `i incr;` and `p count incr: 5;`. The receiver is passed as a place, with write-back through accessor sends. That's the user's original intent: the built-in types are classes written in bob, and their messages are resolved statically. There's no `+=` family. Other updates use `:=` (`p scale := p scale * 2`).

### 4. Sends the static type doesn't declare (revised 2026-12-09)
The first version of this item asked for a checked downcast. The user's position is that a message-based language shouldn't need one: either the compiler resolves the send statically, or the runtime resolves it dynamically. That's how Smalltalk and Objective-C work, and `isKindOf:` is a code smell in Smalltalk too.

**What bob does today.** The analyzer rejects any send the receiver's static type doesn't declare:
- `a bark` with `a: Animal` is `sema.unknownMessage`, "'Animal' doesn't understand 'bark'" (`analyzer.cpp:3254`);
- bob.md Part 4 states this as the design: "sending something a value doesn't understand is a compile error";
- the dynamic path exists (`bob_msgSend`, a cache, a superclass walk, then the `doesNotUnderstand` trap in `objects.cpp:290`), but only through `perform:`. That needs a `Reflector` on `main` and classes at the `invoke` reflection level.

So the runtime half of the message-passing idea is built but locked behind reflection. The question is how much of it to open up.

**What depends on knowing the implementation at compile time:**
- escape summaries (stack allocation);
- failure inference (one failure type per family);
- inherited contracts;
- `noalloc`/interrupt checks;
- `@[shareable]` turn rules;
- the typing of the send's result.

A truly dynamic send can reach any class in the program that has that selector, including classes in DLLs loaded later.

**Options:**
- **A. Status quo plus guidance.** Polymorphism removes most casts: put the message on the base class or a protocol. Real cases left: heterogeneous data from outside, error handlers that want an error subclass's fields, visitors.
- **B. Ask about messages, not classes (recommended).** A runtime test against a *protocol*, with flow narrowing (P12-12):
  ```
  if a supports: Barker { a bark; }     # or: a ifSupports: Barker do: { [b] b bark }
  ```
  It asks "does this object support these messages?", which is the message-oriented question, not "is it a Dog?". After the test the send is checked statically and goes through the itable. The test is a conformance lookup the runtime already has (`classesImplementing:` uses it), needs no reflection level, and can't fail at the send. Error handlers get the same form for error protocols or classes.
- **C. An explicit dynamic send.** For example `a ?bark` or `a bark ifNotSupported: { … }`, compiled to `bob_msgSend`.
  - Its result type comes from the selector, if every `bark` the program can see has one signature (bob already matches selectors by name across images).
  - It needs method tables with implementations for the classes involved (today only `invoke` level emits them).
  - The analyses above must assume every implementation of that selector.

  It's useful for genuinely open data, such as plugins and scripting.
- **D. Implicit fallback. Rejected (user, 2026-12-09).** Every send the compiler can't prove would become dynamic, as in Smalltalk. Typos would become runtime traps, kernel code would lose its guarantees, and the analyses would lose their precision everywhere, not just where it's asked for. The user's experience with Python at work matches this: errors pile up that only show at run time.

**Recommendation:** B now. C only if a real use appears. D is out (decided). It's still worth deciding whether `case a of { Barker: … }` should exist as the multi-way form of B.

### 5. An override can't extend a protocol default
`super` reaches only the superclass. When a class overrides a protocol's default `describe`, it can't call the default it replaces. Java has `P.super.m()`.

Proposal: `super(Shape) describe`, or allow `Shape describe`-style qualified sends only from implementers.

### 6. Overrides reached during construction
Construction runs all field initializers (which can't use `self`, good), then each `init` superclass first. A base `init` that sends `self foo` reaches the subclass's override before the subclass's `init` has run, so invariants that `init` sets aren't there yet.

Options:
- document it (Delphi behaves the same);
- warn on sends to `self` of overridden messages inside `init`;
- forbid them (Swift's two-phase rule).

Recommend a warning.

### 7. Class-side inheritance vs generated constructors
Today a user `@[static]` message with the same selector as the generated constructor takes precedence. Once class-side messages are inherited, `Animal`'s user `@[static] msg name:` would shadow `Dog`'s generated `name:` constructor.

**Decide:**
- either the receiver's own generated constructor beats an inherited user message;
- or the inherited message wins, and with `self` = the receiver class it builds a `Dog`.

The second is consistent with the inheritance sketch, but should be a stated rule.

### 8. Abstract messages in a concrete class
A base class can't declare "every subclass must provide this". Today you write a body that traps. Proposal: a bodiless message in a class (or `@[abstract]`) makes the class non-constructible. Because the hierarchy is closed, the compiler checks that every constructible subclass defines it. Swift lacks this; C++ and Delphi have it. Protocols cover most cases, but not when the base also has fields.

### 9. Covariant results
Overrides must match types exactly. A subclass can't narrow a result (`msg parent -> Node` in a `TreeNode` returning `TreeNode`). C++ and Swift allow it. Low priority. A `-> Self` result type (see class-side inheritance) covers the common case.

### 10. Hierarchy changes break built importers
Importers bake in implementation sets. Adding a subclass or override in an exported hierarchy changes the interface and requires a version bump, but nothing checks that the bump happened. A `bobc` check that diffs the new `.bobi` against the previous one and reports dispatch-visible changes would protect bob DLL users.

## Suggested order
1. Fix 1 (a soundness bug), and add the copy rule (2) as part of `deinit`. Rework setters (3e, the user wants this immediately): `p count := v`, setter declarations, and a fix-it for `p count: v`. Then `@[mutating]` messages (core-types proposal), which bring `incr`/`decr`.
2. Class-side inheritance with rule 7 decided, plus `@[override]`. Do 3d (accessors in the override model) with it, since it's the same machinery.
3. `supports:` with narrowing (4B). Spelling decided by the user: `supports:`, not `understands:`.
4. Field and message privacy (3a, 3b), read-only public fields (3c), and abstract messages (8).
5. The rest as needed.
