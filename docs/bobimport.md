# bobimport: C headers into bob

`bobimport` (design §6.9, phase 12) reads C headers with libclang and writes a bob module of the declarations you ask for. The output covers records, named types, constants and C imports, with the C functions grouped in one class per DLL. It's ordinary, reviewable bob source, compiled like any module. The tool is the idea behind newui's `reflectgen` (libclang over the real headers), aimed at bob.

```
bobimport win32.bobimport            # writes win32.bob, user32.def, gdi32.def … next to the manifest
bobimport win32.bobimport -o out     # … into out/
```

It prints a note for each declaration it leaves out and why, then a summary (`13 functions, 5 records, 19 types, 267 constants`). It exits 1 on errors: a header clang can't parse, or a manifest name that matches nothing.

`examples/win32/` is a complete program: a window, a message loop, GDI text and a window procedure written as a bob block, built from a generated `win32` module. `examples/direct2d/` does the same with Direct2D and DirectWrite, from the Win32 metadata (COM, below).

## The manifest
One directive per line; `#` starts a comment. Names may use `*` to match any run of characters.

| Directive | Meaning |
|---|---|
| `module win32, 1.0.0` | The module the bindings go into, and its version (default `1.0.0`). |
| `header windows.h` | A header to read, as `#include <windows.h>`. Repeatable, in order. |
| `define UNICODE` | A preprocessor definition (`NAME` or `NAME=VALUE`). |
| `argument -IC:/sdk/include` | A raw clang argument. |
| `library user32` | A DLL: the `function` lines after it are bound from `user32.dll`, as class `User32`. |
| `function CreateWindowExW` | A function to bind from the current library. |
| `constant WM_*` | Object-like macros and enum constants to bind. |
| `type RECT` | A record or typedef to bind even if no bound function uses it. |
| `rawStrings LoadCursorW` | Functions whose `const wchar_t*`/`const char*` parameters stay pointers, for APIs that pass numbers through them (`MAKEINTRESOURCE`). |
| `metadata Windows.Win32.winmd` | Read Microsoft's Win32 metadata instead of headers (below). A relative path is from the manifest's directory. A manifest has `header` lines or a `metadata` line, not both. |

Only what's named is bound, plus every type it needs, so a binding is the closure of what you asked for, not all of `windows.h`.

## What it writes
```
module win32, 1.0.0
{
    interface {
        type HWND := opaque;
        type HINSTANCE := opaque;
        @[alias] type HMODULE := HINSTANCE;
        @[alias] type DWORD := uint32;
        @[alias] type WNDPROC := cFunction { HWND?, UINT, WPARAM, LPARAM -> LRESULT };
        record MSG { hwnd: HWND?; message: UINT; wParam: WPARAM; lParam: LPARAM; time: DWORD; pt: POINT; }
        @[constant] WM_PAINT := 15;
        class User32 {
            @[extern: "C", symbol: "GetMessageW"] msg GetMessageW: msg:[[pointer to: MSG]?] wnd: wnd:[HWND?] msgFilterMin: msgFilterMin:UINT msgFilterMax: msgFilterMax:UINT -> BOOL;
        }
    }
}
```
- **Parsing:** clang parses the headers as C17 for `x86_64-pc-windows-msvc` with MSVC extensions. It finds the Windows SDK and MSVC headers the way `clang-cl` does.
- **Handles** are **opaque** types (`type HWND := opaque;`, docs/semantics.md): `DECLARE_HANDLE` types like `HWND`, and `void*` typedefs named `H…` like `HANDLE`.
  - Each is its own type, so passing an `HDC` where an `HWND` belongs is a compile error.
  - A handle typedef of another (`typedef HINSTANCE HMODULE;`) is an `@[alias]` of it, as in C.
  - They're used as `HWND?` everywhere: the headers don't say where NULL is allowed (SAL annotations expand to nothing), and C allows it anywhere. So pass `nil` for "none" and compare with `nil` for failure.
  - `HWND fromValue: 0xFFFF` (unsafe) makes one from a number, for values like `HWND_BROADCAST` and `INVALID_HANDLE_VALUE`, which are bound as numbers.
- **Integer, real and enum typedefs** are `@[alias]` types (`DWORD` is `uint32`), so they mix freely with their base type. C's `long` is 32 bits on Windows; `wchar_t` is `uint16`.
- **Function pointer typedefs** are `@[alias]` `cFunction` types, used as `[WNDPROC]?` (nullable). A capture-free bob block is one (design §6.6).
- **Strings:** a function's `const wchar_t*` parameters (`LPCWSTR`, `PCWSTR`) are `string?`, and the message gets `strings: utf16`. So `User32 CreateWindowExW: 0 className: "BobHello" windowName: "Hello" …` converts at the call, and `nil` passes NULL.
  - `const char*` parameters are `string?` (UTF-8) when the function has no wide ones.
  - Text is told apart from data by the typedef names: in C, `wchar_t` is `unsigned short`, so `const WORD*` and `const BYTE*` stay pointers.
  - Record fields and results stay pointers: a record can't own a temporary, and C owns what it returns. Read them with `string fromUtf16: p` (unsafe).
- **Pointers** are nullable, `[pointer to: T]?`. A `void*` is a `uint64`, and so is a pointer to a struct that's only declared.
- **Records** take the typedef that names the struct itself (`MSG`, not `tagMSG`). Fixed arrays become `array of: T by: [0 to: n-1]`. Field names start lower case.
  - **Layout:** each record is checked against clang's layout. Packed structs (`#pragma pack`) become `@[packed]`, over-aligned ones `@[align: n]`, and anything else that doesn't match is left out with a note.
- **Unions** become `@[union] record`s (docs/semantics.md "Unions"), with `@[union, align: n]` when over-aligned. A nameless member (`struct { … };` inside the union) is left out when named fields cover its bytes, as in `LARGE_INTEGER`, whose `u` holds the same halves. A struct or union with no name of its own, reached through a field, is named after the record and field (`LARGE_INTEGER_u` for `LARGE_INTEGER`'s `u`). The size is checked against clang's, so a union whose nameless member is larger than its named ones is left out with a note.
- **Constants** are evaluated by clang itself. Each selected macro is compiled as `static const __auto_type v = (NAME);`, so values are exact with no expression parser of bob's own; pointer values (`IDC_ARROW`) become their addresses. Enum constants come from their declarations. Function-like macros aren't constants.
  - They're written **untyped** (`@[constant] WM_PAINT := 15;`), so each use takes the type its context wants, as C's do: `message = WM_PAINT` with a `UINT`, `WS_OVERLAPPEDWINDOW or WS_VISIBLE` as a `DWORD`. The value is still checked against that type. Boolean ones stay `bool`.
- **Functions** are class-side `@[extern: "C"]` messages of the DLL's class, called inside an unsafe region, `unsafe { … }` or `unsafe ( … )` (design §6.6).
  - **Labels:** the first keyword is the C name. The others are the parameter names without their Hungarian prefix (`lpClassName` becomes `className:`; `wParam`/`lParam` stay), unless that makes two alike. Names that are bob reserved words get `Value` appended.
- **`.def` files:** one per library, listing the bound functions. The module starts `@[links: "user32, gdi32, kernel32"] module win32, 1.0.0`, so `bobc win32.bob` makes `user32.lib` and the rest from the `.def` files beside it (in process, as `llvm-dlltool` would), and a program that imports `win32` links them without naming them:
  ```
  bobimport win32.bobimport
  bobc win32.bob
  bobc --subsystem=windows hello.bob
  ```
  See docs/semantics.md "Import libraries".

## Left out, with a note
- records with a nameless member, packed unions, unions with bit-fields, and zero-width or unnamed bit-fields;
- variadic functions (`wsprintfW`);
- types with no bob equivalent yet (`__int128`, vectors);
- records whose layout bob can't spell;
- constants that aren't numbers (strings) or that clang can't evaluate.

A function or record that needs something left out is left out too, and the note says why.

## From the Win32 metadata: COM (P12-19)
C headers don't say what COM needs: which parameter is the object a method hands back, which may be null, an interface's GUID. The Windows SDK's IDL for Direct2D and DirectWrite isn't shipped either, so midl can't make C headers for them. Microsoft's [win32metadata](https://github.com/microsoft/win32metadata) project does say all of it, for all of Win32, in one ECMA-335 file, `Windows.Win32.winmd` (the NuGet package `Microsoft.Windows.SDK.Win32Metadata`; Rust's `windows` crate and C#/Win32 are generated from it). With a `metadata` line bobimport reads that file with [microsoft/winmd](https://github.com/microsoft/winmd) (MIT, header-only, in `3rdparty/winmd`), and libclang isn't involved. CMake downloads the file into `3rdparty/win32metadata/` (untracked; `building.md`).

```
module direct2d, 1.0.0
metadata ../../3rdparty/win32metadata/Windows.Win32.winmd
library d2d1
    function D2D1CreateFactory
type ID2D1HwndRenderTarget      # a COM interface: its bases, GUID, function table and wrappers
constant WS_OVERLAPPEDWINDOW    # enum members and Apis constants, by name
```

The directives mean what they mean for headers. A function is found in the metadata by name and must be in the `library` it's listed under (`'D2D1CreateFactory' is in d2d1.dll` otherwise). The output is the same kind of module, with these differences:

| Metadata | bob |
|---|---|
| A handle (`HWND`: a `NativeTypedef` of `void*`, or an integer one with a release function) | `type HWND := opaque;` |
| `AlsoUsableFor` (`HBRUSH` is usable as an `HGDIOBJ`) | `type HBRUSH := opaque inherits HGDIOBJ;`. Two that name each other (`HMODULE`, `HINSTANCE`) are one type, the second an `@[alias]` |
| Other typedefs (`BOOL`, `LPARAM`, `HRESULT`) | `@[alias] type BOOL := int32;` |
| `PWSTR`, `PSTR` | text pointers. A `Const` one in a function or method parameter is a `string` (`string?` when `Optional`) |
| An enum | an `@[alias]` of its storage, and every member as a constant |
| A struct; explicit layout; `NativeBitfield` | a record; `@[union]`; `@[bits: n]` fields with fillers. Pack 1 is `@[packed]`; another pack that changes the layout is left out. Nameless nested types are named `Parent_field` |
| A delegate (`WNDPROC`) | `@[alias] type WNDPROC := cFunction { … };`, used as `[WNDPROC]?` |
| `System.Guid` | `record GUID { data1: uint32; data2: uint16; data3: uint16; data4: uint32; data5: uint32; }` (C's layout, its last eight bytes as two little-endian words) |
| A pointer `T*`; `void*`; a pointer to a handle or interface | `[pointer to: T]?`; `uint64`; `[pointer to: uint64]?` (bob has no address of an optional, so C writes the handle's bits into a `uint64`) |
| An `In` handle or interface parameter that isn't `Optional` | the handle itself; otherwise, and in fields and results, `T?` |

**COM interfaces.** Each is a handle that inherits its base interface, down to `IUnknown`. A `type` line binds one fully, with its bases. An interface that's only mentioned (a parameter's type) is a handle only. A fully bound interface gets:
- its function table as a record in the module's `implementation`, `ID2D1BrushVtbl inherits ID2D1ResourceVtbl`, one `[cFunction { … }]?` field per method with `this` first. A method that can't be spelled keeps its slot as a `uint64`, with a note;
- `@[static] msg iid -> GUID` in an `extends` (every interface, fully bound or not);
- one `unsafe msg` wrapper message per method, in the same `extends`, so it reaches the interfaces below too. It reads the table through the object and calls the slot:
  - when the method returns `HRESULT` and its last parameter is the object it hands back (`ComOutPtr` to an interface, or `RetVal`), the wrapper answers that object and fails with the `HRESULT` when it's negative (with `E_POINTER` if it succeeds without one): `brush := target createSolidColorBrush: color brushProperties: nil;`;
  - other methods answer what C does (`HRESULT` included, for the caller to check). A method that returns a struct gets it through a pointer after `this`, as MSVC's member ABI has it, and the wrapper answers the struct;
  - a `Const` pointer to a struct that's `In`, not `Optional` and not an array is taken by value (`setColor: color:D2D1_COLOR_F`);
  - labels come from the parameter names, as for functions. A duplicate selector gets a digit (`createBitmap2:`), and one that would hide a built-in gets `Method` (`valueMethod`).

`release` is a message like any other: COM objects aren't reference counted by bob. Factory functions (`D2D1CreateFactory`, `DWriteCreateFactory`, `CoCreateInstance`) take the GUID's address and write the object into a `uint64`, which `ID2D1Factory fromValue: bits` turns into an `ID2D1Factory?`. `examples/direct2d/text.bob` does all of it: a window, a Direct2D render target and brush, a DirectWrite text format, and centred text with a colour emoji.

## Not yet (tracker phase 12)
- `LPCWSTR` record fields (`WNDCLASSEXW.lpszClassName`) are pointers, so the caller fills a UTF-16 buffer that outlives the record's use (as `examples/win32/hello.bob` does for its class name).
- `void*` (`LPVOID`) and pointers to structs that are only declared are `uint64` addresses.
- COM through headers: COM interfaces come from the metadata only. Implementing an interface in bob (a callback object with a table bob fills) isn't done.

## Code
- `src/import/import/importManifest.{h,cpp}`: the manifest, as plain data (`ImportManifest`), and `matchesPattern`.
- `src/import/import/headerImporter.{h,cpp}`: `importHeaders(manifest, name)` answers an `ImportResult`: the module source, one `ImportedLibrary` per DLL with its `.def` text, notes, errors and counts. libclang's C API only; `libclang.dll` comes from the same LLVM build bob uses and is copied next to `bobimport.exe`.
- `src/import/import/metadataImporter.{h,cpp}`: `importMetadata(manifest, name)`, the same `ImportResult` from the metadata. `importNames.{h,cpp}`: the naming both front ends share (labels, Hungarian prefixes, reserved words).
- `src/tools/bobimport/main.cpp`: the command line.
- Tests: `tests/importTests.cpp`, over `tests/programs/import/sample.h` (one of each case, with the generated module compiled) and over `windows.h` (generate, compile, make import libraries, and call kernel32 and user32 from a program). Over the metadata (skipped without it): a COM interface's bindings, and `examples/direct2d` built and run.
