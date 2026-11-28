#include <cstdint>
#include <vector>

// operator[]: unchecked, the usual C++ choice. arrayIndex.vectorAt is the checked one.
int main()
{
    const int64_t n = 1000000;
    std::vector<int64_t> items;
    for (int64_t i = 0; i < n; ++i) {
        items.push_back(i);
    }
    int64_t total = 0;
    for (int64_t pass = 1; pass <= 100; ++pass) {
        for (int64_t i = 0; i < n; ++i) {
            total += items[static_cast<size_t>((i * 7919 + pass) % n)];
        }
    }
    return static_cast<int>(total % 1000003);
}
