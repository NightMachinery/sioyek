#include "../../pdf_viewer/render_cache_policy.h"
#include <cassert>

int main() {
    const std::vector<RenderCacheEntry> entries = {
        {1000, 60, false}, {2000, 50, false}, {9500, 80, false}, {500, 0, true}
    };
    // Byte pressure evicts oldest eligible entries even below the count target.
    assert((select_render_cache_evictions(entries, 10000, 1000, 10, 100, false)
        == std::vector<std::size_t>{1, 0}));
    // Count pressure keeps recent entries and in-flight work, even over target.
    assert((select_render_cache_evictions(entries, 10000, 1000, 1, 1000, false)
        == std::vector<std::size_t>{1, 0}));
    // Force-clearing includes pending renders, newest first for safe erasure.
    assert((select_render_cache_evictions(entries, 10000, 1000, 10, 1000, true)
        == std::vector<std::size_t>{3, 2, 1, 0}));
    // A zero page target is safe and the grace period still applies.
    assert((select_render_cache_evictions(entries, 10000, 1000, 0, 1000, false)
        == std::vector<std::size_t>{1, 0}));
}
