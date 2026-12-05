# Boot time (this fork)

What this fork changes to shorten the time from loading the page to the
distro's prompt, what each change bought, and which of them suit the
upstream project (unkernel as it is, which keeps its kernel patch series
close to Linux) and which stay this fork's own because they change how
the kernel or the guest behaves. Measured with `test/boot-bench.ts`
(Node, `--fresh`: each boot in a new process, the kernel's code cold;
Alpine unless it says Debian, 2 GiB, median of 9) and `web/test/boot-bench.mjs` (headless
Chromium, the built page), 2026-12-04, in this container (4 host
threads).

| | Node, cold: "Run /init" | Node, cold: prompt |
| --- | ---: | ---: |
| upstream, one CPU | 107 ms | 296 ms |
| this fork, one CPU | 65 ms | 165 to 171 ms |
| this fork, 4 CPUs, the CPUs brought up in `smp_init()` | 361 ms | 529 ms |
| this fork, 4 CPUs | 85 ms | 190 to 225 ms |

The page in worker mode on 4 CPUs (its default where it can), warm (code
and HTTP caches): 506 ms from the page's start to the prompt with the
CPUs brought up in `smp_init()`, 414 ms now; one CPU 403 ms.

Debian on this fork's kernel, Node, cold, one CPU, prompt (median of 9,
the image as upstream builds it against this one; with `--net` the DHCP
lease too):

| | no network | `--net` |
| --- | ---: | ---: |
| upstream's image | 297 ms | 332 ms |
| this fork's image | 237 ms | 264 ms |

## Suited to upstream

Each is self-contained, keeps behaviour, and helps there as here.

- **wasm-ld `--zero-filled-memory`** (`kernel/patches/llvm/0004-*`, the
  kernel's link): the kernel's memory is imported and always new, so the
  start function no longer clears bss with a 9.75 MB `memory.fill`.
  Upstream already carries patches to wasm-ld; an LLVM upstream proposal
  would need a case beyond this one. The start function (instantiate)
  9.7 to 4.5 ms; a whole boot shows no difference beyond its noise
  (upstream's kernel, Node, cold, 2026-12-05): the "Run /init" 107 to
  71 ms with it and the lazy memmap (below) is the lazy memmap's.
- **The base's `/init` in C** (`kwbox`, `guest/src/kwboot.c`), and the kw
  layer's `rc`, `welcome` and the label lookup: busybox scripts cost about
  20 forks and execs under kwemu for `/init` alone. Same sequence,
  messages, safe mode and state on `/data`; the safe-mode check runs
  `/bin/sh` (a chroot) only when the upper holds something that could
  change it, and otherwise checks without running it that it is an
  executable AArch64 ELF and so is its loader (a `#!` script runs; a
  shell that starts and then fails passes), which upstream may want to
  review on its own. Prompt
  228 to 176 ms.
- **Network and qemu-user formats in `kwbox`** (`kwbox net background`,
  `net wait`, `rc` registering the formats): Alpine's DHCP runs in a
  niced background job, so the console's prompt comes before the lease;
  `kwtty serve` waits for it, so programs the host starts find the network.
- **The page starts the kernel's load with the page** (`main.tsx`,
  `KW.earlyKernel`; the SMP kernel for several CPUs), gives
  `compileStreaming` the fetched response (V8's code cache on later
  loads) and keeps the camera's H.264 probe in localStorage.
- **CPU threads started together** (`js/core/kernel.ts` `startCpu()`,
  `CpuInit.go`): the first `wasm_cpu_start` starts the later CPUs' threads
  too, so a bring-up waits for one thread's start instead of one per CPU
  (Node: 3 CPUs 244 to about 100 ms). Useful upstream with or without the
  deferred bring-up below.
- **Debian's PID 1 in C** (`kwbox`, `kwboot.c` `kwsysv_main`;
  `/usr/local/sbin/kw-init` a link to kwbox): bash's start as PID 1 was
  about 30 ms of every boot. The same sequence and semantics: the layer's
  rc, welcome and network called in the process, box64's binfmt formats,
  sysv-rc's runlevel 2 after the network and 0 or 6 at the end (with
  `/run/kw-runlevel`), the console and `kwtty serve` respawned (a child
  that died within a second waits one), SIGUSR1/SIGUSR2, the machine id a
  second later, the same shutdown. A Debian image with the link needs a
  base that has it (the release pairs them); the safe-mode check skips an
  init that is an ELF file. `kwnet_main background` closes its lock in the
  caller, which now goes on. Prompt about 290 to 237 ms.
- **Debian's login shell without programs**: `/etc/profile` takes bash's
  `EUID` instead of `$(id -u)` and globs `/etc/profile.d` instead of
  running run-parts; `~/.bashrc` sources `/usr/lib/kw-dircolors.sh` (the
  image's `dircolors -b` for xterm-256color, made at build time) on that
  terminal instead of running dircolors. Each program is about 10 ms
  under kwemu. Prompt 297 to about 280 ms.
- **Benchmarks** (`test/boot-bench.ts`, its `--net`, `web/test/boot-bench.mjs`).

## This fork's own

These change kernel semantics or core code that upstream would have to
carry against Linux; they stay here unless upstream wants them.

- **`LAZY_MEMMAP`** (`mm/mm_init.c`, `mm/Kconfig`, arch/wasm setup.c): a
  new mm option. Boot initialises the struct pages of the kernel, the
  memory map, the SMP kernel's per-CPU kwemu state and 96 MiB more
  (`kw.bootmem=`); the idle loop initialises the rest a block at a time,
  and an allocation below its zone's watermark takes the next block
  itself. Boot no longer grows with memory (about 17 ms per GiB). It
  touches the page allocator's slow path and the zones' accounting.
- **devtmpfs nodes queued until init** (`drivers/base/devtmpfs.c`): on
  wasm, `devtmpfs_create_node()` queues the node and returns instead of
  waiting for kdevtmpfs (two host context switches per device);
  `devtmpfs_boot_done()` drains the queue before init. A driver that
  expects its node right after `device_add()` during boot would not find
  it. Prompt 235 to 228 ms.
- **The other CPUs come up after boot** (arch/wasm `smp.c`, `irq.c`,
  `park.c`; `kwtty serve`): `smp_init()` brings up CPU 0 only; the first
  idle of 20 ms or more once init runs (or any idle a second later)
  queues the bring-up (`cpu_device_up()`, without `HOTPLUG_CPU`); kwparkd
  finishes it before a park cycle; `kw.smp=boot` restores the old way.
  Boot's programs run on CPU 0's warm kwemu caches instead of four cold
  ones. A console shell at its prompt may see one CPU for a moment;
  `kwtty serve` listens once every CPU is online, so `exec()` sees them
  all. Node, 4 CPUs: prompt 529 to about 210 ms with the threads started
  together.

## Fixes for this fork's changes

- The SMP kernel's boot memory counts each further CPU's 9 MiB kwemu
  state (16 CPUs panicked: the memory map did not fit in `kw.bootmem`).
- The lazy memmap's and the deferred bring-up's messages go to dmesg at
  KERN_DEBUG, not the console, where they landed in the user's output.

## Not done, measured

- V8's lazy compilation of the kernel is about 50 ms of a cold boot; the
  page cannot set engine flags, and the code cache removes it on later
  loads.
- busybox init's own start in Alpine is about 22 ms (a dynamic busybox).
- Debian's login shell: `bash -lic true` is about 64 ms against 15 ms for
  `bash -c true`, all of it bash's parser and interpreter and glibc's
  malloc in user space (`--profile`), no programs left. Removing every
  comment and blank line from the startup files saves about 7 ms; the
  rest is Debian's own `/etc/bash.bashrc`, `/etc/profile` and skeleton
  `~/.bashrc`, and the kw profile files, which stay.
- The DHCP lease script (`/usr/lib/kw/udhcpc`, five `ip` runs) in C: an
  empty script leaves the prompt with `--net` where it was, since the job
  runs niced and mostly after the prompt.
