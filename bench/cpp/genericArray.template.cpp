#include <cstdint>
#include <vector>

template <typename T>
static int64_t largestIndex(const std::vector<T>& items)
{
    int64_t best = 0;
    for (int64_t i = 1; i < static_cast<int64_t>(items.size()); ++i) {
        if (items[i] > items[best]) {
            best = i;
        }
    }
    return best;
}

int main()
{
    std::vector<int64_t> whole;
    std::vector<double> real;
    int64_t seed = 1;
    for (int i = 1; i <= 1000000; ++i) {
        seed = (seed * 16807) % 2147483647;
        whole.push_back(seed);
        real.push_back(static_cast<double>(seed) / 7.0);
    }
    int64_t total = 0;
    for (int pass = 1; pass <= 50; ++pass) {
        whole[pass] = pass;
        real[pass] = 0.5;
        total += largestIndex(whole) + largestIndex(real);
    }
    return static_cast<int>(total % 1000003);
}
