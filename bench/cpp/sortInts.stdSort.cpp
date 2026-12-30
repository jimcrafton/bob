#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

int main()
{
    std::vector<int64_t> items;
    int64_t seed = 1;
    for (int i = 1; i <= 1000000; ++i) {
        seed = (seed * 16807) % 2147483647;
        items.push_back(seed);
    }
    std::sort(items.begin(), items.end());
    int64_t total = 0;
    for (size_t i = 1; i < items.size(); ++i) {
        if (items[i] < items[i - 1]) {
            return 1;
        }
        total = (total * 31 + items[i]) % 1000003;
    }
    return static_cast<int>(total);
}
