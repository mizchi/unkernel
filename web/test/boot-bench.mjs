// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi
// Boot time of the page in headless Chromium: the boot stages the page
// records (KW.ui.stages(): download, compile, memory, boot, userspace and
// the rest, ms since the page loaded), the first load in a fresh profile
// (cold: no HTTP or code cache, the data disk made from its template)
// and then reloads in the same profile (warm).
//
//   node web/test/boot-bench.mjs [--runs N] [--dev] [--port P] [--query "a=1&b=2"]
//        [--chrome PATH] [--json FILE] [--times] [--verbose]
//
// Needs the page's build (pnpm build:web, web/.output) unless --dev. The
// query defaults to lib.mjs's (worker=0, cpus=1, the page's own desktop);
// --query adds to or overrides it. --times adds each stage's start and end
// (ms since the page loaded): what overlaps and what waits.
import { writeFileSync } from "node:fs";
import { flag, openPage, opt, sleep, startServer } from "./lib.mjs";

const runs = Number(opt("runs", "4"));
if (!Number.isInteger(runs) || runs < 1) {
	console.error(`boot-bench: --runs needs a positive integer, not ${opt("runs") ?? "nothing"}`);
	process.exit(2);
}
const port = Number(opt("port", "8097"));
const extra = new URLSearchParams(opt("query", ""));

const server = await startServer({ port });
let page;
const results = [];
try {
	page = await openPage("boot-bench");
	for (let i = 0; i < runs; i++) {
		const u = new URL(`http://127.0.0.1:${port}/`);
		for (const [k, v] of extra) u.searchParams.set(k, v);
		if (i > 0) {
			// Leave the running page first, so the next load is a fresh one
			// (no beforeunload question: the page is closed by navigation).
			await page.send("Page.navigate", { url: "about:blank" });
			await sleep(500);
		}
		await page.goto(u.href);
		const stages = await page.waitFor(
			"(() => { const s = globalThis.KW?.ui?.stages?.(); const u = s?.find((x) => x.id === 'userspace'); return u && u.t1 != null ? s : null; })()",
			"the userspace stage", 180000);
		if (stages.find((s) => s.id === "userspace")?.s === "fail") throw new Error(`run ${i + 1}: the userspace stage failed`);
		const row = { run: i + 1, kind: i === 0 ? "cold" : "warm" };
		for (const s of stages) row[s.id] = s.ms == null ? null : Math.round(s.ms);
		row.total = Math.round(Math.max(...stages.map((s) => s.t1 ?? 0)));
		results.push(row);
		console.log(`run ${row.run} (${row.kind}): ${stages.map((s) => `${s.id} ${s.ms == null ? "-" : Math.round(s.ms)}`).join("  ")}  total ${row.total}`);
		if (flag("times")) console.log(`  ${stages.map((s) => `${s.id} ${Math.round(s.t0 ?? NaN)}-${Math.round(s.t1 ?? NaN)}`).join("  ")}`);
	}
} finally {
	await page?.close();
	await server.kill();
}
const warm = results.filter((r) => r.kind === "warm");
if (warm.length) {
	const keys = Object.keys(warm[0]).filter((k) => k !== "run" && k !== "kind");
	const med = (k) => {
		const v = warm.map((r) => r[k]).filter((x) => x != null).sort((a, b) => a - b);
		if (!v.length) return null;
		const m = v.length >> 1;
		return v.length % 2 ? v[m] : (v[m - 1] + v[m]) / 2;
	};
	console.log(`warm median (${warm.length}): ${keys.map((k) => `${k} ${med(k)}`).join("  ")}`);
}
if (opt("json")) writeFileSync(opt("json"), JSON.stringify(results, null, 1));
process.exit(0);
