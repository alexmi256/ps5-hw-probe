# Delivery plan

## Sequence

| milestone | goal | exit criterion |
|---|---|---|
| **M1 toolchain** | a payload loads, prints, exits | `hello.elf` prints its version on the console and returns to the loader prompt |
| **M2 CPU memory** | GDDR6 from the CPU side | `ram-pattern` runs 512 MiB and prints a verdict; `ram-soak` runs 60 s |
| **M3 GPU path** | GPU submissions complete | `gpu-smoke` submits a clear, fences, and reads the surface back |
| **M4 GPU memory** | GDDR6 from the GPU side | `vram-pattern` verifies a GPU-written surface and reports mismatches |
| **M5 evidence** | the results are usable | a run book that turns transcripts into a verdict about the console |

M1 is deliberately small. A payload that cannot load and exit cleanly makes every
later result uninterpretable — including a "PASS".

## Issue map

| # | issue | milestone | blocked by |
|---|---|---|---|
| 1 | Build and run the upstream `samples/hello_world` payload | M1 | — |
| 2 | Repo build scaffold: shared `common/` + `make check` host suite | M1 | 1 |
| 3 | `tools/run.sh`: send ELF to `:9021`, record transcript | M1 | 1 |
| 4 | `ram-pattern`: four patterns, address localisation, verdict | M2 | 2 |
| 5 | `ram-soak`: bounded sustained bandwidth + random access | M2 | 4 |
| 6 | Spike: can AGC be driven from a payload, or does it need a native app? | M3 | — |
| 7 | `gpu-smoke`: AGC init, clear submission, fence, readback | M3 | 2, 6 |
| 8 | `gpu-soak`: thousands of submissions without a ring timeout | M3 | 7 |
| 9 | `vram-pattern`: GPU-written surface verified byte-for-byte | M4 | 7 |
| 10 | `vram-soak`: sustained GPU-side traffic over the full allocation | M4 | 9 |
| 11 | Run book: firmware matrix, baseline runs, how to read a verdict | M5 | 4, 7, 9 |

### Critical path

```
1 ──> 2 ──> 4 ──> 5
      │
      └──> 6 ──> 7 ──> 9 ──> 10
                     └──> 8
```

Issue 6 can run in parallel with 2–5: it needs the SDK installed, not the shared
harness. Everything that touches the GPU hangs off it, so it is the one item
worth starting early.

## Parallelism

- 1 → 2 and 3 can be done by separate workers once 1 lands; 3 touches only
  `tools/`.
- 4 and 6 are independent and can run concurrently.
- 5 and 8 are the same shape (a loop around a finished single-shot test) and can
  be written by one worker each, after their prerequisite passes on hardware.

## What the owner must provide

1. **Firmware version** as installed now (Q1). Every transcript records it, and a
   verdict compared across versions without it is meaningless.
2. **Console availability** for the two hardware checkpoints: after M1 and after
   M3. Each is a few minutes, with the console already exploited.
3. **How to reach the development machine** that runs the OpenCode workers
   (Q3). Design does not block on this; delivery does.

## What "the console is failing" looks like, per test

| test | positive result | what it implicates |
|---|---|---|
| `ram-pattern` | mismatches, addresses wander between runs | GDDR6 cells or the memory controller |
| `ram-pattern` | mismatches, a stable address repeats | a specific failing cell, or a code path that writes there |
| `ram-soak` | clean for 60 s but the app crashes | not a plain memory fault — the GPU path |
| `gpu-smoke` | submission never fences | the GPU hang the games hit, reproduced |
| `gpu-smoke` | completes but the surface reads back wrong | the GPU writes corrupt data: memory or the fabric, not scheduling |
| `vram-pattern` | fails while `ram-pattern` passes | the fault is on the GPU side of the memory controller |
| every test | clean, repeatedly | the fault is above the memory layer: driver, firmware, or a title-specific path |

The last row is the one to take seriously. If all seven tests pass for thirty
minutes each, the honest conclusion is that the hardware passes component tests
and the failure lives in the driver/title path — which is a different repair
conversation than "replace the board".
