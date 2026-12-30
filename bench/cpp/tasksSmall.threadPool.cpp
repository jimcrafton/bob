#include <condition_variable>
#include <cstdint>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

class ThreadPool {
public:
    explicit ThreadPool(int count)
    {
        for (int i = 0; i < count; ++i) {
            threads_.emplace_back([this] { run(); });
        }
    }

    ~ThreadPool()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            isDone_ = true;
        }
        wake_.notify_all();
        for (std::thread& thread : threads_) {
            thread.join();
        }
    }

    template <typename Work>
    std::future<int64_t> start(Work work)
    {
        std::packaged_task<int64_t()> task(std::move(work));
        std::future<int64_t> result = task.get_future();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        wake_.notify_one();
        return result;
    }

private:
    void run()
    {
        while (true) {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return isDone_ || !tasks_.empty(); });
            if (tasks_.empty()) {
                return;
            }
            std::packaged_task<int64_t()> task = std::move(tasks_.front());
            tasks_.pop_front();
            lock.unlock();
            task();
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::packaged_task<int64_t()>> tasks_;
    std::vector<std::thread> threads_;
    bool isDone_ = false;
};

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
    ThreadPool pool(8);
    std::vector<std::future<int64_t>> tasks;
    for (int64_t i = 1; i <= 100000; ++i) {
        tasks.push_back(pool.start([i] { return work(i); }));
    }
    int64_t total = 0;
    for (std::future<int64_t>& task : tasks) {
        total += task.get();
    }
    return static_cast<int>(total % 1000003);
}
