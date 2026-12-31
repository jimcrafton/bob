#include "abi.h"
#include "bobRuntime.h"
#include "common/stackOverflow.h"
#include "objectModel.h"
#include "runtimeInternal.h"

#include <signal.h>
#include <stdlib.h>

extern "C" void bobStartHashes();

namespace {

// The arguments after the program name. macOS passes bytes, which needn't be UTF-8.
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

// Leaves with `exit`, which lets C libraries clean up; a trap doesn't (macosConsole.cpp).
extern "C" [[noreturn]] void bobRunProgram(int32_t (*main)(void*), int count, char** arguments)
{
    // Writing to a pipe nobody reads is an error for the write to report, not the end of the program.
    signal(SIGPIPE, SIG_IGN);
    bob::runtime::trapStackOverflows();
    bobStartHashes();
    bobThreadMain();
    void* args = argumentArray(count, arguments);
    int32_t result = main(args);
    bobRelease(args);
    bobThreadLocalsRelease();
    if (bobTasksQuiesce()) {
        bobRuntimeReportLeaks();
    }
    exit(result);
}
