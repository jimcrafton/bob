#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

template <typename T>
static void quicksort(std::vector<T>& items, int64_t low, int64_t high)
{
    while (high - low > 16) {
        int64_t middle = low + (high - low) / 2;
        if (items[middle] < items[low]) {
            std::swap(items[middle], items[low]);
        }
        if (items[high] < items[low]) {
            std::swap(items[high], items[low]);
        }
        if (items[high] < items[middle]) {
            std::swap(items[high], items[middle]);
        }
        T pivot = items[middle];
        int64_t i = low;
        int64_t j = high;
        while (i <= j) {
            while (items[i] < pivot) {
                ++i;
            }
            while (pivot < items[j]) {
                --j;
            }
            if (i <= j) {
                std::swap(items[i], items[j]);
                ++i;
                --j;
            }
        }
        if (j - low < high - i) {
            quicksort(items, low, j);
            low = i;
        }
        else {
            quicksort(items, i, high);
            high = j;
        }
    }
    for (int64_t next = low + 1; next <= high; ++next) {
        T value = std::move(items[next]);
        int64_t hole = next;
        while (hole > low && value < items[hole - 1]) {
            items[hole] = std::move(items[hole - 1]);
            --hole;
        }
        items[hole] = std::move(value);
    }
}

int main()
{
    std::vector<std::string> items;
    int64_t seed = 1;
    for (int i = 1; i <= 200000; ++i) {
        seed = (seed * 16807) % 2147483647;
        items.push_back("customer-" + std::to_string(seed) + (seed % 2 == 0 ? "-ab" : ""));
    }
    quicksort(items, 0, static_cast<int64_t>(items.size()) - 1);
    int64_t total = 0;
    for (size_t i = 1; i < items.size(); ++i) {
        if (items[i] < items[i - 1]) {
            return 1;
        }
        total = (total * 31 + static_cast<unsigned char>(items[i][9])) % 1000003;
    }
    return static_cast<int>(total);
}
