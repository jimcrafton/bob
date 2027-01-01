# bob — proposal: `Target`, platform modules and build options

Status: draft, 2026-12-28, against `25cb6d9`. Everything is **[Proposed]** unless marked **[Decided]**. It belongs with `bob-proposal-linux-port.md`, whose LD3 and LD4 it settles. TG-01 (§3) is built since 2026-12-31: `semantics.md`, "`Target`", says how it works. So is TG-02 (§4): "Conditions decided when compiling" there. TG-04 (§5.1) is built too: "Platform folders" there. A freestanding program uses `platform/none/`, and a file in a platform folder searches the folder holding `platform` first. TG-06 is built for Linux and macOS. Build options (§6) are still to come.

**How it was checked.** I read the analyzer, code generator, driver and docs. The CPU feature lists (§3.4) and C type facts (§3.5) come from asking clang 18 for each target. The bob examples haven't been compiled.

## 1. Summary
Three tools, and no `#if`:

| To vary | Use |
|---|---|
| A whole piece of a program, such as COM or the clipboard | A module per system, with the same name and interface (§5) |
| A few lines | An ordinary `if` or `case` on `Target` (§3, §4) |
| Something the person building chooses | A constant marked `buildOption` (§6) |

**[Decided, user, 2026-12-28]**
- A built-in name, `Target`, describes what the program is being built for. It replaces the planned `compiler target`.
- Win32-only compile-time code, such as COM processing, goes in Windows modules.

**The main rule:** code for other targets is still checked, so it can't quietly break. It produces no code.

**Out of scope:** `#if` on arbitrary lines, and an attribute that removes one declaration (§8).

## 2. What's there today
- `emitIf` always generates both sides, even for a constant condition. The optimiser may remove one later, but not at `-O0`.
- `foldConstant` (`analyzerTypeConstants.cpp`) already works out whole numbers, `bool`s, enum members and constants before any code runs. It doesn't do comparisons, `and`, `or` or `isFalse`.
- "Not on this target" errors exist for freestanding programs: `sema.platformHosted`, from `File`, threads, executors and others.
- **Links belong to a module, not to a call.** Importing `win32` makes the program look for `user32` and the rest, whether or not anything calls them. So dropping an `if` isn't enough: a shared file can't import `win32` at all.
- **`--cpu=native` is recorded only as `cpu=native`.** Two machines with different processors write the same `built:` stamp, so `--make` can accept a library built for the wrong one. This is worth fixing by itself (TG-03).

## 3. `Target`
A built-in name, like `Cpu` and `Clock`. Every message is answered while compiling, in ordinary code and compile-time code alike, and costs nothing at run time.

`Target` is what the program is **built for**. `Cpu` is the processor it's **running on**. Compile-time code runs on the machine doing the build, but `Target` still answers for the program being built.

### 3.1 Systems: `Target os`
Each name arrives with its port (TD2, decided 2026-12-31). One that isn't there yet is an error that names the systems this `bobc` has.

| `TargetOs` | Status |
|---|---|
| `windows` | Now |
| `linux` | Now |
| `macos` | Now, on Apple silicon |
| `ios` | Later |
| `android` | Later. Separate from `linux`: another C library and app model |
| `freebsd`, `openbsd`, `netbsd` | Later |
| `none` | Now: freestanding and UEFI programs |

**`case` without `else`** covers every member, as for any enum; `TargetOs` and `TargetArchitecture` have no rule of their own (TD2). When a port arrives, each `case` that misses it becomes an error.

Two questions cover families. `isApple` comes with the macOS port:

| Message | True for |
|---|---|
| `Target isUnix` | `linux`, `android`, `macos`, `ios` and the BSDs |
| `Target isApple` | `macos`, `ios` |

There's no `isWindows` or `isLinux`: `Target os = TargetOs windows` is the one way to ask.

### 3.2 Processors: `Target architecture`
| `TargetArchitecture` | Status |
|---|---|
| `x64` | Now |
| `arm64` | Now, on macOS. Later: Windows on ARM, Linux, phones |
| `riscv64` | Later: mainly boards and kernels |

**32-bit processors and WebAssembly are left out.** bob's own layouts, such as the 16-byte string, assume 64-bit pointers. Supporting them is a separate project, not another name in a list.

### 3.3 Program and memory
| Message | Answers |
|---|---|
| `Target profile` | `TargetProfile hosted`, `freestanding` or `uefi` |
| `Target pointerSize` | `8` |
| `Target isLittleEndian` | `true` for every target above |
| `Target cacheLineSize` | `64`, or `128` on Apple arm64: a sensible spacing for data that threads write, not a promise about the machine |
| `Target vectorSize` | Widest vector register in bytes: 16, 32 or 64 on x64 |

Page size isn't here. Linux on arm64 can use different sizes on different machines, so it has to be asked at run time.

### 3.4 Processor features
Each answers a `bool`: **may this build use it without asking?** A feature the architecture doesn't have answers `false`, so shared code can ask about any of them.

**x64** (from clang; each level includes those before it):

| Level | Messages that become true |
|---|---|
| `baseline` | None: SSE2 is always there |
| `v2` | `hasSse3`, `hasSsse3`, `hasSse41`, `hasSse42`, `hasPopcnt`, `hasCmpxchg16b`, `hasCrc32c` |
| `v3` | `hasAvx`, `hasAvx2`, `hasFma`, `hasF16c`, `hasBmi`, `hasBmi2`, `hasLzcnt`, `hasMovbe` |
| `v4` | `hasAvx512`: F, BW, CD, DQ and VL together |
| only `native` | `hasAes`, `hasPclmul`, `hasSha`, `hasVaes`, `hasGfni`, `hasAvx512Vnni` |

**arm64**, when there's a port: `hasNeon` (always true), `hasLse` (atomics), `hasCrc32`, `hasCrc32c`, `hasAes`, `hasSha`, `hasDotProduct`, `hasFp16`, `hasSve`, `hasSve2`.

**riscv64**, when there's a port: `hasVector`, `hasBitManipulation`.

- **`hasCrc32` and `hasCrc32c` are different checksums.** x64 has an instruction only for CRC-32C. arm64 has both.
- **There's no `Target cpuLevel`.** `native` doesn't match a level, but it does have a definite set of features.
- **A `false` doesn't mean the user's machine lacks it.** For that, use `Cpu cpuid:`. bob can't yet compile one message for a newer processor and pick it at run time.

### 3.5 C's types
| Message | Windows x64, arm64 | Linux x64 | Linux arm64 | Apple arm64 |
|---|---|---|---|---|
| `Target cLongSize` | 4 | 8 | 8 | 8 |
| `Target wideCharSize` | 2 | 4 | 4 | 4 |
| `Target isCCharSigned` | `true` | `true` | `false` | `true` |

These are for checks and calculations. They can't choose a type, because an `if` can't surround a `type` declaration. A binding that needs C's `long` gets it from a platform module:
```
# platform/windows/cTypes.bob:   @[alias] type CLong := int32;
# platform/linux/cTypes.bob:     @[alias] type CLong := int64;
```

### 3.6 Examples
```
if Target os = TargetOs windows { separator := "\\"; } else { separator := "/"; }

case Target os of {
    TargetOs windows: { return "APPDATA"; }
    TargetOs linux: { return "XDG_CONFIG_HOME"; }
    TargetOs macos: { return "HOME"; }              # once the macOS port is there
    TargetOs none: { return ""; }
}

@[constant] LANES := Target vectorSize / 8;          # real64 lanes in one register
```

### 3.7 Names
- `Target`, `TargetOs`, `TargetArchitecture` and `TargetProfile` are made on first use, and a unit's own declaration wins, as with `File`.
- Add them to bobimport's list of built-in names (`interfaceClassName`).
- `Platform` was already taken, by the freestanding hooks.

## 4. Code for other targets

### 4.1 Which conditions count
The compiler decides a condition early when it's made only of:
- `Target` messages, literals and enum members;
- constants and build options made of the same things, from this module or an imported one;
- `=`, `<>`, `<`, `<=`, `>`, `>=`, `+ - * / %`, `and`, `or` and `isFalse`.

`and` with a decided `false`, or `or` with a decided `true`, is decided whatever the other side is. This extends `foldConstant`.

Anything else is an ordinary condition, including a constant that needs code to run. Both sides are kept.

### 4.2 What happens to the unused side
It applies to `if` and `case`, as statements and as expressions.

| Check | Unused side |
|---|---|
| Names, types, unsafe, `return` on every path, `@[noalloc]`, failures | **Checked as usual** |
| "Not on this target" errors | **Not reported** |
| Generated code | None, at every `-O` level |
| C functions it calls | Not referenced |

So an ordinary mistake shows up whichever target you build. A Linux build accepts this, because the apartment is in an unused side:
```
if Target os = TargetOs windows { options apartment: ComApartment sta; }
```
Outside such an `if`, the same line is an error on Linux.

- **One error for "not on this target":** today's `sema.platformHosted` cases stay, and Windows-only features on Linux use a new `sema.notOnTarget`, naming the systems that have it. Both go through one function, which checks whether the code is kept.
- **Explaining it:** `--explain-dispatch` marks an unused side with the reason, and the editor can grey it out.

## 5. Platform modules

### 5.1 Finding them
For each folder searched today, `import clipboard` looks in this order and takes the first match:

1. `platform/<os>/<architecture>/`
2. `platform/<os>/`
3. `platform/apple/`, on Apple systems
4. `platform/unix/`, on Unix systems
5. `platform/<architecture>/`
6. the folder itself, as today

A match in 5 as well as in 2, 3 or 4, with none in 1, is an error (TD3, decided 2026-12-31): neither folder is more specific. The error names both files, and the one to use goes in `platform/<os>/<architecture>/`.

```
app.bob                          # import clipboard;
platform/windows/clipboard.bob
platform/linux/clipboard.bob
platform/apple/clipboard.bob     # macOS and iOS share one
```
- A file inside a `platform` folder also searches the folder holding `platform`, so it can import shared modules.
- The same order applies to `.bobi` files.
- `bobc --make -v` says which file it chose.
- If only other systems have the module, the error says so: "there's no 'clipboard' for linux; found it for windows".

newui already has `src/win32`, `linux`, `macos`, `apple` and `common`, so it fits this layout.

### 5.2 COM and other compile-time code
```
# platform/windows/comServer.bob
module comServer, 1.0.0
{
    class ComServer {
        @[static, compiletime] msg guidFrom: (text: string) -> GUID { … }
    }
}
```
- A Linux build never opens this file, so its compile-time code is neither checked nor run.
- **It should compute, not call Windows.** GUIDs, tables and layouts are fine. A call to a Win32 function would stop the evaluation today (`linkedLater`), and couldn't work when building for Windows from Linux.
- Exported compile-time messages also need a copy that runs on the build machine. That's LD5 in the Linux plan.
- A shared class that must be a COM object on Windows should hold a Windows-only one from a platform module, not implement the interface itself.

### 5.3 Keeping the versions the same
Building for Windows can't see that the Linux `clipboard` lacks a message. Two things help:
- **`bobc --check-targets=windows,linux app.bob`** checks the program for each target in turn, without generating code. Errors name the target.
- **`tools/check.py`** runs it before a push, so a missing message is found without a Linux machine.

It also needs to compare the versions' exported interfaces, since a message nobody calls yet would otherwise go unnoticed. The rule is TD6's (`design.md` §13): everything a caller can write must match. The comparison behind `--compare-interface` is a start, but too strict as it is: it rejects a `CLong` that differs and every message that uses it, as interfaces write aliases out. A message meant for one system only goes in a module with another name.

### 5.4 Output folders
Modules' `.lib` and `.bobi` files go beside their source by default. Shared modules built for two targets would overwrite each other and be rebuilt every time. Use a folder per target: `--unit-output-dir=out/linux`.

## 6. Build options
```
@[constant, buildOption] TRACE_LAYOUT: bool := false;
@[constant, buildOption] MAX_CLIENTS: int32 := 64;
```
```
bobc --make app.bob --option=layout.TRACE_LAYOUT=true --option=app.MAX_CLIENTS=500
bobc --list-options app.bob
```
- **Types:** `bool`, whole numbers, ranges of them (`1 to: 10000`), `string` and plain enums. `buildOption` without `constant` is an error with a fix-it (TD5). The type is written, and the default is a literal or an enum member.
- **Mistakes are errors:** an unknown module or option, a wrong type, or a value out of range. The error lists the module's options.
- **One value per build.** A module can't have different values for two importers.
- **It's an ordinary constant otherwise,** so an `if` on it follows §4. `string` options work everywhere, but aren't part of deciding an `if`.
- **Rebuilding:** a module's `built:` stamp records its own options. A change rebuilds that module, and its importers if the constant is exported.
- **Libraries without source** keep the value they were built with. Asking for another is an error.
- `--serve` takes `--option=` and `--target=` too, so the editor shows the same program the build makes.

There's no built-in "is this a debug build". `-O` and `-g` are separate switches, and programs should behave the same with either. A program that wants one declares its own `DEBUG` option.

## 7. Decisions
| ID | Question | Recommendation |
|---|---|---|
| TD1 | Name of the built-in | **Decided:** `Target` |
| TD2 | Which systems must a `case` without `else` cover? | **Decided 2026-12-31:** every member, as for any enum. Each name is added when its port arrives, so there's no special rule. (The first pick was to have all the names from the start, and to ask only for those this `bobc` can build for) |
| TD3 | Folder order when several match | **Decided 2026-12-31:** most specific first, and an error when a system's or family's folder and a processor's folder both match (§5.1) |
| TD4 | Is `@[noalloc]` checked in the unused side? | **Decided 2026-12-31:** yes, so the promise is the same on every target and a mistake shows on each |
| TD5 | `buildOption` as an attribute on a constant | **Decided 2026-12-31:** yes, written `@[constant, buildOption]`; ranges are allowed as a type too |
| TD6 | Must versions of a platform module match exactly? | **Decided 2026-12-31:** in everything a caller can write, extra exports included, checked by `--check-targets`. What a type name stands for, a constant's value and private fields may differ (`design.md` §13) |

## 8. Left out, and why
| Idea | Why |
|---|---|
| `#if` around any lines | The unused side isn't checked, and tools can't see it |
| `@[when: …]` on one declaration | No case needs it yet: COM fits modules. If one appears, every use would have to sit under the same condition |
| Conditional `import` | §5 does this without syntax |
| OS version | A program runs on versions newer and older than the build machine's. Ask at run time |
| C library, object format, calling convention | Only the runtime and code generator have needed them |

## 9. Steps
S is a day or less, M a few days.

| ID | Task | Size | Done when |
|---|---|---|---|
| **TG-01** | `Target` with its enums, for Windows x64 and the three profiles | M | Every message in §3 has a test, at run time and compile time |
| **TG-02** | Deciding conditions (§4.1), dropping the unused side, and one function for "not on this target" | M | At `-O0`, an unused side's C function isn't in the object file, and `File` in one is accepted in a freestanding program |
| **TG-03** | Record the actual features for `--cpu=native` in `built:` | S | Stamps for two feature sets differ, and `--make` rebuilds |
| **TG-04** | Platform folders (§5.1), `.bobi` files included | M | Each step of the order has a test, and so do the tie error (TD3) and the "found it for windows" error |
| **TG-05** | `buildOption`, `--option=`, `--list-options` | M | Each mistake in §6 has a test. Changing an option rebuilds only what depends on it |
| **TG-06** | Linux values for `Target`, and `sema.notOnTarget` | S | With the Linux port's step 1 (LX-03) |
| **TG-07** | `--check-targets=`, comparing the versions of each platform module. **Done 2026-12-31** (`semantics.md`, "Checking for several systems") | M | A message missing from the Linux version is reported on Windows |

**Order:** 01 to 03 can start now. 04 should come before the Linux port's step 4. 05 can go anywhere after 02. 06 and 07 need the Linux target.

## 10. Risks
| Risk | Answer |
|---|---|
| Shared files fill up with `if Target os` | The book teaches modules first, and `if` for a few lines |
| Features tested on one build only | `tools/check.py` builds with `--cpu=baseline` and `--cpu=v3` |
| A decided condition changes what a program does | It can't: the same condition is true or false either way. Test each program with folding on and off |

## 11. Documents to change
- `semantics.md`: `Target`, decided conditions, platform folders, build options. Take `compiler target` out of its "not yet" list.
- `design.md` §8.2: `Target` in place of `compiler target`.
- `building.md` and `--help`: the new options and output folders.
- `bob.md`: a chapter on programs for several systems. Its two mentions of `compiler target` go.

## Prompt: implementing this plan
Copy this document into the repository's `docs/` folder, then give this to the Claude working there.

```
Read docs/bob-proposal-target-and-build-options.md in full. It adds the built-in name Target,
platform module folders and build options.

Before building
1. Confirm the claims in §2 against the code, and compile the examples in §3.6 as far as today's
   bobc can. Tell me if a claim or a piece of syntax is wrong.
2. Take me through TD2 to TD6 one at a time, with a recommendation. Record the answers in
   design.md as [Decided].
3. Add TG-01 to TG-07 to docs/roadmap.md and docs/project-tracker.xlsx. Show me the list and wait
   for my go-ahead.

Then one task at a time, in the order in §9: test first, the change, every suite in debug and
release, documents, tracker, commit.

Rules
- The unused side of a condition gets every ordinary check. Only "not on this target" errors are
  held back, and only through the one shared function. Don't skip analysis to make an error go
  away.
- Target answers for the program being built, never for the machine running bobc. Test it in
  compile-time code too.
- Deciding a condition mustn't change what a program does. Run the test programs with it on and
  off, and compare.
- No new statement syntax. If something seems to need it, stop and show me the case.

Build TG-01 to TG-05. Leave TG-06 and TG-07 until the Linux target exists.
```
