#include <cstdint>
#include <future>
#include <vector>

static int64_t work(int64_t seed)
{
    int64_t value = seed;
    for (int i = 1; i <= 100; ++i) {
        value = (value * 16807) % 2147483647;
    }
    return value % 1000;
}

int main()
{
    std::vector<std::future<int64_t>> tasks;
    for (int64_t i = 1; i <= 100000; ++i) {
        tasks.push_back(std::async(std::launch::async, work, i));
    }
    int64_t total = 0;
    for (std::future<int64_t>& task : tasks) {
        total += task.get();
    }
    return static_cast<int>(total % 1000003);
}
