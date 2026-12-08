# ps5-hw-probe

Non-destructive component tests for a PlayStation 5 that crashes in games.

This repository builds small, single-purpose payloads that exercise **one**
hardware component each and print a machine-readable verdict. It exists to
answer a question a crash log cannot: *which part of this console is actually
failing* — RAM/GDDR6, the GPU's command path, or GPU-visible memory — without
opening the console and without guessing.

It contains **no jailbreak, no exploit, no key material, and no game data**.
Payload delivery is out of scope: you bring an already-jailbroken console and an
ELF loader (`elfldr` on port 9021 is the expected one).

**Read [`docs/09-findings.md`](docs/09-findings.md) first:** it is the stable,
evidence-linked summary of what the payloads have established, what they have
ruled out, and what a payload cannot reach, while
[`docs/06-investigation-log.md`](docs/06-investigation-log.md) remains the
chronological record.

## Why this exists

A refurbished PS5 crashes within seconds-to-minutes of starting any game. The
evidence gathered before this repo existed eliminated, in order:

| Ruled out | How |
|---|---|
| Thermal / liquid metal | 17 die sensors peak at 51–53 °C with a 6–7 °C spread, fan pinned at 100 %, crash point unchanged |
| Power delivery | Southbridge errlog empty across repeated crashes after a clear — no power-sequence code, no APU halt |
| Kernel-level fault | No `80800000` kernel panic in the same window |
| Display path / fill rate | 720p output behaves identically |
| Jailbreak stack | Clean control (no exploit, no payloads) crashes identically |
| Install data | Title deleted and reinstalled from disc, same crash |
| Storage contention | Rebuild Database / Clear Cache, no change |

What is left is the APU's graphics path and the GDDR6 it shares with the system.
No public tool tests either one from *inside* the console, which is why these
payloads exist. Full reasoning and the raw fault evidence: `docs/01-evidence.md`.

## What it is not

- Not a benchmark. A benchmark that scores well has still not told you whether
  memory returns the bytes you wrote.
- Not a stress test that tries to *destroy* the console. Every test allocates its
  own memory, writes only its own memory, and never touches system partitions,
  the disc, or another process.
- Not a jailbreak. Loading these requires a console you have already exploited.

## Documents

| file | question it answers |
|---|---|
| [`docs/09-findings.md`](docs/09-findings.md) | what has been established or ruled out, and what the payload method cannot reach |
| [`docs/10-linux.md`](docs/10-linux.md) | what a Linux install on the same console adds, and what it still cannot reach |
| [`docs/00-brief.md`](docs/00-brief.md) | what must this do, what is refused, what is still unknown |
| [`docs/01-evidence.md`](docs/01-evidence.md) | the measurements that scoped the tests |
| [`docs/02-architecture.md`](docs/02-architecture.md) | payload vs native app, repo layout, why one component per binary |
| [`docs/03-conventions.md`](docs/03-conventions.md) | toolchain pins, output format, definition of done |
| [`docs/04-delivery-plan.md`](docs/04-delivery-plan.md) | milestones, issue map, critical path, open questions |
| [`docs/06-investigation-log.md`](docs/06-investigation-log.md) | everything tried before this repo existed, in order, with the traps |
| [`AGENTS.md`](AGENTS.md) | rules for coding agents working in this repo |

## Test programs

One binary per component, in the order they can actually be built:

| binary | component | what it proves |
|---|---|---|
| `hello` | toolchain | a payload loads, prints, and exits cleanly |
| `mem-probe` | allocator pools | direct and flexible memory budgets, plus a 256 MiB flexible map/release |
| `ram-pattern` | GDDR6 via the CPU | every byte written reads back; mismatches reported by address and bit |
| `ram-soak` | GDDR6 via the CPU | sustained bandwidth + random access for N minutes without a bit flip or hang |
| `gpu-smoke` | GPU command path | one AGC submission completes and fences correctly |
| `gpu-soak` | GPU command path | thousands of submissions without a ring timeout |
| `vram-pattern` | GDDR6 via the GPU | GPU-written patterns read back correctly across the whole allocation |
| `vram-pattern` soak mode | GDDR6 via the GPU | sustained GPU-side traffic over the full allocation |
| `vram-frame-soak` | VideoOut + GDDR6 via the GPU | sustained compute dispatches with a registered VideoOut buffer flipping every frame, verified from the CPU |

On PS5 the system RAM **is** GDDR6, so `ram-*` and `vram-*` test the same silicon
from opposite sides of the memory controller. A failure in only one of them is
itself diagnostic.

## Status

Nothing is implemented yet. The plan and the issue graph are the current
artefact; implementation starts at milestone M1 (`hello`), because a payload
that cannot load and exit cleanly makes every later result meaningless.

## Safety

Read [`docs/00-brief.md`](docs/00-brief.md) before running anything. In short:
each test owns only memory it allocates, exits by returning from `main`, and
prints `RESULT: PASS|FAIL|SKIP` as its last line so a failure is a sentence, not
an interpretation.
