#pragma once
#include <stddef.h>
#include <cstdint>
#include <map>
#include <numeric>
#include <vector>

namespace yoneda {
// On the frame multigraph over F2, use two incidence reductions: all
// witnesses, and just shared alternative fillers (strong evidence).
class FrameSheaf {
    struct Forest {
        std::vector<size_t> parent;
        size_t rank = 0;
        explicit Forest(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0); }
        size_t root(size_t i) {
            while (i != parent[i])
                i = parent[i] = parent[parent[i]];
            return i;
        }
        void add(size_t i, size_t j) {
            i = root(i);
            j = root(j);
            if (i != j) {
                parent[i] = j;
                ++rank;
            }
        }
    } all, strong;
    size_t edges = 0;

  public:
    explicit FrameSheaf(size_t n) : all(n), strong(n) {}
    void link(size_t i, size_t j, bool alternative) {
        if (i == j)
            return;
        ++edges;
        all.add(i, j);
        if (alternative)
            strong.add(i, j);
    }
    struct Partition {
        size_t h0, h1, relative_h1, obstruction;
        std::map<size_t, std::vector<uint32_t>> parts;
    };
    Partition partition(const std::vector<uint32_t> &ids) {
        Partition result{ids.size() - all.rank, edges - all.rank, edges - all.rank, 0, {}};
        auto supported = [&](size_t count) { return count >= 2 && 100 * count >= 12 * ids.size(); };
        std::map<size_t, size_t> sizes, anchors;
        for (size_t i = 0; i < ids.size(); ++i)
            ++sizes[strong.root(i)];
        // Pin one frame per supported strong block. Removing the pinned
        // columns from delta drops its rank by k-1 in a component with
        // k>0 pins. These new H1 classes obstruct extending pin labels.
        for (auto [block, count] : sizes)
            if (supported(count))
                ++anchors[all.root(block)];
        for (auto &[component, k] : anchors) {
            --k; // now the dimension of the obstruction space in this component
            result.relative_h1 += k;
        }
        result.obstruction = result.relative_h1 - result.h1;
        for (size_t i = 0; i < ids.size(); ++i) {
            auto component = all.root(i);
            auto part = anchors[component] ? strong.root(i) : component;
            result.parts[part].push_back(ids[i]);
        }
        for (auto it = result.parts.begin(); it != result.parts.end();)
            if (!supported(it->second.size()))
                it = result.parts.erase(it);
            else
                ++it;
        return result;
    }
};
} // namespace yoneda
