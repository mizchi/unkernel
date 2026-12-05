# TODO

## Upstream proposals (pithings/unkernel)

This fork's boot-time work, to propose upstream, largest effect first
among those upstream can take as they are. `.agents/boot.md` has the
measurements and which changes stay this fork's own. Each one is cut on
`upstream/main` and measured there on its own before it is proposed.

Node, cold, median of 9, 2026-12-04 (`test/boot-bench.ts --fresh`).

### In preparation

1. **CPU threads started together** (JS only; `js/core/kernel.ts`
   `startCpu()`, `js/core/cpu.ts` `CpuInit.go`). The first
   `wasm_cpu_start` starts the later CPUs' threads too; they instantiate
   the module and wait on `go`, so a bring-up waits for one thread's start
   instead of one per CPU. With 3 further CPUs, bring-up went from 244 to
   about 100 ms. This helps with or without item 4.
   - [ ] Cut it from `dc89003`, plus the standby-failure handling (a thread
     that fails while it waits is dropped and its CPU started afresh; it
     claims its `go` word so CPU 0 is not stopped).
   - [ ] Measure `--cpus 4` on upstream's kernel: prompt and bring-up.
   - [ ] Test: a failure while waiting (no JSPI, flag check) does not end
     the session.
2. **wasm-ld `--zero-filled-memory`** (`kernel/patches/llvm/0004-*`; the
   kernel's link takes it through `ld-option`). The kernel's memory is
   imported and always new, so the start function no longer clears bss
   with a 9.75 MB `memory.fill`. Together with LAZY_MEMMAP, "Run /init"
   went from 107 to 71 ms; it has not been measured on its own.
   - [ ] Cut the LLVM patch, the `arch/wasm/Makefile` line,
     `build_toolchain`'s per-patch apply and the `.llvm-patches` stamp (a
     kernel build rebuilds a toolchain built without it).
   - [ ] Measure on its own: upstream's kernel with and without the option.
   - [ ] Write down why it is safe: the memory is never reused, a restored
     snapshot writes the whole memory, and the SMP kernel's other CPUs do
     not run the start function's data initialisation (`initFlag`).
4. **The other CPUs come up after boot** (arch/wasm `smp.c`, `irq.c`,
   `park.c`; `kwtty serve` waits for them). `smp_init()` brings up CPU 0
   only; the first idle of 20 ms or more once init runs (or any idle a
   second later) queues the bring-up; kwparkd finishes it before a park;
   `kw.smp=boot` keeps the old way. With 4 CPUs, the prompt went from 529
   to about 210 ms, with item 1. This changes behaviour, so open an issue
   first.
   - [ ] Open an issue: the semantics (a console prompt may see one CPU
     for a moment; `exec()` sees all of them), `kw.smp=boot`, and the
     numbers.
   - [ ] Separate it from LAZY_MEMMAP in `kw_idle()` (both run in the
     idle loop) and from the fork's other kernel fixups.
   - [ ] `kwtty serve`: wait until every CPU is online and active
     (`nproc` counts the affinity mask), except with `nosmp`,
     `kw.smp=boot` or a `maxcpus=` other than NR_CPUS.
   - [ ] Measure with item 1 and without it.

### Later

3. **Base `/init` in C** (`kwbox`, `guest/src/kwboot.c`). The prompt went
   from 228 to 176 ms. Needs upstream's `kw.aslr` ported, and a rebase.
5. **Debian's PID 1 in C, and its login shell without programs**. The
   prompt went from 297 to 237 ms. Depends on item 3.
6. **The page starts the kernel's load with the page** (`KW.earlyKernel`,
   `compileStreaming`). This overlaps upstream's later changes to
   `js/core/load.ts`; rebase it first.
7. **LAZY_MEMMAP**: a new mm option, so discuss it first. Boot no longer
   grows with memory (about 17 ms per GiB).
8. **devtmpfs nodes queued until init**: 7 ms. Low priority.
