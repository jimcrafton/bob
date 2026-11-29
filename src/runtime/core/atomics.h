#pragma once

#include <cstdint>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// Sequentially consistent atomics on the object header's 32-bit counts and the
// leak counters, the only compiler-specific code in the runtime core: MSVC
// intrinsics, or the GCC/Clang builtins elsewhere.
namespace bob::runtime::atomic {

#if defined(_MSC_VER)

static_assert(sizeof(long) == sizeof(uint32_t));

inline volatile long* asLong(volatile uint32_t* p)
{
    return reinterpret_cast<volatile long*>(p);
}

// Each returns the value before the operation.
inline uint32_t fetchAdd(volatile uint32_t* p, uint32_t value)
{
    return static_cast<uint32_t>(_InterlockedExchangeAdd(asLong(p), static_cast<long>(value)));
}

inline uint32_t fetchOr(volatile uint32_t* p, uint32_t value)
{
    return static_cast<uint32_t>(_InterlockedOr(asLong(p), static_cast<long>(value)));
}

inline uint32_t compareExchange(volatile uint32_t* p, uint32_t expected, uint32_t desired)
{
    return static_cast<uint32_t>(_InterlockedCompareExchange(asLong(p), static_cast<long>(desired), static_cast<long>(expected)));
}

inline int64_t fetchAdd(volatile int64_t* p, int64_t value)
{
    return _InterlockedExchangeAdd64(reinterpret_cast<volatile long long*>(p), value);
}

inline uint32_t exchange(volatile uint32_t* p, uint32_t value)
{
    return static_cast<uint32_t>(_InterlockedExchange(asLong(p), static_cast<long>(value)));
}

inline void* exchangePointer(void* volatile* p, void* value)
{
    return _InterlockedExchangePointer(p, value);
}

inline void* compareExchangePointer(void* volatile* p, void* expected, void* desired)
{
    return _InterlockedCompareExchangePointer(p, desired, expected);
}

inline void spinPause()
{
    _mm_pause();
}

// Keeps the compiler from reordering memory accesses across it; x86 hardware
// already keeps stores in order (and loads), which is all the cache needs.
inline void compilerBarrier()
{
    _ReadWriteBarrier();
}

#else

inline void compilerBarrier()
{
    __asm__ __volatile__("" ::: "memory");
}

inline uint32_t exchange(volatile uint32_t* p, uint32_t value)
{
    return __atomic_exchange_n(p, value, __ATOMIC_SEQ_CST);
}

inline void spinPause()
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

inline uint32_t fetchAdd(volatile uint32_t* p, uint32_t value)
{
    return __atomic_fetch_add(p, value, __ATOMIC_SEQ_CST);
}

inline uint32_t fetchOr(volatile uint32_t* p, uint32_t value)
{
    return __atomic_fetch_or(p, value, __ATOMIC_SEQ_CST);
}

inline uint32_t compareExchange(volatile uint32_t* p, uint32_t expected, uint32_t desired)
{
    __atomic_compare_exchange_n(p, &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}

inline int64_t fetchAdd(volatile int64_t* p, int64_t value)
{
    return __atomic_fetch_add(p, value, __ATOMIC_SEQ_CST);
}

inline void* exchangePointer(void* volatile* p, void* value)
{
    return __atomic_exchange_n(p, value, __ATOMIC_SEQ_CST);
}

inline void* compareExchangePointer(void* volatile* p, void* expected, void* desired)
{
    __atomic_compare_exchange_n(p, &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}

#endif

}
