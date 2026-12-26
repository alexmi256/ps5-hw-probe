# Investigation log

What was tried, what was observed, and what each step eliminated. Written for
someone who finds this repository with the same symptom: a PS5 that crashes
seconds to minutes into any game, refurbished, out of warranty, jailbroken.

Read this before designing your own tests. Several of the steps below cost hours
because of a misleading tool or a wrong community reference, and those traps are
recorded at the end.

## The symptom, precisely

| | |
|---|---|
| titles | 5+ retail titles, disc and digital |
| time to failure | seconds to a few minutes after gameplay starts |
| console behaviour | two distinct modes — see below |
| OS code | `CE-108255-1` ("something went wrong with this game or app") |
| thermal | fan at 100 %, SoC 51–53 °C, no throttling |

### Two crash modes, and why the distinction matters

**Mode A — clean app crash.** The title dies, the error dialog appears, the
console stays alive and returns to the home screen. This is `CE-108255-1` and it
is what the OS reports. No reboot, no panic.

**Mode B — hard freeze.** The console locks up completely: no dialog, no
response, screen frozen or black. The only way out is holding the power button
until it shuts off, which the southbridge then records as
`80C00140 MainSOC_FORCEOFF — forced power off via power button`.

This distinction was initially missed and it corrupted an early reading of the
UART log: the log was full of `80C00140` records, which looked like the console
faulting, but most were the owner's own resets after Mode B. After clearing the
buffer and deliberately triggering Mode A crashes, the log stayed **empty** —
because a clean app crash never reaches the southbridge.

Consequence for anyone repeating this: **clear the errlog, then crash the
console without touching the power button, and read again.** Otherwise the log
records your resets, not the fault.

## Phase 1 — the logs the console already has

**Error History** (`Settings → System → System Software → Error History`) stores
one JSON record per event:

```json
{"titleId":"PPSA21564","shortError":"CE-108255-1","internalErrorCode":-2135293940,
 "messageBuffer":"Something went wrong with this game or app.\nASTRO BOT\n",
 "tick":63929784503762000,"displayVersion":"25.06-12.00.00.43-00.00.00.0.1"}
```

`tick` is microseconds since 0001-01-01, not .NET ticks — divide by 1e6.
`internalErrorCode` is the same class of code the kernel log reports.

**Kernel log** over `klogsrv` on TCP 3232, streamed *before* launching the
title because it is a ring buffer. Grepping the tail produced the fault:

```
### suspendPoint() is not called for 45 seconds (suspendPoint is waiting for previous)
# A user thread receives a fatal signal
# exception: 0xa0d0c00c (GPU_FAULT_SUSPENDPOINT_TIMEOUT_IN_RUN_ASYNC)
# proc ID: 97  proc name: eboot.bin
# (Async exception from GPU/system. No thread information.)
```

and, on other runs:

- `0xa0d0c00d` — the same timeout in a SUSPEND context
- `0xa0d0c005` — `GPU_FAULT_PAGE_FAULT_ASYNC`, GPU write to unmapped
  `0x1214140000`
- `# signal: 11 (SIGSEGV)` + `# reason: page fault (user read data, page not present)`
  + `# thread name: Background Worker #9` on a third title
- `Killing Shell UI since HP3D has timed out` — the compositor stalled too, so
  this was not confined to the title's context

**Eliminated:** nothing on its own, but it established three distinct fault
families across different titles — a CPU wild read, a GPU unmapped write, and a
GPU suspend-point timeout. That combination points at shared memory rather than
at one game's code.

## Phase 2 — coredumps

The console writes `devlog/system/sce_coredumps.0/<TITLEID>_<tick>/` containing
`prosperocore-*.prosperodmp` and a `-crash-video.webm`, then deletes the
directory seconds later. An FTP poller that mirrors new `.prosperodmp` files
during the crash catches them.

`.prosperodmp` is not documented anywhere. It decodes as an **LZ4 frame**
(magic `0x184D2204`, 64 KiB blocks) wrapping an **ELF64 `ET_CORE`** with 28
non-standard `PT_NOTE` sections plus ~305 × 16 KiB `PT_LOAD` pages, roughly 8:1
compressed. The fatal code is duplicated inside — `PROCESS_INFO+0x68`,
`GPU_INFO+0x2c`.

- The `-crash-video.webm` is a plain screen recording and says nothing about the
  fault.
- There is **no temperature data anywhere** in a dump (all 28 sections checked).
- `SYSTEM_INFO` does carry the NVMe SMART page: 43.9 °C, 81 % spare, 0 media
  errors, 4 unsafe shutdowns. Storage was not the problem.

**Eliminated:** storage (clean SMART), and any theory that needed a devkit
pipeline — the dump contains the answer without one.

## Phase 3 — telemetry

`ps5-exporter` on :9100, polled at 0.5 s, scraped to `metrics.prom` during the
crash.

- 17 die sensors (`soc0`–`soc15`, `cpu`): peak 51–53 °C, **6–7 °C spread** across
  the whole die, fan duty 1.0 for the entire run.
- GPU boost ~2.1 GHz held to the last sample before the fault.
- Rail power collapses *in the samples after* the fault (98 W → 30 W, 2.23 GHz →
  1.80 GHz). That is the title's load disappearing, not a power failure.
- Time to failure did not change when the console was moved to a colder room.

**Eliminated:** thermal (no hotspot, no ramp, no throttling at full power) and a
whole class of "the PSU browned out" theories.

## Phase 4 — the southbridge log over UART

A 3.3 V USB-UART adapter on the board's UART pads, `errlog 00..1F`. This is where
most of the time was lost, and the traps are in the last section.

What the log contains, once read correctly:

| code | meaning |
|---|---|
| `80C00140` | APU halt, forced power off via power button — **usually the owner's reset** |
| `80800000` | kernel panic shutdown |
| `C0020303` | APU not responding, trying init or reboot |
| `80000009` | AC-in detect, unexpected power loss |
| `80810001` | power sequence error (names GDDR6, APU, data line) — with the timestamp decoded it follows an `80000009` power loss by one second |
| `E0000004` | **invalid checksum on the command line — a framing error, not a fault** |

Three readings that matter:

1. **Before clearing:** 32 records dominated by `80C00140`, `80800000`,
   `C0020303` — consistent with repeated manual resets after Mode B freezes.
2. **After clearing, during Mode A crashes:** the log stayed **empty**. No power
   event, no APU halt, no panic. The OS survived every one of those crashes.
3. **Decode the timestamp field before reading power into the log.** The second
   field is an EMC RTC timestamp (seconds since 2012-01-01). It puts `80810001`
   (2026-11-28 22:11:12) one second after `80000009` (22:11:11) — a power cut
   followed by the sequence error, not a spontaneous one — and dates every
   `808E*` record in the Dec 10 capture to 2026-12-08, our own test day, so those
   six triples are artefacts of the test sessions and not of the fault.

**Eliminated:** power delivery and APU halt as the cause of the clean crashes.
The console is not browning out; it is killing a title.

## Phase 5 — controls

| hypothesis | test | result |
|---|---|---|
| jailbreak stack | boot with no exploit and no payloads, play the same disc title | crashes identically |
| install data | delete and reinstall the title from disc | crashes identically |
| database / cache | Safe Mode → Rebuild Database, Clear Cache | no change |
| display path | force 720p output | crashes identically |
| thermal | fan pinned, console moved to a cold room | no change in time-to-fault |
| storage contention | NVMe SMART + rebuild | clean |

## Phase 6 — workload sensitivity

The most recent evidence, and the most informative:

- **A menu-driven slideshow recap** (static images, minimal 3D, near-zero fill
  rate) still crashed the console.
- **720p instead of 4K** changed nothing.

Together these kill the "GPU load", "fill rate" and "memory bandwidth"
explanations. The fault is not proportional to how hard the GPU is drawing. It
happens when the GPU is asked to do *anything* sustained, including decoding and
presenting still images.

That pattern — failure independent of workload intensity — is characteristic of a
fault in the memory path or the GPU's command/completion path, not of thermal
saturation or power draw.

## What was eliminated, and by what

| ruled out | evidence |
|---|---|
| thermal / liquid metal | 6–7 °C die spread, 51–53 °C peak, fan 100 %, no ramp, cold room no better |
| power delivery | errlog empty across clean crashes; rails flat before the fault |
| kernel-level fault (clean crashes) | no `80800000`, no `C0020303` after a clear |
| display / bandwidth / fill rate | 720p identical; slideshow crash |
| jailbreak stack | clean control with no exploit crashes the same |
| install data | reinstall from disc |
| storage | NVMe SMART clean, rebuild no change |
| the games themselves | five titles, three fault families, two crash modes |

## What remains

The APU's graphics/command path, the GDDR6 it shares with the system, or the
memory controller between them. Nothing observable from software has separated
those three yet, which is precisely what this repository exists to do.

## Traps, recorded so nobody repeats them

1. **`NG E0000004` is not "southbridge cannot read errors".** It is
   `kRxInvalidCsum`: the EMC rejects a command line that carries no checksum,
   before it parses anything. The community code table is wrong for the whole
   `E0000001..6` range. Consequence: `help`, `?` and every other command "fail
   identically", which looks like a dead console and is a framing bug. Command
   lines are `<cmd> [args]:<CSUM>\n` where CSUM is the low byte of the ASCII sum,
   two uppercase hex digits.
2. **Slot indices are hex.** `errlog 0A`, not `errlog 10`. Decimal indexing reads
   the wrong slot and produces silence that looks like an empty log.
3. **There is no `0x05` / Ctrl+E mode byte** on this EMC, whatever the guides say.
   Sending one earns `NG E0000003` (invalid character).
4. **A passive UART "monitor" records nothing.** The EMC never speaks unless
   spoken to, not even across a boot. Poll `errlog` and diff instead.
5. **Do not trust the errlog until you have cleared it.** Otherwise you are
   reading your own power-button resets.
6. **The PS5 FTP server lies, twice.** First, `NLST <path>` on a missing path returns the *current* directory and `RETR` on a directory streams raw dirent blocks instead of failing. Second, its capabilities change between payload versions: v0.22 dropped directory listing entirely (trap 9). `NLST` on a missing path returns the *current*
   directory, and `RETR` on a directory streams raw dirent blocks instead of
   failing. A "copy the crash dumps" loop once mirrored two levels of `/`.
   Verify with `CWD`+`PWD` and whitelist names.
7. **A crash video is not evidence.** Screen recording, no fault data.
8. **`klog` has no temperatures**, and a `.prosperodmp` has no temperatures
   either. Any thermal claim must come from exporter metrics across the hang.
9. **The crash dumps did not move after the firmware update.** On 13.60 they are
   still at `/devlog/system/sce_coredumps.0/<TITLEID>_<tick>/`. What changed is
   the FTP server: the autoloaded `ftpsrv` is now **v0.22**, which has no `NLST`,
   `CWD`, `LIST` or `MLST` (`MLSD` returns `550`), and `RETR`/`SIZE` stop working
   below path depth 3. A listing-based poller therefore captures nothing and
   looks like a moved directory. Verified by `RETR` on the parent (dirent blocks
   contain `PPSA38500_1796534319`) while `RETR` on any child returns `550`.
   **Not every build behaves this way**: `ftpsrv v1.16-ng` implements `NLST`,
   `CWD`, `MLSD` and `MLST` and lists the dumps normally, so the limitation is
   specific to v0.22. Any future capture must fetch a known flat path or use a
   server that can list, and must copy within seconds of the crash —
   `tools/capture-coredumps.py` polls and copies at first sight.
10. **Coredumps are deleted quickly, and a stale dirent block outlives them.**
    With ftpsrv v1.16-ng, `NLST /devlog/system/sce_coredumps.0` returns only
    `.` and `..`, while `RETR` of the same directory still streams a 64 KiB
    dirent block containing `PPSA38500_1796534319` and `NPXS40087_1796523136`.
    The names are real but the entries are gone: the block has not been
    overwritten yet. A payload `opendir`/`readdir` walk returned 0 entries for
    the same reason — the directory was empty by then, not invisible.
    **An earlier version of this note claimed a per-process filesystem view.
    That was wrong**, and the stale dirent block is what produced the illusion.
    Consequence: a capture has to be running *before* the crash and copy the
    directory within seconds. Anything that discovers dumps later is reading
    deleted entries.
11. **"Only the first GPU submission executes" was our own missing call, not a
    hardware fault.** We measured `gpu-smoke iterations=4` and
    `vram-pattern markers=4`: submission 0 fenced in 13 ms and read back
    correctly, submissions 1–3 returned `0` from `sceAgcDriverSubmitDcb` and
    then never fenced and never wrote. `markers=1` passed. For a while that was
    read as a possible fault in the console's command/completion path — exactly
    the class of fault this repository exists to find — and it was not. The
    harness submitted and polled but never called `sceAgcSuspendPoint`. The
    reference implementation calls it after every submit, before polling the
    marker (`BrinooTk/castation tooling/probes/gpu_repeat.cpp:145-153`, 300
    rounds), and **without it the ring does not advance past the first
    submission in a process**. The console's own crash log,
    `suspendPoint() is not called for 45 seconds`, was the same stall staring
    back at us; our harness was reproducing the games' stall by omitting the
    games' missing call.

    The rule: **submit, `sceAgcSuspendPoint`, then poll the fence — every
    time.** `common/gpu.c` owns that order now (`gpu_submit_round()`), the three
    GPU payloads record `submit i=<n> rc=<hex>` followed by
    `suspend i=<n> rc=<hex>`, and a module without the symbol is
    `RESULT: SKIP sceAgcSuspendPoint unavailable` rather than a partial result
    that proves only one submission works. Before calling a working driver
    "hardware", diff the call sequence against the reference; a missing call
    that a reference makes on every iteration looks exactly like a hardware
    limit that only appears on the second iteration.

## If you have this symptom, do this in order

1. Reproduce once and note which crash mode you get (dialog vs freeze).
2. Read Error History — it costs nothing and gives the OS code.
3. Stream klog *before* launching, then crash. Read the symbolic exception name.
4. Scrape exporter metrics during the crash; ignore samples after the fault.
5. Clear the southbridge errlog, crash without touching the power button, read
   again. An empty log is a result: it means the OS survived.
6. Only then consider hardware. If the fault is independent of workload
   intensity and the die is cool and evenly cooled, repasting is not the answer.
