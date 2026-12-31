#include "bobRuntime.h"

extern "C" [[noreturn]] void bobRunProgram(int32_t (*main)(void*), int count, char** arguments);

// A statically linked program's entry: dyld calls it once C libraries are ready. One that shares libbobrt.dylib has
// its own (codeGenerator.cpp, emitSharedEntry).
int main(int count, char** arguments)
{
    bobRunProgram(bobMain, count, arguments);
}
