#include <condition_variable>
#include <cstdint>
#include <deque>
#include <future>
#include <mutex>
#include <thread>

class Executor {
public:
    Executor() : thread_([this] { run(); }) {}

    ~Executor()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            isDone_ = true;
        }
        wake_.notify_one();
        thread_.join();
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
    bool isDone_ = false;
    std::thread thread_;
};

int main()
{
    Executor store;
    int64_t seed = 1;
    for (int i = 1; i <= 100000; ++i) {
        seed = store.start([seed] { return (seed * 16807) % 2147483647; }).get();
    }
    return static_cast<int>(seed % 1000003);
}
