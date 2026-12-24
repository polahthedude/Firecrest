#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <vector>

namespace falcon {

// The free stretches of a buffer that is given out in pieces: `give` puts one back (joined with the ones it touches), `take` finds the
// smallest that holds what is asked for. Kept in order of place. A few hundred at most, so a sorted list does.
class FreeSpans {
public:
    void give(std::uint32_t at, std::uint32_t size) {
        if (size == 0) return;
        total_ += size;
        auto next = std::lower_bound(spans_.begin(), spans_.end(), at, [](const Span& s, std::uint32_t a) { return s.at < a; });
        if (next != spans_.begin()) {
            if (auto before = std::prev(next); before->at + before->size == at) {
                before->size += size;
                if (next != spans_.end() && before->at + before->size == next->at) {
                    before->size += next->size;
                    spans_.erase(next);
                }
                return;
            }
        }
        if (next != spans_.end() && at + size == next->at) {
            next->at = at;
            next->size += size;
            return;
        }
        spans_.insert(next, Span{at, size});
    }
    [[nodiscard]] std::optional<std::uint32_t> take(std::uint32_t size) {
        auto best = spans_.end();
        for (auto it = spans_.begin(); it != spans_.end(); ++it) {
            if (it->size >= size && (best == spans_.end() || it->size < best->size)) best = it;
        }
        if (best == spans_.end()) return std::nullopt;
        const std::uint32_t at = best->at;
        best->at += size;
        best->size -= size;
        if (best->size == 0) spans_.erase(best);
        total_ -= size;
        return at;
    }
    // The span that ends at `end`, taken off (the used part of the buffer gets that much shorter); 0 without one.
    [[nodiscard]] std::uint32_t takeLast(std::uint32_t end) {
        if (spans_.empty() || spans_.back().at + spans_.back().size != end) return 0;
        const std::uint32_t size = spans_.back().size;
        spans_.pop_back();
        total_ -= size;
        return size;
    }
    // The first free span moves up past the `size` used after it (what stood there was moved down into it): it then joins the next one.
    void slideFirst(std::uint32_t size) {
        const Span first = spans_.front();
        spans_.erase(spans_.begin());
        total_ -= first.size;
        give(first.at + size, first.size);
    }
    [[nodiscard]] std::uint32_t firstAt() const { return spans_.front().at; }
    [[nodiscard]] std::uint32_t firstSize() const { return spans_.front().size; }
    void clear() {
        spans_.clear();
        total_ = 0;
    }
    [[nodiscard]] std::uint32_t total() const { return total_; }
    [[nodiscard]] std::size_t count() const { return spans_.size(); }

private:
    struct Span {
        std::uint32_t at, size;
    };
    std::vector<Span> spans_;
    std::uint32_t total_ = 0;
};

// A buffer's used pieces, in order, and the end of the buffer: the run of them that costs the least to move so that the holes among them (the one
// before the first and the one behind the last too) are one hole of `want`. Pieces [first, last) move down to `to`. None: not that much free in all,
// or more than `most` would have to move.
struct UsedPiece {
    std::uint32_t at, size;
};
struct HoleRun {
    std::size_t first = 0, last = 0;
    std::uint32_t to = 0, moved = 0;
};
[[nodiscard]] inline std::optional<HoleRun> cheapestHole(const std::vector<UsedPiece>& used, std::uint32_t end, std::uint32_t want, std::uint32_t most) {
    std::optional<HoleRun> best;
    std::uint32_t moved = 0;
    std::size_t last = 0;
    for (std::size_t first = 0; first <= used.size(); ++first) {
        const std::uint32_t to = first == 0 ? 0 : used[first - 1].at + used[first - 1].size;
        if (last < first) last = first, moved = 0;
        const auto open = [&] { return (last == used.size() ? end : used[last].at) - to - moved; };
        while (open() < want && last < used.size()) moved += used[last++].size;
        if (open() < want) break;  // (starting later leaves out more holes)
        if (moved <= most && (!best || moved < best->moved)) best = HoleRun{first, last, to, moved};
        if (first < used.size() && last > first) moved -= used[first].size;
    }
    return best;
}

// Whether a page of `capacity` can be given up with `spare` still free after its pieces have moved: `free` is what the buffer and all its pages have
// free now, this one included. (Its pieces take capacity - its own free part from the others' free - that part: the part cancels out.)
[[nodiscard]] constexpr bool pageToSpare(std::size_t free, std::size_t capacity, std::size_t spare) { return free >= capacity + spare; }

}  // namespace falcon
