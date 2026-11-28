#include <cstdint>
#include <vector>

int main()
{
    const int64_t n = 20000000;
    std::vector<int64_t> items;
    for (int64_t i = 1; i <= n; ++i) {
        items.push_back(i % 1000);
    }
    int64_t total = 0;
    for (int64_t x : items) {
        total += x;
    }
    return static_cast<int>(total % 1000003);
}
