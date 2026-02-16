#pragma once

#include <queue>
#include <vector>
#include <mutex>
#include <condition_variable>

// Thread-safe work queue for producer-consumer patterns where workers
// both produce and consume (e.g., directory traversal pushing subdirs).
// Tracks active workers: when queue is empty AND active == 0, all work is done.
template <typename T>
class WorkQueue {
public:
    void push(T item) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            q_.push(std::move(item));
        }
        cv_.notify_one();
    }

    void push_bulk(std::vector<T>& items) {
        if (items.empty()) return;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            for (auto& item : items)
                q_.push(std::move(item));
        }
        cv_.notify_all();
    }

    // Pop an item, incrementing active count. Returns false when all work is done.
    bool pop(T& item) {
        std::unique_lock<std::mutex> lk(mtx_);
        for (;;) {
            if (!q_.empty()) {
                item = std::move(q_.front());
                q_.pop();
                ++active_;
                return true;
            }
            if (active_ == 0 || shutdown_) {
                cv_.notify_all();
                return false;
            }
            cv_.wait(lk);
        }
    }

    // Signal that the caller finished processing its popped item.
    // Must be called once per successful pop().
    void task_done() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            --active_;
        }
        cv_.notify_all();
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            shutdown_ = true;
        }
        cv_.notify_all();
    }

private:
    std::queue<T> q_;
    std::mutex mtx_;
    std::condition_variable cv_;
    int active_ = 0;
    bool shutdown_ = false;
};
