#include <cstdint>
#include <string>

// The idiomatic C++ spelling: append in place.
int main()
{
    std::string s;
    for (int i = 1; i <= 50000; ++i) {
        s += "ab";
    }
    int64_t total = 0;
    for (unsigned char b : s) {
        total = (total * 31 + b) % 1000003;
    }
    return static_cast<int>(total + static_cast<int64_t>(s.size()));
}
