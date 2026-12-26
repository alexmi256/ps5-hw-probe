# Evidence that scoped the tests

Everything here was measured on the failing console before this repository
existed. Each row names the instrument, so a reader can re-run it.

### Two crash modes

Crash mode matters more than it looks:

- **Mode A — clean app crash.** Title dies, `CE-108255-1` dialog, console stays
  up. This is the common case and the one the controls below were run against.
- **Mode B — hard freeze.** Console locks up, no dialog, power-button hold
  required. The southbridge then logs `80C00140` — which is the *reset*, not the
  fault.

An errlog full of `80C00140` therefore says "the owner reset the console twelve
times", not "the console faulted twelve times". Clear the buffer before reading,
or you are measuring your own resets.

## Fault signature (kernel log, live capture over `klogsrv` :3232)

| field | value |
|---|---|
| exception | `0xa0d0c00c` — `GPU_FAULT_SUSPENDPOINT_TIMEOUT_IN_RUN_ASYNC` |
| variant | `0xa0d0c00d` — the same code in a SUSPEND context |
| second family | `0xa0d0c005` — `GPU_FAULT_PAGE_FAULT_ASYNC`, GPU write to an unmapped VA |
| suspension hint | `suspendPoint() is not called for 45 seconds`, `Killing Shell UI since HP3D has timed out` |
| userspace family | one title produced `SIGSEGV`, page fault, `copyin: nonsleeping lock` |
| result | title killed, `CE-108255-1`, console stays up |

Two distinct fault families on different titles — a CPU wild read and a GPU
unmapped write — point at the memory both sides share rather than at one title's
code. A third of the titles produced a suspend-point timeout, which is the GPU
ceasing to advance.

### After the 13.60 update (two titles, six crashes)

| title | access | permission | raw fault info | VA |
|---|---|---|---|---|
| GTA VI | Write | `0x5` | `0x00141051` | `0x148f47a000` (82 GiB) |
| GTA VI | Write | `0x5` | `0x00141051` | `0x14a2488000` (82 GiB) |
| GTA VI | Write | `0x5` | `0x00141051` | `0x11a2650000` (70 GiB) |
| Guardians of the Galaxy | Read | `0x3` | `0x00101031` | `0x20810000` (0.5 GiB) |
| Guardians of the Galaxy | Read | `0x3` | `0x00101031` | `0x1a88000` (26 MiB) |
| Guardians of the Galaxy | Read | `0x3` | `0x00101031` | `0x43c900004000` (69 412 GiB) |

All six are `0xa0d0c005 GPU_FAULT_PAGE_FAULT_ASYNC`; the suspend-point timeouts
that dominated 12.00 did not recur. Three things are new:

1. **Reads fault as well as writes.** The GPU is not only failing to write to a
   buffer the game asked for; it is also reading from unmapped addresses. A
   single title writing a bad pointer cannot explain both directions across two
   independent engines.
2. **The raw fault word is stable per direction** (`0x00141051` write,
   `0x00101031` read), so the reporting path is intact and the difference is the
   access, not the encoder.
3. **One address is not plausible as an allocation** — 69 412 GiB. Games do not
   compute pointers into the tens of terabytes; a corrupted descriptor or page
   table entry does.

Time to failure still varies from 3.5 s to 227.9 s, so there is no fixed code
path being walked. `REMAP err:0` in every block: the driver's remap step reports
no error of its own.

Reading: the GPU is being handed addresses that its page tables do not map, in
both directions, at addresses that are sometimes impossible. That is the
signature of the address-translation path — page tables, descriptors, or the
memory holding them — rather than of one title's buffer arithmetic. It raises the
priority of `vram-pattern` (#9) above `gpu-soak` (#8): the question is whether the
GPU's own writes read back correctly, not how long it can sustain traffic.

## Coredumps (`.prosperodmp`, LZ4 frame → ELF64 `ET_CORE`)

- Fatal code duplicated at `PROCESS_INFO+0x68` and `GPU_INFO+0x2c`.
- NVMe SMART inside the dump: 43.9 °C, 81 % spare, 0 media errors, 4 unsafe
  shutdowns. Storage is not the story.
- No temperature data of any kind exists inside a dump.

## Telemetry (ps5-exporter `/metrics`, 0.5 s interval)

- 17 die sensors (`soc0`–`soc15`, `cpu`): peak 51–53 °C, spread 6–7 °C, fan duty
  1.0 for the whole run.
- GPU boost held ~2.1 GHz up to the last pre-fault sample; rail power collapses
  only *after* the fault, which is the load disappearing, not the cause.
- `ps5_power_watts` read after the title has exited is a post-mortem sample, not
  a load measurement. The **104-131 W** figures quoted in early write-ups were
  `metrics.prom` snapshots taken then, when capture-time power had already
  fallen. Load at the moment of a fault requires `tools/fault-recorder.py`
  sampling at 1 Hz while the title runs (`09-findings.md` §8).
- Time to fault did not move when the console was moved to a colder room.

## Southbridge errlog (`errlog 00..1F` over UART, checksummed)

- Before a clear: 32 records dominated by `80C00140` (forced power off via the
  power button), `80800000` (kernel panic), `C0020303` (APU not responding),
  `80810001` (power sequence), `80000009` (AC in detect) — all consistent with
  manual power-cycling after freezes, not with the crashes themselves.
- After clearing the buffer and triggering the crashes repeatedly: **empty**.
  No power-sequence event, no APU halt, no panic. The OS survived each crash.

That contrast is the strongest single result: the crashes are handled in
software, so the southbridge never sees them. Power delivery did not glitch.

- Each record's second field is an EMC RTC timestamp (seconds since 2012-01-01).
  Decoding it dates the records: the `80810001` power-sequence error falls at
  **2026-11-28 22:11:12, one second after** the `80000009` unexpected-power-loss
  record at 22:11:11 — a power interruption followed by the sequence failure,
  not a spontaneous hardware event. The `80800000` kernel panics recur across
  months (Jun 7, Jun 8, Jun 19, Nov 27, Nov 28, Dec 7) and the `C0020303` failed
  starts are dated Jun 7 and Aug 6; both predate this work.
- A later capture (Dec 10) held six `808E9002` / `808E0109` / `808E0005`
  triples, every one dated **2026-12-08** — the day of payload and Linux testing
  — and none in the earlier history. They are artefacts of those sessions (the
  EAP/SSD-CON link seeing an unexpected host handshake), not the fault.
- Cross-checked against the community table at forterfix.com/ps5-uart (957 codes
  against 471 in `data/emc-codes.json`): it annotates `80800000` as "kernel panic
  shutdown (possibly some of GDDR6 RAM ICs faulty)" and `808E0005` as
  "EAP_Fail (SSD_CON) - SIG1. Possibly TPM 2.0 related".

## Controls that eliminated the obvious

| hypothesis | test | result |
|---|---|---|
| jailbreak stack | boot with no exploit, no payloads, play the same disc title | crashes identically |
| install data | delete and reinstall the title from disc | crashes identically |
| database / cache | Safe Mode Rebuild Database, Clear Cache | no change |
| display bandwidth | 720p output | crashes identically |
| workload intensity | menu-driven slideshow recap (static images, negligible 3D) | crashes identically |
| thermal | max fan, cold room, die sensor spread | no change in time-to-fault |

## Component tests run so far

`ram-pattern` on firmware 13.60, console 192.168.8.170:

| run | size | passes | patterns | written + verified | verdict |
|---|---|---|---|---|---|
| 1 | 512 MiB | 4 | 4 | ~8 GiB | PASS, 0 mismatches |
| 2 | 2048 MiB | 2 | 4 | ~16 GiB | PASS, 0 mismatches |
| 3 | 256 MiB | 60 s soak, mixed | 4 | 40.8 GB in 60 s (648 MiB/s) | PASS, 0 errors |
| 4 | 2048 MiB | 3600 s burn-in, `mode=all` | 4 | **304.9 GB**, 141 full passes | PASS, 0 errors |

The hour run is the one that carries weight. Two gigabytes cycled through all four
patterns 141 times — every pattern rewritten and re-verified in full on each pass,
at roughly 85 MiB/s of verified traffic — with a single word never coming back
wrong. Cell-level and address-aliasing faults in the CPU's view of GDDR6 are now
hard to argue for; if this memory is failing, it is not failing where a CPU fill
and verify can see it.

That sentence is the boundary of the result, not a conclusion about the console:
the crash evidence is GPU page faults in both directions, and page tables are a
different animal from cells.

Per pattern the 2 GiB run took ~55 s (fill dominates verify), so roughly
0.3 GB/s of traffic including the rewrite. Twelve full rewrites of two gigabytes
produced not one mismatched word.

Two readings, and the second matters more:

1. The GDDR6 cells return what is written to them **under CPU traffic**, across
   two gigabytes — a quarter of the console's memory, which is as much as a
   single allocation will reasonably take.
2. This says nothing yet about the GPU's view of that memory. The crash evidence
   is GPU page faults in both directions, and page tables are not cells: a
   translation table the GPU reads wrongly is invisible to a CPU fill and
   verify. That is what `vram-pattern` (#9) exists to test, and why a PASS here
   does not close the memory question.

Note: the config parser clamps `size_mib` to 2048, so a request for 4096 is
silently scaled down. Deliberate (one allocation, bounded run) but worth knowing
when reading a log.

### `gpu-smoke` — the AGC path, from a payload (firmware 13.60)

```
module=libSceAgc.sprx load=ok
module=libSceAgcDriver.sprx load=ok
agc_init=0x00000000
direct=allocate=0x00000000 offset=0x2000428000
direct=map=0x00000000 address=0x20001c000
iter=0 submit=ok value=0x53c3f41b4a94ce15
iter=0 fence=ok elapsed_us=15503
iter=0 readback=ok
RESULT: PASS
```

A payload initialised AGC, allocated and mapped 1 MiB of GPU-visible direct
memory, submitted a `WRITE_DATA` packet, fenced in 15.5 ms, and read the value
back through the CPU mapping. The console stayed up.

This is the capability the whole M3/M4 branch depended on, and it is now proven
on the failing console rather than inferred from another project. It also means
a GPU test needs **no title package and no shaders** — a clear/copy submission is
a bare packet.

What it does not yet prove: one submission is a smoke test. Whether the GPU
sustains thousands of them (`gpu-soak`, #8) and whether its writes survive a
pattern check over a large allocation (`vram-pattern`, #9) are the questions that
bear on the crashes.

## What this means for the tests

1. A fault that the OS survives must be *observed from inside*, which is why the
   tests are payloads that print a verdict rather than log scrapers.
2. Two fault families sharing one memory pool means a **pattern test** on that
   pool is the highest-information test available: it either returns the bytes
   it wrote or it does not, with no interpretation in between.
3. Because the GPU also faults, the pool must be tested from **both sides** of
   the memory controller — CPU-side (`ram-*`) and GPU-side (`vram-*`).
4. Thermal and power being ruled out means the tests do not need to run long to
   be meaningful; a 60-second soak that flips one bit is a positive result.
