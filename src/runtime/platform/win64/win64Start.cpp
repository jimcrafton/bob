#include "bobRuntime.h"
#include "win64Platform.h"

#include <Windows.h>

extern "C" [[noreturn]] void bobRunProgram(int32_t (*main)(void*));

// A statically linked program's entry. One that shares bobrt.dll has its own (design §6.9).
extern "C" void bobStart()
{
    bobRunProgram(bobMain);
}

// A program learns of a thread's end from a TLS callback, as a DLL does from its entry. Only programs have one:
// a DLL with a TLS directory can't be loaded from bytes (docs/semantics.md, `Library load:`).
extern "C" {

static void NTAPI atThreadEnd(void*, DWORD reason, void*)
{
    if (reason == DLL_THREAD_DETACH) {
        bob::runtime::win64::endThread();
    }
}

static const PIMAGE_TLS_CALLBACK tlsCallbacks[] = {atThreadEnd, nullptr};
static ULONG tlsIndex = 0;

// The linker takes the directory from the symbol `_tls_used`. A C runtime linked in has its own, which wins over
// this one, and lists the callbacks that are in .CRT$XLC.
extern const IMAGE_TLS_DIRECTORY64 bobTlsUsed;
const IMAGE_TLS_DIRECTORY64 bobTlsUsed = {0, 0, reinterpret_cast<ULONGLONG>(&tlsIndex), reinterpret_cast<ULONGLONG>(tlsCallbacks), 0, {0}};

#pragma section(".CRT$XLC", long, read)
extern __declspec(allocate(".CRT$XLC")) const PIMAGE_TLS_CALLBACK bobTlsCallback;
__declspec(allocate(".CRT$XLC")) const PIMAGE_TLS_CALLBACK bobTlsCallback = atThreadEnd;

#pragma comment(linker, "/include:_tls_used")
#pragma comment(linker, "/alternatename:_tls_used=bobTlsUsed")

}
