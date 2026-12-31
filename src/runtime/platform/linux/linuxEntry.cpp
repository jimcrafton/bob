#include "abi.h"
#include "bobRuntime.h"
#include "common/stackOverflow.h"
#include "objectModel.h"
#include "platform.h"
#include "runtimeInternal.h"

#include <signal.h>
#include <stdlib.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <unistd.h>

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

// The kernel's random numbers. It has none only as the machine starts up: then the time and where the stack is.
uint64_t randomSeed()
{
    uint64_t random = 0;
    if (syscall(SYS_getrandom, &random, sizeof(random), GRND_NONBLOCK) == static_cast<long>(sizeof(random))) {
        return random;
    }
    return static_cast<uint64_t>(bob::runtime::platformWallNanoseconds()) ^ reinterpret_cast<uint64_t>(&random);
}

// `environment` may be null.
void startHashes(char** environment)
{
    const char name[] = "BOB_HASH_SEED=";
    const char* value = nullptr;
    for (char** entry = environment; entry != nullptr && *entry != nullptr && value == nullptr; ++entry) {
        uint64_t same = 0;
        while (name[same] != '\0' && (*entry)[same] == name[same]) {
            ++same;
        }
        if (name[same] == '\0') {
            value = *entry + same;
        }
    }
    uint64_t length = 0;
    while (value != nullptr && value[length] != '\0') {
        ++length;
    }
    bob::runtime::startHashes(reinterpret_cast<const uint8_t*>(value), length, randomSeed());
}

}

// Called by libc's start-up (linuxStart.S), so C libraries are ready. Leaves with `exit`, which lets them
// clean up; a trap doesn't (linuxConsole.cpp).
extern "C" [[noreturn]] void bobLinuxMain(int count, char** arguments, char** environment)
{
    // Writing to a pipe nobody reads is an error for the write to report, not the end of the program.
    signal(SIGPIPE, SIG_IGN);
    bob::runtime::trapStackOverflows();
    startHashes(environment);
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
