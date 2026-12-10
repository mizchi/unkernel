// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi
import { readFileSync } from "node:fs";
import { performance } from "node:perf_hooks";

const SAMPLE_MS = 6000;
const FIXTURE = "/tmp/kw-damage-bench";
const TITLE = "kw-damage-bench";

function percentile(sorted, q) {
	return sorted.length ? sorted[Math.ceil(sorted.length * q) - 1] : null;
}

// Runs inside the page. Keep the same Wayland view and restore its event
// handler when the sample ends. Record commit arrival, not display scanout.
async function observe(keys, format, ms) {
	const view = KW.wayland.wland().view;
	const original = view.handle;
	const frames = new Map(keys.map((key) => [key, []]));
	let rects = 0, pixels = 0, viewMs = 0, invalidDamage = 0;
	const t = performance.now();
	view.handle = (event) => {
		const times = event.type === "commit" && frames.get(`c${event.conn}s${event.surface}`);
		if (!times || (format === "gpu" ? event.format !== "gpu" || !event.image : event.format === "gpu")) return original(event);
		const start = performance.now();
		original(event);
		times.push(start);
		if (format === "gpu") return;
		viewMs += performance.now() - start;
		let area = 0;
		for (let i = 0; i < event.damage.length; i += 4) area += event.damage[i + 2] * event.damage[i + 3];
		pixels += area;
		rects += event.damage.length / 4;
		if (area !== 65_536) invalidDamage++;
	};
	try {
		await new Promise((resolve) => setTimeout(resolve, ms));
	} finally {
		view.handle = original;
	}
	return { elapsedMs: performance.now() - t, frames: [...frames], rects, pixels, viewMs, invalidDamage };
}

export async function renderBench({ fixture, relay, sleep, evaluate, waitFor, sh, launch, windows, report, cleanupApps }) {
	const binary = readFileSync(fixture);
	const encoded = binary.toString("base64");
	await sh(`truncate -s 0 ${FIXTURE}`);
	for (let offset = 0; offset < encoded.length; offset += 24000) {
		const chunk = encoded.slice(offset, offset + 24000);
		await sh(`printf %s '${chunk}' | base64 -d >> ${FIXTURE}`);
	}
	const installed = await sh(`chmod +x ${FIXTURE} && wc -c < ${FIXTURE}`);
	if (Number(installed) !== binary.length) throw new Error("guest fixture upload failed");

	const waitWindows = (title, count) =>
		waitFor(`KW.wayland.windows().length === ${count} && KW.wayland.windows().every(w=>w.title===${JSON.stringify(title)}) && 1`, 60000);
	const sample = async (title, format) => {
		await sleep(2000);
		const list = (await windows()).filter((w) => w.title === title);
		const keys = list.map((w) => w.key);
		const result = await evaluate(`(${observe})(${JSON.stringify(keys)},${JSON.stringify(format)},${SAMPLE_MS})`);
		const remaining = new Set((await windows()).map((w) => w.key));
		return { ...result, valid: keys.length === remaining.size && keys.every((key) => remaining.has(key)), list };
	};

	for (const count of [1, 4, 8, 16]) {
		const name = `render bench: EGL ${count} window(s)`;
		try {
			await sh(`for i in $(seq 1 ${count}); do setsid ${relay} weston-simple-egl -o >/tmp/wl-bench-egl-$i.log 2>&1 </dev/null & done; sleep .2; echo started`);
			if (!await waitWindows("simple-egl", count)) {
				report(name, false, `missing windows: ${await sh("tail -3 /tmp/wl-bench-egl-1.log")}`);
				continue;
			}
			const { elapsedMs, frames, valid, list } = await sample("simple-egl", "gpu");
			const intervals = [];
			const perWindow = frames.map(([key, times]) => {
				const gaps = times.slice(1).map((time, i) => time - times[i]).sort((a, b) => a - b);
				intervals.push(...gaps);
				return { key, size: list.find((w) => w.key === key)?.canvas, commits: times.length,
					rate: times.length * 1000 / elapsedMs, p95Ms: percentile(gaps, .95), p99Ms: percentile(gaps, .99) };
			});
			intervals.sort((a, b) => a - b);
			report(name, valid && perWindow.length === count && perWindow.every((w) => w.commits >= 2),
				JSON.stringify({ elapsedMs, intervalSamples: intervals.length, p95Ms: percentile(intervals, .95),
					p99Ms: percentile(intervals, .99), minRate: Math.min(...perWindow.map((w) => w.rate)), perWindow }));
		} finally {
			await cleanupApps();
		}
	}

	for (const count of [1, 16, 64]) {
		const name = `render bench: SHM damage ${count} rectangle(s)`;
		try {
			await launch(`${FIXTURE} ${count}`, "damage-bench");
			if (!await waitWindows(TITLE, 1)) {
				report(name, false, await sh("tail -8 /tmp/wl-damage-bench.log"));
				continue;
			}
			const { elapsedMs, frames, rects, pixels, viewMs, invalidDamage, valid, list } = await sample(TITLE, "shm");
			const commits = frames[0]?.[1].length ?? 0;
			report(name, valid && commits > 0 && invalidDamage === 0 && rects === commits * count,
				JSON.stringify({ elapsedMs, commits, size: list[0]?.canvas, rate: commits * 1000 / elapsedMs,
					rectsPerCommit: rects / commits, pixelsPerCommit: pixels / commits, viewMsPerCommit: viewMs / commits,
					invalidDamage }));
		} finally {
			await sh(`pkill -f '^${FIXTURE} ' || true`);
			await cleanupApps();
		}
	}
}
