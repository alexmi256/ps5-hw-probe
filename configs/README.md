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

| profile | duration | size | verify_every | tick |
|---|---|---|---|---|
| `vram-soak-1h.conf` | 1 hour (3600 s) | 4 MiB | every dispatch | 60 s |
| `vram-soak-8h.conf` | 8 hours (28800 s) | 4 MiB | every dispatch | 300 s |

A `seconds=0` config is the single-pass mode: it runs `dispatches` submissions
(default 1) and then stops. `size_mib` is clamped to 1..64. A request above
32 MiB is allowed for measuring the threshold, but is flagged in the log because
castation's `gpu_memory.cpp` found 32 MB timed out on every submission; a
failure there is expected and is reported as such, not clamped away.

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

| profile | duration | size | mode | tick |
|---|---|---|---|---|
| `ram-soak-1h.conf` | 1 hour (3600 s) | 2048 MiB | `all` | 60 s |
| `ram-soak-8h.conf` | 8 hours (28800 s) | 2048 MiB | `all` | 60 s |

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

Both profiles allocate **2048 MiB (2 GiB)**, which is **12.5%** of a 16 GiB
console (16384 MiB). The payload can only own the memory the operating system
hands it — it cannot touch the rest — so a single pass never covers all 16 GiB.
Coverage comes from repetition: the same 2 GiB is rewritten and re-verified for
the whole run. 2 GiB was chosen to stay clear of the system's own working set
while still being far larger than a cache line or a few pages, so a single pass
touches every region of the allocation.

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
