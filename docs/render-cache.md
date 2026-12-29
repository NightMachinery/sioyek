# Render cache

`render_cache_size_mb` sets a soft estimated limit in MiB for rendered page
pixmaps and textures. The default is 768. The renderer also respects the
`num_cached_pages` target. Recently accessed slices and in-flight renders may
exceed the byte limit, so it is not a limit on the process's total memory.
Texture sizes are estimates and other caches and temporary allocations are not
included. A lower setting can require more rerendering when navigating or
zooming. When entries are old enough to evict, tiles are removed first,
then full-page rasters larger than 64 MiB, then other pages. The page-count
target does not evict ordinary pages solely because recent tiles are protected. The byte budget can still require those pages to be evicted.

When every reader window has stayed hidden or minimized for ten seconds, the
renderer clears completed page renders and empties the MuPDF resource store.
On macOS, memory pressure also triggers a store trim and evicts old renders.
In either case, workers release their document handles after current work
finishes. On macOS a background task then asks the allocator to return unused
pages. This does not close tabs or discard their search indexes.
Texture deletion requires a shared OpenGL context; if none can be made current,
it is deferred until a context becomes available.

At high zoom or display scale, pages whose raster would exceed 16,777,216 pixels in
area or 8192 pixels on either axis use tiles of approximately 2048 pixels per
side. Only tiles near the visible area are requested. Oversized pages are excluded
from adjacent-page, link-target, and presentation preloads. This limits large
raster allocations but may briefly show blank tiles when moving or zooming,
because a tile grid at one zoom cannot always reuse a different grid. When a
previously displayed grid is still cached, its textures are drawn underneath
missing tiles until sharper renders arrive. Missing or evicted parts of the
previous grid cannot provide this fallback.

When a tab is explicitly removed, the renderer removes queued work and cached
responses for that document, waits for in-flight renders, and cancels an active
search of the same document between pages. It waits for that search to finish
using its caller's state before closing the windows. A search of another
file continues without waiting for its full scan. GPU textures are released
later when a shared OpenGL context is current.

## macOS measurements, December 2026

Compared the merged baseline `be363fe3` with `443f7f23` on the same Apple
Silicon Mac. Each run used a fresh home and instance, a 1200 by 800 point
Cocoa view at 2x, and the same 185-page LittleCMS API PDF from MuPDF.
Temporary tracing recorded command receipt and the first subsequent main
paint with textures for all requested slices. No tracing ships in the app.

Run ten `next_page` commands, ten `screen_down`, four `zoom_in`, then four
`zoom_out`. Wait for a textured paint after each command, allow five seconds
after navigation and zoom groups, return to the beginning and repeat.
For the stress run use ten zoom steps each way. That reaches the zoom cap,
so the second pass starts at a different scale in both stress runs.

- After the first navigation group, macOS `footprint` reported 895 MB before
  and 898 MB after. After zooming it reported 2,345 and 1,628 MB. At 30
  seconds idle after the second pass it reported 1,642 and 1,402 MB.
  Hiding the optimized window for 20 seconds reduced that to 506 MB.
- At idle in the stress run, footprint fell from 6,810 to 1,686 MB. The
  largest changes were Malloc Large (5,465 to 795 MB) and IOAccelerator
  (945 to 494 MB). Live allocations reported by `heap` fell from 3.60 GB to
  60 MB. Allocator regions and graphics memory can remain resident after
  objects are freed. The restricted `leaks` scan cannot rule out leaks.
- Median first-pass page time was 213 ms before and 204 ms after.
  Repeat page times were 0.91 and 0.99 ms. Median scroll times were 0.88
  and 0.85 ms on the first pass, 0.83 and 0.80 ms on repeat. The 256 MiB
  trial took 208 ms for repeat turns. With tile priority at 640 MiB, four
  of ten repeat turns still missed the cache. At 768 MiB all ten hit.

These are small samples of CPU paint timing. They include fallback textures
and sometimes offscreen preloads. They cannot establish GPU presentation
time or full-resolution latency. In the stress run, first-pass zoom-in
median time rose from under 1 ms to 188 ms as new grids needed fresh tiles.
The baseline could immediately reuse a coarse full-page texture. Check
zoom responsiveness separately from page navigation.

One document did not isolate the cost of many tabs, search indexes or
overview windows. Switching views keeps shared documents available.
Explicitly unloading a tab releases that document. Closing one of several
windows does not implicitly unload a shared tab.
