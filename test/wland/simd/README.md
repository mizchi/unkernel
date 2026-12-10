# wland Wasm SIMD microbenchmark

Run these commands from the repository root with Node 24 and Zig 0.16.0.
The baseline is the shipped wland Wasm from the pinned fork commit.

```sh
scratch=$(mktemp -d)
curl -fLsS https://raw.githubusercontent.com/mizchi/wland/78b51a22ff812b8ac637314a579041b412341bc7/lib/wland.wasm -o "$scratch/baseline.wasm"
printf '%s  %s\n' d0fb4889ca4a79dc41e28295a2af4e044847070d8ca1299c2b229c89df45ab9f "$scratch/baseline.wasm" | sha256sum -c -
zig cc -target wasm32-freestanding -msimd128 -O3 -nostdlib \
  -Wl,--no-entry,--export=wland_swizzle,--export-memory \
  -o "$scratch/simd.wasm" test/wland/simd/swizzle.c
node test/wland/simd/bench.mjs "$scratch/baseline.wasm" "$scratch/simd.wasm"
node test/wland/simd/va.mjs
```

The swizzle harness copies damage rectangles from a shared typed array into
each Wasm module and then converts the pixels in place. Before timing XRGB,
it checks ARGB and XRGB outputs against the baseline, including odd widths
and rows with padding. Each result shows baseline and prototype milliseconds
per update and their ratio. Times are medians of eight samples of 250 updates
after warmup, alternating which module runs first. Canvas presentation and FPS
are outside this benchmark.

The remaining rows in the first script and the output of the second script
report current unkernel camera and VA conversion time in milliseconds per
frame on synthetic input with preallocated buffers. They measure conversion
only. The SIMD prototype covers the wland swizzle.

## Chromium Canvas 2D

Build the prototype with imported memory so it can convert pixels in the
baseline module's staging area. Generate a self-contained page and open it in
Chromium. The page verifies ARGB and XRGB Canvas readback and reports time for
copy, swizzle, and the synchronous `putImageData` call at 696×468. Browser
compositing and screen refresh are outside the timed loop.

```sh
zig cc -target wasm32-freestanding -msimd128 -O3 -nostdlib \
  -Wl,--no-entry,--export=wland_swizzle,--import-memory \
  -o "$scratch/simd-import.wasm" test/wland/simd/swizzle.c
node test/wland/simd/make-canvas.mjs "$scratch/baseline.wasm" "$scratch/simd-import.wasm" > "$scratch/canvas.html"
```
