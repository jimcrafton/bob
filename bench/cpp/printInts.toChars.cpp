#include <charconv>
#include <cstdint>

int main()
{
    int64_t total = 0;
    int64_t seed = 1;
    for (int64_t i = 1; i <= 20000000; ++i) {
        seed = (seed * 16807) % 2147483647;
        char text[32];
        char* end = std::to_chars(text, text + sizeof(text), seed).ptr;
        total += (end - text) + static_cast<unsigned char>(text[0]);
    }
    return static_cast<int>(total % 1000003);
}
