#pragma once

#include "falcon/platform/sampling_profiler.hpp"
#include "falcon/platform/system_info.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <queue>
#include <thread>
#include <type_traits>
#include <vector>

namespace falcon {

// A few worker threads that always run the waiting job with the smallest priority number first (for world
// streaming: priority is the distance to the player, so the nearest chunks are made first). Jobs report their
// results themselves (typically into a mutex-protected list the main thread drains); the pool has no futures.
// Destroying the pool finishes the jobs that are running and drops the ones still waiting.
//
// All the threads it will ever use are made at the start, but only the first `active` of them take jobs (setActive changes that): the rest sleep. So the world can be made by
// most of the PC while it loads, and by about half of it once it is being played. The threads run at below-normal priority, so the frame thread keeps its core either way.
class PriorityPool {
public:
    // `ahead`: its threads run before those of the other pools (the Wii, whose one core has no turns: only the priority decides).
    // `soonest`: and before those of other such pools.
    explicit PriorityPool(unsigned threads, bool ahead = false, bool soonest = false) : ahead_(ahead), soonest_(soonest), active_(std::max(1u, threads)) {
        for (unsigned i = 0; i < std::max(1u, threads); ++i) {
            nextThreadMakesChunks(ahead ? 0 : i);  // (ahead: on the core a New 3DS leaves to the game alone, before the chunks made there)
            workers_.emplace_back([this, i] { run(i); });
        }
    }
    ~PriorityPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        for (std::thread& worker : workers_) worker.join();
    }
    PriorityPool(const PriorityPool&) = delete;
    PriorityPool& operator=(const PriorityPool&) = delete;

    void submit(float priority, std::function<void()> job) { push(Task{priority, next_, std::move(job)}); }
    // A job with a result, as std::async's but on this pool's thread: a new thread each time needs its stack in one piece, which a console long at play no
    // longer had (a New 3DS after nine minutes, 28 MB free, 2026-12-25). A job dropped with the pool leaves a broken promise.
    template <class Job>
    [[nodiscard]] std::future<std::invoke_result_t<Job>> ask(Job job) {
        auto task = std::make_shared<std::packaged_task<std::invoke_result_t<Job>()>>(std::move(job));
        auto result = task->get_future();
        submit(0.0f, [task] { (*task)(); });
        return result;
    }
    // A job about the chunk (x, z): reprioritize() can give it a new priority later, `bias` plus what it says for (x, z).
    void submitAt(int x, int z, float bias, float priority, std::function<void()> job) {
        Task t{priority, 0, std::move(job)};
        t.placed = true;
        t.x = x;
        t.z = z;
        t.bias = bias;
        push(std::move(t));
    }
    // Every waiting job submitted with submitAt gets the priority bias + score(x, z) (the player moved or turned); the others keep theirs.
    template <class Score>
    void reprioritize(Score&& score) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (Task& t : queue_) {
            if (t.placed) t.priority = t.bias + score(t.x, t.z);
        }
        std::make_heap(queue_.begin(), queue_.end());
    }
    // Drops every job that has not started yet.
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }
    // Blocks until no job is waiting and none is running (after clear(): what was started has finished).
    void waitIdle() {
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, [this] { return queue_.empty() && running_ == 0; });
    }
    [[nodiscard]] std::size_t waiting() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }
    [[nodiscard]] unsigned threadCount() const { return static_cast<unsigned>(workers_.size()); }
    // How many of the threads take jobs (1 .. threadCount()). A thread that is in the middle of a job finishes it first.
    void setActive(unsigned active) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            active_ = std::clamp(active, 1u, threadCount());
        }
        wake_.notify_all();
    }
    [[nodiscard]] unsigned activeCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_;
    }

private:
    struct Task {
        float priority = 0;
        std::uint64_t order = 0;  // first come, first served among equals
        std::function<void()> job;
        bool placed = false;  // (submitAt: x, z and bias below)
        int x = 0, z = 0;
        float bias = 0;
        bool operator<(const Task& other) const {  // a heap keeps the greatest first, so invert
            return priority != other.priority ? priority > other.priority : order > other.order;
        }
    };
    void push(Task t) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            t.order = next_++;
            queue_.push_back(std::move(t));
            std::push_heap(queue_.begin(), queue_.end());
        }
        wake_.notify_one();
    }

    void run(unsigned index) {
        falcon::profiler::registerThread("worker");  // (does nothing unless FALCON_SAMPLE is set)
        if (ahead_) runAheadOfWorkers(soonest_);
        else lowerCurrentThreadPriority();
        for (;;) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this, index] { return stopping_ || (index < active_ && !queue_.empty()); });
                if (stopping_) return;
                std::pop_heap(queue_.begin(), queue_.end());
                task = std::move(queue_.back());
                queue_.pop_back();
                ++running_;
            }
            try {
                task.job();
            } catch (const std::bad_alloc&) {  // (the Wii's heap is full: the job is lost, not the game. Jobs that owe a result catch their own)
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                --running_;
            }
            idle_.notify_all();
        }
    }

    const bool ahead_, soonest_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    unsigned running_ = 0;  // jobs being run (under mutex_)
    std::vector<Task> queue_;  // a heap (std::push_heap / pop_heap)
    std::vector<std::thread> workers_;
    std::uint64_t next_ = 0;
    unsigned active_ = 1;  // (under mutex_)
    bool stopping_ = false;
};

}  // namespace falcon
