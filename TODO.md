<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- Copyright (C) 2026 mizchi -->
# TODO

## Upstream proposals (pithings/unkernel)

This fork's boot-time work, to propose upstream, largest effect first
among those upstream can take as they are. `.agents/boot.md` has the
measurements and which changes stay this fork's own. Each one is cut on
`upstream/main` and measured there on its own before it is proposed.

Times are `test/boot-bench.ts --fresh` (Node, cold); those under Later
are this fork's (2026-12-04).

### In preparation

Measured on upstream's own kernel and Alpine image (upstream/main
5d0e62f), Node, cold, median of 9, 2026-12-05. Items 1 and 4 are on
mizchi/unkernel as `up/cpu-threads` and `up/deferred-smp` (on upstream
a406e9d, which the fork has as `up/base`), and so are items 2 and 3
(`up/zero-filled-memory`, `up/busybox-pin`). Reference PRs against `up/base`, with the diff
that goes upstream, a Japanese summary and the English text to send:
mizchi/unkernel#4 (item 1) and mizchi/unkernel#5 (item 4).

| Alpine, 4 CPUs | "Run /init" | prompt |
| --- | ---: | ---: |
| upstream | 289 ms | 527 ms |
| 1 only | 187 ms | 416 ms |
| 4 only | 87 ms | 263 ms |
| 1 and 4 | 87 ms | 243 ms |
| upstream, one CPU | 77 ms | 238 ms |

1. **CPU threads started together** (`up/cpu-threads`, JS only;
   `js/core/kernel.ts` `startCpu()`, `js/core/cpu.ts` `CpuInit.go`). The
   first `wasm_cpu_start` starts the later CPUs' threads too; they
   instantiate the module and wait on `go`. A thread that fails while it
   waits claims its word (no stop of CPU 0) and its CPU is started afresh.
   - [x] Cut on upstream/main, with the standby-failure handling.
   - [x] Measured (table above); typecheck, the SMP tests of
     `test/api.test.ts` (11 pass).
   - [x] Failure while waiting, injected for CPU 2: logged, the CPU
     started afresh, `nproc` 4.
   - [x] Pushed (`up/cpu-threads`).
   - [x] Reference PR: mizchi/unkernel#4.
   - [ ] Open the PR on pithings/unkernel (from another machine).
2. **wasm-ld `--zero-filled-memory`** (`up/zero-filled-memory`: LLVM
   patch 0004, the `arch/wasm/Makefile` line, `build_toolchain`'s
   per-patch apply and the toolchain stamp). On its own the start function
   (instantiate) goes from 9.7 to 4.5 ms; a whole boot shows no
   difference beyond noise ("Run /init" 77 vs 79 ms, prompt 238 vs 237
   ms). The earlier 107 to 71 ms was LAZY_MEMMAP's. Small; propose it as
   a cheap cleanup, or measure in a browser first (page commit of 10 MB).
   - [ ] Decide whether to propose it.
3. **Busybox pin** (`up/busybox-pin`): upstream's base build fails, its
   `busybox-static-1.37.0-r31.apk` is gone from Alpine's mirror (404);
   r32 as this fork has.
   - [x] Pushed (`up/busybox-pin`).
   - [ ] Open the PR (independent of the rest).
4. **The other CPUs come up after boot** (`up/deferred-smp`: arch/wasm
   `smp.c`, `smp.h`, `irq.c` `kw_idle()`, `park.c`; `kwtty serve` waits
   for every CPU online and active; tests wait for `nproc`). Separate from
   LAZY_MEMMAP. `kw.smp=boot` keeps the old way.
   - [x] Cut on upstream/main and measured (table above); the SMP tests
     pass; `exec("nproc")` gives 4, `maxcpus=2` 2, `maxcpus=16` 4.
   - [x] Pushed (`up/deferred-smp`).
   - [x] Reference PR: mizchi/unkernel#5.
   - [ ] Open the PR on pithings/unkernel after item 1, its table naming
     item 1's number; its description asks whether
     this should be the default or opt-in (a console prompt may see one
     CPU for a moment).

### Later

5. **Base `/init` in C** (`kwbox`, `guest/src/kwboot.c`). The prompt went
   from 228 to 176 ms. Needs upstream's `kw.aslr` ported, and a rebase.
6. **Debian's PID 1 in C, and its login shell without programs**. The
   prompt went from 297 to 237 ms. Depends on item 5.
7. **The page starts the kernel's load with the page** (`KW.earlyKernel`,
   `compileStreaming`). This overlaps upstream's later changes to
   `js/core/load.ts`; rebase it first.
8. **LAZY_MEMMAP**: a new mm option, so discuss it first. Boot no longer
   grows with memory (about 17 ms per GiB).
9. **devtmpfs nodes queued until init**: 7 ms. Low priority.
