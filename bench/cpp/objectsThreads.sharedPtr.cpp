#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

struct Node {
    int64_t value;
};

int64_t work(int64_t seed)
{
    int64_t total = 0;
    for (int64_t round = 1; round <= 4; ++round) {
        std::vector<std::shared_ptr<Node>> nodes;
        for (int64_t i = 0; i < 250000; ++i) {
            nodes.push_back(std::make_shared<Node>(Node{i + seed + round}));
        }
        for (const auto& node : nodes) {
            total += node->value;
        }
    }
    return total;
}

int main()
{
    int64_t results[8] = {};
    std::vector<std::thread> threads;
    for (int64_t t = 0; t < 8; ++t) {
        threads.emplace_back([&results, t] { results[t] = work(t + 1); });
    }
    int64_t total = 0;
    for (int64_t t = 0; t < 8; ++t) {
        threads[t].join();
        total += results[t];
    }
    return static_cast<int>(total % 1000003);
}
