# Render cache

`render_cache_size_mb` sets a soft estimated limit in MiB for rendered page
pixmaps and textures. The default is 256. The renderer also respects the
`num_cached_pages` target. Recently accessed slices and in-flight renders may
exceed the byte limit, so it is not a limit on the process's total memory.
Texture sizes are estimates and other caches and temporary allocations are not
included. A lower setting can require more rerendering when navigating or
zooming.

When every reader window has stayed hidden or minimized for ten seconds, the
renderer clears completed page renders and empties the MuPDF resource store.
On macOS, memory pressure also triggers a store trim and evicts old renders.
Texture deletion requires a shared OpenGL context; if none can be made current,
it is deferred until a context becomes available.

At high zoom or display scale, pages whose raster would exceed 16 Mi pixels in
area or 8192 pixels on either axis use tiles of approximately 2048 pixels per
side.
Only tiles near the visible area are requested. Oversized pages are excluded
from adjacent-page, link-target, and presentation preloads. This limits large
raster allocations but may briefly show blank tiles when moving or zooming,
because a tile grid at one zoom cannot always reuse a different grid.
