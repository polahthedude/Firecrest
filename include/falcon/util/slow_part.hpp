#pragma once

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "falcon/util/thread_local.hpp"
#include "falcon/util/log.hpp"

namespace falcon {

// FALCON_SLOW_PARTS=<ms>: the log names each marked step of the main thread that took longer (what a console's frame stood still for, where
// no profiler reaches). `SlowPart part("mobs");` for a block.
class SlowPart {
public:
    explicit SlowPart(const char* name) : name_(limit() > 0 ? name : nullptr) {
        if (name_ != nullptr) from_ = std::chrono::steady_clock::now();
    }
    ~SlowPart() {
        if (name_ == nullptr) return;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from_).count();
        add(name_, ms);
        if (ms >= limit()) log::line("[slow] %s %.0f ms\n", name_, ms);
    }
    SlowPart(const SlowPart&) = delete;
    SlowPart& operator=(const SlowPart&) = delete;

    static int limit() {
        static const int ms = std::getenv("FALCON_SLOW_PARTS") != nullptr ? std::atoi(std::getenv("FALCON_SLOW_PARTS")) : 0;
        return ms;
    }

    // This thread's parts since the last call, the dearest thirty, each with what is inside it: " tickMobs 4.1 tickHud 0.6", in ms divided by `by`.
    static std::string takeTotals(int by) {
        auto parts = std::exchange(totals(), {});
        std::sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string out;
        char one[64];
        for (std::size_t i = 0; i < parts.size() && i < 30; ++i) std::snprintf(one, sizeof one, " %s %.2f", parts[i].first, parts[i].second / by), out += one;
        return out;
    }

private:
    friend class SlowSteps;
    static std::vector<std::pair<const char*, double>>& totals() {
        FALCON_THREAD_LOCAL(all, std::vector<std::pair<const char*, double>>);
        return all;
    }
    static void add(const char* name, double ms) {
        for (auto& [n, sum] : totals())
            if (n == name) { sum += ms; return; }
        totals().emplace_back(name, ms);
    }
    const char* name_;
    std::chrono::steady_clock::time_point from_{};
};

// The same for steps one after the other: `steps.done("models");` after each.
class SlowSteps {
public:
    void done(const char* name) {
        const auto now = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - from_).count();
        from_ = now;
        if (SlowPart::limit() > 0) SlowPart::add(name, ms);
        if (SlowPart::limit() > 0 && ms >= SlowPart::limit()) log::line("[slow] %s %.0f ms\n", name, ms);
    }

private:
    std::chrono::steady_clock::time_point from_ = std::chrono::steady_clock::now();
};

}  // namespace falcon
