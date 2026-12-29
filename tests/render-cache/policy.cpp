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
    // Old tiles go before older ordinary pages when count or bytes are tight.
    const std::vector<RenderCacheEntry> mixed = {
        {1000, 40, false, false}, {2000, 40, false, false},
        {8000, 40, false, true}, {9500, 40, false, true}
    };
    assert((select_render_cache_evictions(mixed, 10000, 1000, 3, 1000, false)
        == std::vector<std::size_t>{2}));
    assert((select_render_cache_evictions(mixed, 10000, 1000, 10, 120, false)
        == std::vector<std::size_t>{2}));
    // Protected tiles do not cause ordinary pages within the goal to be evicted.
    assert(select_render_cache_evictions(mixed, 10000, 1000, 2, 1000, false)
        == std::vector<std::size_t>{2});
    // The byte budget can still evict an ordinary page when tiles are protected.
    assert((select_render_cache_evictions(mixed, 10000, 1000, 10, 80, false)
        == std::vector<std::size_t>{2, 0}));
    // Large stale full-page zooms go before older ordinary full-page renders.
    constexpr std::uint64_t mib = 1024ULL * 1024;
    const std::vector<RenderCacheEntry> large = {
        {1000, 30 * mib, false, false}, {2000, 80 * mib, false, false}
    };
    assert((select_render_cache_evictions(large, 10000, 1000, 10, 50 * mib, false)
        == std::vector<std::size_t>{1}));
    // Pending or recent tiles are never victims of ordinary eviction.
    const std::vector<RenderCacheEntry> protected_tiles = {
        {1000, 10, false, false}, {9000, 10, false, false},
        {9500, 10, false, true}, {100, 0, true, true}
    };
    assert(select_render_cache_evictions(protected_tiles, 10000, 1000, 2, 1000, false).empty());

}
