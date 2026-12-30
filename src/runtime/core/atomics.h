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

// What one thread reads while another may write it, outside a lock. What the writer did before `store` is seen
// after a `load` that sees the value. x86-64 does this for every move, so only the compiler is held back.
template <class T>
inline T load(const volatile T* p)
{
    const T value = *p;
    _ReadWriteBarrier();
    return value;
}

// The value alone, for a spin lock to poll: taking the lock then does the ordering.
inline uint32_t peek(const volatile uint32_t* p)
{
    return *p;
}

template <class T, class Value>
inline void store(volatile T* p, Value value)
{
    _ReadWriteBarrier();
    *p = static_cast<T>(value);
}

#else

// See above. `volatile` alone promises nothing between threads here, as it does by MSVC's default.
template <class T>
inline T load(const volatile T* p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

inline uint32_t peek(const volatile uint32_t* p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}

template <class T, class Value>
inline void store(volatile T* p, Value value)
{
    __atomic_store_n(p, static_cast<T>(value), __ATOMIC_RELEASE);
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
