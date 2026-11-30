#include "bobRuntime.h"

extern "C" [[noreturn]] void bobRunProgram(int32_t (*main)(void*));

// A statically linked program's entry. One that shares bobrt.dll has its own (design §6.9).
extern "C" void bobStart()
{
    bobRunProgram(bobMain);
}
