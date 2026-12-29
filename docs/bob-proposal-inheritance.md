# bob: inheritance proposals (closed hierarchies, deinit, class-side inheritance, @[final], @[override])

> **Superseded.** Merged into `bob-classes-and-core-types.md`, which has the current status. As of 2026-12-28, items 1 (as `@[open]`, phase 28), 2 (as `destroy`), 3 and 5 are built, and 4 (`@[final]`) was dropped. Kept for the reasoning.

Written 2026-12-09 against `main` at `1ac0fe8`. Code references are to that commit; nothing was compiled.

Status of each item:
| # | Item | Status |
|---|---|---|
| 1 | Subclassing across modules (closed hierarchies) | For discussion; recommendation below |
| 2 | `deinit` | Agreed: implement. Sketch below |
| 3 | Class-side messages inherited | Agreed: oversight, implement. Sketch below |
| 4 | `@[final]` | Open: implement sensibly or remove |
| 5 | `@[override]` mandatory? | For discussion; recommendation below |

---

## 1. Subclassing across modules

### Today
A concrete class can only be subclassed in its own module (`analyzer.cpp:633`, `sema.closedClass`). There's no `@[open]`. Protocols are the only way to extend across modules. design.md §5.4 calls a future `@[open]` "a purely additive change".

### What the closed hierarchy buys
It is more than call speed. Several whole-hierarchy analyses assume the compiler sees every override:
- **Dispatch:** direct calls when one implementation is reachable, and vtables whose layout only the module controls. Importers devirtualise from the implementation sets in the interface.
- **Escape analysis:** each message's "what it keeps" summary is computed over every implementation a vtable send can reach (semantics.md). Stack placement of objects depends on it.
- **Failure inference:** "one type per family". Overrides are inferred and joined to a common type across the hierarchy (semantics.md §Failures).
- **Contracts:** inherited `pre`/`post` are compiled in the same unit, because "an override is always in the same unit as the message it overrides".
- **Shareable rules:** subclasses of synchronized classes must keep every field protected. `copy` through a base checks shareable fields in subclasses.
- **No fragile base class:** neither the ABI kind (vtable slots shift) nor the semantic kind (a base starts calling `self foo` and breaks a subclass written by a stranger).

### What it costs, long term
- **Framework-style libraries.** No `class MyWindow inherits Window` from another module. That is the VCL, UIKit and Qt pattern, and what a bob UI framework would naturally want. The alternative is protocol + composition (Go, Rust, SwiftUI). It works, but today it is verbose:
  - protocol defaults can't touch fields;
  - forwarding to a helper object is hand-written, one message at a time;
  - protocols can't declare class-side messages yet.
- **Module boundaries become architecture.** A hierarchy can't be split across modules, so large hierarchies pull code into one big module. Splitting a module later is a breaking change if it splits a hierarchy.
- **Testing.** A test module can't subclass a concrete class to stub it. Code has to be designed around protocols from the start, or tests need same-module privileges (Swift's `@testable`).
- **DLLs.** Importers bake in "this message has one implementation, call it directly". A new version of a bob DLL that adds an override to an exported class silently breaks already-built importers. The interface already changes when a subclass is added, so this needs version bumps, and plugins must cross on protocols (which `Plugin` already does). This applies to closed hierarchies today, not just to an open future.
- **`@[open]` is additive to the language but not cheap for the compiler.** An open class needs:
  - a stable, versioned vtable layout;
  - declared (not inferred) failure types and escape summaries at the boundary;
  - contracts exported the way protocol contracts are now;
  - an `init` chain that crosses modules.
  
  Protocols already force all of this, which is why they're the extension point.

### Where other languages went
The trend is closed by default with an explicit opt-in:
- **Kotlin:** final by default, `open` to allow subclassing.
- **Swift:** `public` vs `open`, per class and per method.
- **C#:** guidance to seal classes.
- **Java:** `sealed`.
- **Dart 3:** `final`, `base` and `interface` class modifiers.

Almost none forbid it outright. Delphi and C++ are open by default, and the VCL's design depends on it.

### Recommendation
Keep closed as the default and the rule for now. Don't promise "never": plan `@[open]` the Swift way, on the class *and* on each overridable message, so non-open messages stay devirtualised. Meanwhile, make the composition path cheaper, because closed hierarchies push everyone onto it:
- forwarding sugar (`delegates Drawable to painter`);
- protocol requirements backed by fields (`msg frame -> Rect;` satisfied by a public field `frame`);
- class-side messages in protocols;
- a `--test-of=module` build that grants a test unit same-module rights.

---

## 2. `deinit`: sketch

### Today
The generated `destroy` (`codeGenerator.cpp:427–440`) only releases reference fields. `File` is hard-coded there to close its handle. `bobRelease` (`objects.cpp:197`) sets `bobObjectDestroyed`, holds a weak count, calls `isa->destroy`, then drops the weak count.

### Language
```
class DmaBuffer {
    private { address: uint64; pages: uint64; }
    msg deinit {
        @[unsafe] (Pages free: address count: pages);
    }
}
```
- `msg deinit` takes no arguments and returns nothing. At most one per class. You can't send it (`sema.invalidDeinit`), and it is the mirror of `init`.
- **Order:** the most-derived class's `deinit` first, then each superclass's, then all reference fields are released. Fields are still usable inside `deinit`. This is Swift's order, and C++'s and Delphi's with `inherited` placed last.
- **Not allowed:** in protocols, `@[static]`, `@[async]`, private, or failing out. A `deinit` may use an `error { }` section, but every failure must be handled inside it.
- **`self` can't escape:** storing, returning or capturing `self` is `sema.deinitKeepsSelf`. This reuses the existing per-message summary of what a message keeps, with `self` treated as a borrowed parameter.
- **When it runs:**
  - on the thread that drops the last strong reference;
  - for a `@[shareable]` object, without taking a turn, since nothing else can reach it;
  - for stack-placed objects, at scope exit (`destroyStackObjects` already calls `destroy`). That gives deterministic scope guards with `@[stack]`.
- **When it doesn't run:**
  - objects in reference cycles (they leak, as now);
  - objects still alive at program exit (the leak report lists them);
  - immortal objects.
  
  Never in interrupt handlers: they can't release, so they can't trigger one.
- **Weak references** already read `nil` during `deinit`, because the destroyed flag is set first. Same as Swift.
- **Reflection:** not listed in `c messages`, and `perform:` can't reach it, like `init`.
- **Records and handles:** no `deinit`. They are values and copy freely, so wrap a resource in a class. Move-only records would be a separate, later proposal.

### Implementation
1. **sema:** a `declareDeinit` next to `declareInit` (`analyzer.cpp:791`), plus the checks above. Store it as `ClassInfo::deinitMessage`.
2. **codegen:** a `deinits(object)` function per class that mirrors `inits` (`codeGenerator.cpp:480`) in reverse: its own `deinit`, then `superclass deinits`. In `destroy`, call `deinits` before releasing the fields. Classes in the chain without a `deinit` emit nothing.
3. **runtime:** make `bobRetain`/`bobRelease` no-ops on an object with `bobObjectDestroyed` set. Otherwise a temporary retain/release of `self` inside `deinit` takes the count 0→1→0 and destroys it twice. Both functions already test `flags & bobObjectImmortal`, so the mask becomes `immortal | destroyed` at no extra cost. Safe because sema forbids keeping `self`.
4. **Cross-image:** a DLL class's `deinit` runs through its own `isa->destroy`, which already works across images. DLLs are never unloaded, so the code is always there.
5. **Clean-up:** the `File` special case in `destroy` can become `File`'s own `deinit`.
6. **Tests:**
   - order through a three-level chain;
   - stack objects at scope exit, including `return` and `break` paths;
   - weak reads `nil` inside `deinit`;
   - a send to `self` inside `deinit` doesn't double-destroy;
   - `sema.deinitKeepsSelf`;
   - a DLL class with a `deinit`;
   - a `@[shareable]` class.

---

## 3. Class-side inheritance: sketch

### Today
`checkClassSideSend` (`analyzer.cpp:1051`) looks only in the receiver class's own `classMethods`, so `Dog named:` doesn't find `Animal`'s `@[static] msg named:`. The docs imply inheritance ("from code of the class or a subclass").

### Proposal
- **Lookup** walks the superclass chain, in sends and in the private-access check.
- **Overriding** a class-side message follows the instance rules: same signature, same visibility, and `@[override]` if item 5 is adopted.
- **Dispatch stays static.** Without reflection, the receiver of a class-side send is always a class named in the source, or `self`/`super` in class-side code. So the implementation is known at compile time.
- **Decision: what is `self` in an inherited class-side message?**
  - **(a) The receiver class** (Smalltalk, Delphi, Swift `class func`). `Dog named: "Rex"` runs `Animal`'s code with `self` = `Dog`, so `self name: n` builds a `Dog`.
    
    Implement it by specialising the message per receiving class that actually sends it. That's finite, because the hierarchy is closed. If `Dog` has a required field the inherited factory doesn't pass, that becomes a compile error naming `Dog` at the send. This is Swift's `required init` problem, caught by specialisation.
  - **(b) The declaring class** (C++/Java statics). Simpler, but an inherited factory then quietly returns an `Animal`. That's a trap.
  
  Recommend (a). The declared result type stays as written (`-> Animal`). A `-> Self` result type could follow.
- **Later, separate:** class-side messages in protocols (currently "a later phase"), and polymorphic class values (Delphi's `class of T` with virtual constructors). Today that exists only through reflection (`c new` at `invoke`), and would need a class-side vtable.

---

## 4. `@[final]`: open item

### Today
design.md lists `final` among the attributes and §5.4 says it's allowed on classes and messages. No code in `src/` reads it. I found no check that rejects unknown attributes, so it is probably accepted and ignored.

### Options
- **Implement:**
  - `@[final] class` → `inherits` it is `sema.finalClass`;
  - `@[final] msg` → overriding it is `sema.finalMessage`;
  - checks in `resolveClass` and `completeClass`, about 20 lines;
  - written into interfaces.
  
  Value: intent inside a module, and it becomes meaningful for real if `@[open]` (item 1) ever exists.
- **Remove:** drop it from design.md. With closed hierarchies, the compiler already knows which messages are overridden.

### Separately
Reject unknown attributes (`sema.unknownAttribute`), so a misspelt or unimplemented attribute can't pass silently.

---

## 5. Should `@[override]` be mandatory?

### Recommendation: yes
Require it whenever a message's selector already exists in a supertype: an instance message of a superclass, a protocol message (required or default), or, after item 3, an inherited class-side message. A marker with nothing to override is an error too.

Why:
- **Typos.** bob has no overloading, so a misspelt override (`sounds` for `sound`) silently declares a new message. Today nothing catches this.
- **Accidental overrides.** Adding `area` to a base class silently overrides every subclass's existing `area` if the signature matches. Mandatory markers make that a compile error in each subclass.
- **Readers see inherited obligations.** In bob, an override inherits its supertypes' contracts (`pre`/`post` run), its failure family and its `@[async]`-ness. The marker says "rules from above apply here", which is more than in most languages.
- **Precedent.** Swift, Kotlin and Delphi require it, and C++ added `override` for the same reasons.

### Cost
One more attribute on every override, and the earlier syntax review already flagged attribute noise. If common attributes become keywords (`static msg`), this should be `override msg`. The rule is the same; only the spelling changes. Not required on `init`, `deinit` or `copy`: they chain or are generated rather than override.

### Migration
A `bobfmt --fix` or compiler fix-it can add the markers. Existing overrides are few (tests/programs/run: polymorphism, classes, privateMessages and the itables samples).
