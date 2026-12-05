// SPDX-License-Identifier: MIT
// Copyright (C) 2026 mizchi
// Boot time of a kernel bundle under Node: the module's compile, the
// kernel's start to its "Run /init" line, and the first shell prompt of
// the distro (or the base shell), over several runs, each with a fresh
// compile (the browser compiles once per page load too).
//
//   node test/boot-bench.ts [--kernel FILE[,FILE...]] [--distro FILE|none[,...]]
//        [--runs N] [--mem MiB] [--cpus N] [--append "..."] [--net] [--no-jit] [--fresh] [--json] [--log]
//
// --cpus N boots the bundle's SMP kernel on N CPUs (each a worker thread),
// as the page's worker mode does by default.
// --append adds to the bundle's command line ("console=hvc0 rdinit=/init").
// --net attaches the network the CLI does by default (direct, with its
// DHCP server), so the guest's DHCP runs during boot as on the page.
// Several kernels (or distros, paired with the kernels by position; one
// for all) are variants, booted in turn within each run so that they share
// the host's state, each with its own median: an A/B comparison.
//
// --fresh boots each time in a new Node process: the kernel's code is then
// as cold as on a first page load (V8 reuses a module's compiled and
// tiered-up code for the same bytes while the earlier module lives, so
// later runs in one process run warmer code than any boot in a browser
// that has no code cache yet).
//
// Times are milliseconds from the start of the compile (compile), and from
// the kernel's start (the rest): kinit is the kernel's own printk time of
// "Run /init", init the host's time of that line, prompt the first prompt
// ("$ ", "# " or Alpine's "⇒ " at the end of the output), exit after
// "poweroff". A distro that falls back to the base shell is an error.

import { readFileSync, existsSync } from "node:fs";
import { execFileSync } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createKernel, loadKernelModule } from "../js/node.ts";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const argv = process.argv.slice(2);
const opt = (name: string, dflt?: string) => {
	const i = argv.indexOf(`--${name}`);
	return i >= 0 ? argv[i + 1] : dflt;
};
const flag = (name: string) => argv.includes(`--${name}`);
/** A positive integer option: its default when absent, an error when its operand is missing or not one. */
const intOpt = (name: string, dflt: number) => {
	const v = opt(name);
	if (v === undefined && !flag(name)) return dflt;
	const x = Number(v);
	if (!Number.isInteger(x) || x < 1) {
		console.error(`boot-bench: --${name} needs a positive integer, not ${v ?? "nothing"}`);
		process.exit(2);
	}
	return x;
};

const kernelPaths = opt("kernel", path.join(root, "vendor/build/bundle/unkernel.wasm"))!.split(",");
const distroOpts = opt("distro", path.join(root, "vendor/build/distro/alpine.erofs"))!.split(",");
const runs = intOpt("runs", 5);
const memoryMiB = intOpt("mem", 2048);
const append = opt("append", "");
const cpus = intOpt("cpus", 1);
const jit = !flag("no-jit");
const net = flag("net");
const log = flag("log");

type Run = { compile: number; firstOut: number; kinit: number; init: number; prompt: number; exit: number };
type Variant = { name: string; bytes: Uint8Array<ArrayBuffer>; distro?: string; results: Run[] };
const n = Math.max(kernelPaths.length, distroOpts.length);
const variants: Variant[] = [];
for (let v = 0; v < n; v++) {
	const k = kernelPaths[Math.min(v, kernelPaths.length - 1)]!;
	const d = distroOpts[Math.min(v, distroOpts.length - 1)]!;
	const distro = d === "none" ? undefined : d;
	if (distro && !existsSync(distro)) throw new Error(`no distro image ${distro}`);
	const name = [kernelPaths.length > 1 ? path.basename(k) : "", distroOpts.length > 1 ? path.basename(d) : ""].filter(Boolean).join(" ") || path.basename(k);
	variants.push({ name, bytes: new Uint8Array(readFileSync(k)), distro, results: [] });
}

async function boot(bytes: Uint8Array<ArrayBuffer>, distro: string | undefined): Promise<Run> {
	const t0 = performance.now();
	const module = cpus > 1 ? await loadKernelModule(bytes, { smp: true }) : await WebAssembly.compile(bytes);
	const compile = performance.now() - t0;
	let start = 0;
	const r: Run = { compile, firstOut: NaN, kinit: NaN, init: NaN, prompt: NaN, exit: NaN };
	let out = "";
	let prompted = false;
	const dec = new TextDecoder();
	const vm = await createKernel({
		kernel: module,
		distro,
		memoryMiB,
		jit,
		...(cpus > 1 ? { cpus } : {}),
		...(net ? { net: { kind: "net", backend: { kind: "direct" }, hostLoopback: true } as const } : {}),
		...(append ? { cmdline: `console=hvc0 rdinit=/init ${append}` } : {}),
		onProgress: (p) => { if (p.stage === "start") start = performance.now(); },
	});
	vm.onOutput((b: Uint8Array) => {
		const now = performance.now() - start;
		const s = dec.decode(b, { stream: true });
		if (log) process.stderr.write(s);
		if (Number.isNaN(r.firstOut)) r.firstOut = now;
		out += s;
		if (Number.isNaN(r.init)) {
			const m = /\[\s*(\d+\.\d+)\] Run \S+ as init process/.exec(out);
			if (m) { r.init = now; r.kinit = Number(m[1]) * 1000; }
		}
		// The prompt: "# " or "$ " (the base shell, Debian), "⇒ " (Alpine's
		// user), each maybe followed by the shell's cursor-position query.
		if (!prompted && /(?:[$#]|⇒) (?:\x1b\[[0-9;?]*[a-zA-Z])*$/.test(out.replace(/\x1b\[[0-9;]*m/g, ""))) {
			if (distro && /unkernel base shell \(/.test(out)) {
				console.error(`boot-bench: the distro did not boot: ${/unkernel base shell \([^\n]*/.exec(out)?.[0]}`);
				process.exit(2);
			}
			prompted = true;
			r.prompt = now;
			vm.write("poweroff\n");
		}
		if (out.length > 1 << 16) out = out.slice(-4096);
	});
	const timer = setTimeout(() => vm.stop?.(), 60000);
	await vm.exited;
	clearTimeout(timer);
	if (!prompted) {
		console.error("boot-bench: the guest stopped without a prompt");
		process.exit(2);
	}
	r.exit = performance.now() - start;
	return r;
}

// One boot in a new process (--fresh): this script with --runs 1 --json.
function bootFresh(k: string, d: string): Run {
	const args = [process.argv[1]!, "--kernel", k, "--distro", d, "--runs", "1", "--mem", String(memoryMiB), "--cpus", String(cpus), "--json"];
	if (append) args.push("--append", append);
	if (!jit) args.push("--no-jit");
	if (net) args.push("--net");
	const out = execFileSync(process.execPath, [...process.execArgv, ...args], { encoding: "utf8", stdio: ["ignore", "pipe", "inherit"] });
	const r: Record<string, number | null> = JSON.parse(out.trim().split("\n").pop()!).variants[0].results[0];
	// JSON has no NaN (a milestone not seen, e.g. no timestamps): null back to NaN.
	return Object.fromEntries(Object.entries(r).map(([k, x]) => [k, x ?? NaN])) as Run;
}

for (let i = 0; i < runs; i++) {
	for (const [vi, v] of variants.entries()) {
		const r = flag("fresh")
			? bootFresh(kernelPaths[Math.min(vi, kernelPaths.length - 1)]!, distroOpts[Math.min(vi, distroOpts.length - 1)]!)
			: await boot(v.bytes, v.distro);
		v.results.push(r);
		if (!flag("json")) console.log(`run ${i + 1}${n > 1 ? ` ${v.name}` : ""}: ${Object.entries(r).map(([k, x]) => `${k} ${x.toFixed(1)}`).join("  ")}`);
	}
}

const keys = ["compile", "firstOut", "kinit", "init", "prompt", "exit"] as const;
const med = (results: Run[], k: keyof Run) => {
	const v = results.map((r) => r[k]).filter((x) => !Number.isNaN(x)).sort((a, b) => a - b);
	if (!v.length) return NaN;
	const m = v.length >> 1;
	return v.length % 2 ? v[m]! : (v[m - 1]! + v[m]!) / 2;
};
const summaries = variants.map((v) => ({ name: v.name, size: v.bytes.length, summary: Object.fromEntries(keys.map((k) => [k, Number(med(v.results, k).toFixed(1))])), results: v.results }));
if (flag("json")) console.log(JSON.stringify({ runs, variants: summaries }));
else for (const v of summaries) console.log(`median (${runs} runs, ${(v.size / 1048576).toFixed(2)} MiB${n > 1 ? `, ${v.name}` : ""}): ${Object.entries(v.summary).map(([k, x]) => `${k} ${x}`).join("  ")}`);
process.exit(0);
