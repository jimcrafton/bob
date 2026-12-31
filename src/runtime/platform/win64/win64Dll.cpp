#include "bobRuntime.h"
#include "win64Platform.h"

#include <Windows.h>

// The entry of a bob DLL (`bobc --dll`, design §6.9): the host process calls the DLL's C
// exports, so there's no bobMain. The DLL has its own runtime, heap and classes; only C
// types cross its boundary.
extern "C" BOOL WINAPI bobDllMain(HINSTANCE, DWORD reason, LPVOID ending)
{
    if (reason == DLL_PROCESS_ATTACH) {
        bob::runtime::win64::consoleInit();
        bob::runtime::win64::hashSeedInit();
    }
    if (reason == DLL_THREAD_DETACH) {
        bob::runtime::win64::endThread();
    }
    if (reason == DLL_PROCESS_DETACH && ending == nullptr) {
        bob::runtime::win64::forgetThreads();
    }
    return TRUE;
}
