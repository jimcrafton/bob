#include <cstdint>
#include <functional>

static int64_t fold(int64_t n, int64_t start, const std::function<int64_t(int64_t, int64_t)>& step)
{
    int64_t value = start;
    for (int64_t i = 1; i <= n; ++i) {
        value = step(value, i);
    }
    return value;
}

int main(int argc, char**)
{
    int64_t modulus = 2147483647 - (argc - 1);
    int64_t total = fold(100000000, 1, [modulus](int64_t value, int64_t i) { return (value * 31 + i) % modulus; });
    return static_cast<int>(total % 1000003);
}
