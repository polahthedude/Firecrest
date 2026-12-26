#pragma once

#include "falcon/util/priority_pool.hpp"

#include <atomic>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace falcon {

// Things read off the card the first time one is wanted (a mob's model, a picture), without the frame waiting: a console's took 0.1 to 0.3 s for
// each (a New 3DS, 2026-12-25). Used by one thread; `make` runs on the pool's.
template <class T>
class FirstUse {
public:
    // What `make` made, once; nothing while it is being made (ask again the next frame) or when there was no memory for it (it is begun again).
    // Without a pool it is made here and now.
    template <class Make>
    [[nodiscard]] std::optional<T> take(PriorityPool* pool, const std::string& key, Make make) {
        if (pool == nullptr) return std::optional<T>(make());
        const auto it = jobs_.find(key);
        if (it == jobs_.end()) {
            auto job = std::make_shared<Job>();
            jobs_.emplace(key, job);
            pool->submit(0.0f, [job, make = std::move(make)]() mutable {
                try {
                    job->made.emplace(make());
                } catch (const std::exception&) {
                }
                job->done.store(true, std::memory_order_release);
            });
            return std::nullopt;
        }
        if (!it->second->done.load(std::memory_order_acquire)) return std::nullopt;
        std::optional<T> made = std::move(it->second->made);
        jobs_.erase(it);
        return made;
    }
    [[nodiscard]] bool pending(const std::string& key) const { return jobs_.count(key) != 0; }
    void clear() { jobs_.clear(); }  // (what is being made is dropped when done)

private:
    struct Job {
        std::atomic<bool> done{false};
        std::optional<T> made;
    };
    std::unordered_map<std::string, std::shared_ptr<Job>> jobs_;
};

}  // namespace falcon
