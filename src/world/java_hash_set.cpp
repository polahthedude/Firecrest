#include "falcon/world/java_hash_set.hpp"

namespace falcon {

// HashMap.putVal
void JavaHashSet::add(const std::array<int, 3>& position) {
    const auto u = [](int v) { return static_cast<std::uint32_t>(v); };
    const std::uint32_t code = (u(position[1]) + u(position[2]) * 31u) * 31u + u(position[0]);  // (Vec3i.hashCode)
    const std::uint32_t hash = code ^ (code >> 16);
    Bucket* bucket = &table_[hash & (table_.size() - 1)];
    int last = -1, count = 0;
    for (int i = bucket->first; i >= 0; i = nodes_[static_cast<std::size_t>(i)].next) {
        if (nodes_[static_cast<std::size_t>(i)].at == position) return;
        last = i;
        ++count;
    }
    const int added = static_cast<int>(nodes_.size());
    nodes_.push_back({position, hash});
    if (bucket->tree) {
        int root = bucket->first;
        insertInTree(*bucket, root, added, true);
        rootFirst(*bucket, root);
    } else if (last < 0) {
        bucket->first = added;
    } else {
        nodes_[static_cast<std::size_t>(last)].next = added;
        if (count >= 8) {  // treeifyBin: in a small table it grows instead
            if (table_.size() < 64) resize();
            else makeTree(*bucket);
        }
    }
    if (nodes_.size() > table_.size() / 4 * 3) resize();
}

std::vector<std::array<int, 3>> JavaHashSet::order() const {
    std::vector<std::array<int, 3>> out;
    out.reserve(nodes_.size());
    for (const Bucket& b : table_) {
        for (int i = b.first; i >= 0; i = nodes_[static_cast<std::size_t>(i)].next) out.push_back(nodes_[static_cast<std::size_t>(i)].at);
    }
    return out;
}

// HashMap.resize and TreeNode.split: each bucket falls in two, in its order; what is left of a tree is one still when it has more than six
void JavaHashSet::resize() {
    std::vector<Bucket> old(table_.size() * 2);
    old.swap(table_);
    for (std::size_t b = 0; b < old.size(); ++b) {
        int tail[2] = {-1, -1}, count[2] = {0, 0};
        Bucket* half[2] = {&table_[b], &table_[b + old.size()]};
        for (int i = old[b].first, next; i >= 0; i = next) {
            Node& n = nodes_[static_cast<std::size_t>(i)];
            next = n.next;
            const int h = (n.hash & old.size()) != 0 ? 1 : 0;
            n.next = -1;
            n.prev = tail[h];
            (tail[h] < 0 ? half[h]->first : nodes_[static_cast<std::size_t>(tail[h])].next) = i;
            tail[h] = i;
            ++count[h];
        }
        if (!old[b].tree) continue;
        for (int h = 0; h < 2; ++h) {
            if (count[h] <= 6) continue;
            if (count[1 - h] > 0) makeTree(*half[h]);
            else half[h]->tree = true;  // (all of it went one way: the tree is as it was)
        }
    }
}

// TreeNode.treeify
void JavaHashSet::makeTree(Bucket& bucket) {
    int root = -1, before = -1;
    for (int i = bucket.first; i >= 0; i = nodes_[static_cast<std::size_t>(i)].next) {
        Node& n = nodes_[static_cast<std::size_t>(i)];
        n.prev = before;
        n.left = n.right = n.parent = -1;
        before = i;
        if (root < 0) {
            n.red = false;
            root = i;
        } else {
            insertInTree(bucket, root, i, false);
        }
    }
    bucket.tree = true;
    rootFirst(bucket, root);
}

// The place in the tree by the hash (equal ones do not happen: two positions with one hash are 31 blocks apart); `link` puts it after its parent in the
// list too (putTreeVal).
void JavaHashSet::insertInTree(Bucket&, int& root, int added, bool link) {
    Node& x = nodes_[static_cast<std::size_t>(added)];
    int parent = -1;
    bool left = false;
    for (int p = root; p >= 0;) {
        const Node& n = nodes_[static_cast<std::size_t>(p)];
        parent = p;
        left = static_cast<std::int32_t>(x.hash) <= static_cast<std::int32_t>(n.hash);
        p = left ? n.left : n.right;
    }
    Node& up = nodes_[static_cast<std::size_t>(parent)];
    x.parent = parent;
    (left ? up.left : up.right) = added;
    if (link) {
        x.next = up.next;
        x.prev = parent;
        if (up.next >= 0) nodes_[static_cast<std::size_t>(up.next)].prev = added;
        up.next = added;
    }
    balance(root, added);
}

void JavaHashSet::rotate(int& root, int p, bool left) {
    Node& n = nodes_[static_cast<std::size_t>(p)];
    const int r = left ? n.right : n.left;
    Node& up = nodes_[static_cast<std::size_t>(r)];
    const int inner = left ? up.left : up.right;
    (left ? n.right : n.left) = inner;
    if (inner >= 0) nodes_[static_cast<std::size_t>(inner)].parent = p;
    up.parent = n.parent;
    if (n.parent < 0) {
        root = r;
        up.red = false;
    } else {
        Node& over = nodes_[static_cast<std::size_t>(n.parent)];
        (over.left == p ? over.left : over.right) = r;
    }
    (left ? up.left : up.right) = p;
    n.parent = r;
}

// TreeNode.balanceInsertion
void JavaHashSet::balance(int& root, int x) {
    const auto at = [this](int i) -> Node& { return nodes_[static_cast<std::size_t>(i)]; };
    at(x).red = true;
    for (;;) {
        const int parent = at(x).parent;
        if (parent < 0) {
            at(x).red = false;
            root = x;
            return;
        }
        const int over = at(parent).parent;
        if (!at(parent).red || over < 0) return;
        const bool left = at(over).left == parent;
        const int uncle = left ? at(over).right : at(over).left;
        if (uncle >= 0 && at(uncle).red) {
            at(uncle).red = at(parent).red = false;
            at(over).red = true;
            x = over;
            continue;
        }
        if (x == (left ? at(parent).right : at(parent).left)) {
            x = parent;
            rotate(root, x, left);
        }
        const int up = at(x).parent;
        if (up < 0) continue;
        at(up).red = false;
        if (at(up).parent >= 0) {
            const int top = at(up).parent;
            at(top).red = true;
            rotate(root, top, !left);
        }
    }
}

// TreeNode.moveRootToFront
void JavaHashSet::rootFirst(Bucket& bucket, int root) {
    if (root < 0 || bucket.first == root) return;
    Node& r = nodes_[static_cast<std::size_t>(root)];
    if (r.next >= 0) nodes_[static_cast<std::size_t>(r.next)].prev = r.prev;
    if (r.prev >= 0) nodes_[static_cast<std::size_t>(r.prev)].next = r.next;
    nodes_[static_cast<std::size_t>(bucket.first)].prev = root;
    r.next = bucket.first;
    r.prev = -1;
    bucket.first = root;
}

}  // namespace falcon
