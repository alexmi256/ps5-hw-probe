# Soak profiles

Ready-to-run configuration for the two sustained memory tests. Each file is
uploaded to the console under `/data/ps5-hw-probe/` and drives one long, bounded
soak. The `ram-*` profiles use `tools/burn-in.sh`; the `vram-*` profiles use
`tools/vram-burn-in.sh`.

## vram-soak profiles (GPU side)

Uploaded as `/data/ps5-hw-probe/vram-pattern.conf`. `payloads/vram-pattern`
dispatches a compute shader over the region continuously, rotating the pattern
seed with the dispatch index, and verifies the whole region every
`verify_every` dispatches (and always after the last one).

| profile | duration | size | regions | verify_every | tick |
|---|---|---|---|---|---|
| `vram-soak-1h.conf` | 1 hour (3600 s) | 4 MiB | 1 | every dispatch | 60 s |
| `vram-soak-8h.conf` | 8 hours (28800 s) | 4 MiB | 1 | every dispatch | 300 s |
| `vram-multi-region-10m.conf` | 10 minutes (600 s) | 32 MiB | 8 | every dispatch | 60 s |

A `seconds=0` config is the single-pass mode: it runs `dispatches` rounds
(default 1) and then stops; one round is one submission per obtained region.
`size_mib` is clamped to 1..64 and `regions` to 1..16. A request above 32 MiB
is allowed for measuring the threshold, but is flagged in the log because
castation's `gpu_memory.cpp` found 32 MB timed out on every submission; a
failure there is expected and is reported as such, not clamped away.

`regions=N` allocates N separate direct-memory regions of `size_mib` each and
dispatches one at a time, round-robin. Each region is requested at exactly
`size_mib` (no allocation ladder), so a refusal is visible as that region's
`alloc=0x...` code instead of being hidden by a silent fallback. The summary
records `regions=<obtained>/<requested> coverage_mib=<obtained × size_mib>`.
No `coverage_pct` is printed: a payload does not know the console's VRAM total,
and inventing a denominator would be the same mistake the coverage work exists
to avoid.

`vram-multi-region-10m.conf` (8 x 32 MiB) is the #56 experiment. A single
64 MiB request was refused with `0x80020023`; eight separate 32 MiB requests
answer whether that limit is per allocation or global. If only the first
region allocates, the remaining seven still report their error codes and the
run continues over the region that worked.

The soak profiles set `log_every` so only every Nth dispatch writes its
per-dispatch records; the final dispatch always does and the summary records
`sampled=1/N`. A clean run writes one histogram at the end, not one per
dispatch. See `docs/03-conventions.md`, "Log budget".

## vram-frame-soak profiles (VideoOut + GPU side)

Uploaded as `/data/ps5-hw-probe/vram-frame-soak.conf` and run with
`tools/vram-frame-burn-in.sh`. `payloads/vram-frame-soak` puts the same compute
dispatch into a VideoOut frame loop: one dispatch, one fence, one 1920x1080 flip
and one vblank wait per frame, with the whole pattern region verified every
`verify_every` frames.

| profile | duration | size | verify_every | tick |
|---|---|---|---|---|
| `vram-frame-soak-10m.conf` | 10 minutes (600 s) | 4 MiB | every frame | 30 s |
| `vram-frame-soak-1h.conf` | 1 hour (3600 s) | 4 MiB | every frame | 60 s |
| `vram-power-1h.conf` | 1 hour (3600 s) | 32 MiB | every frame | 60 s |

`vram-power-1h.conf` is the issue #50 power-targeted profile: `kernel=burn`,
`present=0` and `queue_depth=2`, so it spends its time in the dependent burn
loop rather than in a vblank wait. It declares `target_watts=110`, which makes
`tools/vram-frame-burn-in.sh` print the sustained-load warning before starting.
Use it to test the load regime the crashing titles occupied, not to re-test
memory correctness under the old light load.

`size_mib` is clamped to 1..32. `frames=0` means no frame-count limit, so the
run lasts `seconds`; `seconds=0` means no time limit, so the run lasts `frames`
frames; both zero is one frame. VideoOut is required: an open or registration
failure is `RESULT: SKIP videout open=...` or `... register=...`, never a silent
fall back to the compute-only path.

The frame profiles also set `log_every`; the final frame always writes its
records and the summary records `sampled=1/N`. Histograms appear only on a
mismatch and once at the end, so a clean run is quiet. The 10-minute profile
logs every tenth frame and stays under 1 MB; see `docs/03-conventions.md`,
"Log budget".

The GPU stack is one-shot per boot. Run one VRAM profile, read the verdict, then
reboot before the next GPU payload. A fence timeout deliberately leaves the busy
marker, so the next run refuses until the console is power-cycled.

## ram-soak profiles (CPU side)

Uploaded as `/data/ps5-hw-probe/ram-soak.conf`.

| profile | duration | pool | size | segments/chunks | mode | tick |
|---|---|---|---|---|---|---|
| `ram-soak-1h.conf` | 1 hour (3600 s) | direct | 2048 MiB | 1 | `all` | 60 s |
| `ram-soak-8h.conf` | 8 hours (28800 s) | direct | 2048 MiB | 1 | `all` | 60 s |
| `ram-soak-1h-full.conf` | 1 hour (3600 s) | direct | 2048 MiB | 4 | `all` | 60 s |
| `ram-soak-1h-flexible.conf` | 1 hour (3600 s) | flexible | 256 MiB chunks | 8 | `all` | 60 s |

`segment_mib` is the size of one direct region (clamped 1..4096) and
`segments` is how many separate allocations the run attempts (clamped 1..8).
The old `size_mib` key is still accepted as an alias for `segment_mib`, so a
pre-#56 profile keeps working. A segment that cannot be allocated does not
abort the run: the payload keeps the segments that succeeded, records the
failed segment's `alloc=0x... obtained_mib=0`, and the summary reports the
coverage it reached.

### Flexible-memory pool (issue #58)

`pool=direct|flexible` selects the allocator (default `direct`). With
`pool=flexible`, `chunk_mib` (default 256, clamp 16..1024) is the size of each
`sceKernelMapFlexibleMemory` mapping and `segments` is the maximum number of
chunks attempted, clamped 1..8. Allocation stops at the first refused chunk or
when `seconds` has elapsed; the chunks that mapped still run the normal pattern
modes and every one is released with `sceKernelReleaseFlexibleMemory` on exit.
The log records `chunk=<n> alloc=0x... obtained_mib=...` per attempt and a
`release=pool=flexible mapped=... released=...` summary. The two pools are never
mixed in one run.

Run `payloads/mem-probe` first on the same boot: it reports the configured and
available flexible sizes plus the result of a 256 MiB map/release. If available
is below `chunk_mib`, lower it before the soak. `ram-soak-1h-flexible.conf`
asks for 8 x 256 MiB (2048 MiB, 12.5% of 16 GiB) and reports the smaller figure
it actually reaches when the allocator stops early.

The VRAM profiles also accept `alloc=direct|main` (default `direct`) for the
pattern regions: `main` uses `sceKernelAllocateMainDirectMemory` and records
`wall_mib=32-64 result=beaten|refused` for a request above 32 MiB.

`ram-soak-1h-full.conf` is the #56 profile: four 2048 MiB segments, 8192 MiB
(50.0%) if all four are obtained. The operating system may refuse some of
them — that is itself the measurement, and the run reports how much it covered
rather than declaring the memory clean over whatever it managed to get.

### Offset rotation

`offset_step_mib` (0..4096) and `run_index` rotate the start of each segment:
the payload requests `segment_mib + offset` bytes and verifies the suffix
beginning at `offset = run_index * offset_step_mib` MiB. Successive runs can
therefore land on different pages even when the allocator hands out the same
large block. The prefix is clamped so `segment_mib + offset` never exceeds
8192 MiB. The header records `offset_used_mib=`; if the rotated request is
refused the payload retries at offset 0 and records
`offset=fallback segment=<n> ... reason=alloc-failed`.

A 60-second soak is a smoke test. Memory diagnosis needs hours of repeated
coverage across the address space, because marginal cells fail intermittently:
a cell can read back correctly for a thousand sweeps and flip on the thousand
and first. The 1-hour profile is the minimum for a credible clean run; the
8-hour profile is the deliberate long run.

## Run identity and `log_mode`

Every profile in this directory sets `log_mode=truncate`: the payload starts
from a clean file so one run's records are not mixed with the last run's. The
runner appends a `run=<epoch>-<pid> profile=... size_mib=... seconds=...` line
before launching, and truncate keeps that trailing marker, so the fresh file
still names its run. Omit the key (or set `log_mode=append`) for a direct send
where keeping the previous run matters; `append` is the payload default.

The runner searches for `RESULT:` only after its own marker. If the newest
marker has no verdict and its `seconds` plus a 120 s margin has not elapsed,
`tools/burn-in.sh` and `tools/vram-burn-in.sh` refuse with exit 75; `--force`
starts anyway and says that the in-flight verdict may be lost. See
`docs/03-conventions.md` and section 1.6 of `docs/08-runbook.md`.

## What `mode=all` does

`mode=all` cycles the four patterns continuously, one full pass each, in this
order:

1. `address-in-address` — each word holds its own virtual address (catches
   aliasing, a stuck address bit, a swapped line)
2. `walking-ones` — one bit set per word, rotating (catches a stuck data bit, a
   shorted lane)
3. `prng` — seeded splitmix64 stream (catches random single-bit flips under load)
4. `block-xor` — word alternating with its complement per 64 B block (catches
   coupling between adjacent cells)

One **full pass** rewrites the whole region with one pattern and then verifies
it all, so a stale cache line can never mask a bad cell. Each completed full
pass records a `pass=<n> pattern=<name>` line in the log; the cycle then repeats
for the full duration.

## Memory coverage of a 16 GiB console

The payload can only own the memory the operating system hands it — it cannot
touch the rest — so no run is a whole-memory verdict. Coverage is now printed
on every run:

- RAM summaries carry `coverage_mib=` and `coverage_pct=` against a 16 GiB
  (16384 MiB) denominator. The single-segment profiles cover **2048 MiB
  (12.5%)**; `ram-soak-1h-full.conf` covers **8192 MiB (50.0%)** if all four
  segments are obtained, and reports the smaller figure it actually reached
  otherwise.
- VRAM summaries carry `coverage_mib=` only. A payload does not know the VRAM
  total, so `coverage_pct` is deliberately omitted rather than guessed. One
  32 MiB region is 0.2% of a 16 GiB *package* by arithmetic, but the run does not
  claim that denominator; `vram-multi-region-10m.conf` raises the numerator to
  256 MiB (eight regions) when the allocator allows it.

Coverage is a window, not a verdict. Repetition deepens the evidence inside the
window (the same bytes rewritten and re-verified for hours), and the
multi-segment / multi-region profiles widen it. Neither reaches memory the
process never owned: firmware and kernel data, the pages holding GPU page
tables and descriptors, or a title's own allocations. The findings document
states the coverage next to every result for exactly that reason.

## Expected number of full passes

One full pass moves 2 GiB written plus 2 GiB read back — 4 GiB of traffic. At a
conservative single-threaded fill+verify rate of ~4 GiB/s, a pass takes about a
second, so:

| profile | passes per hour | expected total |
|---|---|---|
| 1 hour | ~3,600 | ~3,600 |
| 8 hours | ~3,600 | ~28,800 |

These are estimates, not targets. The console's real rate is what matters and is
printed in the log: the final `soak=… throughput_mib_s=…` line gives the
measured rate, and `pass=<n>` gives the actual completed count. A run that
finishes with far fewer passes than expected is itself a finding (slow or
thrashing memory), not a failure — the verdict is decided by mismatches alone.

## Usage

```bash
# CPU-side: upload the config, run the payload and capture the log
tools/burn-in.sh configs/ram-soak-8h.conf --host 192.168.8.170

# flexible-memory pool: probe its budget first, then the 1-hour profile
tools/run.sh payloads/mem-probe/mem-probe.elf --host 192.168.8.170 --out transcripts || true
tools/burn-in.sh configs/ram-soak-1h-flexible.conf --host 192.168.8.170

# or run a shorter variant without editing the file
tools/burn-in.sh configs/ram-soak-1h.conf --seconds 1800

# GPU-side: same shape, different payload and log
tools/vram-burn-in.sh configs/vram-soak-1h.conf --host 192.168.8.170

# frame-loop GPU run (VideoOut + compute)
tools/vram-frame-burn-in.sh configs/vram-frame-soak-10m.conf --host 192.168.8.170

# power-targeted run: burn kernel, no presentation, two dispatches per frame
tools/vram-frame-burn-in.sh configs/vram-power-1h.conf --host 192.168.8.170

# a ten-minute smoke run of the 4 MiB profile
tools/vram-burn-in.sh configs/vram-soak-1h.conf --seconds 600 --poll 30
```

`--size-mib` and `--seconds` override the profile for one run; `--poll` changes
how often the runner re-reads the remote log (default 60 s). `vram-burn-in.sh`
also accepts `--firmware V` so the transcript header names the console firmware
even when `PS5_FIRMWARE` is not exported.
