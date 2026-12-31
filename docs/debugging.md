# Debugging bob programs

`bobc -g` writes debug information a Windows debugger reads: CodeView in each object and a PDB beside the image. It's
checked with WinDbg's engine (`dbgeng`), which `cdb`, WinDbg and codetools share. Visual Studio reads the same PDB but
hasn't been tried. For Linux and macOS it writes DWARF, for gdb and lldb: [On Linux and macOS](#on-linux-and-macos). The
rest of this page is about Windows where it says PDB or Natvis.

```text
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
```text
cdb -lines prog.exe
0:000> l+t; l+s                                  step by source line, and show the lines
0:000> .reload /f prog.exe                       load its symbols
0:000> bp `prog!shapes.bob:19`                   stop at a line (backquotes)
0:000> bp @!"prog!Shape>>areaOf:scale:"          stop in a message: quoted, because of >> and :
0:000> bm prog!Shape*                            stop in every message of Shape
0:000> bp prog!bobRuntimeTrap                    stop when the program traps
0:000> dx prog!bobTrapReasonText[reason]         there: what the trap says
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
- **A trap's text.** `bobRuntimeTrap(int32_t reason)` gets a number (`abi::TrapReason`). Its text is in the program:
  `const char* const bobTrapReasonText[]`, indexed by that number, with `const int32_t bobTrapReasonCount` entries. Entry 0
  is "unknown trap", for a number outside the array. A tool should read these two rather than keep a copy: new
  reasons are added at the end. Stopped on the first instruction, the number is also in `ecx`.
- **References.** `dv` shows a variable that is a reference as a pointer; `dx` shows its value.
- **Long containers.** `dx` lists 100 elements; `dx -c 100 items` goes on from there, without the class names of objects.
- **C++ keywords.** `dx` reads names as C++, so it can't take a variable called `short` or `long`. `dv` and `dt` can.
- **Lines with several addresses.** `` bp `prog!file.bob:45` `` answers "Ambiguous symbol error" when a line was compiled
  in more than one place: the body of a `defer` is, once for each way out of its scope, and so is an inlined message at
  `-O2`. cdb lists the addresses it matched; set a breakpoint on each. So are the header of a `while` and a loop
  written on one line.

## On Linux and macOS
`bobc -g` writes DWARF 5 there, the same for both but for where it goes:

| | Linux | macOS |
|---|---|---|
| The debug information | in the program itself, no other file | in `prog.dSYM`; keep it beside the program. `dsymutil` makes it, from Xcode's command line tools |
| A bob library's | no bob libraries yet (LX-21) | a bundle of its own, `libapi.dylib.dSYM`, beside the library |
| Debuggers | gdb and lldb | lldb |
| Checked with | gdb 15 and 17, lldb 18 and 21, in WSL | Xcode's lldb |

A module's is in its `.a`, and goes along into the program, as the runtime's own does. Without `-g` neither does.
```text
gdb prog                                            lldb prog
break shapes.bob:19                                 breakpoint set -f shapes.bob -l 19
break -function Shape>>areaOf:scale:                breakpoint set -n "Shape>>areaOf:scale:"
rbreak ^Shape                                       breakpoint set -r "^Shape"
break bobRuntimeTrap                                breakpoint set -n bobRuntimeTrap
print bobTrapReasonText[reason]                     print bobTrapReasonText[reason]
backtrace                                           bt
info args / info locals                             frame variable
print *self                                         frame variable *self
step, next, finish, continue                        step, next, finish, continue
```
- **Names** are bob's, as in the table below. On Linux, debuggers add the types of the parameters:
  `Shape>>areaOf:scale:(Size, int32)`. A plain `break pick:` doesn't work in gdb, because `:` separates a file from a
  line; `break -function pick:` does.
- **Sources** of a Linux program made on Windows are recorded where `bobc` found them, as `D:/code/…`. Say where WSL has
  them, in `~/.gdbinit` (`set substitute-path D:/ /mnt/d/`) or `~/.lldbinit` (`settings set target.source-map D:/ /mnt/d/`).
  Without it everything works but showing the source.
- **Stepping** is as on Windows, but gdb goes from the last statement of a `for` loop over a range straight to the first,
  without stopping on the header in between. lldb stops there.
- **A `defer`'s line** has one breakpoint, which stops at every way out of the scope.
- **Code without a line** has line 0, DWARF's way to say so.
- **`bobTrapReasonCount`** isn't in the program: nothing there uses it, so the linker drops it.
- **"was compiled with optimization"** is about the runtime, which always is.

**Strings, containers and objects.** `bobDebug.py` (`src/shared`) does for both debuggers what the Natvis does on Windows.
Without it values are shown as they're stored: a `string` is `buffer` and `info`, an array is `storage`. Each debugger has
to be told about it once:
- **gdb** finds it in the program: `-g` programs have it in a `.debug_gdb_scripts` section, so it always fits the
  program, also on another machine or with a core dump. gdb runs such a script only from folders you trust. Until then it
  says "auto-loading has been declined". Name the folder your programs are in, in `~/.gdbinit`:
  `add-auto-load-safe-path /mnt/d/code`.
- **lldb on Linux** doesn't look in programs. The file is beside `libbobrt.a`; put this in `~/.lldbinit`, with the whole
  path: `command script import /mnt/d/code/bob/out/build/linux-release/lib/bobDebug.py`. gdb takes the same file with `source`.
- **lldb on macOS** finds it in the `.dSYM`, and runs it only when told to. Put this in `~/.lldbinit`:
  `settings set target.load-script-from-symbol-file true`. Without it lldb names the script and the command that loads it.

| | gdb | lldb |
|---|---|---|
| string, optional, enum, block | as in the table below | as in the table below |
| record, tuple | gdb's own way, `{w = 3, h = 4}` | as in the table below |
| fixed array of bytes | `{7, 8, 9, 10}` | `(7, 8, 9, 10)` |
| array, slice, set | `{count = 3} = {10, 20, 30}` | `{count = 3}`, then `[0] = 10` … |
| dictionary, hashtable | `{count = 2} = {["bo"] = 7, ["cy"] = 9}` | `{count = 2}`, then `[0] = "bo" = 7` … |
| a variable that is an object | its own class and where it is, `Puppy @ 0x7ffff7ea0180` | the same, `0x00007ffff7ea0180 Puppy` |
| the object, `*animal` | `Puppy = {legs = 4, …, weeks = 8, [refs] = 2}` | the same, a line each |

- **An object** has every field of the class it is, whatever the variable's type. If that class's module was built without
  `-g`, it has its name and the fields of the variable's type. There's no `[class]`, `[object]` or `[capacity]`, and an
  `int8` is a number.
- **Expressions.** `print` takes C++: `print self->size.h + 1`. lldb's `frame variable` reads fields and elements without a
  compiler: `numbers[2]`, `leaf->size.w`.
- **What's underneath** is shown by `print/r` in gdb and `frame variable -R` in lldb. Fields go by the names they're stored
  under: `print numbers.storage->elements[2]`.

## With codetools
Its debugger (the IDE's, and the `cppdebug_mcp` server) opens `-g` programs as they are: breakpoints by file and line (on
every address a line has), stepping, the stack with bob's names, locals, and traps with their text. It looks for the PDB
beside the program.

## What you see
This is Windows; [On Linux and macOS](#on-linux-and-macos) says what differs there.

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

**Types** are described as C++ ones, because CodeView has no code for bob. The Natvis shows their values in bob's terms, in
`dv` and `dx` alike:

| bob | Type name | Shown as | Expanded |
|---|---|---|---|
| `string` | `string` | `"text"` | `[count]` and `[bytes]`, in bytes |
| `array of: int32` | `array<int32>` | `{count = 3}` | the elements, `[capacity]` |
| `dictionary of: int32` | `dictionary<string, int32>` | `{count = 2}` | the entries, each `"bo" = 7` |
| `hashtable keys: int64 values: string` | `hashtable<int64, string>` | `{count = 1}` | the entries |
| `set of: int32` | `set<int32>` | `{count = 1}` | the values |
| `set of:` an enum | `set<Suit>` | `clubs \| hearts (0x5)` in `dx` | |
| `int32?` | `optional<int32>` | `6` or `nil` | the value |
| `slice of: uint8` | `slice<uint8>` | `{count = 4}` | the elements |
| `block { int64 -> int64 }` | `block<int64(int64)>` | the function it runs, `[] in main` | `[environment]` |
| record | `Size` | `(w = 3, h = 4)`, up to six fields | the fields |
| `tuple [int32, string]` | `tuple<int32, string>` | `(1, "two")` | `_0`, `_1` |
| `tuple [low: int32, high: int32]` | `tuple<int32 low, int32 high>` | `(low = 1, high = 9)` | the fields |
| enum | `Suit` | its names | |
| enum with payloads | `Form` | `circle: (radius = 2.5)`, `point` | the payload |
| class | `Shape*` | its own class: `Circle` | its fields, `[refs]` (the reference count), `[class]` |
| protocol | `Named*` | its own class | the same |
| distinct type, subrange | a typedef | the value | |

- **Module types** have their module's name, in the module's own frames too: `geometry.Point`, `array<geometry.Point>`.
  Debuggers look types up by name alone, so two plain `Point`s would be mixed up. So do a program's types in a
  namespace: `net.tcp.Socket`. Its other types are plain. The summary of an object is the class's own name, `Socket`.
- **An object's own class.** A variable of a base class or protocol type shows every field of the class it holds. With many
  subclasses (more than 16 conditions, one for each class and each class above it that adds fields), those fields are one
  level down, in `[object]`. The debugger evaluates the conditions for every object it lists: 100 objects take 10 ms that
  way in an image with 200 subclasses, and took 11 seconds with the conditions in place.
- **Objects of a DLL's class** show its name and the fields of the variable's type. Conditions cover the image's own classes.
- **Expressions** use C++ names: `size.w`, `leaf->size.h`. A container is a struct with a pointer to its `storage`, null when
  it's empty: `numbers.storage->elements[2]`, or `numbers[2]` in `dx`. `[<Raw View>]` shows what's underneath.
- **An `int8`** shows as C++'s `char`, number and letter: `65 'A'`.
- **A union** has no summary: nothing says which field is in use.

**Stepping.** Code the compiler adds (reference counting, thunks, object construction) has no lines, so stepping goes over
it. The runtime does have lines, so stepping into a statement can enter a runtime function such as `bobRelease`; step out
again.
- **Into a message or block** stops on its first statement, where its parameters can be read. The code before that has the
  line `0xFEEFEE`, which tells a debugger to go on, as MSVC writes it. A breakpoint on the message's name or its first
  line stops on the first statement too. A tool that looks up the line where a function starts gets `0xFEEFEE`, or none.
- **A `for` loop's header** is one run of code: the start, the step to the next element and the test, then the body. A
  breakpoint on it stops once, when the loop starts. From the body's last statement, step over goes back to the header,
  once for each pass. When the body ends in an `if`, it stops at the body's closing brace first. This is also how a
  `do:` with its block written there works (`items do: { [x] … }`), always by way of the closing brace. When a class's
  own `do:` runs the body (`for x in bag`), it steps into that `do:` instead of back to the header.

The engine sets a breakpoint at every address the line table has for a line. It ignores CodeView's statement flag and
the columns, so the header's code has to be in one place; marking part of it wouldn't do.

## What doesn't work yet
- **Text beyond Latin-1 in `dx`.** It prints `.` for characters such as `→` and `€`. `dv` has them, as far as cdb's console
  can show them, and `[bytes]` has their bytes. Both stop at a NUL inside a string.
- **Modules built without `-g`,** or by a `bobc` from before Natvis: their classes show the fields of the variable's type.
- **Evaluating bob expressions.** Debuggers evaluate C++: `self->size.w`, not `self size w`.
- **Stepping into construction.** `Shape name: …` goes through generated code, so step-into passes over the `init` it calls.
  Set a breakpoint in the `init`.
- **Closing braces.** A message that ends in `return` has no code at its brace, so you can't stop there. Nor has the last
  arm of an `if`.
- **Variables before their declaration.** They are listed from the start of their scope, with whatever is in memory.
- **`pre` variables** while stepping through that message's own `post`.
- **UEFI and freestanding images** in a debugger. The image and its PDB are built and checked, but QEMU's gdbstub needs a
  debugger that reads DWARF, which `bobc` writes only for Linux and macOS. An experiment (LX-20, 2026-12-30) shows it can
  work: see [below](#freestanding-programs-under-qemu-an-experiment).

## With `-O2`
`-g -O2` builds the same instructions as `-O2`, and a breakpoint by line still stops on its line. What's lost:
- **Loop headers.** The code is where the optimizer puts it, so a breakpoint on one can stop on every pass.
- **Variables.** Many are gone or show `<value unavailable>`. In the test program `debugValues.bob`, 16 of the 44 names
  recorded at `-O0` are still there at `-O2`.
- **Frames.** Small messages are inlined. They still show in the stack, marked `(Inline Function)`, with their names and
  lines, but `bp` by name needs `bm`.
- **Whole programs behind an `@[extern: "C"]` entry.** The entry itself has no debug information, and what's inlined into it
  loses its own. A small UEFI program that is all inlined into `efi_main` has no lines left.
- **Order.** Stepping jumps between lines, skips some, and can run past the end of the program's code after an inlined call.
- **Captured variables and large records.** Variables a block captures can be unreadable. Records passed by address are
  listed as locals rather than parameters.

At `-O0`, `-g` changes the code a little: it adds stack slots (`<name>.debug`) holding the addresses of captured variables
and large record parameters, puts an instruction after calls that never return (so a trap's frame shows its own line),
and lays blocks out in source order, a loop's step before its body. At every level it adds unwind tables to all functions.

## Freestanding programs under QEMU: an experiment
Tried with a `bobc` changed to write DWARF for `--profile=uefi` and `freestanding`, linked with `lld-link /debug:dwarf`, and
gdb 15 in WSL. No released `bobc` does this. gdb started QEMU itself, `target remote | qemu-system-x86_64.exe … -S -gdb stdio`,
so no port had to be opened between WSL and Windows.

| At `-O0` | |
|---|---|
| Breakpoints, source, `step`, `next`, variables | work, in a UEFI program, the boot loader, the kernel and its timer's interrupt handler |
| Strings, arrays, dictionaries, objects | work, with `bobDebug.py` as it is |
| The stack, `up`, `finish` | wrong after the first frame: images have Windows' unwind tables, not DWARF's. Right with a gdb unwinder in Python (60 lines) that reads `.pdata`, from the kernel through the boot loader to the firmware. It stops at an interrupt's entry |
| Where the image is | the firmware chooses. A script finds it in the table of loaded images that UEFI keeps for debuggers, before the program starts, in 8 seconds. For the kernel, the boot loader's variable `kernel.base` has it |
| The runtime | function names only: its library has CodeView |

- **It's one or the other.** `lld-link` writes a PDB or keeps DWARF, not both, so this needs an option of its own.
- **Size.** In a small UEFI program the file is 30 KB larger than with a PDB, and the same size in memory.
- **At `-O2`** there was little to see, with the PDB as with DWARF: see the entry above.

## Tests
`tests/debugInfoTests.cpp` reads the PDBs with `llvm-pdbutil`. `tests/debuggerTests.cpp` runs programs under `dbgeng`:
breakpoints, the stack, variables, what the Natvis shows, and stepping. Both are skipped when the tool isn't installed ([building.md](building.md)).
`tests/linuxDebugTests.cpp` checks the DWARF with `llvm-dwarfdump --verify` and gives gdb and lldb the same scripted sessions in
WSL; each is skipped without its debugger. Some of them load `bobDebug.py`, as described above, and look at a value of every kind.
On macOS, `tests/lldbTests.cpp` checks the same programs in `lldb`.

## Not built
In the order `bob-proposal-debugging.md` puts them:
- **`.bobmeta`**, a section in the image: build id, classes and interfaces, for crash handlers and tools.
- **The `.bobdb` sidecar**: what CodeView can't say, such as blocks' home messages, dispatch and spawn sites.
- **DWARF** for freestanding targets: [tried](#freestanding-programs-under-qemu-an-experiment), not built.
