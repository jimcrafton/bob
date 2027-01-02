# Building bob

## Requirements
On Windows; [Linux](#linux) and [macOS](#macos) have their own.

| Tool | Used for | Where it's found |
|---|---|---|
| Visual Studio 2026 (MSVC `cl`, MASM `ml64`) | building the compiler, runtime and tests | VS developer environment (`vcvars64.bat`) |
| CMake ≥ 3.30, Ninja | build system | bundled with Visual Studio |
| LLVM 23.1.2 (22.1.7 is the oldest tried), Debug and Release builds | code generation library (`bobCompiler`), `llvm-dlltool` | `BOB_LLVM_ROOT` (set by the presets) |
| `lld-link` | linking bob programs | `C:\Program Files\LLVM\bin` (found at configure time, else PATH, else `--linker=`) |
| GoogleTest 1.15.2 | `bobTests`, `bobToolingTests` | downloaded by CMake `FetchContent` at configure time |

Debug builds of bob must link against the **Debug** LLVM build and Release builds against the **Release** build. MSVC's debug and release C runtimes and STL layouts can't be mixed, which is why the presets point at different LLVM roots.

The prebuilt `clang+llvm-<version>-x86_64-pc-windows-msvc.tar.xz` from the LLVM GitHub releases worked as the Release root for 22.1.7. The one for 23.1.2 doesn't on its own: its libraries need zlib and zstd, which it leaves out. [Building LLVM](#building-llvm) has the commands to build a small Release LLVM from source. The `LLVM-<version>-win64.exe` installer has no `lib/cmake/llvm`, so it never works as a root. LLVM ships no Debug build, so a Debug root has to be built from source. Tested with 22.1.7 (Release) and 23.1.2 (Debug and Release).

## Presets
| Preset | Build type | LLVM root |
|---|---|---|
| `x64-debug` | Debug | `D:/code/LLVM-23.1.2_debug` |
| `x64-release` | RelWithDebInfo | `D:/code/LLVM-23.1.2` |
| `x64-tooling-debug` | Debug | none: [only the tooling libraries](#only-the-tooling-libraries) |
| `x64-tooling-release` | RelWithDebInfo | none |
| `mac-debug` | Debug | `/opt/homebrew/opt/llvm`: [macOS](#macos) |
| `mac-release` | RelWithDebInfo | `/opt/homebrew/opt/llvm` |

### Building LLVM
This makes a Release LLVM with only what bob's build and tests use. It takes about 15 minutes with 24 processors. From a VS developer prompt, in an
empty folder:
```text
curl -LO https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.2/llvm-project-23.1.2.src.tar.xz
mkdir source
C:\Windows\System32\tar.exe -xf llvm-project-23.1.2.src.tar.xz -C source --strip-components 1 --exclude "*/test/*" --exclude "*/unittests/*" --exclude "*/mlgo-utils/*.py" "*/llvm" "*/lld" "*/clang" "*/libc" "*/cmake" "*/third-party" "*/libunwind"
cmake -S source/llvm -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=D:/code/LLVM-23.1.2 ^
  -DCMAKE_C_COMPILER=cl.exe -DCMAKE_CXX_COMPILER=cl.exe "-DLLVM_ENABLE_PROJECTS=clang;lld" -DLLVM_TARGETS_TO_BUILD=X86 ^
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_DIA_SDK=OFF ^
  -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF -DCLANG_ENABLE_STATIC_ANALYZER=OFF ^
  "-DLLVM_DISTRIBUTION_COMPONENTS=llvm-headers;llvm-libraries;cmake-exports;lld;llvm-dlltool;llvm-pdbutil;libclang;libclang-headers"
cmake --build build --target install-distribution
```
The files `tar` leaves out are ones Windows can't unpack, or that nothing here needs. `BOB_LLVM_ROOT` is then the install prefix.

### LLVM in a different place on this machine
Set an environment variable to the LLVM root (the folder that holds `lib/cmake/llvm`). It wins over the preset's path, so the presets can stay shared between machines:

| Variable | Used by |
|---|---|
| `BOB_LLVM_DEBUG_ROOT` | Debug builds (`x64-debug`) |
| `BOB_LLVM_ROOT` | every other build type (`x64-release`) |

For example `setx BOB_LLVM_DEBUG_ROOT C:\code\LLVM-23.1.2_debug`, then open a new prompt and configure again. When no LLVM is found at the root, configuration stops and names the variable to set. `-DBOB_LLVM_ROOT=...` on the command line also works, but the environment variable overrides it.

### LLVM and the MSVC version
LLVM must be built by the same MSVC version that builds bob. Visual Studio updates the compiler on its own, and an update can change how C++ classes are laid out: after the update from MSVC 14.51 to 14.52, an LLVM built by 14.51 crashed `bobc` on every program, inside LLVM (`BasicBlock::getParent` while naming an instruction).

To catch this, configuring bob builds and runs `cmake/llvmAbiCheck.cpp` against the LLVM libraries (`cmake/checkLlvmAbi.cmake`). It creates a function, adds a named instruction and reads its parent block back. If that fails, configuration stops; rebuild LLVM with the current Visual Studio and configure again. The check runs again only when the LLVM root, the compiler version or the build type changes. `-DBOB_CHECK_LLVM_ABI=OFF` skips it. Only a build with MSVC makes the check.

To see which compiler built an LLVM, look at the `CMAKE_CXX_COMPILER` path (it names the MSVC version, e.g. `MSVC/14.51.36231`) in `CMakeFiles/<cmake version>/CMakeCXXCompiler.cmake` in the LLVM build folder, and compare it with `cl` in a developer prompt.

## Command line
From a VS developer prompt (`vcvars64.bat`):
```text
cmake --preset x64-debug
cmake --build --preset x64-debug
out\build\x64-debug\bin\bobTests.exe
```
Visual Studio opens the folder directly and picks up the presets.

## Only the tooling libraries
`-DBOB_TOOLING_ONLY=ON` (the `x64-tooling-*` presets) builds just `bobSyntax`, `bobSemantic` and `bobTooling`: no LLVM, no
assembler, no Python, no runtime and no `bobc`. With tests, also `bobToolingTests`, for which CMake downloads GoogleTest;
with `-DBOB_BUILD_TESTS=OFF` nothing is downloaded.

It works as part of another CMake project:
```cmake
set(BOB_TOOLING_ONLY ON)
add_subdirectory("D:/code/bob" bob EXCLUDE_FROM_ALL)
target_link_libraries(mytool PRIVATE bob::tooling)
```
There the tests are off unless the project sets `BOB_BUILD_TESTS`. The project picks the C runtime (`/MD`, `/MT`) and where
the files go. It gets one include folder, `src/tooling/include` (C++17), and none of bob's compiler options. Nothing is
written to bob's folder.

`bob/tooling/version.h` tells whether a tool and a `bobc` were built from the same front end: `frontEndId()` is a hash of
the sources of the three libraries (and `src/shared/abi.h`), and `bobc --version` prints it as `front end <id>`. The build
makes it (`cmake/frontEndId.cmake`), again whenever one of those files changes. Line endings don't count; comments do.

## Linux
bob is being ported to hosted Linux x86-64 (`bob-proposal-linux-port.md`, roadmap "Linux port (LX)"). So far, on Linux with
clang 18 or later, Ninja and CMake 3.30 or later (Ubuntu 24.04's CMake is 3.28: `pip install cmake`):

- **The tooling libraries and `bobToolingTests`.** Module scanning is turned off, as bob has no C++ modules and Ubuntu's
  clang has no `clang-scan-deps` beside it:
  ```text
  cmake -S . -B out/build/linux-tooling -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER=clang++ \
        -DCMAKE_CXX_SCAN_FOR_MODULES=OFF -DBOB_TOOLING_ONLY=ON
  cmake --build out/build/linux-tooling && out/build/linux-tooling/bin/bobToolingTests
  ```
  With GCC or Clang, warnings are `-Wall -Wextra` (less `-Wmissing-field-initializers`) and the checked copies use
  `_GLIBCXX_ASSERTIONS`.
- **The runtime for Linux programs**, a project of its own in `src/runtime/linux`. It makes `libbobrt.a` and `libc.so.6`
  (a stub that only stands in for the system's libc in a link) in `out/build/linux-release/lib`, which is what
  `bobc --runtime-dir=` wants. Its tests link a small program as `bobc` does and check how it starts, prints and ends:
  ```text
  cd src/runtime/linux && cmake --preset linux-release && cmake --build --preset linux-release
  ctest --test-dir ../../../out/build/linux-release --output-on-failure
  ```
  A libc function the runtime starts to use goes in both `platform/linux/libc.map`, under the glibc version that
  introduced it (at most 2.34), and `libcStub.cpp`.
- **Data races: `tests/threadSanitizer.sh [times] [at once]`**, in WSL. It runs the programs that use threads, and the
  runtime's own thread tests, under ThreadSanitizer, with the runtime and the code `bobc` generates both checked. It
  needs a release build of `bobc`, and `opt` from the LLVM that build uses. Run it after changing `core/tasks.cpp`,
  `waiting.cpp`, `locks.cpp`, `executors.cpp`, `threadLocals.cpp`, `pageHeap.cpp` or `linuxThreads.cpp`: once takes about 40 seconds.

- **Programs for Linux: `bobc --target=linux`.** `bobc` itself runs on Windows and macOS, not on Linux yet. It writes ELF objects and
  static libraries and links with `ld.lld`, which comes with LLVM, against the runtime above. The program runs on any
  x86-64 Linux with glibc 2.34 or later, WSL included:
  ```text
  bobc --target=linux -c app.bob          # → app.o
  bobc --target=linux geometry.bob        # → libgeometry.a + geometry.bobi
  bobc --target=linux --runtime-dir=out/build/linux-release/lib app.bob    # → app
  ```
  - Tasks, pools and executors run on threads as on Windows. `ThreadOptions` differs a little: semantics.md, "Thread
    options".
  - A module is compiled for one system, which its interface's `built:` records. Importing it for the other is
    `sema.otherTarget`, so give each system its own `--unit-output-dir`: in one folder, `--make` rebuilds the modules each
    time the target changes.
  - `.o` and `.a` files can be linked in, in place of `.obj` and `.lib`.
  - `@[extern: "C"]` reaches the libc functions in the stub (`platform/linux/libc.map`), which are those the runtime
    uses and `dlsym`. That finds the others: `dlsym(0, "sched_getcpu")`, then `fromValue:` of a `cFunction` type.
  - `-g` puts DWARF in the program, for gdb and lldb. `bobDebug.py`, beside `libbobrt.a`, shows them bob's values
    ([debugging.md](debugging.md#on-linux-and-macos)).
  - `@[links: "z"]` finds `libz.so` or `libz.a` ([semantics.md](semantics.md), "Import libraries"). Windows has no Linux
    libraries of its own, so copy them from a Linux system and name their folder:
    `bobc --target=linux --sdk-lib-path=linuxLibs app.bob`. `LinuxLinks` in `bobTests` tests it, with a C compiler in WSL.
  - Not supported yet: `--dll` and `Library load:`. Records with bit-fields in C signatures are refused
    (`sema.unsupported`).
  - `--profile=freestanding` and `uefi` images have no system: they're the same whatever `bobc` runs on.

- **C signatures.** `LinuxCSignatures` in `bobTests` compares random signatures with GCC and clang in WSL
  (`sudo apt-get install gcc clang`), each without AVX and with it, and skips the compiler that isn't there. It tries 250
  for each of the four (50 in a debug build, which is slow). For the whole test, about four minutes in 14 parts with
  `GTEST_TOTAL_SHARDS`, set `BOB_C_SIGNATURES=10000`, and `BOB_C_SEED` to another number for other signatures. Run it
  after changing `codegen/codegenExtern.cpp` or `Analyzer::checkCTypes`.
- **Their tests.** `bobTests` on Windows also compiles the `run` programs for Linux and runs them in the default WSL
  distribution, at `-O0` and `-O2` (`RunLinuxProgram`), and `io.bob` (`LinuxProgram`). It uses the release runtime above, or the one in CMake's
  `BOB_TEST_LINUX_RUNTIME_DIR`, and skips them without it, WSL or glibc. `LinuxRuntime.IsUpToDate` fails when that runtime
  is older than its sources: build it again. A program that calls Windows has its Linux version in
  `tests/programs/runLinux`, under the same name. Every `run` program runs there, in one version or the other, and one that only
  Linux can run is in `onlyOnLinux` in `tests/runProgramTests.cpp`.
  `LinuxDebugInfo` checks the DWARF of `-g` with `llvm-dwarfdump`, looked for in the LLVM installation, and
  `LinuxDebugger` runs `-g` programs under `gdb` and `lldb` in WSL (`sudo apt install gdb lldb`), and skips the one that isn't
  there. CMake's `BOB_TEST_GDB` and `BOB_TEST_LLDB` name others.

The compiler and `bobTests` don't build on Linux yet: they need MSVC on Windows, or clang on [macOS](#macos). [porting.md](porting.md#linux-port-status) says how far the port is.

## macOS
`bobc` runs on macOS 14.4 or later on Apple silicon, and makes programs for it: the port's tasks, MX-01 to MX-11, are done (`bob-proposal-macos-port.md`; [porting.md](porting.md#34-macos-arm64) has what differs from Windows). It needs Xcode's command line tools, CMake 3.30 or later, and `brew install llvm lld ninja`. LLVM comes from `/opt/homebrew/opt/llvm`, or from `BOB_LLVM_ROOT` in the environment (`BOB_LLVM_DEBUG_ROOT` for a debug build; the same LLVM does for both here).

- **`bobc`, `bobimport` and `bobTests`**, with the runtime beside them (presets `mac-release` and `mac-debug`):
  ```text
  cmake --preset mac-release && cmake --build --preset mac-release
  out/build/mac-release/bin/bobTests
  out/build/mac-release/bin/bobc hello.bob && ./hello
  ```
  `bobTests` skips what needs Windows, x86-64 or a later step, and says which. The `run` programs that call the system have their macOS versions in `tests/programs/runMacos`, or in `runLinux` when one version does for both; the two that need x86-64 are in `notOnMacos` in `tests/runProgramTests.cpp`. A build folder from before it built there needs `-DBOB_BUILD_TESTS=ON` once. The benchmarks are for Windows only. `-g` needs `dsymutil`, from the command line tools ([debugging.md](debugging.md)). Libraries (`--dll`, `--dll=bob`) are `.dylib` files; semantics.md, "bob DLLs", has what differs from Windows. For the whole test of C signatures: `BOB_C_SIGNATURES=10000 out/build/mac-release/bin/bobTests --gtest_filter='*AgreeWithClang*'`; `BOB_C_SEED` gives it other signatures.
- **Other systems from a Mac.** `bobc --target=linux -c` and `--target=windows -c` write objects there, and so do `--profile=uefi -c` and `--profile=freestanding -c`. Linking them needs that system's runtime in `--runtime-dir=`, which the Mac build doesn't make: the freestanding one, `bobrtFreestanding.lib`, is built with MSVC only.
- **The tooling libraries and `bobToolingTests`:**
  ```text
  cmake -S . -B out/build/mac-tooling -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBOB_TOOLING_ONLY=ON
  cmake --build out/build/mac-tooling && out/build/mac-tooling/bin/bobToolingTests
  ```
- **The runtime for macOS programs**, in `src/runtime/macos`. It's built with `bobc` too; this is for its tests. It makes `libbobrt.a`, `libbobrt.dylib`, `libbobrtImage.a` and `libSystem.tbd`, a stub that stands in for the SDK's in a link, in `out/build/macos-release/lib`. Its tests are the Linux runtime's, with macOS's answers where the two differ:
  ```text
  cd src/runtime/macos && cmake --preset macos-release && cmake --build --preset macos-release
  ctest --test-dir ../../../out/build/macos-release --output-on-failure
  ```
  A libSystem function the runtime starts to use goes in `platform/macos/libSystem.tbd`.
- **Data races: `bash tests/threadSanitizer.sh [times] [at once]`**, as in [Linux](#linux), with the `mac-release` build and its LLVM's `opt` and `clang++`. Once takes about 20 seconds.

## Checks before pushing
bob has no hosted CI. `tools/check.py` builds and tests everything on this machine, from any prompt (on macOS it's `python3`, and there's one part):
```text
python tools/check.py              # everything
python tools/check.py --quick      # no sanitizers, no fuzzing
python tools/check.py --windows    # only the Windows part; --linux: only the Linux part
```
It prints a line for each step, with its time, and exits with 1 if one failed. The whole output of each step is in
`out/check`. The Windows and Linux parts run at the same time, each with half the processors; the sanitizers and the fuzzing wait for the Windows part.

| Part | Steps |
|---|---|
| First | every `.cpp` under `src/` and `tests/` is named in a CMake file, or listed in `waitingSources` in the script with the roadmap task that adopts it |
| Windows | the `x64-release` build, `bobToolingTests`, the sample modules checked with `--check-targets=windows,linux,macos`, `bobTests` in four processes |
| macOS | the check of `src/runtime/core` below; the `mac-release` build, the runtime in release and debug and its tests, `bobToolingTests`, the samples checked as on Windows, `bobTests` in four processes |
| | not in quick mode: `tests/threadSanitizer.sh`, `bobToolingTests` under AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer, and five minutes of [fuzzing](#fuzzing) |
| Linux | nothing in `src/runtime/core` other than `atomics.h` and `intrinsics.h` tests the compiler or the OS |
| | the runtime for Linux programs, release and debug, and its tests; the tests again on glibc 2.34 in a container, skipped without Docker in WSL |
| | the tooling libraries with clang, `bobToolingTests`, and every `run` program through the analyzer (`Tooling.RunProgramsHaveNoErrors`) |
| | not in quick mode: `bobToolingTests` under AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer, and five minutes of [fuzzing](#fuzzing) with four processes. An input that fails is kept in `out/fuzz/found` |

- **It checks the files in the working folder,** with what isn't committed, not the commits being pushed.
- **The generated IR is verified** in every compile `bobTests` does (`DriverOptions::verifyIr` is on unless the command line leaves it off), so a mistake in code generation fails a test. An ordinary release `bobc` skips that; a debug one, `--verify-ir` and `.ll` inputs don't. If a release `bobc` crashes in LLVM, try `--verify-ir` first.
- **The debug build isn't part of it.** Run its `bobTests.exe` too after a change to the compiler or the runtime.
- **Nor is ThreadSanitizer, except on macOS:** `tests/threadSanitizer.sh` ([Linux](#linux)).
- **The Linux part** needs a default WSL distribution with `clang`, `ninja-build` and `python3-venv`. The script keeps its
  builds in `~/.cache/bob-check` there, and a CMake of its own when the system's is older than 3.30. Deleting that folder
  is safe, but then run the script again before `bobTests`: the Linux runtime's build uses that CMake.
- **A pre-push hook** runs quick mode before each `git push`. To install it, once for each clone:
  `git config core.hooksPath tools/hooks`. `git push --no-verify` goes without it.

## Outputs (`out/build/<preset>/bin`)
| File | What |
|---|---|
| `bobc.exe` | compiler driver |
| `bobimport.exe`, `libclang.dll` | the importer of C headers and Windows metadata (`docs/bobimport.md`), and the libclang it reads headers with |
| `bobrt.lib` | runtime for Windows programs (no CRT, only `kernel32`) |
| `bobrtFreestanding.lib` | the same core for `--profile=freestanding` and `--profile=uefi`: no OS, memory and output through the program's `extends Platform` hooks |
| `bobrt.dll`, `bobrtShared.lib`, `bobrtImage.lib` | the runtime as a DLL, its import library, and what each image that shares it links of its own (`mem*`, `__chkstk`): used by bob DLLs (`--dll=bob`) and the programs that use them. `bobc` copies `bobrt.dll` next to such an image. On macOS `libbobrt.dylib` and `libbobrtImage.a` |
| `bobrtHosted.lib` | the same runtime core built for the compiler's own process; linked into `bobc` so compile-time code (ORC JIT) runs against it. Not shipped with programs |
| `kernel32.lib` | import library generated from `src/runtime/platform/win64/kernel32.def` by `llvm-dlltool` |
| `bobTests.exe` | GoogleTest unit and end-to-end tests |
| `bobToolingTests.exe` | the tests of `bob::tooling` alone, which are in `bobTests` too. It runs them on copies of the three libraries compiled with the checked STL (`_MSVC_STL_HARDENING=1`), so an index past the end stops the test. The libraries themselves are never built that way: a failed check can't be caught |
| `bobBench.exe`, `bench/*.exe` | bob vs C++ benchmarks and their C++ counterparts (`docs/benchmarks.md`) |

These are the Windows build's. The macOS build has `bobc`, `bobimport`, `bobTests` and `bobToolingTests` without `.exe`, and for the runtime `libbobrt.a`, `libbobrt.dylib`, `libbobrtImage.a`, `libbobrtHosted.a` and `libSystem.tbd`. It has no freestanding runtime and no benchmarks.

`bobc` looks for `bobrt.lib` and `kernel32.lib` next to itself by default (`--runtime-dir=` overrides this). If the generated `kernel32.lib` is missing, it falls back to the newest Windows SDK `kernel32.lib`, or to `--sdk-lib-path=`. Programs that import from `kernel32` themselves link with the generated one too, so don't take a function out of `kernel32.def` when the runtime stops using it (`LoadLibraryW` is there only for them).

## Using bobc on bob source
A `program` unit compiles to an executable. `bobc --help` lists every option:
```text
bobc prog.bob                      # → prog.exe
bobc -O2 prog.bob -o fast.exe      # optimize (-O0 default, -O1..-O3)
bobc -O2 --cpu=v3 prog.bob         # use AVX2/FMA (baseline default = SSE2; v2, v3, v4, native)
bobc -g prog.bob                   # → prog.exe + prog.pdb (+ prog.natvis), for a debugger (docs/debugging.md)
bobc -c prog.bob                   # object file only
bobc --target=linux -c prog.bob    # → prog.o, for Linux ("Linux" above)
bobc --dump-llvm prog.bob          # print the generated LLVM IR instead of compiling
bobc --explain-dispatch prog.bob   # also report how each send and block is compiled
bobc --explain-effects prog.bob    # also report which messages may allocate, and why
bobc --explain-generics prog.bob   # also report how much code each filled-in generic class adds
bobc --time-phases prog.bob        # also report how long each phase of the compile took
bobc --verify-ir prog.bob          # check the generated LLVM IR (for work on bobc; below)
bobc --reflect-max=none prog.bob   # emit no reflection metadata (none, identity, introspect, invoke)
bobc --contracts=off prog.bob      # remove plain pre/post checks (guards stay)
bobimport win32.bobimport          # C headers to a bob module + .def files (docs/bobimport.md)
bobc win32.bob                     # → win32.lib + win32.bobi, and user32.lib … from the .def files it links
bobc app.bob user32.def           # make user32.lib from a .def and link it
bobc --subsystem=windows hello.bob # a GUI program: no console window (examples/win32)
bobc --dll mathlib.bob             # a lib as mathlib.dll + mathlib.lib + mathlib.h (C exports)
bobc --dll=bob api.bob             # a lib for bob code: api.dll + api.lib + api.bobi, sharing bobrt.dll
bobc --dll=bob --compare-interface=released/api.bobi api.bob   # an error for each change that breaks programs built with the released one
bobc -O2 --error-traces=on prog.bob   # record error-return traces (default: on at -O0, off otherwise)
bobc --profile=uefi boot.bob       # → boot.efi, an EFI application entered at efi_main (no OS layer)
bobc --profile=freestanding --entry=kernelStart kernel.bob   # no OS layer, /subsystem:native
bobc --syntax-only prog.bob        # report syntax errors only (exit 1 if any)
bobc --lint --syntax-only prog.bob # also warn about style (docs/tooling.md "Lint")
bobc --lint=fix prog.bob           # rewrite prog.bob with the style fixes
bobc --fix prog.bob                # rewrite prog.bob with the fixes its errors suggest
bobc --warnings-as-errors prog.bob # report warnings as errors, and build nothing if there are any
bobc --diagnostics=json prog.bob   # errors and warnings as JSON lines (docs/serve.md)
bobc --serve                       # answer an editor's requests on stdin (docs/serve.md)
bobc --dump-tokens prog.bob        # token stream
bobc --dump-ast prog.bob           # syntax tree, text
bobc --dump-ast=json prog.bob      # syntax tree, JSON (see docs/tooling.md)
bobc --version                     # bobc's version, then the id of its front end
```
The file names are Windows'. For Linux and macOS a program has no extension, an object is `prog.o`, a module's library is `libgeometry.a`, and a macOS DLL is `libmathlib.dylib`. `.def` files and `--subsystem=windows` are for Windows only. `--cpu=v2` to `v4` are levels of x86-64, so not for macOS; `native` is the processor `bobc` runs on, so only for a target that has it.

A `module` or `lib` unit builds into a static library plus its interface. Build the modules first, then the program that imports them:
```text
bobc geometry.bob                  # → geometry.lib + geometry.bobi
bobc -c geometry.bob               # → geometry.obj + geometry.bobi
bobc shapes.bob                    # a lib importing geometry: finds geometry.bobi next to shapes.bob
bobc app.bob --module-path=libs    # also searches libs\ for interfaces; links each module's .lib
```
**Lists of files.** An option that takes several files or folders has a second form that reads them from a file:

| option | the same as | a line of the file |
|---|---|---|
| `--link-list=<file>` | `.obj`, `.lib`, `.def`, `.o` and `.a` files after the input | `libs/physics.lib` |
| `--module-path-list=<file>` | `--module-path=` for each | `libs/modules` |
| `--module-interface-list=<file>` | `--module-interface=` for each | `geometry=out/geometry.bobi` |

- The file is UTF-8 text with one entry on each line, without quotes, so a path may have spaces. Empty lines don't count. An entry that doesn't fit is an error with the file and the line.
- Relative paths start at the folder `bobc` runs in, not the list's.
- The entries count as if they stood in the option's place, so a list can be given more than once and beside the ordinary form.
- `--depfile=` names the lists too, so Ninja builds again when one changes.

There's no limit to how many a list has. Windows takes 32,767 characters in a command line, which the paths of a few hundred modules fill. `bobc` uses files for what it starts itself as well: `--make` gives each compile a `--module-interface-list=`, and the linker reads its arguments from a file (`@file`). `-v` prints the link command with all of them.

`-g` puts debug information in each object or `.lib`, and a PDB beside every image linked, named after it (`-o out\app.exe` → `out\app.pdb`). Beside it goes `out\app.natvis`, how debuggers show the image's types; the PDB has a copy, so nothing needs the file. A Linux program has its debug information in itself instead, and a macOS one in `out/app.dSYM`. It works with every `-O` level, `--dll` and `--profile`.

After changing only a module's implementation, rebuild just that module. If its interface changed, `bobc` says which dependents to recompile ("'shapes' was compiled against a different interface of 'geometry'"). `tests/programs/modules` has a working example.

### Make mode
`--make` does those steps itself, like Delphi's compiler: one command builds the program and every module it imports, directly or not, in dependency order.
```text
bobc --make app.bob                          # builds geometry, then shapes, then app
bobc --make -j8 app.bob                      # up to 8 modules at once, also --jobs=8 (default: one per processor)
bobc --make --unit-output-dir=out app.bob    # modules' .lib and .bobi go to out\, not beside their source
bobc --build-all app.bob                     # rebuild every module that has source
bobc --make --depfile=app.d app.bob          # also write a Makefile rule naming every file read (Ninja, CMake)
bobc --make -v app.bob                       # or --verbose: say what is compiled and why, and what is up to date
```
- **Finding modules.** `import geometry` looks in the importing file's directory, then in each `--module-path`, for `geometry.bob`, else `geometry.bobi`. In each of them, the platform folders come first (`platform/linux/geometry.bob`; `semantics.md`, "Platform folders"). `-v` says which file each module is. A module with source can be rebuilt. One with only an interface (a shipped library, a `--dll=bob` lib) is used as it is.
- **What is out of date.** A module is compiled again when:
  - its `.lib` or `.bobi` is missing;
  - its source, or a `.def` it links, is newer than its `.lib`;
  - an interface it was compiled against now has another fingerprint, its imports' imports included (what would otherwise be `sema.staleModule`);
  - it imports a module it didn't before;
  - its compile-time code ran a module that was built again. The interface records which (`runs: "geometry"`, outside the fingerprint): a changed body there can change a constant here, with no interface saying so.
  - it was built from another platform folder's version, which matters with `--unit-output-dir=`;
  - it was built with other options, or by another `bobc`. The interface records both as `built: "O2 cpu=baseline profile=hosted … compiler=e94ad2080872a082"`, outside the fingerprint. The compiler's id is a hash of the sources that decide a module's code: the front end, the code generator, `src/shared`, the runtime and the LLVM version (`cmake/compilerId.cmake`). Debug and release builds of the same sources have the same id.

  Fingerprints decide, not file times. A change to a module's implementation only rebuilds that module, and its `.bobi` is left untouched (`bobc` never rewrites an interface with the same text), so nothing that imports it is rebuilt.
- **The program itself** follows the same rules. `--make` keeps the program's object (`app.bobp.obj`) and a record of what it was compiled from (`app.bobp`), in `--unit-output-dir` or beside the output. When its source, the options, the compiler and every interface it saw are the same, `bobc` only links; its warnings appear when it's compiled, not each time. Both files can be deleted at any time. With `-c`, `--dll`, `--lint`, `--dump-llvm` or `--explain-…` the program is always compiled.
- **bob DLLs.** A module last built with `--dll=bob` (its `.bobi` says so) is out of date for the same reasons, and `--make` builds it as a DLL again, with the program's options. The first time, build it with `--dll=bob` yourself: `--make` makes a static library of a module that has no `.bobi` yet. It doesn't know about `.obj` or `.lib` files you gave on that command line, so build such a DLL yourself. After switching a module between a static library and a DLL, use `--build-all` once: modules that import it were compiled for the other kind, and don't link (`undefined symbol: class.…`).
- **Without source.** `--make` can't rebuild a module that has only an interface. When another `bobc` built it, the import is the warning `sema.otherCompiler`, with `--make` or without: get a copy of the library built by this version.
- **Parallel.** A module compiles as soon as the interfaces of everything it imports are written, which is before their code is generated: a module that another waits for writes its `.bobi` right after its analysis. So even modules that each import the one before overlap. When only one module can start and others wait for it, `bobc` works out its interface in its own process, where it has already read those of the modules before it, and a child then compiles the code. A module with compile-time code is always left to its child. Two kinds wait for their imports' code as well: a module whose compile-time code runs some of it, and a bob DLL, which links it. An interrupted build leaves a `.bobi` with no `.lib`, which counts as not built. Each one runs in its own `bobc` process, because compile-time code runs on the compiler's in-process runtime, one evaluation per process. A module's messages are printed together when it finishes. After a failure, the modules already compiling finish, no new ones start, and `bobc` exits 1. `-j1` compiles them one after another in the same process.
- **Options.** Modules are compiled with the program's `-O`, `-g`, `--cpu`, `--profile`, `--target`, `--reflect-max`, `--contracts`, `--error-traces`, `--warnings-as-errors`, `--verify-ir` and toolchain options. `--warnings-as-errors` counts as a build option, so a module that was built without it is compiled again and its warnings show. `--subsystem`, `--dll` and `-c` apply only to the input.
- **Exact interfaces.** Each compile is told which interface every module it imports must come from (by a `--module-interface-list=` with lines such as `geometry=out\geometry.bobi`), so an old `.bobi` lying beside a source can't hide the one just built.
- **Cycles.** Two modules that import each other are an error naming the circle: "modules can't import each other in a circle: 'a' imports 'b' imports 'a'".

Without `--make`, `bobc` builds only its input, as before.

**Checking for other systems.** `bobc --check-targets=windows,linux,macos app.bob` checks the program and its modules for each system, without building anything, and compares the versions of modules in `platform/` folders (`semantics.md`, "Checking for several systems"). It needs no runtime or linker for them. It takes `--module-path=`, `--cpu=`, `--reflect-max=`, `--contracts=`, `--warnings-as-errors`, `--diagnostics=json` and `-v` too.

The grammar is in `docs/grammar.md`, the type rules in `docs/semantics.md`. Runtime traps (overflow, division by zero…) print to stderr and exit with code 101. If objects are still allocated when `main` returns, the runtime prints `bob: leak: …` to stderr.

## Test programs
`tests/programs/run/*.bob` are compiled and run by `bobTests` at `-O0` and `-O2`. Each declares its outcome in header comments: `# expect-exit: <code>` and optionally `# expect-stderr: <text>`. Every program must also exit without a leak report, unless its expected stderr is the leak report itself. To add a test, drop in a new file. No other registration is needed. Programs assert with `check that: cond;`: a false check traps with its condition and location (`bob: check failed in 'main:': … (file.bob:12:13)`), so the test fails with exit 101 and says which check.

Table hashes have a new seed in each run (`semantics.md`, "The seed of the hashes"), so a test that fails only now and then may depend on the order of a table. `BOB_HASH_SEED=<n>` in the environment gives the seed: try some numbers until one repeats the failure.

`Freestanding.UefiHelloBootsUnderQemu` builds `tests/programs/uefi/uefiHello.bob` (and the module it imports, `tests/programs/boot/pcBoot.bob`) with `--profile=uefi` and boots it under QEMU with OVMF. It looks for `qemu-system-x86_64` on PATH, then in `C:\Program Files\qemu`, and for `share\edk2-x86_64-code.fd` next to it. Without them the test is skipped. QEMU is optional: install it from qemu.org (the Windows build ships the edk2 firmware).

`Freestanding.BootLoaderStartsTheKernel` builds `tests/programs/boot/kernel.bob` (`--profile=freestanding --entry=kernelStart`) and `bootLoader.bob` (`--profile=uefi`). It boots them together under QEMU: the bob loader loads the bob kernel, which takes real timer interrupts. `docs/boot.md` walks through both and shows how to run them by hand.

The tests of `-g` build `tests/programs/debug/*.bob`. `DebugInfo.*` reads the PDBs with `llvm-pdbutil`, looked for in the LLVM installation. `Debugger.*` runs the programs under `dbgeng.dll` from the Windows SDK's "Debugging Tools for Windows" (`C:\Program Files (x86)\Windows Kits\10\Debuggers\x64`; `-DBOB_TEST_DEBUGGERS_DIR=` for another place). `Lldb.*` runs them under `lldb` on macOS. All three tools are optional; what needs a missing one is skipped. Lines the tests use are marked `# at: <name>` in the programs.

bobimport's COM front end reads `3rdparty/win32metadata/Windows.Win32.winmd` (untracked; MIT-licensed metadata, `sdk_license.txt` beside it). When the file is missing, configuring downloads the NuGet package `Microsoft.Windows.SDK.Win32Metadata` (the version in `BOB_WIN32_METADATA_VERSION`, top-level `CMakeLists.txt`) and extracts it there. Configuring stops if the package isn't the one `BOB_WIN32_METADATA_SHA256` names; change both together. `-DBOB_FETCH_WIN32_METADATA=OFF` stops the download; without the file, `Import.MetadataBindsComInterfaces` and `Import.Direct2DWindowProgram` are skipped. The reader, `3rdparty/winmd` (microsoft/winmd, MIT), is tracked.

The `bob` Python module (`bob.cp313-win_amd64.pyd`) is built when `3rdparty/python` holds a Python 3.13 x64 with `include/` and `libs/` (python-build-standalone, not tracked; copy it in, as for curvy). Without it, the module is skipped and so is `Python.ModuleScriptPasses`. See `docs/python.md`.

Porting the runtime or the compiler to another OS: see `docs/porting.md`.

`tests/programs/unicode/GraphemeBreakTest.txt` is Unicode's conformance data for grapheme clusters. `Unicode.GraphemeBreakConformance` runs every case against the runtime's segmenter (`src/runtime/core/unicode.cpp`, compiled into `bobTests` too).

## The documentation's tests
`tests/docTests.cpp`, in `bobTests`, checks `README.md` and `docs/` (`--gtest_filter=Docs*`, about a second):
- **Examples.** The code blocks of the current documents say what they hold, after the ``` that opens them:

  | Block | Checked how |
  |---|---|
  | `bob` | a whole unit is compiled, and linked if it's a program. It can import the modules shown before it in the same document. Fragments, and code with `…` for what's left out, are only parsed |
  | `bob excerpt` | parsed only: a whole unit that leaves out things it needs |
  | anything else, such as `text` or `cpp` | not checked. `text` is for commands and output |

  A block that doesn't say is an error. Programs aren't run, so what a comment says they print isn't checked.
- **Links** lead to a file and a heading that exist, and [README.md](README.md) lists every file in `docs/`.
- **Diagnostic codes:** each one in `src/` is in `semantics.md`, `tooling.md` or `bob.md`, and those name none that's gone.
- **Options:** each long option in `bobc --help` is in this file, and the commands shown use options that exist.

`design.md`, the `bob-*` files and the `proposals*` files keep the syntax of their time, so only their links are checked.

## Fuzzing
`tests/fuzz` is a CMake project of its own: a libFuzzer target over `bob::tooling` (open, diagnostics, classes, outline,
semantic tokens, complete, hover, definition, references, rename). It compiles its own copies of the three libraries with AddressSanitizer and the checked STL
(`_MSVC_STL_HARDENING=1`), which the libraries that tools link must not have: a failed check is a `__fastfail`, which
nothing can catch. It needs LLVM's `clang-cl` (19 is tested) and no LLVM libraries. From a VS developer prompt, with
`clang-cl` on the path:
```text
cd tests\fuzz
cmake --preset x64-fuzz
cmake --build --preset x64-fuzz
cd ..\..
mkdir out\fuzz\corpus out\fuzz\found
out\build\x64-fuzz\bobFuzz.exe out\fuzz\corpus tests\fuzz\seeds tests\programs\run -dict=tests\fuzz\bob.dict -artifact_prefix=out\fuzz\found\ -max_len=20000 -timeout=25 -rss_limit_mb=3000 -max_total_time=600
```
- New inputs go to the first folder. `tests/fuzz/seeds` holds deep, long and cyclic declarations; `#----` lines in an input
  separate documents opened together.
- A crash is written to `out/fuzz/found`. Run `bobFuzz.exe <file>` to see it, and `-minimize_crash=1` to shrink it. Each one becomes a
  test in `ToolingFuzz` (`tests/toolingTests.cpp`) and gets fixed.
- For more cores, start several, each with its own first folder.
- **On macOS** the preset is `macos-fuzz`, with Homebrew's clang, as Xcode's has no libFuzzer. It looks for leaks only with `ASAN_OPTIONS=detect_leaks=1`. `ulimit -s 65520` is the most there. In a folder with a space in its name, start it by a path without one, or `-fork` does nothing. Look at its last line, as its exit code can be 0 after a finding.
- **On Linux** the preset is `linux-fuzz`, with `clang`; it adds LeakSanitizer and UndefinedBehaviorSanitizer. Run
  `ulimit -s 65536` first, because the sanitizers' stack frames are large. `tools/check.py` has the whole command.

Two more, which `tools/check.py` doesn't run:
- **`tools/serveFuzz.py`** drives a real `bobc --serve` with valid requests and malformed ones mixed: the server mustn't
  die, every line it writes is one JSON object, every request with an `id` gets its answer, and a valid request after a
  malformed one still does. `python3 tools/serveFuzz.py --bobc out/build/mac-release/bin/bobc`; `--seed`, `--messages` and
  `--iterations` repeat or lengthen a run.
- **`tests/runtimeFuzz/containerFuzz.cpp`** is a libFuzzer target over the runtime's arrays and tables, checked against
  `std::vector` and `std::map`. No CMake project builds it yet.

## Unicode tables
`src/runtime/core/unicodeTables.inc` (grapheme break properties, Extended_Pictographic, Indic_Conjunct_Break) is generated from the UCD files in `tools/unicodegen/ucd` (Unicode 16.0.0) and checked in. To regenerate it after updating those files, run this from a VS developer prompt in the repository root:
```text
cl /std:c++20 /EHsc /O2 tools\unicodegen\unicodegen.cpp /Fe:unicodegen.exe
unicodegen.exe tools\unicodegen\ucd src\runtime\core\unicodeTables.inc
```
Update `tests/programs/unicode/GraphemeBreakTest.txt` to the same Unicode version.

## Using bobc on LLVM IR (phase 0)
`bobc` accepts hand-written LLVM IR that defines `i32 @bobMain()`:
```text
bobc hello.ll                  # → hello.exe
bobc -c hello.ll -o hello.obj  # object only
bobc -v hello.ll               # also print the lld-link command
```
Programs are linked with `/entry:bobStart /nodefaultlib` against `bobrt.lib` and `kernel32.lib` only. The resulting exe imports nothing but kernel32.

`.obj` and `.lib` files after the input are linked in too: assembled code (design §6.7) or more import libraries. A module packs its `.obj` inputs into its own static library:
```text
ml64 /c /Fo switch.obj switch.asm
bobc kernel.bob switch.obj      # a program: linked into kernel.exe
bobc tasks.bob switch.obj       # a module: switch.obj goes into tasks.lib
```
Runtime functions available to IR in phase 0:
```text
declare void @bobRuntimeWrite(i32 %stream, ptr %bytes, i64 %count)   ; stream 1 = stdout, 2 = stderr; UTF-8 bytes
```
