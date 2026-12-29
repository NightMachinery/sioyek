# Document caches

The word navigation cache keeps word and character rectangles for at most ten
pages per open document. It evicts both sets together, so navigating back to an
evicted page recomputes them from that page's structured text. Reloading or
reflowing a document clears both caches because its page geometry can change.

Structured text keeps image blocks: the renderer uses them when preserving
image colors. Its existing page cache is separate from the word cache.

Document teardown releases the table-of-contents model and both the document's
original and generated outline nodes. Reload and reflow join the indexing
thread before clearing those outlines and rebuilding them.
