#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

struct RenderCacheEntry {
    std::int64_t last_access_time;
    std::uint64_t bytes;
    bool pending;
    bool is_tile = false;
};

// Return indices in descending order so that callers can erase them safely.
inline std::vector<std::size_t> select_render_cache_evictions(
    const std::vector<RenderCacheEntry>& entries, std::int64_t now,
    std::int64_t grace_ms, std::size_t page_limit, std::uint64_t byte_limit,
    bool force_all) {
    std::uint64_t bytes = 0;
    std::size_t non_tiles = 0;
    std::vector<std::size_t> candidates;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        bytes += entries[i].bytes;
        if (!entries[i].is_tile) ++non_tiles;
        if (force_all || (!entries[i].pending && now - entries[i].last_access_time > grace_ms)) {
            candidates.push_back(i);
        }
    }
    // Stale tiles usually belong to earlier zoom levels. Large full-page
    // rasters are also costly to keep; preserve ordinary pages when possible.
    constexpr std::uint64_t large_page_bytes = 64ULL * 1024 * 1024;
    auto priority = [&](std::size_t i) {
        return entries[i].is_tile ? 0 : (entries[i].bytes > large_page_bytes ? 1 : 2);
    };
    std::sort(candidates.begin(), candidates.end(), [&](std::size_t a, std::size_t b) {
        if (priority(a) != priority(b)) return priority(a) < priority(b);
        return entries[a].last_access_time < entries[b].last_access_time;
    });
    std::size_t remaining = entries.size();
    std::vector<std::size_t> result;
    for (std::size_t index : candidates) {
        if (!force_all && bytes <= byte_limit &&
            (remaining <= page_limit || (!entries[index].is_tile && non_tiles <= page_limit))) break;
        bytes -= entries[index].bytes;
        --remaining;
        if (!entries[index].is_tile) --non_tiles;
        result.push_back(index);
    }
    std::sort(result.begin(), result.end(), std::greater<std::size_t>());
    return result;
}
