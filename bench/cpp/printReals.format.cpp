#include <cstdint>
#include <format>
#include <string>

int main()
{
    int64_t total = 0;
    int64_t seed = 1;
    for (int64_t i = 1; i <= 5000000; ++i) {
        seed = (seed * 16807) % 2147483647;
        std::string text = std::format("{}", static_cast<double>((seed % 1000000) * 8 + 1) / 8.0);
        total += static_cast<int64_t>(text.size()) + static_cast<unsigned char>(text[0]) + static_cast<unsigned char>(text.back());
    }
    return static_cast<int>(total % 1000003);
}
