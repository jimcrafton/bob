#include <cstdint>
#include <format>
#include <string>

int main()
{
    int64_t total = 0;
    int64_t seed = 1;
    for (int64_t i = 1; i <= 20000000; ++i) {
        seed = (seed * 16807) % 2147483647;
        std::string text = std::format("{}", seed);
        total += static_cast<int64_t>(text.size()) + static_cast<unsigned char>(text[0]);
    }
    return static_cast<int>(total % 1000003);
}
