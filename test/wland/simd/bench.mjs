// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {rgbaTo, yuv420To, camera420Layout} from '../../../js/core/camera-pixels.ts';
function build(file) {
  const module = new WebAssembly.Module(readFileSync(file));
  const imports = {};
  for (const {module: ns, name, kind} of WebAssembly.Module.imports(module)) {
    assert.equal(kind, 'function');
    (imports[ns] ??= {})[name] = () => { throw Error(name); };
  }
  const {memory, wland_swizzle} = new WebAssembly.Instance(module, imports).exports;
  const base = memory.buffer.byteLength;
  memory.grow(32);
  const mem = new Uint8Array(memory.buffer);
  return {mem, base, swizzle: wland_swizzle};
}
if (process.argv.length !== 4) throw new Error("Usage: node bench.mjs WLAND_BASELINE_WASM SIMD_PROTOTYPE_WASM");
const scalar = build(process.argv[2]);
const vector = build(process.argv[3]);
const median = xs => xs.sort((a,b) => a-b)[xs.length >> 1];
function input(bytes) {
  const src = new Uint8Array(new SharedArrayBuffer(bytes));
  let seed = 12345;
  for (let i = 0; i < bytes; i++) {
    seed = (Math.imul(seed, 1664525) + 1013904223) | 0;
    src[i] = seed >>> 24;
  }
  return src;
}
function run({mem, base, swizzle}, src, stride, rects, opaque) {
  let out = base;
  for (const [x, y, w, h] of rects) {
    const row = w * 4, at = y * stride + x * 4;
    if (row === stride) mem.set(src.subarray(at, at + row * h), out);
    else for (let r = 0; r < h; r++) mem.set(src.subarray(at + r * stride, at + r * stride + row), out + r * row);
    swizzle(out, row, out, w, h, opaque);
    out += row * h;
  }
  return out - base;
}
function bench(fn, n) {
  const start = performance.now();
  for (let i=0;i<n;i++) fn();
  return (performance.now() - start) / n;
}
for (const [label, stride, h, rects] of [
  ['696x468', 696*4, 468, [[0,0,696,468]]],
  ['odd 693x461', 696*4, 468, [[1,3,693,461]]],
  ...[1,16,64].map(n => {
    const cols = Math.sqrt(n), size = 256/cols;
    return [n+' rects', 640*4, 480, Array.from({length:n}, (_,i) => [8+i%cols*size, 8+Math.floor(i/cols)*size,size,size])];
  }),
]) {
  const src = input(stride*h);
  for (const opaque of [0, 1]) {
    const size = run(scalar, src, stride, rects, opaque);
    assert.equal(run(vector, src, stride, rects, opaque), size);
    assert.deepEqual(vector.mem.subarray(vector.base, vector.base+size), scalar.mem.subarray(scalar.base, scalar.base+size));
  }
  const a = () => run(scalar, src, stride, rects, 1);
  const b = () => run(vector, src, stride, rects, 1);
  bench(a, 120); bench(b, 120);
  const as = [], bs = [];
  for (let i=0;i<8;i++) {
    if (i%2) { bs.push(bench(b,250)); as.push(bench(a,250)); }
    else { as.push(bench(a,250)); bs.push(bench(b,250)); }
  }
  console.log(label, median(as).toFixed(4), median(bs).toFixed(4), (median(as)/median(bs)).toFixed(2));
}
for (const [w,h] of [[1280,720],[1920,1080]]) {
  const src = input(w*h*4), nv12 = input(w*h*1.5);
  const layout = camera420Layout('NV12',w,h);
  for (const f of ['NV12','I420','YUYV']) {
    const out = new Uint8Array(w*h*(f === 'YUYV' ? 2 : 1.5));
    const fn = () => rgbaTo(f, src, w, h, out);
    bench(fn,20);
    console.log(w,h,'RGBA to',f,median(Array.from({length:5},()=>bench(fn,20))).toFixed(3));
    if (f === 'NV12') continue;
    const planes = () => yuv420To(nv12,layout,'NV12',w,h,f,out);
    bench(planes,20);
    console.log(w,h,'NV12 to',f,median(Array.from({length:5},()=>bench(planes,20))).toFixed(3));
  }
}
