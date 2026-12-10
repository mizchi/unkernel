// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi

#include <stdint.h>
#include <wasm_simd128.h>
void wland_swizzle(const uint8_t *src, unsigned stride, uint8_t *dst, unsigned width, unsigned height, unsigned opaque) {
    const v128_t alpha = wasm_i32x4_splat(opaque ? 0xff000000u : 0);
    for (unsigned y = 0; y < height; ++y) {
        unsigned x = 0;
        for (; x + 4 <= width; x += 4) {
            v128_t rgba = wasm_v128_load(src + 4 * x);
            rgba = wasm_i8x16_shuffle(rgba, rgba, 2,1,0,3, 6,5,4,7, 10,9,8,11, 14,13,12,15);
            wasm_v128_store(dst + 4 * x, wasm_v128_or(rgba, alpha));
        }
        for (; x < width; ++x) {
            const unsigned i = x * 4;
            uint8_t b = src[i], r = src[i + 2];
            dst[i] = r;
            dst[i + 1] = src[i + 1];
            dst[i + 2] = b;
            dst[i + 3] = opaque ? 255 : src[i + 3];
        }
        src += stride;
        dst += width * 4;
    }
}
