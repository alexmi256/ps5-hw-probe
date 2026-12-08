# The Linux track

The payload method on the PS5 OS cannot reach past about 2 GiB of GPU-visible
memory, exposes no clock, no page tables and no fault latch. Installing Linux on
the same console closes those gaps, at the cost of losing the trigger: the fault
lives in a title's memory management under Sony's driver, and `amdgpu` is a
different driver.

So this track answers **"is the silicon sound?"**, not **"what does the title
do?"**. It is included because the answer came back unusually one-sided.

## Configuration

| item | value |
|---|---|
| image | Ubuntu 26.04.1, kernel 7.3.3 (`ps5-linux/ps5-linux-image`, `latest`) |
| PS5 patches present | `ps5_smu`, `ps5_sensors`, `ps5_cu_unlock` (kept at `0` = 36 CUs) |
| GPU carve-out | `vram.txt` = `0x180000000` (6 GiB), set as hex |
| ttm ceiling | `cmdline.txt` += `ttm.pages_limit=2621440` (10 GiB) |
| swap | `swapoff -a` for every run (zram would hide RAM pressure) |
| CPU boost | enabled (`cpufreq/boost=1`), resets to 0 at every boot |
| desktop | 1920x1080 (session switching and 4K120 provoke GPU page faults by themselves) |

Resulting layout: `amdgpu: VRAM: 6144M`, `8891M of GTT`, RADV device-local heap
`10023 MiB`, OS RAM `8891 MiB`.

## Harnesses

Both are small single-file Vulkan programs, written for this and kept on the
console under `~/vramtest` and `~/gfxstress`.

**`vramtest`** — compute shader doing indexed read/write over storage buffers.
Fills each element with a hash of its index, then re-reads and verifies. Reports
mismatched words. Overdraws nothing; it is a memory and addressing test.
`--churnbufs K` frees and reallocates K buffers per iteration, which exercises
allocation and page-table teardown rather than steady-state residency.

**`gfxstress`** — offscreen render at 1920x1080: a grid of quads, a depth buffer,
a texture fetched per pixel, then a full copy back and a **per-pixel** comparison
against values the CPU computes independently. The fragment colour is
`hash(x,y,seed) ^ texel(x,y)`, derived only from the pixel coordinate, so
overlapping draws cannot make the expected image ambiguous and overdraw can be
raised freely. This covers primitive assembly, rasterisation, texture sampling,
depth writes and render-target writes, none of which a compute shader touches.

## Results

Every run below reports zero mismatches and zero GPU faults.

| test | pool | duration | throughput | clock | temp |
|---|---|---|---|---|---|
| sustained fill/verify | 6 GiB | 10 min | 412 GB/s | 2047 MHz | 58-59 °C |
| churn, 512 MiB/iter | 6 GiB | 10 min | 118 GB/s | 500-2230 MHz | 44-52 °C |
| CPU + GPU | 6 GiB | 10 min | 400 GB/s | 1992 MHz | 58-63 °C |
| sustained fill/verify | **10 GiB** | 10 min | 410 GB/s | 2047 MHz | 58-59 °C |
| churn, 512 MiB/iter | **10 GiB** | 5 min | 262 GB/s | 1500-2230 MHz | 53-60 °C |
| CPU + GPU | **10 GiB** | 5 min | 400 GB/s | 2046 MHz | 58-60 °C |
| graphics, light | 1080p | 10 min | 374 Mpixel/s | 500 MHz | 45-51 °C |
| graphics, heavy | 1080p | 10 min | **4.0 Gpixel/s** | 2199 MHz | 63-64 °C, fan 94-100 % |

Totals from the two longest graphics runs alone: 1.17 million frames at 147,456
triangles each, about **172 billion triangles**, every verified pixel correct.

Ten GiB resident is **five times** the largest allocation the PS5 title heap
allowed. `stress-ng` reported 16/16 CPU workers passing under the combined runs.

### Register-level confirmation (UMR)

UMR reads GPU MMIO directly, including the VM hub's fault latch, which is an
independent check on a quiet `dmesg`.

| register | idle | under 4 Gpixel/s | after |
|---|---|---|---|
| `mmGCVM_L2_PROTECTION_FAULT_STATUS` | 0x00000000 | **0x00000000** | 0x00000000 |
| `mmGRBM_STATUS2` | 0x00000008 | **0x52130008** | 0x00000008 |

`GRBM_STATUS2` changing proves the GPU was genuinely working at the moment the
fault register read zero. On the PS5 OS, the same console latches a GPU page
fault within 2-16 minutes of running a retail title.

## Established

- **The APU sustains far heavier memory and graphics load than any title
  reaches, without a fault.** 10 GiB resident, 410 GB/s, 172 billion triangles,
  4 Gpixel/s, 16 CPU threads, repeatedly, for up to ten minutes.
- **The GPU reaches and holds its full clock** (2199-2230 MHz observed), and the
  kernel's fan curve controls the fan correctly (0 % to 94-100 % as temperature
  crossed 45-64 °C).
- **The VM page-fault latch stays clear** under that load, measured directly in
  hardware rather than inferred from logs.
- **Buffers can be allocated well past the carve-out.** `vram.txt` is a residency
  hint: 6 GiB allocated and verified on a 512 MB carve, via GTT, at the same
  throughput, because GTT on this console is the same GDDR6.

## Indicated

- **Marginal GDDR6 is now poorly supported.** Three independent stacks (payload
  pattern tests, Sony's QA inspection, `amdgpu` under 4 Gpixel/s graphics and
  10 GiB residency) fail to provoke it.
- **The fault is more likely in the PS5 graphics stack than in the silicon** —
  firmware or UMD page-table handling that `amdgpu` does not share — because
  quantity of load does not reproduce it while a title reproduces it in minutes.
- **A defect that only Sony's driver provokes** remains possible: different clock
  and voltage states, or different memory placement, could reach a state this
  driver never enters.

## Unreachable by this method

- **The trigger.** No Linux workload reproduces the title fault; that is not a
  negative result about the hardware, it is a missing capability of the method.
- **Power draw.** `hwmon` exposes temperature and clock but no `power1_input` on
  this image, so none of these runs has a wattage figure. The PS5-side
  comparison (~197 W at fault, 274 W in Sony's max-load test) has no Linux
  counterpart, which limits how directly the loads compare.
- **Sony's driver.** GNM/AGC, the PS5 UMD and its firmware are absent by
  definition; anything that depends on them cannot be tested here.
- **VRAM bad pages.** The `ras/` directory is not exposed on this kernel, so
  there is no bad-page counter; fill-and-verify is the substitute.

## Concurrency, transients, submission rate, copies, and EDC

Every test above holds one context in steady state. A title does neither: it runs
several address spaces, it transitions between idle and load constantly, and it
submits work in small bursts. This suite covers those, and reads the GPU's
error-detection counters around each phase.

### Results

| phase | what it does | duration | result |
|---|---|---|---|
| 1 | **four concurrent contexts** (2 graphics + 2 compute), each its own address space | 8 min | 0 mismatches, 2090 MHz, 62 °C |
| 2 | **load oscillation**, 3 s load / 3 s idle, 100 cycles | 10 min | 0 mismatches across 100 transitions |
| 3 | **submit-rate churn**, 1 MiB buffers, ~1024 submissions per iteration | 5 min | 7,380 iterations (~7.6 M submissions), 50 GB/s, 0 mismatches |
| 4 | **copy path**, 2 GiB chained through 32 buffer copies per iteration | 5 min | 13,894 iterations, 193 GB/s, 0 mismatches, 2191 MHz |

Phase 1 matters most: it is the only configuration where the GPU reloads page
tables underneath running work, because four processes hold four independent
address spaces. Phase 2 is the only one that leaves steady state, so it is the
one that could catch a clock or voltage transition problem.

### EDC and fault counters

Read with UMR before the suite and after every phase. Correctable memory errors
are exactly what a marginal-DRAM theory predicts and no pass/fail test can see.

| register | what it counts | baseline | after 4 phases |
|---|---|---|---|
| `mmGCVM_L2_PROTECTION_FAULT_STATUS` | GPU page faults | 0x00000000 | **0x00000000** |
| `mmGCEA_EDC_CNT` | GC memory correctable EDC | 0x00000000 | **0x00000000** |
| `mmGCEA_EDC_CNT2` | GC memory correctable EDC | 0x00000000 | **0x00000000** |
| `mmGC_EDC_OVERFLOW` | EDC counter overflow | 0x00000000 | **0x00000000** |
| `mmCP_GFX_ERROR` | command processor error | 0x00000000 | **0x00000000** |
| `mmCPC_UTCL1_ERROR` | CP translation error | 0x00000000 | **0x00000000** |
| `mmMMEA0_EDC_CNT` | MMHUB memory correctable EDC | 0x00000000 | **0x00000000** |

(`mmGCEA_ERR_STATUS` reads 0x00000300 at baseline and is unchanged throughout —
static configuration bits, not an error count.)

Across roughly 30 minutes of concurrent, oscillating, submit-heavy and
copy-heavy load, the memory subsystem never logged a single correctable error.

### SDMA is not reachable from Vulkan here

RADV on this APU exposes graphics+compute, video decode, video encode and
sparse queue families — but **no transfer-only family**, so the SDMA engines
cannot be driven from Vulkan. Phase 4 exercises the copy path on the GFX ring
instead. The DMA engines remain the one GPU block this track has not loaded.

### Harness note

The copy mode initially reported every word wrong. That was a harness bug, not
hardware: a single descriptor set was updated twice while recording the command
buffer, so the fill dispatch resolved to the destination buffer and the copy
chain then overwrote it. Two descriptor sets, and it passes at 193-202 GB/s.
Worth stating because the failure looked exactly like corrupt memory.

## Pitfalls that cost time (all application bugs, none hardware)

1. **RADV segfaults instead of erroring** when a compute shader uses a descriptor
   set or push-constant block the pipeline layout does not declare: SIGSEGV at
   `+0xb0` inside `libvulkan_radeon.so`, no output at all because stdout is
   buffered. Cause is always a copied `VkPipelineLayoutCreateInfo` with
   `setLayoutCount` left at 0.
2. **Readback buffers must be `HOST_CACHED`.** A host-visible buffer that lands
   in write-combined memory made a graphics test run at 6 frames in 5.8 s;
   selecting a cached type gave 942 frames in 5 s. It looks exactly like a dead
   GPU.
3. **Per-frame verification makes a graphics test host-bound.** Comparing 2
   Mpixels per frame capped throughput near 170 fps with the GPU at 500 MHz and
   50 °C. Drawing 32 frames per submit and verifying the last reached 4 Gpixel/s
   at 64 °C. Judge load by temperature and clock, not frame rate.
4. **Full-memory churn is allocation-bound.** Freeing and reallocating 6-10 GiB
   costs ~0.68 s per round against ~30 ms of GPU work, leaving the GPU idle. Churn
   a slice (512 MiB of a 10 GiB pool) instead.
5. **`vram.txt` is hex bytes.** A decimal value gives a black screen at boot.
   6 GiB = `0x180000000`, 8 GiB = `0x200000000`.

## Reproducing

Boot configuration and recovery procedure: `~/ps5-linux-runbook.md` on the
console (also kept outside the repo). The harnesses build with
`glslangValidator` + `g++ ... -lvulkan`; UMR needs a source build and two
PS5-specific adjustments (force `-f cyan_skillfish`, since no database entry
exists for `did 0x13fc`, and substitute the missing `dcn_2_0_3.reg` display file
so the database loads).
