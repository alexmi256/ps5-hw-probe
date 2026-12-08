# Architecture

## Two shipping forms, and the difference matters

A **payload** is an ELF built with [`ps5-payload-sdk`](https://github.com/ps5-payload-dev/sdk),
sent to `elfldr` on TCP 9021, and executed inside an already-exploited console
with system privileges. It prints to the loader's socket, so output needs no
extra service.

A **native app** is a packaged title (`PPSAxxxxx`) with a signed executable,
launched from the home screen. It can own VideoOut and present frames.

The CPU-side tests (`ram-*`) are payloads: no display, no AGC, no packaging.
The GPU-side tests may have to be native apps, because driving the GPU means
initialising AGC the way a title does. **This is not yet verified** (Q2 in the
brief, filed as a spike). The plan assumes the harder case so the GPU work is
not scheduled on an assumption.

## Layout

```
payloads/<name>/        one binary per component, each with its own Makefile
  Makefile
  src/main.c
common/                 shared, host-testable, no console dependencies
  probe.h / probe.c     logging, verdict line, argument parsing
  patterns.h / .c       deterministic fill + verify (the part worth testing)
tests/host/             unit tests for common/, built with the host compiler
tools/
  run.sh                send an ELF to a console and record the transcript
  seed_issues.sh        create labels, milestones and issues (idempotent)
docs/                   the plan
```

`common/patterns.c` is the only place that decides what a "correct" memory
pattern is, and it is compiled a second time by the host test suite. A test that
passes on the host and fails on the console is therefore a memory fault, not a
pattern bug.

## Test design

### What each test owns

Each test allocates its own region and never addresses anything else — R1 in the
brief. No test reads system memory, maps physical addresses, or pokes another
process. The reason is not politeness: a test that corrupts the shell tells you
nothing about the GPU and costs a reboot.

### Patterns

Four independent checks, because each catches a different failure:

| pattern | catches |
|---|---|
| address-in-address (each 64-bit word holds its own virtual address) | aliasing, a stuck address bit, a swapped line |
| walking ones / zeros | a stuck data bit, a shorted lane |
| 32-bit PRNG stream (xorshift, seeded) | random single-bit flips under load |
| block XOR / complement | coupling between adjacent cells |

The first is the important one on a machine that is aliasing memory: a word that
reads back as *another* word's address localises the fault to a bit in the
address path.

### Reporting

Every line is `key=value` or a fixed-column record; the verdict is the last line:

```
probe=ram-pattern version=0.1.0 seed=0x5eed size_mib=512 passes=8
pattern=address-in-address pass=1 errors=0
pattern=walking-ones pass=1 errors=0
pattern=prng pass=0 errors=3 first=0x0000007f3a2c1000 expect=0x4d2c... got=0x4d28...
RESULT: FAIL 3 errors
```

`first=` carries the offending address so a failure can be compared across runs.
Addresses that move are corruption; an address that repeats is a code path.

### Coverage (issue #56)

A clean run is a statement about a window, not about the package. The payloads
therefore report the window on every summary:

- `ram-soak` obtains `segments` (1..8) separate regions of `segment_mib`
  (1..4096 MiB) each and cycles the patterns across all of them under one
  deadline. Its summary names `pool=direct|flexible`, then
  `segments=<obtained>/<requested>`, `coverage_mib=` and `coverage_pct=`
  against a 16 GiB (16384 MiB) denominator. A segment that cannot be allocated
  is recorded with its `alloc=` code and the run continues over the segments
  that did succeed; the flexible path uses `chunk=` records for the same
  purpose.
- `vram-pattern` obtains `regions` (1..16) separate direct-memory allocations
  of `size_mib` each, dispatches one at a time round-robin, and reports
  `regions=<obtained>/<requested> coverage_mib=`. It deliberately does **not**
  print `coverage_pct=`: a payload does not know the console's VRAM total, and a
  made-up denominator is worse than an honest numerator.
- `ram-soak` also accepts `offset_step_mib` and `run_index`. The allocation is
  `segment_mib + offset` and the verified suffix starts at
  `offset = run_index * offset_step_mib` MiB, so successive runs can touch
  different pages of a reused large block. The prefix is clamped so the request
  never exceeds 8192 MiB, and a refused rotated request falls back to offset 0
  with an explicit record.

What this reaches is exactly the memory the operating system hands to the
process, at the sizes and count the allocator permits. What it cannot reach:
physical addresses, firmware and kernel memory, the pages holding GPU page
tables and descriptors, a title's own resource heap, or the whole 16 GiB. The
multi-segment and multi-region profiles widen the window — the full RAM profile
asks for 50 % of RAM but the measured direct-memory ceiling was three of four
2 GiB segments (37.5 %), and the VRAM profile asks for 1 GiB of
payload-allocated direct memory — but they do not turn a clean run into a
whole-memory verdict. `docs/09-findings.md`
quotes the coverage next to every result for that reason.

### Allocator selection (issue #58)

Three different pools exist and a result is only attributable if the run names
the one it used:

| payload / key | allocator | why |
|---|---|---|
| `ram-soak` `pool=direct` (default) | `malloc`, which the SDK backs with the process heap | the original CPU-side path; one `segment_mib` region per `segments` entry, with optional offset rotation |
| `ram-soak` `pool=flexible` | `sceKernelMapFlexibleMemory` | the pool the kernel reports for a title's flexible-memory budget; chunked so the run can stop at a real refusal instead of asking for one impossible size |
| `vram-pattern` `alloc=direct` (default) | `sceKernelAllocateDirectMemory(0, total, ...)` | GPU-visible direct memory through the explicit search-range call |
| `vram-pattern` `alloc=main` | `sceKernelAllocateMainDirectMemory` | the convenience form of the same request; kept as a separate symbol so a 48/64 MiB run can say which entry point was refused |
| `mem-probe` | none (one temporary 256 MiB flexible map) | reports the budget before a big run, without testing a pattern |

The flexible path is deliberately bounded three ways: at most `segments`
(1..8) chunks, each `chunk_mib` (16..1024 MiB), and no attempt after the run's
`seconds` deadline. It stops on the first refused chunk and reports the chunks
that did map; it never retries a smaller chunk silently. Every mapped chunk is
released with `sceKernelReleaseFlexibleMemory` on every exit path, including a
failed shuffle allocation, and the log carries a per-chunk `release=` code plus
a `release=pool=flexible mapped=... released=...` tally. Direct regions are
freed with `free()`.

The SDK stubs export the symbols but contain no prototypes. The flexible
functions called here use the public PS4/PS5 libkernel ABI (cross-checked
against shadPS4's `memory.h` and AnyPS5's flexible-memory tests):
`int sceKernelMapFlexibleMemory(void **, size_t, int, int)` and
`int sceKernelReleaseFlexibleMemory(void *, size_t)`, with the size queries
taking `size_t *`. `sceKernelMapNamedFlexibleMemory`,
`sceKernelAllocateDirectMemory2` and `sceKernelAllocateDirectMemoryForApp` are
exported but not called in this change; their exact signatures remain
**unresolved** rather than guessed. `vram-pattern`'s `alloc=main` path uses
`sceKernelAllocateMainDirectMemory`, which was already declared in
`common/gpu-lifecycle.h` and used by the payload.

Measured ceiling (2026-12-07, firmware 13.60, before the flexible run):
`sceKernelAllocateDirectMemory` tops out at 4 GiB per allocation (8 GiB returns
`obtained_mib=0`) and four 2 GiB requests yield three (6 GiB, 37.5 % of 16 GB).
GPU-visible allocations refuse above 32–64 MiB (`0x80020023`). These are
allocator limits, not a package-wide memory verdict; the flexible pool is the
untested route around the direct-memory wall.

### Bounded by default

`--seconds` and `--passes` both default to something that finishes in under two
minutes. A test that can run forever is a test that ends with someone pulling
the power cord, which we know corrupts the evidence (the southbridge log fills
with `80C00140` forced-off records).

## GPU path

Driven through AGC, the console's low-level graphics interface, following the
structure of [`ps5-agc-gears`](https://github.com/mpereiraesaa/ps5-agc-gears)
(GPL-3.0, independently authored AGC integration, gfx1013 shaders, exact
fence/flip ownership):

1. initialise AGC, obtain a graphics context;
2. allocate a GPU-visible direct-memory region and map it;
3. CPU-fill the region with a known pattern, so an unwritten word is visible;
4. submit one `DISPATCH_DIRECT` of a hand-written compute shader that writes a
   32-bit pattern over the region;
5. call `sceAgcSuspendPoint` **immediately after every accepted submit**,
   before polling the completion marker;
6. wait on the GPU-written marker that the submission returns, with a bounded
   deadline;
7. read the region back through the CPU mapping and verify it with a
   host-testable verifier (`payloads/vram-pattern/src/vram.c`, compiled a second
   time by `tests/host`), the same discipline `common/patterns.c` gives the RAM
   tests.

Step 5 is not optional, and it is not a hint to the GPU to finish early. Without
it only the **first** submission in a process ever executes: later
`sceAgcDriverSubmitDcb` calls return 0 but never fence and never write. That is
measured on firmware 13.60 with `gpu-smoke iterations=4` (iteration 0 fences in
13 ms, iterations 1–3 time out and leave the marker untouched); the older
packet-path `vram-pattern markers=4` run recorded `markers_ok=1` the same way.
The reference implementation calls
the suspend point after every submit for exactly this reason
(`BrinooTk/castation tooling/probes/gpu_repeat.cpp:145-153`), and the console's
own crash log — `suspendPoint() is not called for 45 seconds` — is the same
stall from the other side. It is also the trap recorded in
`docs/06-investigation-log.md`: the missing call was briefly read as a possible
hardware fault.

So `common/gpu.c` now owns the call order, not each payload: it resolves
`sceAgcInit`, `sceAgcDriverSubmitDcb` and `sceAgcSuspendPoint` once
(`dlsym=<name> result=ok|missing`), and `gpu_submit_round()` performs submit,
suspend, fence in that order. `vram-pattern` uses `gpu_submit_then_suspend()`
for the same reason and polls its own GPU-written marker afterwards. A missing
`sceAgcSuspendPoint` is
`RESULT: SKIP sceAgcSuspendPoint unavailable` before AGC is initialised —
a run that only its first submission could execute says so instead of reporting
a misleading partial pass.

Step 6 is the actual GPU test: a ring timeout is exactly the
`GPU_FAULT_SUSPENDPOINT_TIMEOUT` the console already produces, so a submission
that never fences is the same failure the games hit, reproduced under control.

### `vram-pattern`: the compute path (issue #35)

The packet path could never fill a real region: a TYPE3 `WRITE_DATA` packet
writes four bytes, so hundreds of packets had to share one submission, and that
submission never executed. A compute shader dispatched from a payload is proven
on this console — castation's `gpu-triangle.elf` verified 65 536 pixels
(`GPU_TEXTURED_TRIANGLE_CONFIRMED`) — so `vram-pattern` is built on it.

- **One submission in flight; one region at a time.** `regions` (default 1,
  clamp 1..16) separate direct-memory regions of `size_mib` are allocated and
  dispatched round-robin, so a round covers every obtained region once. Each
  region is requested at exactly `size_mib` (no ladder fallback) so a refusal is
  visible as that region's return code; the regions that did allocate continue.
  The CPU prefill is rewritten before every dispatch and the whole region
  written is verified, so a dispatch that does nothing cannot be masked by the
  one before it. `seconds=0` (the default) is one pass of `dispatches` rounds
  (default 1, clamp 1..8). With `seconds>0` it keeps dispatching for that many
  seconds, verifying the region just written every `verify_every` dispatches
  (default 1, clamp 1..1024) and always after the last one.
- **Size is measurable, not silently assumed safe.** `size_mib` defaults to 1
  and is clamped to 1..64. The log keeps `requested_size_mib` separately from
  the effective value; a request above 32 MiB also writes a warning record
  naming castation's `gpu_memory.cpp`, which found 32 MiB timed out on every
  submission with the dispatch held identical. A failure there is expected and
  is reported as such, rather than clamped down to a size that hides it. The
  aggregate summary records `regions=<obtained>/<requested>` and
  `coverage_mib=`; there is no `coverage_pct=` because a payload does not know
  the VRAM total.
- **Seed rotation.** The 32-bit seed handed to the shader is the folded base
  seed plus the 0-based dispatch index. A soak therefore writes a different
  pattern every submission, so a stale value left behind by an earlier dispatch
  cannot match the expected pattern of a later one.
- **One word per thread, 64 threads per group.** The shader reads a 16-byte
  parameter block (base address, 32-bit pattern seed, word count) and writes
  `seed + index` into each word. Word `i` naming its own index is what makes a
  permuted write visible; a constant fill verifies clean under an address
  permutation. `groups` is `ceil(words / 64)` — 4096 groups for 1 MiB.
- **Record shape.** Each dispatch writes
  `dispatch=<n> region=<r> groups=<n> size_mib=<n> submit=<rc> suspend=<rc>
  fence_us=<n> verified=<0|1> mismatches=<n>`. Each region also gets a final
  `region=<r> alloc=0x… map=0x… obtained_mib=<n> mismatches=<n>` record, so a
  refused region names its error code instead of disappearing. A verified
  region that found mismatches is followed by the first eight bad byte offsets
  with `expected=`/`got=` and a 16-bucket mismatch histogram; the final verify
  writes one. `log_every=N` samples the per-dispatch records and the summary
  records `sampled=1/N`; the last dispatch is always written
  (`docs/03-conventions.md`, "Log budget"). The CPU prefill is the complement of
  the expected pattern, so every untouched word is a mismatch rather than a
  coincidence.
- **Soak records.** A run writes `tick elapsed_s=<n> dispatches=<n> bytes=<n>
  mismatches=<n>` every `tick_s` (default 60), then a final
  `soak=size_mib=<n> dispatches=<n> bytes=<n> verified_bytes=<n> seconds=<n>
  throughput_mib_s=<n> mismatches=<n>` before the verdict. A hang therefore
  leaves a readable tail, and a completed run carries the measured throughput.
- **Shader build.** `payloads/vram-pattern/src/compute_fill.s` is gfx1030
  assembly adapted from `BrinooTk/castation tooling/probes/compute_fill.s`
  (GPL-3.0; see `NOTICE.md`). The payload Makefile assembles it with
  `llvm-mc-18 -triple=amdgcn-amd-amdhsa -mcpu=gfx1030
  -mattr=+wavefrontsize64,-wavefrontsize32 -filetype=obj`, extracts `.text`
  with `llvm-objcopy-18 --dump-section`, and embeds the binary with `.incbin`,
  the same invocation as castation's `tools/build-gpu-probe.sh`. Both tools
  ship in the reference container's `llvm-18` package. The shader is a build
  input, not a host-test input: `make check` never invokes `llvm-mc-18`.

The command stream still uses the `SET_SH_REG` packets and the 16-byte
submission descriptor proven by `gpu-submit`; only the work inside the
submission changed. The command stream, shader code and completion marker live
in a separate 64 KiB control region, so the verified surface contains nothing
but the pattern.

`amdllpc` is **not** needed for this path: the shader is hand-written assembly,
so only an assembler is required. A *compiled* shader or a draw still needs the
public `amdllpc` build to support `-gfxip=10.1.3`; until that is in place
`gpu-smoke` can only do clears and copies, which is still enough to exercise
submission and completion.

### `vram-frame-soak`: the compute path in a VideoOut frame loop (issue #45)

The memory tests are clean far past any plausible threshold, while the games
crash within seconds to minutes. The remaining difference in *context* is that a
title owns a VideoOut swapchain, presents every vblank, and submits work in a
frame cadence. `vram-frame-soak` is the same compute dispatch as
`vram-pattern`, driven by exactly that loop. It is not a title and it does not
reproduce a game's allocations, but it separates "sustained compute" from
"sustained compute plus presentation".

- **VideoOut is required.** The payload opens VideoOut, allocates a
  double-buffered 1920x1080 frame region, registers it, and flips one buffer per
  frame. If the open or registration fails it prints
  `RESULT: SKIP videout open=<rc>` or `RESULT: SKIP videout register=<rc>` and
  stops. It never silently falls back to the non-presenting compute path,
  because the frame loop is the experiment. The call order and parameter types
  are copied from castation's `tooling/probes/gpu_probe_present.hpp`
  `show_triangle()` (the `-DGPU_TRIANGLE` path of `gpu_submit.cpp`), with the
  2 x 16 MiB type-3 frame allocation and `SubmitFlip` + `WaitVblank` cadence
  from `src/demo_renderer.cpp`; see `NOTICE.md`.
- **Frames are serialised; dispatches within a frame are not.** Each frame
  CPU-prefills the pattern surface with the complement of the expected words,
  then submits `queue_depth` identical-seed dispatches back to back (default 1,
  clamp 1..4), calls `sceAgcSuspendPoint` after each, and fences each on its
  own GPU-written marker under `fence_timeout_ms`. Only after every queued
  dispatch has fenced does it flip and wait for the vblank, and only then does
  the next frame prefetch. The whole pattern region is verified from the CPU
  every `verify_every` frames and always after the last one. At depth 1 this is
  the original one-submission-in-flight loop; at depth 4 the ring is never
  asked to hold more than the proven limit.
- **Bounded in both clocks.** `seconds` (0..86400) is a wall-clock limit and
  `frames` is an optional frame-count limit; the run stops at whichever comes
  first. `frames=0` means no frame limit and `seconds=0` means no time limit;
  both zero is one frame, never an unbounded run. The default is 60 s.
  `flip_timeout_s` re-arms the driver-call watchdog around the
  `SubmitFlip`/`WaitVblank` pair, so a console that stops presenting produces a
  `RESULT: SKIP flip stalled` and leaves the busy marker, rather than spinning.
- **Records.** One line per queued dispatch:
  `dispatch frame=<n> slot=<j> submit=<rc> suspend=<rc> fence_us=<n>
  fenced=<0|1>`; one line per frame:
  `frame=<n> submit=<rc> suspend=<rc> fence_us=<n> flip=<rc|skipped>
  mismatches=<n> queue=<n> dispatches=<n>`; ticks every `tick_s`:
  `tick elapsed_s=<n> frames=<n> bytes=<n> mismatches=<n> fps=<n>`; and a final
  `frame_soak=frames=<n> bytes=<n> verified_bytes=<n> seconds=<n> fps=<n>
  mismatches=<n>` before the verdict. A frame that did not flip because its
  submit or fence failed records a negative flip code; a non-zero flip return
  is counted as an error. `present=0` records `flip=skipped`. A histogram is
  written only for a verify that found mismatches, plus one at the end of the
  run; `log_every=N` samples the per-frame records and the summary records
  `sampled=1/N`, with the final frame always written
  (`docs/03-conventions.md`, "Log budget").
- **Size.** `size_mib` defaults to 4 and is clamped to 1..32. That is the range
  the compute path has evidence for; a larger request is not promoted to a
  default. The frame buffers are separate allocations, so the run records both
  the pattern allocation and the frame allocation.
- **Lifecycle.** It uses the same busy marker, allocation ladder, init/submit
  watchdog and discovery-only teardown as the other GPU payloads. A fence
  timeout keeps the marker and releases nothing. The host suite pins the config
  parser, the frame/verify schedule and the summary arithmetic; VideoOut itself
  is only exercised on the console.

### Power-targeted load: `kernel`, `queue_depth` and `present` (issue #50)

Every payload test before #50 loaded the console to roughly **25 W**, while the
crashing titles run at about **197 W** (1 Hz recorder, `09-findings.md` §8). The
**104-131 W** figures quoted in #50 were `metrics.prom` snapshots taken after
the title had exited, not load. The ~40 W payload ceiling is a factor of five
below real load, but that applies to the payloads, not the project: the later
Vulkan stress title reached **234-257 W** (`09-findings.md` §10). The frame soak
above proves presentation plus compute stays clean, but it does not put the GPU
in the load regime where the crashes happen. Three changes make that regime
reachable without pretending a payload is a game:

- **`kernel=fill|burn`** (default `fill`). `fill` is the unchanged,
  one-word-per-thread vram-pattern shader. `burn` is a second hand-written
  gfx1030 shader (`payloads/vram-frame-soak/src/burn.s`): per thread, a
  dependent integer chain (multiply, add, xor) that feeds the next iteration,
  an FP chain that consumes the integer result and feeds itself, an `LDS` add,
  and a strided global read plus a strided global write. `burn_iters`
  (1..1000000, default 1000) controls the dependent loop, so dispatch time
  scales with a parameter instead of only with grid size.
- **`queue_depth=1..4`** (default 1). Each frame builds that many command
  buffers and completion markers, submits them back to back, and then fences
  each one under the same bounded deadline. A depth-1 loop spends most of its
  time waiting on a fence; the depth is capped at four so the ring is never
  asked to hold more submissions than the proven path can retire.
- **`present=0|1`** (default 1). `present=0` skips VideoOut open, registration,
  flip and vblank entirely, so a power run spends its time dispatching. It is
  selected explicitly and recorded; a VideoOut failure at `present=1` is still
  a `RESULT: SKIP`, never a quiet fall-through to `present=0`.

Both kernels end with the same `seed + index` value in every surface word, so
the CPU verifier and its prefill are unchanged. The burn kernel's global write
half targets a 16 KiB scratch region inside the payload's own control
allocation, not the verified surface: a racing write from another thread would
otherwise make the expected pattern nondeterministic. Its read half and both
walk indices are wrapped against the exact region sizes, so it cannot address
anything the payload did not allocate.

Kernel selection is explicit at run time. The payload embeds both binaries with
`.incbin`; `kernel=burn` with an empty burn binary is
`RESULT: SKIP kernel unavailable`, never a silent fall back to `fill`. A build
assembles both shaders with the same `llvm-mc-18` / `llvm-objcopy-18`
invocation; `make check` still never invokes the shader toolchain.

The harness is part of the load model. `tools/vram-burn-in.sh` and
`tools/vram-frame-burn-in.sh` poll `http://HOST:9100/metrics` on every poll and
append `power_w=`, `fan=` and `temp_cpu=` to the tick line they print, using the
exporter's real names (`ps5_power_watts`, `ps5_fan_duty_ratio`,
`ps5_temperature_celsius{sensor="cpu"}`). Peak and mean watts go in the final
summary and into the transcript. An unreachable exporter records
`power=unknown` and does not fail the run. Above 85 °C `temp_cpu` the harness
stops polling and records `ABORT thermal ...` in the transcript; it cannot kill
the payload from the host, so the operator still supervises the console. A
profile that declares `target_watts` above 90 W prints a warning before the
run starts.

### Inter-submission strategies (issue #33)

The packet-path submission (`WRITE_DATA` into a large allocation) never fences
its second and later submissions on firmware 13.60. `sceAgcSuspendPoint` after
every submit did not change that (#29, #32), and neither did any of the
strategies below — every one of them blocked or silently dropped the second
submission (#33).

What did work was changing the *content* of the submission: a compute dispatch
(#35) repeats indefinitely — 85 699 sequential dispatches in a one-hour soak,
`submit_errors=0`, `mismatches=0`. So the suspend-point state is a packet-path
symptom, not a general prerequisite, and the strategies below are diagnostics
for that path rather than a live defect in the GPU path we now ship.

The earlier claim that the reference implementation "hangs identically" was
withdrawn: `gpu_repeat.cpp` in our run reported `repeat: completed=0/300` and
exited, so it neither confirms nor refutes our observation.

`gpu-smoke` keeps a `strategy` config key (default `plain`) that selects one
inter-submission experiment per hardware session:

| strategy | what runs between submissions | what it tests |
|---|---|---|
| `plain` | nothing; submit → suspend → fence | the baseline the other strategies are compared against |
| `wait_clear` | submit → suspend → bounded poll of `sceAgcDriverIsSuspendPointInFlight` until it reports not-in-flight → fence | whether the driver's suspend-point state clears before the next submission |
| `reset` | `sceAgcDriverResetGc` before each iteration after the first | whether the graphics context needs an explicit reset between submissions |
| `set_mode` | one `sceAgcSetSubmitMode(submit_mode)` before the loop | whether a different submission mode changes the completion behaviour |
| `multi` | `sceAgcDriverSubmitDcb` on iteration 0, `sceAgcDriverAgrSubmitMultiDcbs` afterwards | whether the single-DCB submit entry point is what stops after the first call |

`submit_mode` is configurable and clamped to the `int` range; `set_mode` records
both the value and the return code. Every iteration writes one record:

```
iter=<n> api=<name> submit=<rc> suspend=<rc> strategy=<name> extra=<rc>
```

and a `rc=pending` line is written before every driver call (submit, suspend and
any strategy-specific call), so a hang names its own location instead of leaving
a blank tail. The AGC stubs have no headers: each optional symbol's arity is
inferred and documented in `common/gpu-strategy.h`, and a symbol whose arity
cannot be justified is resolved and recorded as present but never called. Every
optional lookup is logged once as `dlsym=<name> result=ok|missing`; if the
selected strategy needs a symbol that did not resolve, the run ends with
`RESULT: SKIP strategy unavailable` rather than silently running `plain`.

### One GPU payload per boot, and the machinery that enforces it

The graphics stack is not safe to re-drive within one boot. Measured on firmware
13.60 (console 192.168.8.170), repeated GPU payload runs wedged the stack: four
processes died at one address (the AGC compositor, an `eboot.bin`, two system
processes), direct-memory allocation began returning `0x80020023`, and a later
`vram-pattern` run hung after writing only its config line — before any AGC
record. A single-shot run (one init, one submit, clean exit) had been fine. So
every GPU payload now treats the graphics stack as a one-shot-per-boot resource
and proves, before it runs, that it is not already wedged.

Three pieces implement that contract (`common/gpu.c`, `common/gpu-lifecycle.c`):

1. **Busy marker with a boot identity.** The payload writes
   `/data/ps5-hw-probe/gpu-busy` before its first AGC call (`sceAgcInit`) and
   removes it only after a clean teardown. The file is deliberately a
   human-readable `key=value` marker an operator can fetch over FTP:

   ```
   probe=<payload name> version=<payload version>
   written=<UTC timestamp, YYYY-MM-DDTHH:MM:SSZ>
   boot_mono=<CLOCK_MONOTONIC seconds when written>
   state=wedged
   ```

   On read the payload parses `boot_mono`. `CLOCK_MONOTONIC` resets at boot, so
   a stored value more than `GPU_MARKER_BOOT_TOLERANCE_S` (default 5 s) ahead
   of the current monotonic clock was written by an earlier boot. That marker
   is stale: the run records
   `gpu-busy=stale stored_mono=<n> current_mono=<n> action=cleared`, removes the
   file and continues. The tolerance exists because a coarse `CLOCK_MONOTONIC`
   may advance in ticks rather than exact seconds; NTP cannot move the
   monotonic clock, so a wall-clock step is not a reason to widen it. A marker
   with a missing or unparseable `boot_mono` is treated as still wedged — it
   cannot prove a reboot, so clearing it would weaken the same-boot refusal.

   If the process hangs — init wedged, or a fence that never returns — the
   marker is left behind. A marker from this boot makes the next run refuse
   with
   `RESULT: SKIP graphics stack previously wedged; reboot the console or delete /data/ps5-hw-probe/gpu-busy`
   before it touches AGC. Both instructions now work: a reboot makes the
   marker stale, and deleting it removes the condition. On a fence timeout the
   process also leaves the marker, because a submission may still be in flight
   and the stack is plausibly wedged.
2. **Driver-call watchdog.** Driver calls can block, and a blocked call is
   precisely the wedge that must not hang the loader. Before `sceAgcInit` the
   payload arms a timer (`init_timeout_ms`, default 5000); `vram-pattern`
   re-arms the same timer around every `sceAgcDriverSubmitDcb` call with the
   phase name `submit`. The suspend point is called immediately after the
   submit inside that same phase, so one deadline covers both: they are one
   submission step, and a suspend point that blocks is as much a stall as a
   submit that does not return. If a call has not returned before its deadline, a
   `SIGALRM` handler writes `RESULT: SKIP <phase> stalled` through
   `common/probe.c` and terminates with `_exit(3)` — the one place `_exit` is
   allowed, because `main` is wedged and cannot return. The same path therefore
   produces `RESULT: SKIP AGC init stalled` or `RESULT: SKIP submit stalled`
   depending on which call blocked: **every driver call, not just init, is
   deadline-covered.** Because the submission loop logs each `submit` call
   before and after it returns, the log also names the last submission that did
   return; per-second `tick submits=… elapsed_s=…` records make progress visible
   without a klog. The SDK does not expose pthread (`libpthread.a` is an empty
   archive), so the watchdog is a `setitimer`/signal handler rather than a
   thread.
3. **Allocation ladder.** Direct-memory allocation degrades instead of failing:
   the payload requests `size_mib` and then descends (requested, then halves,
   down to 4 MiB) until `sceKernelAllocateMainDirectMemory` succeeds, recording
   `alloc size_mib=<n> rc=<code>` for every attempt. It refuses with
   `RESULT: SKIP` only if even 4 MiB is refused. `vram-frame-soak` and
   `gpu-soak` use this ladder. `vram-pattern` deliberately does not for its
   pattern regions: a ladder fallback would hide whether the 32–64 MiB wall is
   per allocation or global, so each of its `regions` is requested at exactly
   `size_mib` and a refusal is reported with its code.

**Teardown.** After using AGC, and only once the GPU is known idle, the
payload resolves whichever of `sceAgcShutdown`, `sceAgcDriverShutdown` and
`sceAgcDriverClose` exist, in reverse order of init. The SDK declares none of
these — there are no AGC headers — so their signatures are unverified. On
x86-64 SysV a call written as taking no arguments still passes whatever happens
to be in `rdi`/`rsi`/`rdx`; if an entry point really expects a context pointer,
invoking it is a wild pointer into the graphics stack. That guess costs a
wedged console, which is exactly the failure this machinery exists to prevent.
So **calls are off by default** (`teardown_call=0`): the payload only
*discovers* the symbols and records `teardown=<symbol>=present` for each — or
`teardown=none-available` when none exists, so a run that could not tear down
is never silently reported as clean — and calls nothing. Setting
`teardown_call=1` in `vram-pattern.conf` or `gpu-soak.conf` actually calls them
and records `teardown=<symbol>=<rc>`; do that on a rebooted console, with the
watchdog armed, not as part of a routine run. Because discovery touches
nothing, a clean run clears the busy marker either way.

The upshot for an operator: **run one GPU payload, read its verdict, then reboot
before running another.** A payload that returns normally has cleared the
marker; a payload that hangs has left it, and if it is from this boot the next
run refuses. A power cycle is enough for a marker written by this code: the
next GPU payload sees the stored monotonic value ahead of the new boot's clock,
records `gpu-busy=stale` and clears it. Manual deletion is only needed for a
marker with no `boot_mono` (an older format or a damaged file) or when an
unlink fails.

## Output channel (measured on firmware 13.60)

Payload stdout does **not** reach the loader socket:

- `elfldr` accepts the ELF, closes the connection immediately, and the payload's
  `printf` output is lost. The only proof of execution is the kernel log line
  `# process pid=N, payload.elf calls exit() exit_value=0`.
- `sceKernelSendNotificationRequest` works (the SDK's `hello_world` uses it) but
  it renders a screen notification, not a machine-readable record.
- The autoloaded `ftpsrv` is v0.22 and does not implement `NLST`, `CWD`, `LIST`
  or `MLST`; `MLSD` answers `550`. `RETR`/`SIZE` work, but only down to path
  depth 3 — `/devlog/system/sce_coredumps.0` answers, anything below it returns
  `550`.

So a payload cannot print its verdict, and a runner cannot list the filesystem to
find one. `common/probe.c` (issue #2) therefore writes results to a **flat file at
a known depth-3 path** and the runner fetches that exact path:

1. open `/data/probe-<name>.log`, by default with `O_APPEND`, and append each
   record, flushed per line — a hang mid-test still leaves the records that were
   produced, and a rerun does not destroy the previous run's log;
2. write the `RESULT:` line last and `fsync` it;
3. optionally emit one UDP datagram to a host read from
   `/data/ps5-hw-probe/agent.conf`, for live observation;
4. the runner `RETR`s the log by exact path afterwards, never listing a
   directory.

The append/truncate decision is explicit. `probe_open()` appends; a payload
that wants a fresh file calls `probe_open_flags(name, version,
PROBE_LOG_TRUNCATE)` or sets `log_mode=truncate` in its config, which truncates
once at the start of the run. The header records which happened (`log=append
path=...` or `log=truncated path=...`) and names the path actually opened. The
burn-in runners append a `run=<epoch>-<pid> profile=... size_mib=...
seconds=...` marker before launch; truncate keeps the trailing marker, so a
fresh file still identifies its own run and a second runner can refuse an
overlap (issue #41). `probe_path()` returns that same resolved path,
so a payload's own records cannot point at a different file. A long-running
runner such as `tools/burn-in.sh` uses the marker to delimit its verdict block;
that is a deliberate operator action, not the default.

That design is a direct consequence of the console's behaviour, not a
preference — anything that assumes a working `ls` will silently capture nothing,
which is exactly how the previous crash-capture tooling failed.

## Assume the console can hang

The console under test freezes hard, sometimes with no log written at all. A test
harness that assumes a responsive target will hang the operator's terminal at the
worst moment, and a harness that blindly retries will turn one freeze into three.

Rules for anything that talks to it:

1. **Probe before use.** Check that the loader port (`9021`) accepts a connection
   before sending, that FTP (`2121`) responds, and that the console answers a
   ping. A refused connection is a normal state, not an exception.
2. **Never block indefinitely.** Every read has a deadline; a payload that
   produces no `RESULT:` within its expected duration is classified as
   `UNKNOWN (console stopped responding)`, not left running.
3. **Never auto-retry after a silence.** A silent console most likely needs a
   power cycle, which only the owner can do. Retrying hides the event and adds
   second failure to an already corrupted state.
4. **Record the state you found, not the state you wanted.** Transports start with
   a one-line status block: reachable / ports open / loader version / firmware.
5. **Assume our own programs will crash it.** They exercise the exact component
   that is failing. A test that hangs is data; a harness that assumes otherwise
   is a bug.

## What would make a test invalid

- Any allocation reused between patterns without a full rewrite: a stale line in
  cache can return a good value for a bad cell.
- Verifying before `msync`/fence when the GPU wrote the data.
- Running two tests concurrently: a shared failure then cannot be attributed.
- Comparing verdicts across firmware versions without recording the version.
