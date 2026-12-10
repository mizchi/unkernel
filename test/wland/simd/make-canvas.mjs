// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi

import { readFileSync } from "node:fs";

const [baseline, prototype] = process.argv.slice(2);
if (!baseline || !prototype) throw new Error("Usage: node make-canvas.mjs BASELINE_WASM SIMD_WASM");
const embed = (id, path) => `<script type="text/plain" id="${id}">${readFileSync(path).toString("base64")}</script>`;
const body = readFileSync(new URL("./canvas.js", import.meta.url), "utf8");
console.log(`<!doctype html>
<meta charset="utf-8">
<title>wland Canvas 2D swizzle comparison</title>
<canvas width="696" height="468"></canvas>
<pre id="result"></pre>
${embed("baseline", baseline)}
${embed("simd", prototype)}
<script>${body}</script>`);
