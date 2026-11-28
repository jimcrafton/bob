#include <cstdint>
#include <string>

int main()
{
    int64_t total = 0;
    for (int64_t i = 1; i <= 2000000; ++i) {
        std::string s = "item " + std::to_string(i) + ";";
        total += static_cast<int64_t>(s.size());
    }
    return static_cast<int>(total % 1000003);
}
