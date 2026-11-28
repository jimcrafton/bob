#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

int main()
{
    const int64_t count = 200000;
    std::vector<std::string> keys;
    for (int64_t i = 1; i <= count; ++i) {
        keys.push_back("key" + std::to_string(i));
    }
    std::unordered_map<std::string, int64_t> table;
    int64_t i = 0;
    for (const std::string& key : keys) {
        table[key] = i;
        ++i;
    }
    int64_t total = 0;
    for (int pass = 1; pass <= 10; ++pass) {
        for (const std::string& key : keys) {
            auto found = table.find(key);
            total += found != table.end() ? found->second : 0;
        }
    }
    return static_cast<int>(total % 1000003);
}
