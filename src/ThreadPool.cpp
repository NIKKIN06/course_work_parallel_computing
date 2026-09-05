#include "ThreadPool.h"

#include <algorithm>

ThreadPool::ThreadPool(size_t num_threads) : stop(false), paused(false) {
    if (num_threads == 0) {
        throw std::invalid_argument("Thread count must be positive");
    }
    try {
        for (size_t i = 0; i < num_threads; ++i) {
            workers.emplace_back(&ThreadPool::worker_routine, this);
        }
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            stop = true;
        }
        cv.notify_all();
        for (auto& worker : workers) {
            worker.join();
        }
        throw;
    }
}

ThreadPool::~ThreadPool() {
    {
        std::unique_lock<std::mutex> lock(queue_mutex);
        stop = true;
    }

    cv.notify_all();

    for (std::thread& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}

void ThreadPool::worker_routine() {
    while (true) {
        std::function<void()> task;

        {
            std::unique_lock<std::mutex> lock(queue_mutex);

            cv.wait(lock, [this]() { return stop || (!tasks.empty() && !paused); });

            if (stop && tasks.empty()) {
                return;
            }

            task = std::move(tasks.front());
            tasks.pop();
        }

        try {
            task();
        } catch (...) {
            std::lock_guard<std::mutex> lock(queue_mutex);
            if (!first_exception) {
                first_exception = std::current_exception();
            }
        }

        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            active_tasks--;

            if (active_tasks == 0) {
                cv_active_tasks_finished.notify_all();
            }
        }
    }
}

void ThreadPool::pause() {
    std::unique_lock<std::mutex> lock(queue_mutex);
    paused = true;
}

void ThreadPool::resume() {
    {
        std::unique_lock<std::mutex> lock(queue_mutex);
        paused = false;
    }

    cv.notify_all();
}

void ThreadPool::stop_immediately() {
    {
        std::unique_lock<std::mutex> lock(queue_mutex);
        stop = true;

        active_tasks -= tasks.size();

        std::queue<std::function<void()>> empty_queue;
        std::swap(tasks, empty_queue);
    }

    cv.notify_all();
    cv_active_tasks_finished.notify_all();
}

size_t ThreadPool::get_threads_count() const {
    return workers.size();
}

void ThreadPool::wait_all() {
    std::unique_lock<std::mutex> lock(queue_mutex);
    cv_active_tasks_finished.wait(lock, [this]() { return active_tasks == 0; });
    auto error = std::exchange(first_exception, nullptr);
    lock.unlock();
    if (error) {
        std::rethrow_exception(error);
    }
}
