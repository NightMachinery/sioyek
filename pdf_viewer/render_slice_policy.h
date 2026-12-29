#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Keep a single RGB tile near 12 MiB before allocator and driver overhead.
constexpr int MAX_RENDER_TILE_PIXELS = 2048;
constexpr int MAX_UNTILED_AXIS_PIXELS = 8192;
constexpr double MAX_UNTILED_AREA_PIXELS = 16.0 * 1024 * 1024;
constexpr int MAX_RENDER_GRID_AXIS = 1024;

struct RenderSliceGrid {
    int columns;
    int rows;
    bool oversized;
};

inline RenderSliceGrid render_slice_grid(double width, double height, double zoom,
    double display_scale, int base_columns = 1, int base_rows = 1) {
    if (base_columns < 1 || base_rows < 1 || base_columns > MAX_RENDER_GRID_AXIS || base_rows > MAX_RENDER_GRID_AXIS)
        return {0, 0, true};
    const double scale = zoom * display_scale;
    const double pixel_width = width * scale;
    const double pixel_height = height * scale;
    if (!std::isfinite(pixel_width) || !std::isfinite(pixel_height) ||
        pixel_width <= 0 || pixel_height <= 0) return {0, 0, true};
    const bool oversized = pixel_width > MAX_UNTILED_AXIS_PIXELS || pixel_height > MAX_UNTILED_AXIS_PIXELS ||
        pixel_width * pixel_height > MAX_UNTILED_AREA_PIXELS;
    if (!oversized) return {std::max(1, base_columns), std::max(1, base_rows), false};
    // Account for outward rounding of both page edges by MuPDF.
    const double columns = std::ceil((pixel_width + 2) / MAX_RENDER_TILE_PIXELS);
    const double rows = std::ceil((pixel_height + 2) / MAX_RENDER_TILE_PIXELS);
    // Do not attempt an unbounded allocation or iteration for invalid/extreme dimensions.
    if (columns > MAX_RENDER_GRID_AXIS || rows > MAX_RENDER_GRID_AXIS) return {0, 0, true};
    return {std::max(std::max(1, base_columns), static_cast<int>(columns)),
            std::max(std::max(1, base_rows), static_cast<int>(rows)), true};
}

struct RenderSlicePosition {
    int column;
    int row;
    int columns;
    int rows;
};

inline RenderSlicePosition rotated_slice_position(int column, int row, int columns, int rows, int rotation) {
    switch (rotation % 4) {
    case 1: return {rows - 1 - row, column, rows, columns};
    case 2: return {columns - 1 - column, rows - 1 - row, columns, rows};
    case 3: return {row, columns - 1 - column, rows, columns};
    default: return {column, row, columns, rows};
    }
}

inline int render_slice_edge(int start, int end, int part, int count) {
    return static_cast<int>(static_cast<std::int64_t>(start) +
        (static_cast<std::int64_t>(end) - start) * part / count);
}
