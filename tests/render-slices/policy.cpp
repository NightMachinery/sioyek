#include "../../pdf_viewer/render_slice_policy.h"
#include <cassert>
#include <limits>

int main() {
    auto fit = render_slice_grid(612, 792, 1, 2);
    assert(!fit.oversized && fit.columns == 1 && fit.rows == 1);
    auto retina_fit = render_slice_grid(1200, 1700, 1, 2);
    assert(!retina_fit.oversized && retina_fit.columns == 1 && retina_fit.rows == 1);
    auto four_k = render_slice_grid(3840, 2160, 1, 1);
    assert(!four_k.oversized);
    auto wide = render_slice_grid(9000, 500, 1, 1);
    assert(wide.oversized && wide.columns == 5 && wide.rows == 1);
    auto existing = render_slice_grid(612, 792, 1, 2, 1, 5);
    assert(!existing.oversized && existing.rows == 5);
    auto large = render_slice_grid(612, 792, 10, 2);
    assert(large.oversized && large.columns == 6 && large.rows == 8);
    assert(render_slice_edge(0, 12240, 6, 6) == 12240);
    for (int i = 0; i < large.rows; ++i)
        assert(render_slice_edge(-1, 15841, i + 1, large.rows) - render_slice_edge(-1, 15841, i, large.rows) <= MAX_RENDER_TILE_PIXELS);
    auto r0 = rotated_slice_position(1, 2, 4, 3, 0);
    auto r1 = rotated_slice_position(1, 2, 4, 3, 1);
    auto r2 = rotated_slice_position(1, 2, 4, 3, 2);
    auto r3 = rotated_slice_position(1, 2, 4, 3, 3);
    assert(r0.column == 1 && r0.row == 2 && r0.columns == 4 && r0.rows == 3);
    assert(r1.column == 0 && r1.row == 1 && r1.columns == 3 && r1.rows == 4);
    assert(r2.column == 2 && r2.row == 0 && r2.columns == 4 && r2.rows == 3);
    assert(r3.column == 2 && r3.row == 2 && r3.columns == 3 && r3.rows == 4);
    auto extreme = render_slice_grid(1e12, 100, 1, 1);
    assert(extreme.oversized && extreme.columns == 0 && extreme.rows == 0);
    auto invalid = render_slice_grid(100, 100, std::numeric_limits<double>::infinity(), 1);
    assert(invalid.oversized && invalid.columns == 0);
}
