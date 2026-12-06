# ram-soak profiles

Ready-to-run configuration for `payloads/ram-soak`. Each file is uploaded to the
console as `/data/ps5-hw-probe/ram-soak.conf` (or run end-to-end with
`tools/burn-in.sh`) and drives one long, bounded memory soak.

## The two profiles

| profile | duration | size | mode | tick |
|---|---|---|---|---|
| `ram-soak-1h.conf` | 1 hour (3600 s) | 2048 MiB | `all` | 60 s |
| `ram-soak-8h.conf` | 8 hours (28800 s) | 2048 MiB | `all` | 60 s |

A 60-second soak is a smoke test. Memory diagnosis needs hours of repeated
coverage across the address space, because marginal cells fail intermittently:
a cell can read back correctly for a thousand sweeps and flip on the thousand
and first. The 1-hour profile is the minimum for a credible clean run; the
8-hour profile is the deliberate long run.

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
# upload the config and run the payload, capturing the log
tools/burn-in.sh configs/ram-soak-8h.conf --host 192.168.8.170

# or run a shorter variant without editing the file
tools/burn-in.sh configs/ram-soak-1h.conf --seconds 1800
```

`--size-mib` and `--seconds` override the profile for one run; `--poll` changes
how often `burn-in.sh` re-reads the remote log (default 60 s).
