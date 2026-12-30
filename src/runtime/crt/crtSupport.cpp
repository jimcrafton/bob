#include <cstddef>

#if defined(_MSC_VER)
#include <intrin.h>
#define BOB_CDECL __cdecl
#define BOB_NO_BUILTIN
#else
#define BOB_CDECL
// Keeps the loops below from being recognised as calls to the functions they implement.
#define BOB_NO_BUILTIN __attribute__((no_builtin))
#endif

namespace {

// rep movsb and rep stosb: written as the instructions, so the compiler can't
// turn them back into calls to the functions they implement. arm64 has loops, which
// BOB_NO_BUILTIN keeps as loops.
BOB_NO_BUILTIN inline void copyForward(unsigned char* dest, const unsigned char* src, size_t count)
{
#if defined(_MSC_VER)
    __movsb(dest, src, count);
#elif defined(__aarch64__)
    for (size_t i = 0; i < count; ++i) {
        dest[i] = src[i];
    }
#else
    __asm__ __volatile__("rep movsb" : "+D"(dest), "+S"(src), "+c"(count) : : "memory");
#endif
}

BOB_NO_BUILTIN inline void fill(unsigned char* dest, unsigned char value, size_t count)
{
#if defined(_MSC_VER)
    __stosb(dest, value, count);
#elif defined(__aarch64__)
    for (size_t i = 0; i < count; ++i) {
        dest[i] = value;
    }
#else
    __asm__ __volatile__("rep stosb" : "+D"(dest), "+c"(count) : "a"(value) : "memory");
#endif
}

}

extern "C" {

#if defined(_MSC_VER)
// MSVC's code refers to it when it uses floating point.
int _fltused = 0;
#endif

void* BOB_CDECL memcpy(void* dest, const void* src, size_t count);
void* BOB_CDECL memset(void* dest, int value, size_t count);
void* BOB_CDECL memmove(void* dest, const void* src, size_t count);
int BOB_CDECL memcmp(const void* lhs, const void* rhs, size_t count);

#if defined(_MSC_VER)
#pragma function(memcpy, memset, memmove, memcmp)
#endif

BOB_NO_BUILTIN void* BOB_CDECL memcpy(void* dest, const void* src, size_t count)
{
    copyForward(static_cast<unsigned char*>(dest), static_cast<const unsigned char*>(src), count);
    return dest;
}

BOB_NO_BUILTIN void* BOB_CDECL memset(void* dest, int value, size_t count)
{
    fill(static_cast<unsigned char*>(dest), static_cast<unsigned char>(value), count);
    return dest;
}

BOB_NO_BUILTIN void* BOB_CDECL memmove(void* dest, const void* src, size_t count)
{
    auto* d = static_cast<unsigned char*>(dest);
    const auto* s = static_cast<const unsigned char*>(src);
    if (d <= s || d >= s + count) {
        copyForward(d, s, count);
    }
    else {
        while (count > 0) {
            --count;
            d[count] = s[count];
        }
    }
    return dest;
}

BOB_NO_BUILTIN int BOB_CDECL memcmp(const void* lhs, const void* rhs, size_t count)
{
    const auto* a = static_cast<const unsigned char*>(lhs);
    const auto* b = static_cast<const unsigned char*>(rhs);
    for (size_t i = 0; i < count; ++i) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

}
