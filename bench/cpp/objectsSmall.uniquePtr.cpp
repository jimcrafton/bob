#include <cstdint>
#include <memory>
#include <vector>

struct Node {
    int64_t value;
};

int main()
{
    int64_t total = 0;
    for (int64_t round = 1; round <= 5; ++round) {
        std::vector<std::unique_ptr<Node>> nodes;
        for (int64_t i = 0; i < 1000000; ++i) {
            nodes.push_back(std::make_unique<Node>(Node{i + round}));
        }
        for (const auto& node : nodes) {
            total += node->value;
        }
    }
    return static_cast<int>(total % 1000003);
}
