#pragma once

struct BobClass;

// The image's own class registry (bob::abi::classRegistrySection): the pointers from first() to last(), with
// zeros allowed between them. How the linker brackets them depends on the object format, so the core asks here.
#ifdef _MSC_VER

// COFF: Windows, freestanding and UEFI. The brackets are one-entry arrays (platform/common/coffClassRegistry.cpp).
extern "C" const BobClass* const bobClassRegistryStart[];
extern "C" const BobClass* const bobClassRegistryEnd[];

namespace bob::runtime::classRegistry {

inline const BobClass* const* first() { return bobClassRegistryStart + 1; }
inline const BobClass* const* last() { return bobClassRegistryEnd; }

}

#elif defined(__APPLE__)

// Mach-O: the linker defines these around the section `__DATA,__bobcls` of each image, and makes them equal when
// it has no such section.
extern "C" const BobClass* const bobClassRegistryStart[] __asm("section$start$__DATA$__bobcls");
extern "C" const BobClass* const bobClassRegistryEnd[] __asm("section$end$__DATA$__bobcls");

namespace bob::runtime::classRegistry {

inline const BobClass* const* first() { return bobClassRegistryStart; }
inline const BobClass* const* last() { return bobClassRegistryEnd; }

}

#else

// ELF: the linker defines these around the section `bobcls`. Weak, as a program without such classes has no
// section, and then both are null; hidden, as each image has its own.
extern "C" __attribute__((weak, visibility("hidden"))) const BobClass* const __start_bobcls[];
extern "C" __attribute__((weak, visibility("hidden"))) const BobClass* const __stop_bobcls[];

namespace bob::runtime::classRegistry {

inline const BobClass* const* first() { return __start_bobcls; }
inline const BobClass* const* last() { return __stop_bobcls; }

}

#endif
