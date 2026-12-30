#include "abi.h"
#include "bobRuntime.h"
#include "objectModel.h"
#include "runtimeInternal.h"

#include <signal.h>
#include <stdlib.h>

namespace {

// The arguments after the program name. Linux passes bytes, which needn't be UTF-8.
void* argumentArray(int count, char** arguments)
{
    void* args = nullptr;
    for (int i = 1; i < count; ++i) {
        uint64_t length = 0;
        while (arguments[i][length] != '\0') {
            ++length;
        }
        BobStr arg{nullptr, 0};
        bob::runtime::stringFromBytesLossy(reinterpret_cast<const uint8_t*>(arguments[i]), length, &arg);
        bobArrayPush(&args, &arg, &bob::runtime::stringElement);
    }
    return args;
}

}

// Called by libc's start-up (linuxStart.S), so C libraries are ready. Leaves with `exit`, which lets them
// clean up; a trap doesn't (linuxConsole.cpp).
extern "C" [[noreturn]] void bobLinuxMain(int count, char** arguments, char**)
{
    // Writing to a pipe nobody reads is an error for the write to report, not the end of the program.
    signal(SIGPIPE, SIG_IGN);
    bobThreadMain();
    void* args = argumentArray(count, arguments);
    int32_t result = bobMain(args);
    bobRelease(args);
    bobThreadLocalsRelease();
    if (bobTasksQuiesce()) {
        bobRuntimeReportLeaks();
    }
    exit(result);
}
