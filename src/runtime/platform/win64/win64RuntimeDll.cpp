#include "bobRuntime.h"
#include "win64Platform.h"

#include <Windows.h>

// bobrt.dll's entry: the runtime shared by a program and its bob DLLs (design §6.9).
// Each image registers its own classes from its entry; here only output is set up.
extern "C" BOOL WINAPI bobRuntimeDllMain(HINSTANCE, DWORD reason, LPVOID ending)
{
    if (reason == DLL_PROCESS_ATTACH) {
        bob::runtime::win64::consoleInit();
    }
    if (reason == DLL_THREAD_DETACH) {
        bob::runtime::win64::endThread();
    }
    if (reason == DLL_PROCESS_DETACH && ending == nullptr) {
        bob::runtime::win64::forgetThreads();
    }
    return TRUE;
}
