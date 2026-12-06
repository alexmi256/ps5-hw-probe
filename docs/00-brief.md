# Brief

## Problem

A refurbished, out-of-warranty PS5 crashes within seconds to minutes of starting
any game. Every software channel that could explain it has been exhausted
(`01-evidence.md`). The remaining candidates are the APU's graphics path,
GDDR6, or the memory controller that joins them — and no public tool tests those
from inside the console.

The owner will not update the firmware, has no warranty route, and wants
evidence before opening the console to change thermal paste.

## What the project must do

1. Build small payloads that load on an already-jailbroken console via an ELF
   loader and run to completion.
2. Exercise **one** component per binary, with a verdict that is a measurement,
   not an opinion.
3. Be non-destructive: see the refuse list.
4. Produce output that can be recorded, diffed between runs, and handed to
   someone else without this conversation.
5. Run the same binary twice and give the same verdict on healthy hardware.

## Requirements

| id | requirement |
|---|---|
| R1 | Each test allocates its own memory and never writes outside it |
| R2 | Each test exits by returning from `main`; no `exit()`/`atexit` reliance |
| R3 | Last line of stdout is `RESULT: PASS`, `RESULT: FAIL <n> errors` or `RESULT: SKIP <reason>` |
| R4 | Machine-readable detail goes to stdout before the verdict, one record per line |
| R5 | A run is bounded by a duration or iteration flag, never unbounded by default |
| R6 | Tests are deterministic given a seed; the seed is printed and can be replayed |
| R7 | No payload writes to `/dev`, `/system_data`, `/user`, the disc drive, or another process's memory |
| R8 | Host-side logic (pattern generation, verification, reporting) is unit-tested without a console and runs in CI |

## Refuse list

These are design constraints, not implementation details. An issue that needs to
cross one of these lines is mis-scoped:

| refused | why |
|---|---|
| Writing to any block device or raw flash | bricks the console; not reversible |
| Testing memory outside our own allocations | requires kernel access we do not have and cannot safely use |
| Burning in at elevated temperature or voltage | the console is already failing; making it fail harder teaches nothing |
| Touching the disc drive, BD-J, or the drive firmware | unrelated to 3D workloads, and destructive failure modes |
| Shipping any Sony binary, key, or decrypted module | licence risk; the build must be reproducible from public sources |
| Modifying the jailbreak or its kernel patches | out of scope; the project consumes a jailbroken console |
| Anything that requires updating the console | explicitly refused by the owner |

## Open questions

| id | question | affects | working assumption |
|---|---|---|---|
| Q1 | Exact firmware version now installed | payload compatibility, AGC shader target | unknown — must be reported before M3 |
| Q2 | Can AGC be driven from a *payload*, or does GPU work require a packaged native app (`PPSAxxxxx`)? | M3–M5 shipping form | assume payload is impossible; M3 starts with a spike |
| Q3 | How is the remote development machine reached from the orchestrator? | delivery | unknown — blocks delegation, not design |
| Q4 | Is GDDR6 shared with system memory in a way that makes `ram-*` a valid memory test? | test design | yes — PS5 uses unified GDDR6, so the CPU path exercises the same silicon |

Q2 is the one that can change the shape of the project. It is filed as a spike
issue rather than assumed away.
