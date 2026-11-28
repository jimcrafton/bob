#include <cstdint>
#include <string>
#include <vector>

int main()
{
    std::vector<std::string> pieces;
    for (int i = 1; i <= 200000; ++i) {
        pieces.push_back(std::to_string(i));
    }
    std::string text;
    for (size_t i = 0; i < pieces.size(); ++i) {
        if (i != 0) {
            text += ',';
        }
        text += pieces[i];
    }
    int64_t total = 0;
    for (int pass = 1; pass <= 20; ++pass) {
        for (unsigned char b : text) {
            total += b;
        }
    }
    return static_cast<int>(total % 1000003);
}
