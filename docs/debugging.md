# Debugging bob programs

`bobc -g` writes debug information a Windows debugger reads: CodeView in each object and a PDB beside the image. It's
checked with WinDbg's engine (`dbgeng`), which `cdb`, WinDbg and codetools share. Visual Studio reads the same PDB but
hasn't been tried.

```
bobc -g prog.bob                   # → prog.exe + prog.pdb
bobc -g --make app.bob             # the modules too, each with its own debug information
bobc -g --dll mathlib.bob          # → mathlib.dll + mathlib.pdb
bobc -g --profile=uefi boot.bob    # → boot.efi + boot.pdb
```
- The PDB is named after the image and sits beside it. The image records where it was written.
- `-g` works with every kind of image: console, `--subsystem=windows`, both kinds of DLL, UEFI and freestanding.
- `prog.natvis`, written beside the PDB, tells debuggers how to show the image's types, those of its modules included. The
  PDB has a copy, which cdb and WinDbg use by themselves (`.nvlist` shows it), so the file needn't be shipped or loaded.
- A module's debug information is in its `.lib`, and goes into the PDB of whatever links it. A module compiled without
  `-g` has no lines there. `--make` compiles the modules with the program's `-g` and rebuilds those built without it.
- Without `-g`, objects are byte for byte what they would be if the option didn't exist.
- For stepping and variables, use `-O0` (the default). [What `-O2` loses](#with--o2) is below.

## With cdb or WinDbg
Both come with the Windows SDK's "Debugging Tools for Windows". They look for the PDB where the image says it is, and
bob source by its full path.
```
cdb -lines prog.exe
0:000> l+t; l+s                                  step by source line, and show the lines
0:000> .reload /f prog.exe                       load its symbols
0:000> bp `prog!shapes.bob:19`                   stop at a line (backquotes)
0:000> bp @!"prog!Shape>>areaOf:scale:"          stop in a message: quoted, because of >> and :
0:000> bm prog!Shape*                            stop in every message of Shape
0:000> bp prog!bobRuntimeTrap                    stop when the program traps
0:000> g                                         run
0:000> kn                                        the stack
0:000> dv                                        parameters and locals
0:000> dx self                                   a variable with its fields
0:000> p                                         step over; t steps into, gu steps out
```
- **Traps.** A trap ends the program with exit code 101 and doesn't say where. With a breakpoint on
  `prog!bobRuntimeTrap` the program stops there, and its caller on the stack is the bob line that trapped (`.frame 1`,
  then `dv` for its variables). Failed contracts and `check that:` go to `prog!bobContractFailed`. At `-O2` that frame
  can show the line of the next statement.
- **References.** `dv` shows a variable that is a reference as a pointer; `dx` shows its value.
- **C++ keywords.** `dx` reads names as C++, so it can't take a variable called `short` or `long`. `dv` and `dt` can.
- **Lines with several addresses.** `` bp `prog!file.bob:45` `` answers "Ambiguous symbol error" when a line was compiled
  in more than one place: the body of a `defer` is, once for each way out of its scope, and so is an inlined message at
  `-O2`. cdb lists the addresses it matched; set a breakpoint on each.

## With codetools
Its debugger (the IDE's, and the `cppdebug_mcp` server) opens `-g` programs as they are. Tried with `cppdebug_mcp`:
launching, breakpoints by file and line, stepping over, the stack with bob's names, and locals. It looks for the PDB beside
the program.

A breakpoint on a line with several addresses stays pending there and never stops, for the reason above. Until codetools
sets one on each address, use the first line of the message, or the line after.

## What you see
**Names** are bob's:

| Function | Shown as |
|---|---|
| a message of a class or record | `Shape>>areaOf:scale:` |
| a static message | `Shape class>>named:` |
| a message of the unit | `pick:` |
| a message added with `extends` | `int32>>squared` |
| a block | `[] in main` |
| the initial values of fields | `Shape field initializers` |
| contracts compiled as functions | the message's name, then ` pre` or ` post` |

The program's entry, `bobMain`, is the caller of `main`. Two blocks in one message have the same name and differ by line.

**Types** are described as C++ ones, because CodeView has no code for bob:

| bob | In the debugger |
|---|---|
| class | a pointer to a struct: `objectHeader`, then the fields, inherited ones first |
| protocol | a pointer to the header only |
| record, tuple | a struct; a tuple's unnamed elements are `_0`, `_1` |
| `string` | both of its forms: `buffer` and `info`, or `inlineBytes` when `inlineInfo` is 128 or more |
| array | `count`, `capacity` and `elements`, declared with one element: `dx items->elements[2]` reads further |
| dictionary, hashtable, set | `count`, `capacity` and untyped `entries` |
| optional | `hasValue` and `value` |
| enum | its names; with payloads, `tag` and a union `payload` |
| slice | `data` and `count` |
| block | `code` and `environment` |
| distinct type, subrange | a typedef |

**Values.** With the Natvis, a record shows its fields on one line, `(w = 3, h = 4)`, up to six of them, and an object
shows its declared class. A field named like a C++ keyword shows `?` there; expand the record to see it. A union has no
summary.

**Stepping.** Code the compiler adds (reference counting, thunks, object construction) has no lines, so stepping goes over
it. The runtime does have lines, so stepping into a statement can enter a runtime function such as `bobRelease`; step out
again.

## What doesn't work yet
- **An object's own class.** A variable shows the fields of its declared type, not those of the subclass it holds.
- **Readable strings, dictionaries and optionals.** They show as the structs above. That is what Natvis is for.
- **Two types with one name.** Debuggers look a type up by its name alone. When a program and a module both have a `Pair`,
  a field of that type can show the other one's fields.
- **Evaluating bob expressions.** Debuggers evaluate C++: `self->size.w`, not `self size w`.
- **Stepping into construction.** `Shape new` goes through generated code, so step-into passes over the `init` it calls.
  Set a breakpoint in the `init`.
- **Closing braces.** A message that ends in `return` has no code at its brace, so you can't stop there. Nor has the last
  arm of an `if`.
- **Variables before their declaration.** They are listed from the start of their scope, with whatever is in memory.
- **`pre` variables** while stepping through that message's own `post`.
- **UEFI and freestanding images.** The image and its PDB are built and checked, but nothing has debugged one. QEMU's
  gdbstub needs DWARF, which `bobc` doesn't write.

## With `-O2`
`-g -O2` builds the same instructions as `-O2`, and a breakpoint by line still stops on its line. What's lost:
- **Variables.** Many are gone or show `<value unavailable>`. In the test program `debugValues.bob`, 16 of the 44 names
  recorded at `-O0` are still there at `-O2`.
- **Frames.** Small messages are inlined. They still show in the stack, marked `(Inline Function)`, with their names and
  lines, but `bp` by name needs `bm`.
- **Order.** Stepping jumps between lines, skips some, and can run past the end of the program's code after an inlined call.
- **Captured variables and large records.** Variables a block captures can be unreadable. Records passed by address are
  listed as locals rather than parameters.

At `-O0`, `-g` changes the code a little: it adds stack slots (`<name>.debug`) holding the addresses of captured variables
and large record parameters, puts an instruction after calls that never return (so a trap's frame shows its own line),
and lays blocks out in source order. At every level it adds unwind tables to all functions.

## Tests
`tests/debugInfoTests.cpp` reads the PDBs with `llvm-pdbutil`. `tests/debuggerTests.cpp` runs programs under `dbgeng`:
breakpoints, the stack, variables and stepping. Both are skipped when the tool isn't installed ([building.md](building.md)).

## Not built
In the order `bob-proposal-debugging.md` puts them:
- **The rest of Natvis**: strings, containers, optionals, payload enums, blocks and an object's own class.
- **`.bobmeta`**, a section in the image: build id, classes and interfaces, for crash handlers and tools.
- **The `.bobdb` sidecar**: what CodeView can't say, such as blocks' home messages, dispatch and spawn sites.
- **DWARF** for freestanding targets.
