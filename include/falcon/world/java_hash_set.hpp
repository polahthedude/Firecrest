#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace falcon {

// The order a java.util.HashSet<BlockPos> gives its positions back in, for positions added one after the other: what the game's vegetation patches and tree
// decorators go through. The buckets come in turn, and each one's positions in the order they were added, until a bucket gets its ninth: from then on it is
// a red-black tree whose list has the root first and a new position right after its parent (HashMap.TreeNode). BlockPos.hashCode puts x + z in the low
// bits, so the flat patches of the lush caves and the pale garden have such buckets often.
class JavaHashSet {
public:
    void add(const std::array<int, 3>& position);
    [[nodiscard]] std::vector<std::array<int, 3>> order() const;

private:
    struct Node {
        std::array<int, 3> at{};
        std::uint32_t hash = 0;
        int next = -1, prev = -1, parent = -1, left = -1, right = -1;
        bool red = false;
    };
    struct Bucket {
        int first = -1;
        bool tree = false;
    };
    void resize();
    void makeTree(Bucket& bucket);
    void insertInTree(Bucket& bucket, int& root, int added, bool link);
    void balance(int& root, int x);
    void rotate(int& root, int p, bool left);
    void rootFirst(Bucket& bucket, int root);

    std::vector<Node> nodes_;
    std::vector<Bucket> table_ = std::vector<Bucket>(16);
};

}  // namespace falcon
