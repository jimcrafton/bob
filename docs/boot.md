# Booting a bob kernel with a bob bootloader

`tests/programs/boot/` holds a UEFI bootloader and a kernel, both written in bob, that boot together under QEMU. The test `Freestanding.BootLoaderStartsTheKernel` builds and boots them at `-O0` and `-O2`. It's a sketch: the smallest real path from firmware to a kernel taking hardware interrupts, not a finished OS.

All of this is built on Windows: only the Windows build of bob has the freestanding runtime, `bobrtFreestanding.lib`, and the kernel's DLLs are Windows DLLs. On macOS the tests named here are skipped.

## The files
| File | What it is |
|---|---|
| `bootLoader.bob`, `kernel.bob` | the two programs |
| `bootInfo.bob` | the contract between them: `BootInfo`, `Module`, the magic number, the kernel heap's address and size |
| `pcBoot.bob` | what any bob program needs on a bare PC, also used by `tests/programs/uefi`: `Serial` (COM1), `Qemu` (isa-debug-exit), the UEFI table records, `Guids`, `Firmware` (UEFI page allocation) and `PageHeap` (pages for the `allocatePages:` and `freePages:count:` hooks). `pageHeapCheck.bob` tests the page heap as an ordinary Windows program (`Freestanding.PageHeapReusesAndJoinsPages`) |
| `peLoader.bob` | the PE loader. `peLoaderCheck.bob` tests it as an ordinary Windows program, over damaged images (`Freestanding.PeLoaderRefusesDamagedImages`) |
| `pluginApi.bob`, `tally.bob`, `doubler.bob` | the plugin protocol and the two bob DLLs the kernel loads |

`extends Platform` can't be in a module, so each program has its own, with one-line hooks that call `pcBoot`. A hook may call another module's message only when that message is `@[noalloc]`, so `Serial`, `Qemu` and `PageHeap` are.

## What happens
```text
firmware (OVMF) ──► bootLoader.bob (EFI application, \EFI\BOOT\BOOTX64.EFI)
                      1. reserve its own heap
                      2. find its device, open the file system, read \kernel.efi
                      3. lay the PE sections out in fresh pages, apply base relocations
                      4. read \tally.dll and \doubler.dll, the bob DLLs the kernel loads
                      5. reserve the kernel's heap and a scratch page, fill in BootInfo
                      6. take the memory map, ExitBootServices
                      7. call the kernel's entry with the BootInfo's address
                 ──► kernel.bob (--profile=freestanding --entry=kernelStart)
                      1. start its heap, check BootInfo, count usable memory
                      2. Library loadImage: each DLL, run the plugin it finds; make and drop
                         more strings than the heap could hold at once
                      3. build its own IDT (timer vector 32, faults 8, 13, 14), lidt
                      4. mask the legacy PIC, start the local APIC timer, sti
                      5. hlt; Interrupts runDeferred; … until 5 ticks
                      6. report over COM1, exit QEMU through isa-debug-exit
```
Expected serial output (debug build sizes):
```text
loader: bob bootloader
loader: kernel at 232747008, 139264 bytes
loader: read tally.dll, 4608 bytes
loader: read doubler.dll, 5632 bytes
loader: leaving boot services
kernel: started at 232747008, no firmware underneath
kernel: 201 MB of usable memory in 105 regions
plugin: doubling 21
plugin: doubling 100
kernel: plugins said doubler, made in a DLL 42 242;
kernel: made and dropped 16 MB of strings
kernel: timer on, interrupts enabled
kernel: tick 1
…
kernel: tick 5
kernel: 5 timer interrupts, deferred work ran 5 times
kernel: boot ok
```
The kernel writes its failure count to port `0xF4`, so a good boot ends QEMU with exit status 1 (isa-debug-exit reports `(value << 1) | 1`). A fault ends it with the vector in the low byte: 0x10D (#GP) gives 539, 0x10E (#PF) gives 541, 0x108 (#DF) gives 529.

## Running it yourself
From a PowerShell prompt in the repository:
```powershell
$bobc = "out\build\x64-release\bin\bobc.exe"
New-Item -ItemType Directory -Force esp\EFI\BOOT, modules | Out-Null
Copy-Item tests\programs\boot\pcBoot.bob, tests\programs\boot\bootInfo.bob, tests\programs\boot\peLoader.bob, tests\programs\boot\pluginApi.bob, tests\programs\boot\tally.bob, tests\programs\boot\doubler.bob modules
& $bobc modules\pcBoot.bob
& $bobc modules\bootInfo.bob
& $bobc modules\peLoader.bob
& $bobc modules\pluginApi.bob
& $bobc --dll=bob modules\tally.bob
& $bobc --dll=bob modules\doubler.bob
Copy-Item modules\tally.dll, modules\doubler.dll esp
& $bobc --profile=freestanding --entry=kernelStart --module-path=modules tests\programs\boot\kernel.bob -o esp\kernel.efi
& $bobc --profile=uefi --module-path=modules tests\programs\boot\bootLoader.bob -o esp\EFI\BOOT\BOOTX64.EFI

& "C:\Program Files\qemu\qemu-system-x86_64.exe" -nodefaults -machine q35 -m 256 `
  -drive "if=pflash,format=raw,readonly=on,file=C:\Program Files\qemu\share\edk2-x86_64-code.fd" `
  -drive "format=raw,file=fat:rw:esp" `
  -serial stdio -display none `
  -device isa-debug-exit,iobase=0xf4,iosize=0x04 -no-reboot
$LASTEXITCODE
```
`esp` and `modules` are scratch; delete them afterwards.

`-g` writes a PDB for these images, as for any other. Stepping through the loader and the kernel with `gdb` under QEMU needs DWARF, which was tried and isn't built ([debugging.md](debugging.md#freestanding-programs-under-qemu-an-experiment)).

## The loader (bootLoader.bob)
- **UEFI tables as records.** `SystemTable` and `BootServices` (up to `ExitBootServices`) in `pcBoot`, and the loader's own `LoadedImage`, `SimpleFileSystem` and `FileProtocol` are records whose function entries are `cFunction { … }?` fields, called without unwrapping: a nil one traps. Unused entries are plain `uint64` words that keep the offsets right. Calls are `entry run: […, …]` inside `unsafe`.
- **Protocols** come from `HandleProtocol` with the GUID as a two-word record. `Guids parse: "964e5b22-6459-11d2-8e39-00a0c969723b"` makes one from the usual text while compiling, and a malformed GUID is a compile error.
- **The file** is opened on the loader's own device (`LoadedImage.device`) with a UCS-2 name built in a page. Its size comes from seeking to the end (`SetPosition` to all ones, then `GetPosition`). It's read into fresh `EfiLoaderData` pages.
- **Failures** are a `LoadError` that says why: `notFound: 14` carries the firmware's error number (14 is `EFI_NOT_FOUND`), `shortRead:` the bytes that came, and `badImage:` the PE loader's reason. The loader prints it and exits QEMU with 3 for the kernel or 9 for a DLL. `Freestanding.BootLoaderRefusesADamagedKernel` boots it with half a kernel, and with none.
- **Cleanup** is `defer`, next to what it undoes: the volume and the file are closed and the file's pages freed on every path, and `defer ifFailed` gives back the pages of a read or an image that didn't work out.
- **PE loading** is `peLoader`, in two steps, so the loader can allocate in between:
  - `PeLoader inspect: file size: n` checks the file and writes nothing. It answers a `PeImage` (size, entry, sections, relocations) or fails with a `BadImage`: `truncated`, `notPe`, `notX64`, `badHeaders`, `badSection`, `badRelocation` or `fixedAddress`.
  - `PeLoader place: image at: base` zeroes the image (for `.bss`), copies the headers and each section's stored bytes, and adds `base - ImageBase` to every `IMAGE_REL_BASED_DIR64` entry. It answers the entry's address.
  - The headers are `@[packed]` records (`DosHeader`, `FileHeader`, `OptionalHeader64`, `SectionHeader`, `BaseRelocationBlock`), since PE fields needn't be aligned. A compile-time check compares their sizes with the format's.
  - Every offset and size is checked against the file or the image before it's used, so a damaged file can't make the loader write elsewhere.
  - An image without relocations is placed at its preferred address. If that memory is taken, the loader stops.
  - The relocation arithmetic is `@[overflow: wrap]`: the kernel lands below its preferred base, so the difference wraps around modulo 2^64.
- **Memory:** the loader's heap is fixed at 0x4000000, the kernel's at 0x8000000 (1024 pages), each taken with `AllocatePages(AllocateAddress)`. A two-page block holds the BootInfo and the scratch page the kernel uses for its IDT. The loader asks `GetMemoryMap` for the map's size and allocates room for it, plus 8 descriptors, before the final call.
- **Leaving boot services:** between `GetMemoryMap` and `ExitBootServices` nothing calls the firmware. The loader's own allocations come from its heap, not the firmware, so building strings there is safe. If the key is stale, it tries again, three times in all.
- **The jump:** `KernelEntry fromValue: address` makes a `cFunction { uint64 -> uint64 }` of the entry's address (unsafe), and `run:` calls it. The kernel never returns. If it does, the loader exits QEMU with 8.

## The handoff (BootInfo)
Both programs import `bootInfo`, which declares the record:

| Field | Meaning |
|---|---|
| `magic` | `0xB0B0B007` |
| `heapBase`, `heapPages` | the kernel's heap (0x8000000, 1024 pages); its first page holds the page heap's state |
| `scratch` | one zeroed page, used for the IDT |
| `memoryMap`, `mapSize`, `descriptorSize` | the final UEFI memory map (descriptors are `descriptorSize` apart, which may exceed the record) |
| `kernelBase`, `kernelSize` | where the kernel was loaded |
| `modules`, `moduleCount` | the DLL files the loader read, as `Module { base, size }` records in the BootInfo page, in the order the kernel loads them |

The kernel runs on the loader's stack, in the firmware's GDT and identity-mapped page tables, with interrupts off.

## The kernel (kernel.bob)
- **The timer is a device object** (design §6.8 decision 8). `Timer`'s `@[interrupt] msg fire:` belongs to the object, and `timer interruptEntry: "fire"` binds it.
  - The handler touches only an `@[atomic]` counter and a `@[spinLock]` record.
  - It queues the `@[deferred] msg report`, which prints. Printing allocates a string, which a handler can't do.
  - The main loop's `Interrupts runDeferred` runs it after each `hlt`.
- **IDT gates** are built with the selector from `Cpu codeSegment`, which was added for this. A gate must name the code segment the kernel runs in, and the firmware's isn't known in advance.
- **The local APIC** is found through MSR 0x1B. The timer runs periodic on vector 32, divided by 16, from a count of 100000. Each handler writes the APIC's EOI register. The legacy 8259 PIC is masked.
- **Faults** (#DF, #GP, #PF) are `@[static]` handlers that exit QEMU with their vector.
- **Loading bob DLLs** (P12-20, docs/semantics.md "bob DLLs"). The DLLs are ordinary `bobc --dll=bob` files built for Windows:
  - `tally.dll` has a `Tally` class.
  - `doubler.dll` imports `tally` and the static module `pluginApi`, and has a `Doubler` class that implements `pluginApi`'s `Plugin` protocol.
  - The kernel imports `pluginApi` too, and calls `Library loadImage: (bytes slice: size)` on each DLL in turn. Its runtime maps the DLL into heap pages, relocates it, and resolves its imports: `bobrt.dll`'s from the runtime functions the kernel carries, and `tally.dll`'s from the copy loaded just before. Then it runs the DLL's entry, which registers its classes.
  - `classesImplementing: Plugin` finds `Doubler`. The kernel makes one and calls it twice. The plugin's `Console printLine:` comes out through the kernel's `write:` hook, and its `Tally` lives on the kernel's heap.
  - A DLL that fails to load ends the check with id 7, and wrong results with id 8.

### Bob lives...
<img width="1117" height="839" alt="image" src="https://github.com/user-attachments/assets/9e9dfe46-93b7-4f11-a2f9-328eafdc99ee" />


## Left out
- The kernel keeps the firmware's GDT and page tables, and runs on the loader's stack. A real kernel would set its own GDT and TSS (with IST stacks for #DF), its own page tables, and a stack it owns.
- One processor. The other cores stay parked, and there's no SMP start-up.
- No reclaiming of boot-services memory, no ACPI (the APIC address comes from the MSR, not the MADT), and no framebuffer (output is COM1 only).
- The loader handles PE images with `DIR64` relocations only, and reads the whole file at once. The DLL list is fixed in the loader.
- Loaded DLLs get no page protection (their code and data share the kernel's identity-mapped heap) and are never unloaded.
- Each interrupt handler message serves one object (§6.8 decision 8), so two devices of one class need two handler messages for now.
