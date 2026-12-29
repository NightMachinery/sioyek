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
pages. After ten seconds without a completed render, macOS also gets a
chance to reclaim free heap pages without evicting cached renders. Neither
action closes tabs or discards their search indexes.
Texture deletion requires a shared OpenGL context. If none can be made current,
it is deferred until a context becomes available.

At high zoom or display scale, pages whose raster would exceed 16,777,216 pixels in
area or 8192 pixels on either axis use tiles of approximately 2048 pixels per
side. Only tiles near the visible area are requested. Oversized pages are excluded
from adjacent-page, link-target, and presentation preloads. This limits large
raster allocations. While a new grid renders, the viewer scales a cached
whole page or prior grid behind the new tiles. Each completed tile replaces
its part of the preview. First loads and missing or evicted previews can
still leave gaps. Render requests wake workers immediately and completions
schedule a paint in an 8 ms batch, independent of the 200 ms UI timer.

When a tab is explicitly removed, the renderer removes queued work and cached
responses for that document, waits for in-flight renders, and cancels an active
search of the same document between pages. It waits for that search to finish
using its caller's state before closing the windows. A search of another
file continues without waiting for its full scan. GPU textures are released
later when a shared OpenGL context is current.

## macOS measurements, December 2026

Compared the merged baseline `be363fe3` with `b73bbda1` on the same Apple
Silicon Mac. Each run used a fresh home and instance, a 1200 by 800 point
Cocoa view at 2x, and the same 185-page LittleCMS API PDF from MuPDF.
Temporary tracing recorded command receipt and the first subsequent main
paint with textures for all requested slices. No tracing ships in the app.

Run ten `next_page` commands, ten `screen_down`, four `zoom_in`, then four
`zoom_out`. Wait for a textured paint after each command, allow five seconds
after navigation and zoom groups, return to the beginning and repeat.
For the stress run use ten zoom steps each way. That reaches the zoom cap,
so the second pass starts at a different scale in both stress runs.

- After initial navigation, macOS `footprint` showed 895 MB before and
  896 MB after. After four zoom steps each way it showed 2,345 and 1,652 MB.
  At 30 seconds idle after the second pass it showed 1,642 and 1,228 MB.
  IOAccelerator dropped from 932 to 707 MB and Malloc Large from 320 to
  131 MB. Live allocations reported by `heap` fell from 155 to 58 MB.
- At idle in the stress run, footprint fell from 6,810 to 1,659 MB. Malloc
  Large fell from 5,465 to 762 MB and IOAccelerator from 945 to 494 MB.
  The restricted `leaks` scan cannot rule out leaks.
- Median first-pass page time was 213 ms before and 30 ms after.
  Repeat page times were both 0.91 ms. Median scroll times were 0.88
  and 0.90 ms on the first pass, 0.83 and 0.88 ms on repeat. The slowest
  first-pass scroll fell from 229 to 32 ms. These are ten samples per
  action per pass, timed to CPU paint including any scaled preview.
- The 256 MiB trial took 208 ms for repeat turns. With tile priority at
  640 MiB, four of ten repeat turns still missed the cache. At 768 MiB
  all ten hit.
- Separate tests on `443f7f23` measured 1,402 MB idle and 506 MB after
  hiding for 20 seconds. Injecting the pressure notification into just
  the test process reduced 1,404 MB to 718 MB. Explicit unload then
  reduced it to 512 MB. Closing while a background search was busy also
  returned successfully with the fast index disabled.

These single-document runs do not isolate the cost of many tabs, search
indexes or overview windows. Switching views keeps shared documents
available. Closing a window does not implicitly unload a shared tab.

## Visible zoom test after adding previews

On the first page of the same PDF, zoom in four steps and back out four
steps. Repeat once. For every paint, intersect the page with the viewport.
Classify each visible region by exact-resolution texture, scaled texture,
or missing content, accounting for the area drawn by the preview behind
the tiles. Exclude offscreen preloads. Measure from command receipt to the
Qt `frameSwapped` event for the first frame with full exact coverage.
This measures Qt submission in a nonactivating Cocoa window, not panel
scanout.

The intermediate tiled build (`49acc4e2`) showed a blank visible page on
the third and fourth zoom-ins. Both the merged baseline (`be363fe3`) and
the preview build (`b73bbda1`) had zero blank area across all 16 actions.
On all four first-pass zoom-ins the preview build initially showed the
same page scaled from its previous resolution. Zoom-outs and repeat actions hit exact textures.

Median and worst times in milliseconds, baseline then preview build, were

- Four first-pass zoom-ins, 216 / 408 then 60.5 / 74.8.
- Four first-pass zoom-outs, 10.7 / 11.3 then 6.6 / 7.2.
- All eight first-pass actions, 104 / 408 then 33 / 74.8.
- All eight repeat actions, 9.9 / 35.2 then 9.6 / 12.3.

This is one matched run. It does not cover every document, monitor,
rotation or pressure state. The earlier CPU paint proxy cannot answer how
long the user waits for sharp text.
