# bobimport: C headers into bob

`bobimport` (design §6.9, phase 12) reads C headers with libclang and writes a bob module of the declarations you ask for. The output covers records, named types, constants and C imports, with the C functions grouped in one class per DLL. It's ordinary, reviewable bob source, compiled like any module. The tool is the idea behind newui's `reflectgen` (libclang over the real headers), aimed at bob.

```text
bobimport win32.bobimport            # writes win32.bob, user32.def, gdi32.def … next to the manifest
bobimport win32.bobimport -o out     # … into out/
```

It prints a note for each declaration it leaves out and why, then a summary (`bobimport: win32.bob: 13 functions, 5 records, 19 types, 0 interfaces, 267 constants (… left out)`). It exits 1 on errors: a mistake in the manifest, a header clang can't parse, or a manifest name that matches nothing.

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
| `function D2D1CreateFactory makes ID2D1Factory` | Also write a message that answers the COM object the function makes ("Factory functions", below). Several interfaces are separated by commas. Metadata only. |
| `function CreateFontW owned` | The function's handle is the caller's to free, so answer it in an object that does ("Owned handles", below). Metadata only. |
| `constant WM_*` | Object-like macros and enum constants to bind. From the metadata, also COM class IDs: `constant CLSID_FileOpenDialog`. |
| `type RECT` | A record or typedef to bind even if no bound function uses it. |
| `rawStrings LoadCursorW` | Functions whose `const wchar_t*`/`const char*` parameters stay pointers, for APIs that pass numbers through them (`MAKEINTRESOURCE`). |
| `metadata Windows.Win32.winmd` | Read Microsoft's Win32 metadata instead of headers (below). A relative path is from the manifest's directory. A manifest has `header` lines or a `metadata` line, not both. |
| `anyThread ID2D1*` | COM interfaces whose objects may be used and released on any thread ("Threads", below). Metadata only. |

Only what's named is bound, plus every type it needs, so a binding is the closure of what you asked for, not all of `windows.h`.

## What it writes
```bob excerpt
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
            @[extern: "C", symbol: "GetMessageW"] msg getMessageW: (msg: [pointer to: MSG]?) wnd: (HWND?) msgFilterMin: (UINT) msgFilterMax: (UINT) -> BOOL;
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
- **Function pointer typedefs** are `@[alias]` `cFunction` types, used as `WNDPROC?` (nullable). A capture-free bob block is one (design §6.6).
- **Strings:** a function's `const wchar_t*` parameters (`LPCWSTR`, `PCWSTR`) are `string?`, and the message gets `strings: utf16`. So `User32 createWindowExW: 0 className: "BobHello" windowName: "Hello" …` converts at the call, and `nil` passes NULL.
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
  - **The first keyword** is the C name with its first word in lower case, as bob's own messages are: `getMessageW:`, `shCreateItemFromParsingName:`, `d2d1CreateFactory:`. A leading acronym counts as one word. The `symbol:` in the binding is the C name, which is also what the manifest uses. When two functions come out alike, the second gets a digit; a bob reserved word gets `Value`, and a message every object has gets `Method`.
  - **The other keywords** are the parameter names without their Hungarian and pointer prefixes: `lpClassName` becomes `className:`, `pcbRead` `read:`, `ppIFactory` `factory:`. `wParam` and `lParam` stay, and so do prefixes that say something: `c` for a count, `rg` for an array. Parameters that would come out alike keep their C names. Reserved words get `Value` appended.
- **`.def` files:** one per library, listing the bound functions. The module starts `@[links: "user32, gdi32, kernel32"] module win32, 1.0.0`, so `bobc win32.bob` makes `user32.lib` and the rest from the `.def` files beside it (in process, as `llvm-dlltool` would), and a program that imports `win32` links them without naming them:
  ```text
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

```text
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
| A delegate (`WNDPROC`) | `@[alias] type WNDPROC := cFunction { … };`, used as `WNDPROC?` |
| `System.Guid` | `record GUID { data1: uint32; data2: uint16; data3: uint16; data4: uint32; data5: uint32; }` (C's layout, its last eight bytes as two little-endian words) |
| A pointer `T*`; `void*`; a pointer to a handle or interface | `[pointer to: T]?`; `uint64`; `[pointer to: uint64]?` (bob has no address of an optional, so C writes the handle's bits into a `uint64`) |
| An `In` handle or interface parameter that isn't `Optional` | the handle itself; otherwise, and in fields and results, `T?`. A COM method's interface parameters are classes instead (below) |

### Owned handles
`owned` after a function's name (P21-03) says that you must free the handle it answers. The message has the same name and parameters, but answers an object whose `destroy` frees the handle:
```text
library gdi32
    function CreateFontW owned
library kernel32
    function CreateFileW owned
```
```bob
file := Kernel32 createFileW: path desiredAccess: GENERIC_READ …;    # an OwnedHANDLE, or the HRESULT
type := Kernel32 getFileType: file raw;
```
- **The class** is `Owned` and the handle's name: `OwnedHFONT`, `OwnedHANDLE`. `raw` is the handle, for other C functions. Keep the object as long as C uses the handle.
- **What frees it** is what the metadata names (`RAIIFree`): `DeleteObject` for a font, `CloseHandle` for a `HANDLE`. Some functions name their own, and get their own class: `FindFirstFileW` answers an `OwnedHANDLE_FindClose`. It's linked without a line in the manifest.
- **Failure:** nil, and the handle's other invalid values (`CreateFileW`'s -1), fail with `HRESULT_FROM_WIN32(GetLastError())`, as COM's failures are `HRESULT`s: a missing file is `0x80070002`. A function that sets no last error, as GDI's don't, fails with `E_FAIL`.
- **`detach`** (unsafe) answers the handle and gives it up, for C functions that take it over. `OwnedHFONT owning: handle` (unsafe) is the opposite, for handles that came another way.
- **It's opt-in,** because the metadata rarely tells a handle you own from one you're lent. `owned` is an error on the few functions marked as lending theirs (`GetModuleHandleW`). For others, check Windows' documentation: `GetStockObject` lends its handle and isn't marked.
- **Check the class it answers.** `LoadImageW` is declared as a plain `HANDLE`, so it would be closed with `CloseHandle`, which is wrong for a bitmap or an icon.
- **Not covered:** handles the metadata has no single function to free, which is an error: `HWND`, `HDC` (freed by `DeleteDC`, `ReleaseDC` or `EndPaint`). Nor handles that come through a parameter, such as `RegOpenKeyExW`'s.
- **No thread check,** unlike COM's classes: any thread may free kernel and GDI handles. When Windows refuses to free one, as `DeleteObject` does for a font still selected into an `HDC`, `destroy` ignores it.

### COM interfaces
Each interface becomes two types, and both inherit as the interfaces do, down to `IUnknown`:
- **a handle**, `ID2D1Factory`: the bare pointer, which C functions and record fields take;
- **a class**, `D2D1Factory` (P21-02): it owns one reference to its object. Its `destroy` calls `Release`, so an object is released with its last bob reference, on success and on failure. Ordinary code never sends `release`:
  ```bob
  ink := target createSolidColorBrush: blue brushProperties: nil;   # released with its last reference
  ```

The class drops the interface's `I`. A name bob already has gets `Object` (`IFile` is `FileObject`), as does one with no `I`. If a metadata type already has the name, the usual suffix rule applies, with a note.

A `type` line binds an interface fully, with its bases: its class has a message per method. An interface that's only mentioned (a parameter's type) has a class with ownership and no methods.

**Methods.** Each is an `unsafe msg` of the class that reads the function table through the object and calls the slot. It takes and answers the classes.
- When the method returns `HRESULT` and its last parameter is the object it hands back (a required out pointer to an interface, or `RetVal`), the message answers that object, owned. It fails with the `HRESULT` when it's negative, and with `E_POINTER` if it succeeds without an object.
- Any other method that returns `HRESULT` also fails when it's negative, and otherwise answers it, so `S_FALSE` isn't lost: `format setTextAlignment: DWRITE_TEXT_ALIGNMENT_CENTER;`.
- Other methods answer what C does. One that returns a struct gets it through a pointer after `this`, as MSVC's member ABI has it, and the message answers the struct.
- A `Const` pointer to a struct that's `In`, not `Optional` and not an array is taken by value (`setColor: (color: D2D1_COLOR_F)`).
- Names follow the same rules as functions' (`OMSetRenderTargets` is `omSetRenderTargets:`). A repeated selector gets a digit, and so does one an inherited method already has (`createBitmapBrush2:` on `D2D1DeviceContext`), because it would override that method. One that would hide a built-in gets `Method` (`valueMethod`).
- `QueryInterface`, `AddRef` and `Release` have no messages: `from:`, `sharing:` and `destroy` are what they're for.
- What C writes through a pointer stays bits: a method like `getFactory: bits address` stores an owned pointer in a `uint64`. Wrap it with `owning:`, or it leaks. An interface a method returns directly is a bare handle, since the metadata doesn't say who owns it.

**In and out of a class:**

| | |
|---|---|
| `D2D1Factory owning: handle` | Takes over a reference you hold, such as one a C function handed back. Unsafe. |
| `D2D1Factory sharing: handle` | Keeps a borrowed pointer: calls `AddRef` first. Unsafe. |
| `D2D1Factory from: other` | Asks another object with `QueryInterface`, and fails with the `HRESULT` if it isn't one. Unsafe. |
| `ID2D1Factory borrowedFrom: x` | The handle of `x`, for a C function or a record field. It's only good while `x` is alive. |
| `x raw` | The same as the interface at the root, an `IUnknown`. |
| `ID2D1Factory iid` | The interface's GUID. |

- `copy` isn't available, as for any class with a `destroy`. `x: D2D1Factory;` makes an empty object, and using it traps.
- An interface that doesn't come from `IUnknown` (`IXAudio2Voice`) has no `Release`. Its class only holds the pointer, through `sharing:`, and there's no `owning:` or `from:`.
- The function table is a record in the module's `implementation`, `ID2D1BrushVtbl inherits ID2D1ResourceVtbl`: one `cFunction { … }?` field per method, with `this` first. A method that can't be spelled keeps its slot as a `uint64`, with a note.

**Threads.** An object remembers the thread it was wrapped on (`Thread current`, which is never reused, unlike Windows' thread ids). Using it on another thread traps, and so does dropping the last reference there:
```text
bob: check failed in 'Unknown raw': a COM object is used or released on another thread than the one it was wrapped on: …
```
- **Why:** an object in a [single-threaded apartment](https://learn.microsoft.com/en-us/windows/win32/com/single-threaded-apartments) may only be called on its own thread, and `Release` is a call like any other. bob's sharing rules don't prevent it: a `@[shareable]` class can hold a COM object in a private field, and its last reference can go on a pool thread.
- **A thread of its own for COM:** `{ … } startOnNewThread: (ThreadOptions apartment: ComApartment sta)` sets COM up for the block, and closes it after the task's last object is gone (semantics.md, "Thread options").
- **`anyThread ID2D1*`** in the manifest turns the check off for objects wrapped as those classes. Use it for:
  - objects of the [multithreaded apartment](https://learn.microsoft.com/en-us/windows/win32/com/multithreaded-apartments), when every thread that uses them is in it;
  - agile objects;
  - Direct2D, whose objects have no home thread. With a [`D2D1_FACTORY_TYPE_SINGLE_THREADED`](https://learn.microsoft.com/en-us/windows/win32/api/d2d1/ne-d2d1-d2d1_factory_type) factory, calls to the factory and everything it made still mustn't overlap, so keep them all inside one `@[shareable]` object. A multithreaded factory does its own locking.
- It's a plain check, so compiling the generated module with `--contracts=off` removes it.
- C++'s `CComPtr`, `ComPtr` and `winrt::com_ptr` have no such check: they release on whichever thread destroys them.

**Agile references** (P21-06) carry a COM object to another thread, as C++'s `winrt::agile_ref` does. A manifest that binds `RoGetAgileReference` (Windows 8.1 or later) gets the class `AgileReference`, and each COM class with a GUID gets `resolving:`:
```text
library ole32
    function CoInitializeEx
    function RoGetAgileReference
```
```bob
shared := AgileReference to: dialog;                      # on the dialog's thread
task := { return unsafe (self optionsFrom: shared); } start;
…
dialog := FileOpenDialog resolving: shared;               # on the other thread: a FileOpenDialog of its own
```
- An `AgileReference` is shareable between tasks, and keeps the object alive. It may be released on any thread.
- What `resolving:` answers belongs to the thread that asked, with the usual check. It's the object itself, or a proxy that sends each call to the object's thread. It fails with the `HRESULT` when the object isn't one of those.
- **COM must be running on the other thread:** it calls `CoInitializeEx` first, unless the process has a multithreaded apartment.
- **A single-threaded apartment has to pump messages** for calls to arrive. If the object's thread blocks in `task wait`, the other thread's calls stall until it stops waiting, which can be a deadlock. Keep the message loop running there, or make the object from a thread in the multithreaded apartment.
- `to:` fails for objects that refuse to be passed on (`CO_E_NOT_SUPPORTED`), and `resolving:` for interfaces COM has no proxy for. `anyThread` is for objects that need no proxy.
- `IAgileReference`'s own class is named `AgileReferenceObject`.

**Factory functions** (P21-01). A C function that makes a COM object takes an interface's GUID and a place to put the pointer. The metadata can't say which interfaces you want from it, so the manifest does:
```text
library d2d1
    function D2D1CreateFactory makes ID2D1Factory
library ole32
    function CoCreateInstance makes IShellItem, IFileOpenDialog
constant CLSID_FileOpenDialog
```
Each interface gets a message beside the C function, `make` and the class's name. It has the function's other parameters, answers the object, owned, and fails with the `HRESULT`:
```bob
factory := D2d1 makeD2D1Factory: D2D1_FACTORY_TYPE_SINGLE_THREADED factoryOptions: nil;
dialog := Ole32 makeFileOpenDialog: CLSID_FileOpenDialog unkOuter: nil clsContext: CLSCTX_INPROC_SERVER;
```
- The interface is bound fully, as by a `type` line.
- The parameters follow the rules for methods: classes for interfaces, structs by value.
- A function whose place has the interface's own type (`CreateStreamOnHGlobal`, `D3D11CreateDevice`) works too. If it also takes an ID, that stays a parameter, because it's about something else.
- If two functions in one DLL make the same interface, the second message gets a digit.
- It's an error when the function isn't an `HRESULT` one, hands back no such object, or isn't bound.
- Every module with COM classes has the constant `E_POINTER`, which is what a wrapper fails with when C reports success without an object.

`examples/direct2d/text.bob` does all of it: a window, a Direct2D render target and brush, a DirectWrite text format, and centred text with a colour emoji.

## Linux and macOS
What `bobimport` writes is for Windows, whatever system it runs on (it's built on macOS too):
- It parses headers for `x86_64-pc-windows-msvc`, so C's `long` is 32 bits and `wchar_t` 16.
- It binds each function from a DLL, and writes a `.def` file for it. `bobc` refuses a `.def` file for `--target=linux` and `--target=macos`, as it lists a Windows DLL's exports. `.def` files for those systems are planned (roadmap TG-08).
- The Win32 metadata is downloaded only when bob is configured on Windows, unless `-DBOB_FETCH_WIN32_METADATA=ON` asks for it.

For a C library on Linux or macOS, write the `@[extern: "C"]` messages yourself, as `tests/programs/runLinux/externC.bob` does for libc (docs/semantics.md "ABI" has how values are passed there). Its library is found by one rule (semantics.md, "Import libraries"), and only its file's name differs:
- **macOS:** `@[links: "z"]` finds `libz.tbd`, `libz.dylib` or `libz.a` beside the source or in a `--module-path=` folder, then `libz.tbd` in `--sdk-lib-path=` or the macOS SDK.
- **Linux:** `@[links: "z"]` finds `libz.so` or `libz.a` in the same folders, `--sdk-lib-path=` included. On Windows, copy the library from a Linux system into one of them.

## Not yet (tracker phase 12)
- `LPCWSTR` record fields (`WNDCLASSEXW.lpszClassName`) are pointers, so the caller fills a UTF-16 buffer that outlives the record's use, with `"BobHello" utf16Into: buffer` (as `examples/win32/hello.bob` does for its class name).
- `void*` (`LPVOID`) and pointers to structs that are only declared are `uint64` addresses.
- COM through headers: COM interfaces come from the metadata only. Implementing an interface in bob (a callback object with a table bob fills) isn't done.

## Code
- `src/import/import/importManifest.{h,cpp}`: the manifest, as plain data (`ImportManifest`), and `matchesPattern`.
- `src/import/import/headerImporter.{h,cpp}`: `importHeaders(manifest, name)` answers an `ImportResult`: the module source, one `ImportedLibrary` per DLL with its `.def` text, notes, errors and counts. libclang's C API only; libclang comes from the same LLVM build bob uses, and on Windows `libclang.dll` is copied next to `bobimport.exe`.
- `src/import/import/metadataImporter.{h,cpp}`: `importMetadata(manifest, name)`, the same `ImportResult` from the metadata. `importNames.{h,cpp}`: the naming both front ends share (labels, Hungarian prefixes, reserved words).
- `src/tools/bobimport/main.cpp`: the command line.
- Tests: `tests/importTests.cpp`, over `tests/programs/import/sample.h` (one of each case, with the generated module compiled) and over `windows.h` (generate, compile, make import libraries, and call kernel32 and user32 from a program). Over the metadata (skipped without it): a COM interface's bindings, the classes' ownership and thread check (`tests/programs/import/ownership.bob`, over a COM object the program makes itself), factory functions (`factories.bob`), agile references (`agile.bob`), owned handles (`handles.bob`), and `examples/direct2d` built and run.
