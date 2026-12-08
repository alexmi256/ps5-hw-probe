# Findings so far

**Status: 2026-12-07.** This is the stable summary of what the payloads have
established, what they have ruled out, and what the method cannot reach. It is
not the chronology. The chronological record, including the wrong turns, is
[`06-investigation-log.md`](06-investigation-log.md); the operator instructions
are [`08-runbook.md`](08-runbook.md).

Every hardware result below was recorded on firmware **13.60** on the failing
console (`192.168.8.170`) on 2026-12-06 or 2026-12-07, unless the row says
otherwise. The crash records in [§5](#5-what-the-crash-records-show) predate the
payloads and are not dated in the source.

## How to read the grades

- **Established** — repeated, instrumented, with a transcript or log line.
- **Indicated** — the evidence points one way, but it is a single observation or
  an inference from one. Not strong enough to treat as a hardware verdict.
- **Unreachable by this method** — a limit of payload testing, not a statement
  about the hardware.

## Summary

| area | strongest result | coverage | grade |
|---|---|---|---|
| System RAM (CPU side) | 2 GiB rewritten and verified for one hour: 304,942,678,016 bytes, `pass=141`, `errors=0` | 2048 MiB, 12.5 % of 16 GiB | **established** for the allocation tested |
| System RAM allocator ceiling | one direct allocation tops out at 4 GiB (8 GiB gives `obtained_mib=0`); four 2 GiB requests yield three | 6144 MiB, 37.5 % of 16 GiB | **established** as an allocator ceiling, not a memory result |
| VRAM (GPU side) | 32 MiB verified clean for 10 minutes: 14,419 dispatches, 483,821,355,008 bytes, `mismatches=0` | 32 MiB, 0.2 % of a 16 GiB package | **established** for payload-sized allocations |
| AGC packet path | one submission with hundreds of `WRITE_DATA` packets stalled inside `sceAgcDriverSubmitDcb`; a second small packet submission returned 0 and never executed | n/a (command path) | **established** as a failure of the packet design, not a hardware verdict |
| AGC compute path | 4/4, 8/8 and 14,419/14,419 compute dispatches completed; castation's texture triangle verified 65,536/65,536 pixels | 32 MiB surface at most (0.2 %) | **established** |
| Thermal | 17 die sensors peaked at 51–53 °C with a 6–7 °C spread and fan at 100 %; cold room did not change time-to-fault | n/a (whole-die sensors) | **indicated** that thermal is not the cause |
| Crash records | `0xa0d0c005` page faults in both directions across two titles, with impossible virtual addresses | n/a (title allocations) | **indicated** that the fault is in address translation or the memory holding it |
| 64 MiB VRAM allocation | `0x80020023`; the ladder fell back to 32 MiB | 32 MiB, 0.2 % | **unreachable by this method** beyond 32 MiB |
| First-party max-load diagnostic | QA Inspection Max Load: mean 274.3 W, peak 284.5 W for 10.5 min, no faults; GDDR6 Inspection: mean 111.4 W | n/a (whole-console telemetry, not a memory window) | **established** for the load levels measured |
| Control: a light title | PPSA04354 ran 54.8 min at mean 55.5 W (45.3-58.6), 36-39 C, GPU domains at 2.230 GHz, no fault | 1 title, ~1 hour | **established** |
| Power at fault | 1 Hz recorder, 10 s before a genuine `0xa0d0c005` fault: 196.5-199.0 W, mean 197.6 W, slope +0.12 W/s. `PPSA01748`: four captures at 197.6 / 200.5 / 200.9 / 201.7 W mean; `PPSA38500`: two at 216.5 and 218.2 W mean | 6 captures, 2 titles | **established** for these titles and loads |
| Output resolution vs load | GotG at 720p output drew 199.3-201.3 W, the same as its default 197-218 W, and still faulted (2.2 min) | 1 title | **established** that output resolution does not reduce the workload |
| Title GPU path | A Vulkan title (PPSA99130, RADV/AGC) ran all 16 samples clean: 36.3-66.0 W per sample, 0 faults | 1 title, 16 samples | **established** |
| Our own stress title | 106.8 min capture, 5,220 samples above 200 W, peak 257.1 W, 72 C, GPU clock 2.000-2.230 GHz, 0 faults; 2048 MiB/s allocation churn for 414 rounds with 0 failures | up to 2048 MiB per allocation, 2048 MiB/s churn | **established** that these levels do not reproduce the fault |

Coverage is the window a result actually tested, not a verdict on the package.
The multi-segment and multi-region payloads added in #56 have been run: the RAM
ceiling reached **6144 MiB (37.5 %)** and verified clean, and the flexible-memory
probe and soak added in #58 were run too - they failed (section 1), which is why
the figure did not improve. The 4 GiB/6 GiB direct-memory ceiling is a measured
allocator limit, not a clean-run coverage row.

---

## 1. System RAM

`ram-pattern` and `ram-soak` exercise GDDR6 through the CPU's mapping. PS5
system RAM is GDDR6, so this is the same silicon the GPU reads, but it is not the
GPU's view of it (`01-evidence.md:112-145`).

### Established

| run | parameters | coverage | result | source |
|---|---|---|---|---|
| `ram-soak` 1 h | 2048 MiB, 3600 s, `mode=all`, `tick_s=60` | 2048 MiB, 12.5 % | `bytes=304942678016 verified=304942678016 seconds=3600 pass=141`; `errors=0`; `RESULT: PASS` | #19; `01-evidence.md:119-126` |
| `ram-soak` 60 s | 256 MiB, 60 s, `mode=mixed` | 256 MiB, 1.6 % | 40.8 GB, 648 MiB/s, 0 errors | `01-evidence.md:118`; #5 |
| `ram-pattern` run 1 | 512 MiB, 4 passes, 4 patterns, seed 24242 | 512 MiB, 3.1 % | 8 GiB of writes verified (512 MiB × 4 × 4), 0 mismatches | `01-evidence.md:114-117`; #4 |
| `ram-pattern` run 2 | 2048 MiB, 2 passes, 4 patterns, seed 24242 | 2048 MiB, 12.5 % | 16 GiB of writes verified (2048 MiB × 2 × 4), 0 mismatches | `01-evidence.md:117`; #4 |

The one-hour run is the one that carries weight: the whole 2 GiB buffer was
rewritten and re-verified through all four patterns for an hour, with the byte
counter and the completed-pass counter both printed (`01-evidence.md:121-126`;
#19). `pass` counts only sweeps the payload judged complete; `bytes` includes
the work in the final, deadline-cut sweep
(`payloads/ram-soak/src/soak.c`), so the two counters are not expected
to be exact multiples of each other. No recorded console run has reported a
single mismatched word on the CPU side.

Every row above is a **12.5 %-or-less window**, and all of them sit at the start
of the allocator's address space. `ram-soak` accepts `segments` (1..8) and
`segment_mib` (1..4096) and reports `coverage_mib=` / `coverage_pct=`; the
`ram-soak-1h-full.conf` profile asks for four 2048 MiB segments.

The direct-memory ceiling was measured on hardware on 2026-12-07, before the
flexible-memory work: a single `sceKernelAllocateDirectMemory` allocation tops
out at **4 GiB** (an 8 GiB request returns `obtained_mib=0`), and four 2 GiB
segments yield only three (`segment=3 alloc=0xffffffff obtained_mib=0`). That
is **6 GiB, 37.5 % of 16 GiB** — the largest direct window measured, not a
clean result over 6 GiB. The previous plan's 8192 MiB (50.0 %) figure assumed
all four 2 GiB segments would allocate; the fourth is refused.

### Flexible-memory pool (issue #58)

`mem-probe` reports `sceKernelGetDirectMemorySize`,
`sceKernelConfiguredFlexibleMemorySize`, `sceKernelAvailableFlexibleMemorySize`
and the result of one 256 MiB `sceKernelMapFlexibleMemory` map/release, one
value per line and then `RESULT:`. It allocates nothing permanent. Run it
first: it is the measurement that says whether a following flexible soak has a
budget at all.

`ram-soak` now accepts `pool=direct|flexible` (default `direct`) and
`chunk_mib` (default 256, clamp 16..1024). With `pool=flexible` it maps at most
`segments` chunks, each `chunk_mib`, stopping at the first refusal or after
`seconds`; the mapped chunks are tested with the same pattern modes and released
with `sceKernelReleaseFlexibleMemory` on every exit path. `configs/ram-soak-1h-flexible.conf`
is 8 x 256 MiB, so its ceiling is **2048 MiB (12.5 %)** if all eight chunks map,
and the summary prints the smaller figure it actually reached.

**Measured on the console (FW 13.60).** `mem-probe` reports
`configured=8192 MiB`, `available=8159 MiB`, one 256 MiB map/release succeeding,
and `direct_memory_size=0`. Two flexible soaks then failed in a way that is
itself the result:

| request | outcome |
|---|---|
| 8 x 1000 MiB (8000 MiB) | blocked on the first chunk, **no `chunk=` line at all**; kernel `FMEM allocation timeout` + `LOW FMEM` every 20 s; `ftpsrv` and `ps5-exporter` both died; swap climbed |
| 6 x 1000 MiB (6000 MiB, fresh boot) | blocked on the first chunk; `LOW FMEM timed-out 426 pages` |
| 8 x 2048 MiB direct (comparison) | 3 segments obtained = **6144 MiB, PASS**, 30 418 927 616 B written, 30 064 771 072 B verified, 0 errors |

So `AvailableFlexibleMemorySize` is not headroom: asking for 8000 MiB of an
8159 MiB pool starves the system it is meant for. A large flexible chunk blocks
rather than failing, which hangs the payload inside
`sceKernelMapFlexibleMemory`. **Coverage stays at 6144 MiB (37.5 %) reached
through the direct path**; the flexible pool cannot beat it, because `segments`
is clamped at 8 and a small enough chunk (256 MiB) tops out at 2048 MiB
(issue #67).

### Indicated

- A plain cell-level or address-aliasing fault in the CPU-visible allocation is
  not present. The four patterns are aimed at different failure modes
  (`02-architecture.md:51-60`), and all four stayed clean.
- This does **not** mean "the memory is fine". The crash evidence is GPU page
  faults in both directions, and page tables are not cells. A translation table
  the GPU reads wrongly is invisible to a CPU fill and verify
  (`01-evidence.md:128-145`).

### Unreachable by this method

- Only memory the payload can allocate is tested. The recorded 2 GiB is 12.5 %
  of a 16 GiB console (`configs/README.md`, "Memory coverage").
- The multi-segment path raises the ceiling only to what the operating system
  will hand out: measured, three of four 2048 MiB direct segments (6144 MiB,
  37.5 %). `ram-soak-1h-full.conf` still asks for four and reports the segment
  the OS refuses; it never turns a partial run into a 50 % result.
- `ram-pattern` clamps `size_mib` to 2048 (`payloads/ram-pattern/src/config.h`).
  `ram-soak` clamps `segment_mib` to 4096 and `segments` to 8, but the recorded
  runs above all used a single 2048 MiB region. The 4 GiB single-allocation
  ceiling and the 6 GiB three-segment figure have no stored transcript in this
  document yet; they are the measured context for #58, not a clean-run row.
- The flexible pool is bounded by the configured `segments` and `chunk_mib`,
  not by "all remaining memory". A clean flexible run says something about the
  chunks the kernel actually mapped, and the log's `chunk=` / `release=` records
  are the authority for how much that was.
- Offset rotation (`offset_step_mib`, `run_index`) moves the start of each
  allocation between runs, so successive clean runs need not land on the same
  pages. It does not give the payload a physical address or reach memory the OS
  keeps.
- The tests address virtual memory. They cannot read physical addresses, the
  memory controller's own state, or the pages that hold GPU page tables and
  descriptors.

---

## 2. VRAM

`vram-pattern` allocates a direct-memory region, has the GPU fill it with a
compute shader, fences on a GPU-written completion marker, then verifies every
32-bit word from the CPU (`02-architecture.md:86-186`). Each dispatch rotates
the pattern seed and rewrites the CPU prefill, so an earlier round cannot satisfy
a later one (`payloads/vram-pattern/src/main.c`).

### Established

| run | parameters | coverage | result | source |
|---|---|---|---|---|
| single dispatch | 1 MiB | 1 MiB, 0.006 % of a 16 GiB package | `fence_us=1117 mismatches=0`; `RESULT: PASS` | #35 |
| single dispatch | 4 MiB | 4 MiB, 0.02 % | `fence_us=1112 mismatches=0`; `RESULT: PASS` | #35 |
| four dispatches | 1 MiB each, re-seeded each round | 1 MiB, 0.006 % | `dispatches=4 completed=4 mismatches=0 submit_errors=0 fence_timeout=0` | #35 |
| baseline | 8 dispatches × 4 MiB | 4 MiB, 0.02 % | `completed=8 mismatches=0`, fence flat at **1114–1121 µs**, 32 MiB written and verified in total | #38, baseline comment |
| size sweep | 8, 16, 32 MiB | 8/16/32 MiB, 0.05/0.1/0.2 % | all allocated; `mismatches=0`; fences 2229, 1119 and 2254 µs respectively | #38, size-sweep comment |
| 64 MiB request | one dispatch | 32 MiB actually allocated, 0.2 % | allocation `rc=0x80020023`; ladder fell back to 32 MiB; `fence_us=3270 mismatches=0` | #38, size-sweep comment |
| 10-minute soak | 32 MiB, `verify_every=1`, every dispatch verified | 32 MiB, 0.2 % | `dispatches=14419 bytes=483821355008 verified_bytes=483821355008 seconds=600 throughput_mib_s=769 mismatches=0`; `RESULT: PASS` | #38, soak comment |

The 32 MiB soak wrote and read back 483,821,355,008 bytes (about 484 GB) in
14,419 sequential submissions with zero mismatches. That is the strongest
GPU-side memory result in the repository — inside a 32 MiB window, which is
0.2 % of a 16 GiB package.

`vram-pattern` now accepts `regions` (1..16) and allocates that many separate
`size_mib` regions, reporting `regions=<obtained>/<requested>` and
`coverage_mib=`. `vram-multi-region-10m.conf` (8 × 32 MiB = 256 MiB, 1.6 % of
16 GiB by arithmetic) is the run that would answer whether the 32–64 MiB wall
is per allocation or global. That console run is **not yet recorded**; the
figures in this table remain single-region results.

Issue #58 adds `alloc=direct|main` (default `direct`). `main` calls
`sceKernelAllocateMainDirectMemory`; a `size_mib` above 32 also writes
`wall_mib=32-64 result=beaten|refused` with the allocation code. A 48 or 64 MiB
GPU-visible region that maps and verifies would move the recorded VRAM ceiling
above 32 MiB; a refusal is recorded as a refusal, not clamped away. No run with
`alloc=main` is recorded yet.

### Indicated

- The GPU's compute path writes and reads back correctly across its own
  direct-memory allocation, at least to 32 MiB, repeatedly and for ten minutes.
- The 64 MiB allocation failure is an allocator/policy limit, not a VRAM or
  submission fault. 32 MiB succeeds; 64 MiB is refused before any dispatch.
  The ceiling this exposes is between 32 and 64 MiB (#38).
- This is not a verdict on title-scale VRAM. A title allocates through a
  different path and can exceed what a payload obtains (#33, 04:08Z comment);
  the crash buffers are not the ones this test writes.

### Unreachable by this method

- Everything above 32 MiB of payload-allocated direct memory. The observed
  `0x80020023` on a 64 MiB request puts title-scale allocation out of reach
  without a different delivery path (#38). The multi-region path can raise the
  aggregate to 16 × 64 MiB if the allocator allows it, but each region is still
  a payload-sized direct-memory allocation, not a title's resource heap.
- A payload does not know the VRAM total, so its summaries print
  `coverage_mib=` without a `coverage_pct=`. The percentage figures in this
  table use a 16 GiB package denominator only for comparison, and say so.
- The title's render-target, presentation and VideoOut path. `vram-pattern`
  exercises a compute dispatch into its own allocation, not the buffers a game
  presents.
- No completed 1-hour or 8-hour `vram-pattern` run is recorded. The one-hour run
  announced in #38 has no result in the thread, and `08-runbook.md:848-851`
  records the long GPU soak as unrun. That is an evidence gap, not a hardware
  finding.
- **A Linux install on the same console reaches what this list cannot.** With
  `amdgpu` the GPU holds 10 GiB resident (5x the title heap), runs at its full
  2.2 GHz clock, and exposes the VM fault latch for direct reading. The ceiling
  described above is a limit of the payload method, not of the hardware. See
  [`10-linux.md`](10-linux.md).

---

## 3. AGC: packet path vs compute path

AGC can be driven from a payload. That was the Q2 question in
`00-brief.md:58-63`, and it is settled: a payload can `dlopen` the AGC modules,
initialise AGC, and submit GPU work without a title package. The path that
works is a compute dispatch. The path that did not work was filling memory with
`WRITE_DATA` packets.

### Established

- **One AGC submission works.** On firmware 13.60, `gpu-smoke` loaded
  `libSceAgc.sprx` and `libSceAgcDriver.sprx`, `agc_init=0x00000000`, allocated
  and mapped 1 MiB of direct memory, submitted a `WRITE_DATA` pair, fenced in
  **15.5 ms**, and read the value back exactly (`01-evidence.md:151-167`; #7).
- **The compute path works, independently too.** On this console, castation's
  `gpu-triangle.elf` ran a compute shader, verified
  `triangle: mismatches=0/65536 GPU_TEXTURED_TRIANGLE_CONFIRMED`, and registered
  and flipped a VideoOut frame (#33, 04:08Z comment; `07-agc-spike.md:231-235`).
- **Repeated compute submissions work.** Four 1 MiB dispatches completed
  (#35), eight 4 MiB dispatches completed (#38), and a ten-minute soak completed
  14,419 dispatches (#38).
- **`sceAgcSuspendPoint` is required after every accepted submit.** Without it,
  only the first submission in a process executes: `gpu-smoke iterations=4`
  fenced on iteration 0 in 13 ms, while iterations 1–3 returned 0 from
  `sceAgcDriverSubmitDcb` and never wrote (`02-architecture.md:107-119`;
  `06-investigation-log.md:240-264`).
- **The packet path failed.** A `vram-pattern` run at 8 MiB with 256 markers
  stopped inside `sceAgcDriverSubmitDcb`: the log ended at `cmd=map=0x00000000`,
  produced no further records, and the payload stayed resident (#26). In a
  separate `gpu-smoke iterations=2 strategy=plain` run, iteration 0 fenced and
  read back, while iteration 1 returned `submit=ok` (0) and never executed;
  the fence timed out at 2,000,117 µs and the readback was the CPU's complement
  (#33, 04:08Z comment).
- **Calling the suspend point was necessary but not sufficient for the packet
  path.** With the call in the right place, iteration 0 still fenced and
  iteration 1 still produced nothing (#29; #32).

### Indicated

- The packet path is a limitation of our probe design, not a verdict that the
  console cannot accept packets. A single `WRITE_DATA` pair works (#7), and the
  same console executes a compute shader and VideoOut from a payload (#33).
- The packet path was abandoned because a `WRITE_DATA` packet writes four bytes,
  so a real fill needed hundreds of packets in one submission, and that
  submission did not execute (#26; #35; #37). The compute path replaced it.
- The exact cause of the packet-path stall/drop was **not** isolated. #26 added
  `batch=1` and a watchdog, but #27 records that `batch=1` had no console run;
  the design was then replaced rather than diagnosed (#35).

### Unreachable by this method

- The driver's internal ring state, suspend-point retirement, and why a second
  packet submission is accepted then dropped. The payloads can observe return
  codes and fences, not the ring's internal state.
- A title's submission pattern. The compute path proves execution, not that a
  payload reproduces the games' command stream.

---

## 4. Thermal

### Established

- 17 die sensors (`soc0`–`soc15`, `cpu`) peaked at **51–53 °C** with a
  **6–7 °C spread** across the die; fan duty was 1.0 for the whole run
  (`01-evidence.md:79-85`; `06-investigation-log.md:104-117`).
- The 10 s before a genuine `0xa0d0c005` fault was sampled at 1 Hz by the fault
  recorder: **196.5-199.0 W** (mean **197.6 W**, slope **+0.12 W/s**), CPU
  **49 → 56 °C** (slope +0.57 °C/s), clock domains 20 and 25 at 2.22 GHz with no
  drop event. Three later captures of the same title ran at **200.5 / 200.9 /
  201.7 W** mean, and two captures of a second title (`PPSA38500`) at **216.5 /
  218.2 W** mean - six captures across two titles, none with a power sag.
  The **104-131 W** figures quoted earlier were `metrics.prom` snapshots read
  after the title had been torn down: post-mortem samples, not load
  ([§8](#8-fault-recorder-issue-57); `captures/recorder/fault-20261207T140102Z`).
- GPU boost held about 2.1 GHz to the last pre-fault sample. Snapshots *after*
  the fault show the rail falling (98 W → 30 W, 2.23 GHz → 1.80 GHz); the 98 W
  is itself a post-fault sample, not pre-fault load, and the sequence is the
  title's load disappearing, not a power failure (`01-evidence.md:83-84`;
  `06-investigation-log.md:111-113`).
- Moving the console to a colder room did not change the time to fault
  (`01-evidence.md:85`; `06-investigation-log.md:114`).
- There is no temperature data in a coredump (all 28 `PT_NOTE` sections were
  checked) or in the kernel log. Any thermal claim must come from exporter
  metrics captured across the hang (`01-evidence.md:77`;
  `06-investigation-log.md:97`, `214-215`).

### Indicated

- Thermal and liquid-metal replacement are not implicated in the recorded
  crashes: there is no hotspot, no ramp, no throttling at full power, and the
  failure time did not move when the console was cooled.
- This is an absence-of-evidence result. It does not prove the console can never
  overheat under a different workload, only that these crashes did not coincide
  with a thermal signature.

### Unreachable by this method

- The payloads do not measure die temperature. Temperature evidence comes from
  `ps5-exporter` on :9100, not from `ram-*` or `vram-*`.

---

## 5. What the crash records show

### Established

- **Two crash modes.** Mode A is a clean app crash: the title dies, the console
  shows `CE-108255-1`, and the console stays up. Mode B is a hard freeze: no
  dialog, power-button hold required, and the southbridge then logs
  `80C00140` — the forced power-off, **not** the fault
  (`01-evidence.md:8-18`; `06-investigation-log.md:21-40`).
- **The southbridge was silent for clean crashes.** After clearing the errlog
  and triggering Mode A crashes without touching the power button, the log
  stayed empty. No power-sequence event, no APU halt, no kernel panic; the OS
  survived every one of those crashes (`01-evidence.md:87-97`;
  `06-investigation-log.md:119-143`).
- **On 13.60, six crashes in two titles were all `0xa0d0c005`
  `GPU_FAULT_PAGE_FAULT_ASYNC`.** The fault word was stable per direction:
  GTA VI writes used permission `0x5`, raw `0x00141051`; Guardians of the
  Galaxy reads used permission `0x3`, raw `0x00101031`
  (`01-evidence.md:36-63`).

  | title | access | permission | raw fault word | fault VA |
  |---|---|---|---|---|
  | GTA VI | Write | `0x5` | `0x00141051` | `0x148f47a000` (82 GiB) |
  | GTA VI | Write | `0x5` | `0x00141051` | `0x14a2488000` (82 GiB) |
  | GTA VI | Write | `0x5` | `0x00141051` | `0x11a2650000` (70 GiB) |
  | Guardians of the Galaxy | Read | `0x3` | `0x00101031` | `0x20810000` (0.5 GiB) |
  | Guardians of the Galaxy | Read | `0x3` | `0x00101031` | `0x1a88000` (26 MiB) |
  | Guardians of the Galaxy | Read | `0x3` | `0x00101031` | `0x43c900004000` (69,412 GiB) |

- Time to failure ranged from **3.5 s to 227.9 s**. `REMAP err:0` appeared in
  every block, so the driver's remap step reported no error of its own
  (`01-evidence.md:61-63`).
- **On 12.00 the dominant family was different.** The kernel log recorded
  `0xa0d0c00c` (`GPU_FAULT_SUSPENDPOINT_TIMEOUT_IN_RUN_ASYNC`) and its SUSPEND
  variant `0xa0d0c00d`, with `suspendPoint() is not called for 45 seconds` and
  `Killing Shell UI since HP3D has timed out`. One title also produced
  `SIGSEGV` / page fault / `copyin: nonsleeping lock`
  (`01-evidence.md:20-34`; `06-investigation-log.md:56-75`).

### Indicated

- The GPU is being handed addresses its page tables do not map, in **both
  directions**, across two unrelated titles. A single title writing a bad
  pointer cannot explain both directions across two engines
  (`01-evidence.md:47-70`).
- One fault VA, `0x43c900004000` (69,412 GiB), is not plausible as an
  allocation. A game does not compute a pointer into the tens of terabytes; a
  corrupted descriptor or page-table entry does (`01-evidence.md:57-59`).
- The reading that fits is the address-translation path — page tables,
  descriptors, or the memory holding them — not one title's buffer arithmetic
  (`01-evidence.md:65-70`). That is an inference, not a direct measurement.

### Unreachable by this method

- These records cannot say whether the bad translation originates in the system
  RAM backing the tables, in the GPU's translation logic, or in the driver/ring.
  Separating those is the open question in [§7](#7-open-questions).

---

## 6. Prior-art corrections

These are places where an earlier reading, in this repository or in another
project, would point the next person in the wrong direction.

### Established

- **castation's 32 MB timeout is not a property of this hardware.** Their
  `gpu_memory.cpp` records that 32 MB made every submission time out. On this
  console 32 MiB fills and verifies with `mismatches=0` (2254 µs for one
  dispatch), and a ten-minute soak at 32 MiB completed 14,419 dispatches with
  `mismatches=0` (#38, size-sweep and soak comments; `02-architecture.md:151-156`).
  Do not inherit their ceiling as a fact.
- **"Only the first GPU submission executes" was our own missing call.** The
  harness submitted and polled but did not call `sceAgcSuspendPoint`. Submission
  0 fenced and read back; submissions 1–3 returned 0 and never wrote. It was
  briefly read as a possible hardware fault in the command/completion path; it
  was not (`06-investigation-log.md:240-264`; `02-architecture.md:107-119`).
- **"The reference implementation stalls at round 2 too" was withdrawn.** The
  castation `gpu_repeat` log showed `repeat: completed=0/300`, not a stall at
  round 2. The earlier empty log was buffered output from a process that had not
  flushed. The reference therefore neither confirms nor refutes our
  second-submission stall (#33, 04:05Z comment).
- **The packet path was replaced, not blamed on the console.** A single
  `WRITE_DATA` pair works; hundreds per submission did not. The compute path was
  adopted because it is proven, not because the hardware was declared broken
  (#35; #37).

### Indicated

- The packet-path failure is a probe/design limitation. The same console runs a
  compute shader and VideoOut from a payload (#33), so "the GPU cannot accept
  our packets" is not a hardware conclusion.

---

## 7. Open questions

The central question is still: **is the fault bad system RAM backing a
GPU-mapped buffer, GPU address translation, or a driver/ring defect?** The
current tests bound it; they do not separate it.

| question | what the evidence already says | evidence that would separate it |
|---|---|---|
| **Bad system RAM backing a GPU-mapped buffer** (including page tables/descriptors) | CPU fill/verify is clean over 2 GiB (12.5 %; #19); GPU compute fill/verify is clean over 32 MiB (0.2 %) for ten minutes (#38). But page tables are not cells (`01-evidence.md:128-145`). | Verify the memory that actually holds GPU page tables and descriptors, not just payload buffers. Correlate a fault VA with a physical page. Show corruption following a physical page across allocations, or a CPU pattern failure in the allocator's table pages. A title-scale allocation through a native app would also reach memory the payload cannot. |
| **GPU address translation** (page tables, descriptors, or the memory holding them) | Faults occur in both directions, the raw word is stable per direction, one VA is 69,412 GiB, and `REMAP err:0` (`01-evidence.md:36-70`). The compute path translates 32 MiB correctly (#38). | Inject a deliberately bad descriptor or page-table entry and compare its fault with the games' fault. Dump and compare page-table entries for a fault VA. Run a GPU-side pattern over the exact buffer and VA a title used, at title scale. A known-good console would show whether the same page-table state faults. |
| **Driver/ring defect** | 14,419 compute submissions completed in ten minutes with no fault (#38), and the first-party Max Load module sustained 274.3 W mean for 10.5 min with no fault (§9). The old packet path dropped/stalled on a second submission (#33), and the games crash independent of workload intensity (`01-evidence.md:99-108`; `06-investigation-log.md:156-171`). | Reproduce the games' submission sequence, or run a native title under instrumentation, and capture the ring/suspend state at the fault. Run the 1-hour/8-hour compute soak to see whether sustained traffic alone eventually stalls. Compare driver return codes and suspend-point state on a known-good console. |

One discriminator is worth stating plainly: a fault that follows a **buffer**
across CPU and GPU access points at the cells; a fault that follows an
**address** across buffers points at translation; a fault that appears only with
a **title-like submission sequence** points at the driver/ring.

The first-party max-load result in [§9](#9-first-party-diagnostics-qa-inspection-app)
is evidence already in hand, not a test still to run. The console sustained
274.3 W mean and 284.5 W peak for 10.5 minutes with no fault, while titles fail
at 197–218 W. For the load levels measured, that excludes power delivery, VRM,
cooling/thermal throttling and SoC arithmetic at maximum APU load as
explanations for those crashes. It does not choose between the three rows above:
a console can pass a compute/power load and still hand the GPU a bad address.

### Other outstanding evidence

- No completed 1-hour or 8-hour `vram-pattern` run is recorded (#38;
  `08-runbook.md:848-851`). The ten-minute soak is established; the long soak is
  not.
- `gpu-soak` has no hardware run recorded (`08-runbook.md:779`; #23). It is the
  test that would separate "fails at rest" from "fails after sustained
  submissions" on the packet path, but the compute path has now supplied the
  sustained-submission evidence instead.
- `ram-pattern` has no run above 2 GiB. Its clamp is 2048 MiB
  (`payloads/ram-pattern/src/config.h`), so a 4 GiB run requires a code or
  configuration change. `ram-soak`'s multi-segment profiles are the intended
  route past that single-allocation window and have not been run on the console
  yet.
- The multi-segment RAM (`ram-soak-1h-full.conf`, 4 × 2048 MiB) and
  multi-region VRAM (`vram-multi-region-10m.conf`, 8 × 32 MiB) profiles are
  implemented and host-tested but have **no console transcript**. They need a
  run before their coverage figures can move out of this section.
- The flexible-memory path (`payloads/mem-probe`, `ram-soak` with
  `pool=flexible`, `ram-soak-1h-flexible.conf`) is implemented and host-tested
  but has **no console transcript**. Run the probe first and use its
  `available_flexible_memory mib=` line to choose `chunk_mib`; do not assume the
  profile's 2048 MiB ceiling was reached.
- The `vram-pattern` `alloc=main` wall run (`size_mib=48` or `64`, one region)
  has no transcript. The existing 32 MiB clean soak remains the ceiling until
  a larger region both allocates and verifies.

---

## 8. Fault recorder (issue #57)

**Grade: established** for the captures recorded.

`tools/fault-recorder.py` samples `ps5-exporter` at 1 Hz and streams the kernel
log across a real title run, so a crash can be bracketed in time instead of
timed by hand. Five captures were recorded on firmware 13.60 on 2026-12-07, all
on the same title and all ending in `0xa0d0c005` / `Unmapped page access`.

The first, `captures/recorder/fault-20261207T140102Z`, bracketed the fault within
one sample. In the 10 s before it:

| metric | value |
|---|---|
| power | min **196.5 W**, mean **197.6 W**, max **199.0 W**, slope **+0.12 W/s** |
| CPU temperature | **49 → 56 °C**, slope **+0.57 °C/s** |
| SoC clocks (domains 20, 25) | **2.22 GHz**, +/-0.18 % jitter, **0 drop events** |

The other five captures split by title: `PPSA01748` at **200.5, 200.9 and
201.7 W** mean, `PPSA38500` at **216.5 and 218.2 W** mean, each over its last
10 s, again with no power sag or clock drop. The older **104-131 W** figures were
`metrics.prom` snapshots taken after the game had exited; capture-time power had
already fallen, so they are post-mortem samples, not load. Measure load at fault
only with the recorder running during the title.

Taken together, these captures exclude power delivery and thermal throttling
for these crashes with numbers: there was no sag and no drop. They do not prove
the title crashed, which the klog match does, and they do not identify the
fault's cause. The recorder's hint is an observation with numbers, not a
verdict.

---

## 9. First-party diagnostics (QA Inspection app)

**Grade: established** for the load levels measured.

On firmware 13.60 on 2026-12-07, the console's own QA Inspection app
(`PPSA01385`) was run while `ps5-exporter` sampled at 1 Hz. Two inspection
modules were exercised, and only the console's telemetry was recorded (#65).
These are our measurements, not Sony's pass/fail criteria.

| module | duration | power | temperature | clocks / faults |
|---|---|---|---|---|
| GDDR6 Inspection | 5.2 min | 109.0–112.5 W, mean **111.4 W**, stdev 0.76 | 45 → 52 °C, plateau 50–52 °C | steady; none |
| Max Load Inspection ("Native Power Test") | 10.5 min | 240.1–284.5 W, mean **274.3 W**, max 284.5 W, 624/629 samples > 250 W | 55 → 79 °C, settled 75–78 °C | all domains up, none dropped; no faults |

For comparison, the same console fails in real titles at **197–218 W**, within
**3.5 s to 22.7 min** (five recorded crashes, `0xa0d0c005`). Max Load therefore
held 25–30 % more power than any failing title, for two orders of magnitude
longer.

That sustained measurement excludes, for this console and these load levels:

- power delivery and PSU capacity;
- VRM stability under sustained maximum load;
- cooling capacity and thermal throttling;
- SoC arithmetic stability at maximum APU load.

It corroborates the independent payload results in §§1–2. It does not separate
the remaining memory and address-translation hypotheses in
[§7](#7-open-questions): it is a load result, not a memory result.

### Caveats

- These are **our measurements of the console's telemetry**, not Sony's
  criteria. No first-party documentation is reproduced in this repository.
- `ps5_fan_duty_ratio` read **18.5 %** at 78 °C and never moved. That is not
  physically consistent with a stable 274 W, so treat it as a commanded value or
  an unreliable metric rather than an actual fan speed. Do not draw a thermal
  conclusion from it.
- Max Load is a compute/power test, not a memory test. GDDR6 Inspection is the
  memory module and it peaks at **112 W**, far below the regime where titles
  fail. Passing GDDR6 Inspection therefore does **not** cover title-scale GPU
  memory usage.

---

## 10. Load tests: control, title path and stress

**Grade: established** for the levels and durations measured; the fault was not
reproduced at any of them.

The question this section answers is narrow: can this console be loaded past the
point where real titles fail, with something we control? The titles fail at
**197-218 W** with GPU clock domain 20 at ~2.22 GHz, after 3.5 s to 22.7 min
(1 Hz recorder, [§8](#8-fault-recorder-issue-57); the older 104-131 W figures
were post-crash snapshots, not load).

The #50 power-targeted payloads reached about **40 W**, a factor of five below
the real load. That factor applies to the payloads, not to the project's current
capability: the Vulkan stress title below sustained **234-257 W**, so the old
"~40 W synthetic ceiling" is not a current limit.

### Established

- **A light title is a usable control.** `PPSA04354` (a 2D title) ran **54.8 min**
  at 45.3-58.6 W (mean 55.5), 36-39 C, with GPU domains 20 and 25 held at
  **2.230 GHz** throughout, and no fault. So a title can hold maximum GPU clock
  at a quarter of the failing power. (`captures/control-light`)
- **Output resolution is not a lever on the workload.** The failing title
  `PPSA01748` with output set to **720p** drew **199.3-201.3 W** - the same as
  its default-settings 197-218 W - held domain 20 at 2.22 GHz, and faulted after
  **2.2 min** at 200.9 W, 65 C, `VA 0x000000000189c000`. It renders internally
  and downsamples, so the setting changes the picture, not the work.
  (`captures/low-load/fault-20261207T203712Z`)
- **The title GPU path itself is sound.** A Vulkan title built against RADV and
  linked into a real title (`PPSA99130`, 16 samples) ran every sample clean:
  `computeparticles` 36.3 W, `deferred` 44.7 W, `instancing` 65.2 W,
  `rayquery` 66.0 W, 15.1 min total, peak 89.1 W at sample transitions, 0 faults.
  It also drove **1199 AGC submissions with the suspend path live**
  (`suspend_ms=10.4`), which is the path our own payloads stall on (#33).
  (`captures/vulkan-samples`)
- **A configurable stress sample passed the failing regime.** A sample built into
  that title takes instances (1k-100k by indirect draw), scene recordings per
  frame (1-16), shadows (off / shadow map / ray query), a compute fill and
  allocation churn:

  | configuration | power | fps | GPU clock |
  |---|---|---|---|
  | 12,288 objects, 1 draw | 67.6 W | 120 | 2.230 GHz |
  | 100,000 objects, 1 draw | 150-175 W | 120 | 2.230 GHz |
  | 100,000 objects, 4 draws | 234 W | 90-107 | 2.174 GHz |
  | 100,000 objects, 6 draws, shadow map, 1024 MiB fill | 238 W | 35-41 | 2.159 GHz |
  | 2,000 objects, 8 draws, ray query | **257.1 W** | 37-60 | 2.113 GHz |
  | 8,000 objects, 2 draws, ray query, 2048 MiB fill, 2048 MiB/s churn | 229.5-232.4 W | 15-23 | **2.230 GHz** |

  The whole session: **106.8 min**, 6,407 samples, **5,220 samples above 200 W**
  (~87 min), peak **257.1 W**, CPU max **72 C**, GPU clock 2.000-2.230 GHz,
  **0 faults**, 0 crash records. Allocation churn ran **414 rounds** of
  2048 MiB allocate + write + free with **0 failures** (~828 GiB through the GPU
  allocator) while the console held ~230 W. (`captures/stress-sample`)
- **Every captured fault address is different.** Seven captures, two titles, one
  fault class, seven addresses: `0x0189c000`, `0x0ce9a88000`, `0x436900004000`,
  `0x09b8da0000`, `0x133efe0000`, `0x11bc10a000`, plus the earlier
  `0x20810000`, `0x1a88000`, `0x43c900004000`, `0x148f47a000`, `0x14a2488000`
  and `0x11a2650000` in section 5. A title bug faults at a repeatable address.

### Indicated

- **Total load, GPU clock, temperature and raw bandwidth are excluded as
  sufficient causes.** This console sustained 230-257 W at 2.11-2.23 GHz, 72 C,
  with a gigabyte of compute fill per frame and two gigabytes per second of
  allocation churn, for 87 minutes above 200 W, without producing
  `0xa0d0c005`. Its failing titles do so at lower power.
- **The remaining difference is a title's own memory manager.** A shipped title
  allocates through its engine, continuously, with its own sizes and lifetimes,
  inside its own VM. Our churn is one process asking a Vulkan allocator for two
  buffers a second - far coarser, and it did not fault.

### Unreachable by this method

- **A single device-local allocation above 2048 MiB.** The sample asks for 8192
  MiB and is clamped to 2048 MiB on this console; the Vulkan heap reports
  `budget=8192 usage=12440 MiB`, which is whole-device usage and not this
  title's own. Linux with `amdgpu` is the only route to the whole 16 GiB.
- **A title's own allocator.** No payload or sample can call the paths a game's
  engine calls while it streams.
- **VRAM health at the hardware level.** There is no VRAM counter in the console
  telemetry at all (`PrefBar` shows 0 because nothing publishes it), and no
  bad-page or ECC report.

---

## What this document does not claim

- It does not claim the console's RAM or VRAM is healthy. It claims the tested
  allocations returned the bytes written to them, on the CPU side and on the
  GPU compute path. Every result is bounded by the coverage figure next to it;
  a clean 12.5 % or 0.2 % window does not exonerate the rest of the package.
- It does not claim the crashes are explained. The crash records point at
  address translation; neither the payloads nor a 106.8-minute stress session
  above 200 W reproduced that fault (section 10).
- It does not override the chronological record or the run book. Where an older
  status table disagrees with a later issue transcript, the transcript cited
  here is the newer evidence.
