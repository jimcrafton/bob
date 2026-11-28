#include <cstdint>
#include <string>
#include <vector>

int main()
{
    std::vector<std::string> words;
    for (int i = 1; i <= 2000; ++i) {
        words.push_back("a-fairly-long-shared-prefix-for-testing-" + std::to_string(i % 1000));
    }
    int64_t same = 0;
    for (const std::string& a : words) {
        for (const std::string& b : words) {
            if (a == b) {
                ++same;
            }
        }
    }
    return static_cast<int>(same % 1000003);
}
