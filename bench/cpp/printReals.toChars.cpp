#include <charconv>
#include <cstdint>

int main()
{
    int64_t total = 0;
    int64_t seed = 1;
    for (int64_t i = 1; i <= 5000000; ++i) {
        seed = (seed * 16807) % 2147483647;
        char text[32];
        char* end = std::to_chars(text, text + sizeof(text), static_cast<double>((seed % 1000000) * 8 + 1) / 8.0).ptr;
        total += (end - text) + static_cast<unsigned char>(text[0]) + static_cast<unsigned char>(end[-1]);
    }
    return static_cast<int>(total % 1000003);
}
