#include <cstdint>
#include <unordered_map>

int main()
{
    const int64_t n = 1000000;
    std::unordered_map<int64_t, int64_t> table;
    for (int64_t i = 0; i < n; ++i) {
        table[(i * 7919) % 10000019] = i;
    }
    int64_t total = 0;
    for (int pass = 1; pass <= 5; ++pass) {
        for (int64_t i = 0; i < n; ++i) {
            auto found = table.find((i * 7919) % 10000019);
            total += found != table.end() ? found->second : 0;
        }
    }
    return static_cast<int>(total % 1000003);
}
