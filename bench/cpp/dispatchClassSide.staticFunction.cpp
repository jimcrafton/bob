#include <cstdint>

struct Random {
    static int64_t next(int64_t seed) { return (seed * 16807) % 2147483647; }
};

int main()
{
    int64_t seed = 1;
    for (int64_t i = 1; i <= 100000000; ++i) {
        seed = Random::next(seed);
    }
    return static_cast<int>(seed % 1000003);
}
