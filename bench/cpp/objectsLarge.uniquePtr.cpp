#include <cstdint>
#include <memory>
#include <vector>

struct Blob {
    int64_t id;
    uint8_t data[5000];
};

int main()
{
    int64_t total = 0;
    for (int64_t round = 1; round <= 5; ++round) {
        std::vector<std::unique_ptr<Blob>> blobs;
        for (int64_t i = 0; i < 10000; ++i) {
            auto blob = std::make_unique<Blob>();
            blob->id = i + round;
            blobs.push_back(std::move(blob));
        }
        for (const auto& blob : blobs) {
            total += blob->id + static_cast<int64_t>(sizeof(blob->data));
        }
    }
    return static_cast<int>(total % 1000003);
}
