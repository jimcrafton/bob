#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

int main()
{
    std::vector<std::string> items;
    int64_t seed = 1;
    for (int i = 1; i <= 200000; ++i) {
        seed = (seed * 16807) % 2147483647;
        items.push_back("customer-" + std::to_string(seed) + (seed % 2 == 0 ? "-ab" : ""));
    }
    std::sort(items.begin(), items.end());
    int64_t total = 0;
    for (size_t i = 1; i < items.size(); ++i) {
        if (items[i] < items[i - 1]) {
            return 1;
        }
        total = (total * 31 + static_cast<unsigned char>(items[i][9])) % 1000003;
    }
    return static_cast<int>(total);
}
