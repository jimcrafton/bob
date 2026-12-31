#pragma once

#include <cstdint>

#if defined(_MSC_VER)
#include <intrin.h>
// cli, sti and pushfq are always the instructions, whatever the build's /Oi.
#pragma intrinsic(_disable, _enable, __readeflags)
#endif

// The processor instructions the runtime asks for by name, with an MSVC and a
// GCC/Clang version, as atomics.h does for atomics. x86-64, and arm64 with
// GCC/Clang. Nothing here depends on the operating system.
namespace bob::runtime::intrinsic {

#if defined(_MSC_VER)

inline uint64_t byteSwap64(uint64_t value)
{
    return _byteswap_uint64(value);
}

// The index of the highest set bit; `value` isn't 0.
inline uint32_t highestBit64(uint64_t value)
{
    unsigned long index = 0;
    _BitScanReverse64(&index, value);
    return static_cast<uint32_t>(index);
}

// All 128 bits of a product: the low half, and the high one in `high`.
inline uint64_t multiplyFull(uint64_t a, uint64_t b, uint64_t& high)
{
    return _umul128(a, b, &high);
}

// The flags register (pushfq), whether interrupts are on in it, and cli and sti.
inline uint64_t readFlags()
{
    return __readeflags();
}

inline bool interruptsOn(uint64_t flags)
{
    return (flags & 0x200) != 0;
}

inline void disableInterrupts()
{
    _disable();
}

inline void enableInterrupts()
{
    _enable();
}

#else

inline uint64_t byteSwap64(uint64_t value)
{
    return __builtin_bswap64(value);
}

inline uint32_t highestBit64(uint64_t value)
{
    return 63u - static_cast<uint32_t>(__builtin_clzll(value));
}

inline uint64_t multiplyFull(uint64_t a, uint64_t b, uint64_t& high)
{
    const unsigned __int128 product = static_cast<unsigned __int128>(a) * b;
    high = static_cast<uint64_t>(product >> 64);
    return static_cast<uint64_t>(product);
}

#if defined(__aarch64__)

// The interrupt masks (DAIF), where a set I bit means off. Only a kernel may touch them, as with cli and sti.
inline uint64_t readFlags()
{
    uint64_t flags;
    __asm__ __volatile__("mrs %0, daif" : "=r"(flags) : : "memory");
    return flags;
}

inline bool interruptsOn(uint64_t flags)
{
    return (flags & 0x80) == 0;
}

inline void disableInterrupts()
{
    __asm__ __volatile__("msr daifset, #2" : : : "memory");
}

inline void enableInterrupts()
{
    __asm__ __volatile__("msr daifclr, #2" : : : "memory");
}

#else

inline uint64_t readFlags()
{
    uint64_t flags;
    __asm__ __volatile__("pushfq\n\tpopq %0" : "=r"(flags) : : "memory");
    return flags;
}

inline bool interruptsOn(uint64_t flags)
{
    return (flags & 0x200) != 0;
}

inline void disableInterrupts()
{
    __asm__ __volatile__("cli" : : : "memory");
}

inline void enableInterrupts()
{
    __asm__ __volatile__("sti" : : : "memory");
}

#endif

#endif

}
