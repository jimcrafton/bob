#include "bobRuntime.h"
#include "runtimeInternal.h"
#include "win64Platform.h"

#include <Windows.h>

#include <immintrin.h>
#include <intrin.h>

namespace {

bool started = false;

// 0 from a processor without RDRAND, or one that has none ready.
uint64_t processorRandom()
{
    int registers[4] = {};
    __cpuid(registers, 1);
    constexpr int hasRandom = 1 << 30;
    unsigned long long value = 0;
    if ((registers[2] & hasRandom) != 0) {
        for (int i = 0; i < 10; ++i) {
            if (_rdrand64_step(&value) != 0) {
                return value;
            }
        }
    }
    return 0;
}

// Windows' own source of random numbers isn't in kernel32, and a DLL's entry may not load another DLL. So the
// processor's, with what differs between runs in case it has none: the clocks, the thread and where the stack is.
uint64_t randomSeed()
{
    LARGE_INTEGER ticks = {};
    QueryPerformanceCounter(&ticks);
    FILETIME now = {};
    GetSystemTimePreciseAsFileTime(&now);
    const uint64_t parts[] = {
        static_cast<uint64_t>(ticks.QuadPart),
        static_cast<uint64_t>(now.dwHighDateTime) << 32 | now.dwLowDateTime,
        GetCurrentThreadId(),
        reinterpret_cast<uint64_t>(&ticks),
        processorRandom(),
    };
    return bob::runtime::hashBytes(reinterpret_cast<const uint8_t*>(parts), sizeof(parts));
}

}

namespace bob::runtime::win64 {

void hashSeedInit()
{
    if (started) {
        return;
    }
    started = true;
    wchar_t wide[64];
    const DWORD error = GetLastError();
    const DWORD length = GetEnvironmentVariableW(L"BOB_HASH_SEED", wide, ARRAYSIZE(wide));
    // An unset variable is no error of the program's.
    SetLastError(error);
    // One that doesn't fit isn't a number either; only its length is known.
    uint8_t text[ARRAYSIZE(wide)] = {'?'};
    const bool fits = length < ARRAYSIZE(wide);
    for (DWORD i = 0; fits && i < length; ++i) {
        text[i] = wide[i] < 0x80 ? static_cast<uint8_t>(wide[i]) : uint8_t('?');
    }
    startHashes(text, fits ? length : 1, randomSeed());
}

}
