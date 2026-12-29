#include "objectModel.h"

// The class registry's brackets in a COFF image (Windows, and the freestanding
// and UEFI profiles, which use the same object format). Generated code puts a
// pointer to each class in `.bobcls$m` (bob::abi::classRegistrySection); the
// linker sorts `.bobcls$…` contributions by suffix, so these two enclose them,
// and it may pad between them with zeros. core/objects.cpp walks the range.
#pragma section(".bobcls$a", read)
#pragma section(".bobcls$z", read)
extern "C" __declspec(allocate(".bobcls$a")) const BobClass* const bobClassRegistryStart[] = {nullptr};
extern "C" __declspec(allocate(".bobcls$z")) const BobClass* const bobClassRegistryEnd[] = {nullptr};
