# Run book

This is the operator's document for issue #11. It answers two questions: how do
I run each component test, and what does the log I get back mean? It is written
for the owner in three months, or for anyone else who inherits the console and
the repository.

The engineering rules are in [`00-brief.md`](00-brief.md) and
[`03-conventions.md`](03-conventions.md); this document does not replace them.

**Status at this commit.** Five hardware results are recorded in this
repository: two `ram-pattern` runs, two `ram-soak` runs and one `gpu-smoke` run
(`01-evidence.md:110-177`). `hello-log` has no stored hardware transcript.
`gpu-soak` has no hardware run at all (#23). `vram-pattern` has been rebuilt on
the compute-dispatch path (#35), but that path has no recorded hardware run yet;
the earlier packet-path attempt stalled inside a driver call (#26).
`vram-frame-soak` (#45) is new and has no hardware run. Do not read this document
as a claim that every test has passed.

**Citation convention.** A factual statement is followed by a document line, a
source file line, or an issue number. A statement with no citation is guidance
about how to operate the tests, not a measured result. Logs quoted here are from
`01-evidence.md` or the issue named beside them; nothing has been invented for
this document.

---

## 1. Preconditions

### 1.1 The console

The console must already be jailbroken and reachable on the LAN. Payload
delivery is out of scope: you bring an exploited console and an ELF loader
(`README.md:11-13`). The owner must be present, because the console is the
artefact under test and its state is evidence (`03-conventions.md:158-165`).

Every transcript must name the firmware version. A verdict compared across
firmware versions without it is meaningless (`03-conventions.md:99-107`;
`02-architecture.md:237`). Every hardware result in this repository is from
firmware **13.60** (`01-evidence.md:112`).

Before anything else, probe the console. The script checks all four ports with a
per-port deadline and distinguishes "refused" (host up, service down) from
"timeout" (no answer) (`tools/ps5-status.sh:52-95`):

```bash
tools/ps5-status.sh --host 192.168.8.170
```

| exit | meaning | what to do |
|---|---|---|
| `0` | loader port 9021 is open | ready to send |
| `2` | host answers, but 9021 is closed | the loader is not running; do not send |
| `3` | nothing answers at all | the console is off or hung; power-cycle is the owner's call |

These exit codes are defined in `tools/ps5-status.sh:14-17` and produced by
`tools/ps5-status.sh:89-95`.

### 1.2 Services, and which ones are required

| port | service | required | why |
|---|---|---|---|
| `9021` | `elfldr` | yes | every payload is streamed here; `elfldr` on 9021 is the expected loader (`README.md:13`, `02-architecture.md:5-7`) |
| `2121` | FTP, normally `ftpsrv` | yes | the verdict is a flat file on the console, fetched over FTP (`02-architecture.md:178-206`); `tools/burn-in.sh:30-31` uses 2121; also where the owner-maintained firmware file is read (section 6) |
| `3232` | `klogsrv` | optional | live kernel log, useful when a test hangs (`01-evidence.md:20`; `06-investigation-log.md:56-58`); a best-effort firmware channel, but `klogsrv` sends no banner, so section 6 explains what it can and cannot supply |
| `9100` | `ps5-exporter` | optional | telemetry during a hang (`01-evidence.md:79-85`; `06-investigation-log.md:104-117`); its `ps5_info` metric is the firmware channel `tools/run.sh` prefers |

In payload terms, the console must have `elfldr` loaded and listening on 9021
(`README.md:11-13`; `02-architecture.md:5-7`) and an FTP server such as `ftpsrv`
on 2121. `klogsrv` and `ps5-exporter` are optional, but load them before a GPU
or soak run if you want evidence from a hang; starting them after a freeze is
too late for the fault. This repository does not ship or install these
services; it consumes an already-exploited console.

`ftpsrv v1.16-ng` is the recommended FTP server: it implements `NLST`, `CWD`,
`MLSD` and `MLST`, and lists directories normally
(`06-investigation-log.md:223-227`). The autoloaded `ftpsrv v0.22` does not
implement those commands, and its `RETR`/`SIZE` stop working below path depth 3
(`02-architecture.md:187-190`). The tests in this runbook fetch exact flat paths
such as `/data/probe-ram-pattern.log`, so v0.22 is sufficient for the verdicts;
v1.16-ng, or another server that can list, is needed when you want to inspect
the filesystem rather than fetch a known name.

**The loader does not relay payload stdout.** On firmware 13.60, `elfldr`
accepts the ELF, closes the connection immediately, and the payload's `printf`
output is lost; the only proof of execution is the kernel log line
`# process pid=N, payload.elf calls exit() exit_value=0`
(`02-architecture.md:180-186`). That is why every payload writes a flat file and
why `tools/run.sh` will normally exit with `UNKNOWN (console stopped
responding)` even when the test ran perfectly. Read the file, not the runner's
exit code.

### 1.3 One GPU payload per boot, and the `gpu-busy` marker

The graphics stack is **not safe to re-drive within one boot**. On firmware
13.60, repeated GPU payload runs wedged it: four processes died at one address
(the AGC compositor, an `eboot.bin`, two system processes), direct-memory
allocation began returning `0x80020023`, and a later `vram-pattern` run hung
after writing only its config line (`02-architecture.md:114-123`; #24). The
operational rule is therefore:

> **Run one GPU payload, read its verdict, then reboot before running any other
> GPU payload.** A payload that returns normally has cleared the marker; a
> payload that hangs has left it, and the console needs a power cycle before the
> next attempt (`02-architecture.md:173-176`).

`gpu-smoke`, `gpu-soak`, `vram-pattern` and `vram-frame-soak` implement this
rule. Before their first AGC call they write `/data/ps5-hw-probe/gpu-busy`, and
they remove it after a clean teardown (or when init was refused before anything
was initialised) (`02-architecture.md`, "GPU path"; `common/gpu.c`). All four
also check it before touching AGC.

The marker carries a boot identity as well as the payload that wrote it:

```
probe=<payload name> version=<payload version>
written=<UTC timestamp, YYYY-MM-DDTHH:MM:SSZ>
boot_mono=<CLOCK_MONOTONIC seconds when written>
state=wedged
```

`CLOCK_MONOTONIC` resets at boot, so if the stored `boot_mono` is more than the
5 s tolerance ahead of the current monotonic clock, the marker is from an
earlier boot. A run that finds one records
`gpu-busy=stale stored_mono=<n> current_mono=<n> action=cleared`, deletes the
file and continues. A marker from **this** boot still refuses with
`RESULT: SKIP graphics stack previously wedged; reboot the console or delete /data/ps5-hw-probe/gpu-busy`
before touching AGC. A marker with no parseable `boot_mono` is treated as this
boot's (fail closed), because it cannot prove a reboot. Presence is tested as
"exists and is non-empty"; an empty file counts as absent (`common/gpu.c`).

The marker is a **lifecycle flag, not a hardware verdict**. It means "a GPU
payload started, and did not complete a clean teardown"; it does not say why,
and it does not prove the GPU is damaged (`02-architecture.md`, "GPU path"). A
stalled driver call or a hard freeze also leaves it set.

### 1.4 Before every run

1. **Probe.** `tools/ps5-status.sh` must exit 0 (`tools/ps5-status.sh:89-95`).
2. **Record the three identifiers.** Builder, SDK release and firmware; the
   runner derives the last two where it can and records which channel won
   (section 6; `03-conventions.md:99-107`).
3. **Know the boot state.** No game and no other GPU payload in this boot. For
   any GPU payload, check the marker (section 1.5); for `gpu-smoke`, reboot
   first if you are unsure.
4. **Build in the reference container.** A host build with clang 23 produces a
   different ELF (OS/ABI FreeBSD, entry `0x0`) and is for iteration only
   (`03-conventions.md:84-97`).
5. **Decide append or truncate before sending.** `probe_open()` appends by
   default, so a rerun keeps the previous records and the log is not the first
   casualty of a mistake. A payload can ask for a fresh file with
   `log_mode=truncate` in its config (or `probe_open_flags(...,
   PROBE_LOG_TRUNCATE)`), which truncates once at open and records
   `log=truncated`. The burn-in profiles set `log_mode=truncate`, and their
   runners append a run marker before launching; see section 1.6. Doing it by
   hand is fine when you want a single-run file, but an append-mode log is the
   safer default because a hang is exactly when the earlier records matter.
6. **Send, wait for `RESULT:`, fetch the log.** Do not rely on the loader socket.
7. **Save the transcript.** The payload log has no timestamp; `tools/run.sh`
   writes one into its own header along with the builder, SDK and firmware.
8. **Reboot after any GPU payload** before the next one (`02-architecture.md:173-176`).

Payload ELFs are gitignored (`*.elf` in `.gitignore`), so a fresh checkout has no
binaries. A long run legitimately refuses with `no such payload ... (build it
first)` if you forgot to build (#19 comment).

### 1.5 Commands used below

Build inside the container. The image is the reference environment
(`03-conventions.md:32-58`); the repository is mounted at `/work` and
`PS5_PAYLOAD_SDK` is exported by the image (`docker/Dockerfile:52-61`).

```bash
make docker-build
make docker-shell
# now inside the container:
for p in hello-log mem-probe ram-pattern ram-soak gpu-smoke gpu-soak vram-pattern vram-frame-soak; do
    make -C "payloads/$p"
done
```

The build shell is a container; `exit` back to the host before running the
per-test send/fetch blocks below, or define the helpers in that shell. The ELF
appears in the host's `payloads/<name>/` because the repository is mounted at
`/work` (`Makefile:8`, `74-75`; `docker/Dockerfile:61`).

On the host, these helpers keep the per-test commands short. They use the same
FTP method as `tools/burn-in.sh`: full paths, no `CWD`, because the console's
`ftpsrv v0.22` does not implement `CWD` (`tools/burn-in.sh:162-191`).

```bash
export HOST=192.168.8.170
FTP="curl -sS --connect-timeout 5 --max-time 20 --ftp-method nocwd"

get() {  # get <remote-path> <local-file>
    $FTP "ftp://$HOST:2121$1" -o "$2"
}

put() {  # put <remote-path> <local-file>
    $FTP -Q "*MKD /data/ps5-hw-probe" -T "$2" "ftp://$HOST:2121$1"
}

truncate_log() {  # truncate_log <remote-path>
    : > /tmp/empty
    put "$1" /tmp/empty
}

wait_log() {  # wait_log <remote-path> <local-file> <seconds>
    local end=$(( $(date +%s) + $3 ))
    while [ "$(date +%s)" -lt "$end" ]; do
        get "$1" "$2" 2>/dev/null || true
        grep -q '^RESULT:' "$2" 2>/dev/null && return 0
        sleep 5
    done
    get "$1" "$2" 2>/dev/null || true
    grep -q '^RESULT:' "$2" 2>/dev/null
}
```

Send with the repository runner:

```bash
tools/run.sh "payloads/<name>/<name>.elf" --host "$HOST" --out transcripts || true
```

`tools/run.sh` probes 9021 first and refuses if it is closed
(`tools/run.sh:73-91`), streams the ELF, reads the loader reply until EOF or the
deadline, and classifies the transcript only by whether it contains a line
starting with `RESULT:` (`tools/run.sh:113-144`). Because stdout is not relayed
(`02-architecture.md:180-186`), exit 3 and `UNKNOWN (console stopped
responding)` are the **normal** outcome for a healthy payload. The `|| true`
above is deliberate: the file is the receipt.

Check the GPU marker:

```bash
if get /data/ps5-hw-probe/gpu-busy /tmp/gpu-busy 2>/dev/null && [ -s /tmp/gpu-busy ]; then
    echo "gpu-busy present: reboot before any GPU payload"
else
    echo "gpu-busy absent or empty: the stack is not marked wedged"
fi
```

Upload a config with `put`, for example:

```bash
put /data/ps5-hw-probe/ram-pattern.conf /tmp/ram-pattern.conf
```

### 1.6 Run markers, log mode and the overlap refusal

A long run appends an identity line to its log before the payload starts:

```text
run=<epoch>-<pid> profile=<path> size_mib=<n> seconds=<n>
```

The lines after that marker, up to the next `run=` line, are that run's block.
`tools/burn-in.sh` and `tools/vram-burn-in.sh` look for `RESULT:` only inside
their own block, so an older verdict in an append-mode file cannot satisfy them
and a later run's records cannot bury the answer (#41). Do the same when reading
a log by hand: find the `run=` line you care about before quoting a `RESULT:`.

`log_mode` in a burn-in config controls the payload's side of the file:

| `log_mode` | what the payload does | when |
|---|---|---|
| `append` (default) | opens with `O_APPEND`; earlier runs survive and the header says `log=append` | a direct send, and the general rule from #31: a hang keeps what was written before it |
| `truncate` | truncates once at open; the header says `log=truncated` | the long burn-in profiles, so each run starts from a clean file |

Truncate does not erase a trailing `run=` marker: the payload keeps it, so the
fresh file still identifies the run that just started. The default is `append`
because the previous log is evidence, and a runner can always delimit its own
block without destroying it.

Before launching, the scripts fetch the log and look at its newest marker. If
that marker has no `RESULT:` after it and the run's own `seconds` plus a 120 s
margin has not fully elapsed, they refuse and exit `75`:

```text
burn-in.sh: refusing to start: a run is still in flight
burn-in.sh:   run=1700000000-1234 profile=configs/ram-soak-1h.conf size_mib=2048 seconds=3600
burn-in.sh:   no RESULT after that marker; only 100s of its 3600s + 120s margin has elapsed
burn-in.sh: --force starts anyway: the two runs share one console and one log,
burn-in.sh: and starting now may overwrite or lose the in-flight verdict.
```

`--force` is for the deliberate case; it starts the second run anyway, and the
in-flight verdict may be overwritten or lost. Once the window has fully elapsed
(a run that hung long ago), a new run proceeds without `--force`.

Two console-free modes exist for inspecting a saved log:

```bash
tools/burn-in.sh --check-log /tmp/probe-ram-soak.log --now 1700000100
tools/burn-in.sh --check-log /tmp/probe-ram-soak.log --now 1700000100 --force
tools/burn-in.sh configs/ram-soak-1h.conf --dry-run
```

`--check-log` runs the overlap check and exits `0` or `75`; `--dry-run` prints
the effective config, including `log_mode`, without uploading anything. Both
are what the host test exercises without a console.

---

## 2. The tests

Each section follows the same shape: what it exercises, the exact commands, the
expected duration, what each verdict means for **this** test, what a PASS does
not prove, and the log lines that matter. All payloads write key=value records
and put `RESULT:` last (`common/probe.c:64-115`; `03-conventions.md:123-135`).

### 2.1 `hello-log`

**Exercises.** The delivery and logging channel rather than hardware: it opens
`/data/probe-hello-log.log`, writes two records and a verdict, and returns from
`main` (`payloads/hello-log/src/main.c:15-22`; `common/probe.c:26-115`). It is
the M1 "a payload loads, prints and exits" check (`04-delivery-plan.md:7`).

**Build.**

```bash
make docker-build
make docker-shell
make -C payloads/hello-log
```

**Run and fetch.**

```bash
truncate_log /data/probe-hello-log.log
tools/run.sh payloads/hello-log/hello-log.elf --host "$HOST" --out transcripts || true
wait_log /data/probe-hello-log.log /tmp/hello.log 15
cat /tmp/hello.log
```

**The path is now self-describing.** `probe_open("hello-log", ...)` opens
`/data/probe-hello-log.log`, and the payload's own `channel=` record prints the
path returned by `probe_path()` rather than rebuilding it from the probe name,
so the record always names the file that exists. An older build wrote
`/data/probe-hello.log` and printed that shorter path (#14); try it only when
looking at an old capture.

**Expected duration.** No timed loop; seconds. No hardware timing is recorded
for this payload. Issue #2 describes the flat-file mechanism as proven by
`hello-log`, but no transcript from that run is stored in this repository, so
the table in section 3 marks it as having no recorded hardware transcript rather
than as a PASS.

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | the payload loaded, wrote the records, wrote the verdict and returned |
| `RESULT: FAIL` | not produced by this payload: it has no failing measurement (`payloads/hello-log/src/main.c:15-22`) |
| `RESULT: SKIP` | not produced: it has no skip path |
| no log / no `RESULT:` | a build, loader, FTP or path failure. It is **not** a memory or GPU result |

**What a PASS does not prove.** That any component works. It proves only that
one ELF loaded, executed, wrote to `/data` and returned; it says nothing about
RAM, the GPU, or the rest of the matrix.

**Lines that matter.**

| line | why |
|---|---|
| `probe=hello-log version=0.1.0` | the payload actually ran (`common/probe.c:54`) |
| `channel=flat-file path=...` | the channel record; note the path mismatch above |
| `note=written by the payload process, read back over FTP` | second record, proving per-line writes |
| `RESULT: PASS` | last line, fsynced (`common/probe.c:108-111`) |

### 2.2 `ram-pattern`

**Exercises.** GDDR6 through the CPU by allocating `size_mib`, then filling and
verifying every 64-bit word with each of four patterns for `passes` rounds, and
rewriting the whole buffer before every verify so a stale cache line cannot mask
a bad cell (`payloads/ram-pattern/src/main.c:86-142`;
`common/patterns.c:49-87`).

**Build.**

```bash
make docker-build
make docker-shell
make -C payloads/ram-pattern
```

**Configure.** Defaults are 512 MiB, 4 passes and seed 24242; `size_mib` is
clamped to 1..2048 and `passes` to 1..64
(`payloads/ram-pattern/src/config.h:21-29`). Upload an explicit config so the
log is self-describing:

```bash
cat > /tmp/ram-pattern.conf <<'EOF'
size_mib=512
passes=4
seed=24242
EOF
put /data/ps5-hw-probe/ram-pattern.conf /tmp/ram-pattern.conf
```

**Run and fetch.**

```bash
truncate_log /data/probe-ram-pattern.log
tools/run.sh payloads/ram-pattern/ram-pattern.elf --host "$HOST" --out transcripts || true
wait_log /data/probe-ram-pattern.log /tmp/ram-pattern.log 300
cat /tmp/ram-pattern.log
```

**Expected duration.** Run 1 (512 MiB, 4 passes, 4 patterns) measured about
6.8 s total across the four pattern records (#4). Run 2 (2048 MiB, 2 passes)
takes minutes; `01-evidence.md:132` records about 55 s per pattern at 2 GiB.
Allow 4 min for the 2 GiB case.

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | all four patterns, every pass, every word read back correctly (total errors 0) |
| `RESULT: FAIL n errors` | at least one word differed; look for `pattern=... pass=0` and `mismatch` lines. `n` is the total bad words across patterns (`payloads/ram-pattern/src/main.c:122-152`) |
| `RESULT: SKIP ...` | the test did not run: `short allocation` (`obtained_mib=0`) or an unreadable config (`payloads/ram-pattern/src/main.c:63-82`). A skip is not a clean memory result |

**What a PASS does not prove.** It does not test the GPU's view of memory or
the page tables, and it does not cover the whole console: 512 MiB or 2 GiB is a
fraction of the 16 GiB the machine has (`01-evidence.md:136-145`;
`configs/README.md:38-46`). It exercises the CPU's path to the cells, not the
GPU read path that the crash evidence also implicates
(`01-evidence.md:49-59`). A single pass can also miss an intermittent cell,
which is why `ram-soak` exists (`configs/README.md:14-18`).

**Lines that matter.**

| line | why |
|---|---|
| `probe=ram-pattern version=...` | start of this run |
| `config=size_mib=... passes=... seed=... rejected=...` | what actually ran, including clamped values and dropped config lines (`payloads/ram-pattern/src/main.c:70-72`) |
| `alloc=requested_mib=... obtained_mib=...` | the size actually obtained; a silent fallback would invalidate the run (`03-conventions.md:117-118`) |
| `pattern=<name> pass=1 errors=0 time_us=...` | one line per pattern on a clean run |
| `pattern=<name> pass=0 errors=... first=0x...` | the first bad offset for that pattern (`payloads/ram-pattern/src/main.c:124-139`) |
| `mismatch offset=... expected=... got=...` | up to eight examples; the offsets are the datum |
| `RESULT: PASS` or `RESULT: FAIL n errors` | the verdict |

If a request for 4096 MiB appears as 2048 in the log, that is the documented
clamp, not corruption (`01-evidence.md:147-149`;
`payloads/ram-pattern/src/config.h:21-24`).

### 2.2a `mem-probe` — run this first (issue #58)

**Exercises.** No pattern and no persistent allocation. It reads the direct and
flexible memory budgets, tries one 256 MiB `sceKernelMapFlexibleMemory`,
releases it immediately, and records every return code. Run it on the boot
where a flexible soak will follow: the available figure is the budget that soak
can actually use.

**Build.**

```bash
make docker-build
make docker-shell
make -C payloads/mem-probe
```

**Run and fetch.**

```bash
truncate_log /data/probe-mem-probe.log
tools/run.sh payloads/mem-probe/mem-probe.elf --host "$HOST" --out transcripts || true
wait_log /data/probe-mem-probe.log /tmp/mem-probe.log 30
cat /tmp/mem-probe.log
```

**Expected duration.** Seconds; there is no timed loop.

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | the queries worked and the 256 MiB map/release was recorded. A refused map is still a PASS; its `rc=` is the measurement |
| `RESULT: FAIL n errors` | a size query failed, a mapping reported success without an address, or the release failed (the budget was not returned) |

**What a PASS does not prove.** It does not test memory contents and does not
prove the whole flexible budget is usable for a long soak. It reports one
256 MiB map; choose `chunk_mib` from `available_flexible_memory mib=` and let
the soak report partial allocation if the allocator stops earlier.

**Lines that matter.**

| line | why |
|---|---|
| `direct_memory_size bytes=... mib=...` | the direct-memory pool size |
| `configured_flexible_memory rc=... mib=...` | what the kernel configured |
| `available_flexible_memory rc=... mib=...` | what is actually available now |
| `map_flexible_256mib rc=... obtained_mib=...` | whether one default chunk maps; a non-zero `rc` is data |
| `release_flexible_256mib rc=...` / `...=skipped` | the mapping was returned, or was never made |
| `available_flexible_after rc=... mib=...` | confirms the release was visible to the budget |

Then run the big flexible soak on the same boot:

```bash
tools/burn-in.sh configs/ram-soak-1h-flexible.conf --host "$HOST"
```

If `available_flexible_memory mib=` is below 256, lower `chunk_mib` in the
profile (clamp 16..1024) before starting; otherwise the first chunk is refused
and the run correctly reports `RESULT: SKIP short allocation`.

### 2.3 `ram-soak`

**Exercises.** Sustained CPU-side GDDR6 traffic for a bounded wall-clock time in
sequential, seeded-random or `mode=all` sweeps, where `mode=all` cycles all four
patterns and counts completed full passes
(`payloads/ram-soak/src/soak.h:30-47`; `payloads/ram-soak/src/soak.c:293-356`).
It is the test for a fault that needs minutes of traffic, not one fill
(`configs/README.md:14-18`).

**Build.**

```bash
make docker-build
make docker-shell
make -C payloads/ram-soak
```

**Run the 60 s smoke profile** (matching the first recorded soak):

```bash
cat > /tmp/ram-soak-60s.conf <<'EOF'
size_mib=256
seconds=60
mode=mixed
tick_s=1
seed=24242
EOF
tools/burn-in.sh /tmp/ram-soak-60s.conf --host "$HOST"
```

**Run the one-hour profile:**

```bash
tools/burn-in.sh configs/ram-soak-1h.conf --host "$HOST"
```

**Run the flexible-memory profile** (after `mem-probe` on the same boot):

```bash
tools/burn-in.sh configs/ram-soak-1h-flexible.conf --host "$HOST"
```

`pool=flexible` maps `chunk_mib` (default 256, clamp 16..1024) chunks with
`sceKernelMapFlexibleMemory`, up to `segments` (1..8), stopping at the first
refusal or after `seconds`. Every mapped chunk is released with
`sceKernelReleaseFlexibleMemory` on every exit path; the log carries
`chunk=<n> alloc=0x... obtained_mib=...`, the per-chunk test result, and
`release=pool=flexible mapped=... released=...`. The direct profile is
unchanged and remains the default.

`tools/burn-in.sh` uploads the profile to `/data/ps5-hw-probe/ram-soak.conf`,
appends its `run=` marker to `/data/probe-ram-soak.log`, sends the ELF, polls
the log, and captures the verdict and log path (`tools/burn-in.sh`). The profile
sets `log_mode=truncate`, so the payload starts a clean file and keeps the
marker; the script reads `RESULT:` only inside its own block (section 1.6). It
uses the FTP method above and never retries a silent console.

**Expected duration.** The configured `seconds` plus at most 120 s of margin
(`tools/burn-in.sh:216-219`): a 60 s run finishes within about 3 minutes of
wall clock including polling; the 3600 s run took one hour in practice (#19).
The first poll interval is 60 s by default (`tools/burn-in.sh:32`).

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | `errors=0`: every verified word across the run read back correctly |
| `RESULT: FAIL n errors` | a mismatch was seen; the run stops early after 1000 bad words (`payloads/ram-soak/src/soak.h:22-25`). `first_error_us=` and `mismatch` lines say when and where |
| `RESULT: SKIP ...` | did not run: short allocation, shuffle allocation failure, or unreadable config (`payloads/ram-soak/src/main.c:66-105`) |
| `UNKNOWN (console stopped answering)` | no verdict; the console went silent or the run outlasted its deadline. This is not a PASS or a SKIP (`tools/burn-in.sh:221-252`) |

**What a PASS does not prove.** The same boundary as `ram-pattern`: CPU side
only, one allocation (the recorded runs use 2 GiB, 12.5% of 16 GiB), and a
bounded duration (`configs/README.md:38-46`). The direct config permits up to
four 2048 MiB segments in the 1-hour profile, but the measured allocator ceiling
is three (6144 MiB, 37.5 %); the log's `alloc=` line is the authority. A
flexible run covers only the `chunk_mib` chunks that mapped, never the whole
flexible pool. "Clean for 60 s but the app still crashes" is exactly the matrix
row that points at the GPU path, not at a pass (`04-delivery-plan.md:68`).

**Lines that matter.**

| line | why |
|---|---|
| `config=pool=... chunk_mib=... segments=... seconds=... mode=... tick_s=... seed=...` | what ran, including which allocator (`payloads/ram-soak/src/main.c`) |
| `flexible=requested_chunks=... chunk_mib=... requested_mib=...` | the flexible allocation plan (absent on a direct run) |
| `chunk=<n> alloc=0x... obtained_mib=...` | one flexible mapping; a refusal stops further allocation |
| `chunk=<n> release=0x...` / `release=pool=flexible mapped=... released=...` | every mapping was returned; a non-zero code is a release failure |
| `tick elapsed_s=... bytes=... errors=...` | progress; the last tick before a hang is the useful one |
| `pass=<n> pattern=<name>` | a completed full pass in `mode=all` (`payloads/ram-soak/src/main.c:45-50`) |
| `soak=pool=... mode=... bytes=... verified=... seconds=... throughput_mib_s=... pass=... coverage_mib=... coverage_pct=...` | totals; `verified=` and the coverage fields are the numbers to quote (`payloads/ram-soak/src/soak.c`) |
| `errors=0` or `errors=... first_error_us=...` | the mismatch summary (`payloads/ram-soak/src/main.c:123-135`) |
| `RESULT: ...` | the verdict |

### 2.4 `gpu-smoke`

**Exercises.** One GPU submission: load `libSceAgc.sprx` and
`libSceAgcDriver.sprx`, initialise AGC, allocate and map 1 MiB of direct
memory, submit one two-packet `WRITE_DATA` that writes a 64-bit value at offset
512 KiB, wait on that marker with a bounded deadline, and read it back
(`payloads/gpu-smoke/src/main.c:185-339`). The value is derived from
`value_seed` and the iteration, so a no-op GPU cannot be mistaken for a write
(`payloads/gpu-smoke/src/main.c:71-84`, `268-270`).

**Build.**

```bash
make docker-build
make docker-shell
make -C payloads/gpu-smoke
```

**Check the marker first.** `gpu-smoke` will not check it for you:

```bash
if get /data/ps5-hw-probe/gpu-busy /tmp/gpu-busy 2>/dev/null && [ -s /tmp/gpu-busy ]; then
    echo "reboot before gpu-smoke"
    exit 1
fi
```

**Configure.** Defaults are a 3000 ms fence timeout, one iteration and seed
24242 (`payloads/gpu-smoke/src/config.h:27-30`):

```bash
cat > /tmp/gpu-smoke.conf <<'EOF'
fence_timeout_ms=3000
iterations=1
value_seed=24242
EOF
put /data/ps5-hw-probe/gpu-smoke.conf /tmp/gpu-smoke.conf
```

**Run and fetch.**

```bash
truncate_log /data/probe-gpu-smoke.log
tools/run.sh payloads/gpu-smoke/gpu-smoke.elf --host "$HOST" --out transcripts || true
wait_log /data/probe-gpu-smoke.log /tmp/gpu-smoke.log 60
cat /tmp/gpu-smoke.log
```

**Expected duration.** One submission fenced in **15.5 ms** on firmware 13.60,
so the test itself is seconds (#7; `01-evidence.md:159-167`). With `iterations`
greater than one, allow up to `iterations * fence_timeout_ms` plus init. There
is **no watchdog** in this payload: if `sceAgcInit` blocks, there is no
`RESULT:` and no duration bound.

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | AGC initialised, the allocation and mapping succeeded, every iteration submitted, fenced and read back exactly |
| `RESULT: FAIL n errors` | a real failure: `agc_init` returned non-zero, a submit returned an error, a fence timed out, or the readback differed (`payloads/gpu-smoke/src/main.c:222-339`) |
| `RESULT: SKIP ...` | did not run: AGC modules or entry points unavailable, direct allocation/map refused, or unreadable config (`payloads/gpu-smoke/src/main.c:171-220`, `229-251`) |

On `fence=timeout` the payload deliberately does **not** unmap or release the
region, because a submission may still be in flight
(`payloads/gpu-smoke/src/main.c:341-347`). Reboot before any further GPU work
even if the console still answers.

**What a PASS does not prove.** One submission is a smoke test
(`01-evidence.md:173-177`). It verifies **8 bytes** at the marker; the other
1 MiB minus 8 B is not checked. It does not prove sustained submission
(`gpu-soak`), a large GPU-written surface (`vram-pattern`), shader/draw
execution (none of these tests draw), or that the GPU's page tables are sound.
It also does not exercise GPU reads of memory.

**Lines that matter.**

| line | why |
|---|---|
| `config=fence_timeout_ms=... iterations=... value_seed=...` | what ran (`payloads/gpu-smoke/src/main.c:180-183`) |
| `module=libSceAgc.sprx load=ok` / `libSceAgcDriver.sprx load=ok` | the modules were reachable |
| `agc_init=0x00000000` | init succeeded; a non-zero code is the failure datum |
| `direct=allocate=... offset=...` and `direct=map=... address=...` | the 1 MiB region was obtained |
| `iter=0 submit=ok value=...` | the packet pair was accepted |
| `iter=0 fence=ok elapsed_us=...` | the GPU completed within the deadline |
| `iter=0 readback=ok` or `readback=mismatch got=... expected=...` | the GPU's write matched or did not |
| `iter=0 fence=timeout ...` / `readback=timeout ...` | the ring-timeout path; this is the fault the games hit (`02-architecture.md:100-102`) |
| `RESULT: ...` | the verdict |

### 2.5 `gpu-soak`

**Exercises.** Repetition of the proven submission path: a 1 MiB direct
allocation, a fresh 64-bit marker value per iteration, a bounded fence, and a
readback every `verify_every` iterations and on the last fenced one
(`payloads/gpu-soak/src/main.c:170-247`;
`payloads/gpu-soak/src/soak.c:72-146`). A single fence timeout is recorded and
the loop continues; after `max_timeouts` (default 3) it stops, because a GPU
that times out repeatedly is the fault being hunted (#23).

**Build.**

```bash
make docker-build
make docker-shell
make -C payloads/gpu-soak
```

**Check the marker first.** `gpu-soak` checks it itself and refuses if present
(`payloads/gpu-soak/src/main.c:292-297`), but checking before you upload a config
is cheap:

```bash
if get /data/ps5-hw-probe/gpu-busy /tmp/gpu-busy 2>/dev/null && [ -s /tmp/gpu-busy ]; then
    echo "reboot before gpu-soak"
    exit 1
fi
```

**Configure.** Defaults are 30 s, time-bounded (`iterations=0`), fence 2000 ms,
verify every 100, stop after 3 timeouts, init watchdog 5000 ms, no teardown
calls (`payloads/gpu-soak/src/config.h:37-45`):

```bash
cat > /tmp/gpu-soak.conf <<'EOF'
seconds=30
iterations=0
seed=24242
fence_timeout_ms=2000
verify_every=100
max_timeouts=3
init_timeout_ms=5000
teardown_call=0
EOF
put /data/ps5-hw-probe/gpu-soak.conf /tmp/gpu-soak.conf
```

**Run and fetch.**

```bash
truncate_log /data/probe-gpu-soak.log
tools/run.sh payloads/gpu-soak/gpu-soak.elf --host "$HOST" --out transcripts || true
wait_log /data/probe-gpu-soak.log /tmp/gpu-soak.log 180
cat /tmp/gpu-soak.log
```

**Expected duration.** `seconds` (default 30) plus up to `max_timeouts *
fence_timeout_ms` (6 s at defaults) plus init; a 180 s deadline covers the
default. If you set `iterations` non-zero it overrides the time bound
(`payloads/gpu-soak/src/soak.c:86-99`). There is **no hardware run recorded**
for this payload (#23).

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | no fence timeouts, no submit errors, no verify errors over the configured bound |
| `RESULT: FAIL n errors` | the sum of timeouts, submit errors and verify errors is non-zero (`payloads/gpu-soak/src/main.c:448-454`). A single timeout still produces FAIL |
| `RESULT: SKIP ...` | the test did not run: busy marker, AGC modules/entry points missing, allocation refused, init stalled under the watchdog, map failed, or invalid bounds (`payloads/gpu-soak/src/main.c:279-297`, `320-390`, `408-419`) |

**What a PASS does not prove.** It exercises one 1 MiB region and one 8-byte
marker per iteration, not a large surface and not the whole allocation. It does
not draw or run shaders, does not exercise GPU reads, and does not test every
virtual address or every timing. It does prove that the submission/fence path
can sustain the configured rate for the configured time, which is exactly the
question `gpu-smoke` cannot answer (`04-delivery-plan.md:69`; #7 comment).

**Lines that matter.**

| line | why |
|---|---|
| `config=seconds=... iterations=... seed=... fence_timeout_ms=... verify_every=... max_timeouts=... init_timeout_ms=... teardown_call=...` | what ran (`payloads/gpu-soak/src/main.c:284-290`) |
| `gpu-busy=set` | the lifecycle guard is active |
| `watchdog=armed timeout_ms=...` | init has a deadline; `watchdog=arm-failed` means it does not |
| `agc_init=0x00000000` | init succeeded |
| `alloc size_mib=... rc=...` | the allocation ladder; a refusal is a SKIP, not a memory fault (`common/gpu-lifecycle.c:107-130`) |
| `tick elapsed_s=... submits=... timeouts=... max_fence_us=...` | per-second progress |
| `iter=<n> fence=timeout elapsed_us=...` | a timeout and its iteration number |
| `iter=<n> verify=mismatch got=... expected=...` | a readback failure |
| `soak submits=... timeouts=... seconds=... avg_fence_us=... max_fence_us=... subs_per_s=...` | the summary (`payloads/gpu-soak/src/main.c:421-433`) |
| `gpu-busy=kept reason=fence-timeout` | the stack may be wedged; reboot before the next GPU payload (`payloads/gpu-soak/src/main.c:435-446`) |
| `RESULT: ...` | the verdict |

### 2.6 `vram-pattern`

**Status: rebuilt on the compute path (#35); no hardware transcript yet for
this path.** The code is merged, but no completed run has been recorded. The
recorded packet-path attempt with `size_mib=8 markers=256` reached
`gpu-busy=set`, `agc_init=0x00000000`, `alloc`, `surface=map` and `cmd=map`,
then produced no further records: it stalled inside `sceAgcDriverSubmitDcb`
(#26). That path is gone; the compute dispatch is the one proven on this console
(castation's `gpu-triangle.elf`, `GPU_TEXTURED_TRIANGLE_CONFIRMED`). A completed
1 MiB transcript is the next thing owed.

**Exercises.** The GPU side of GDDR6: CPU-fill a direct-memory surface with the
complement of the expected pattern, dispatch one compute shader that writes a
32-bit pattern over the whole region, fence on a GPU-written completion marker,
then verify every 32-bit word from the CPU. The prefill is rewritten before
every dispatch, so a round that does nothing is visible even after a clean one.
A mismatch is reported with its byte offset, expected and got value, plus a
16-bucket histogram over the region; a clean verify writes no histogram, and the
final verify always writes exactly one
(`payloads/vram-pattern/src/main.c`; `payloads/vram-pattern/src/vram.c`).
`log_every=N` samples the per-dispatch records and the summary records
`sampled=1/N` (`docs/03-conventions.md`, "Log budget"). The shader code,
parameter block, completion marker and command buffer live in a separate 64 KiB
control region, so the verified surface contains only the pattern.

**Build.** The compute shader is assembled inside the reference container with
`llvm-mc-18` / `llvm-objcopy-18` (part of the image's `llvm-18` package) and
embedded with `.incbin`. `make check` stays host-only.

```bash
make docker-build
make docker-shell
make -C payloads/vram-pattern
```

**Check the marker first.** It checks it itself, but do not start if it is
present:

```bash
if get /data/ps5-hw-probe/gpu-busy /tmp/gpu-busy 2>/dev/null && [ -s /tmp/gpu-busy ]; then
    echo "reboot before vram-pattern"
    exit 1
fi
```

**Configure.** Defaults are 1 MiB, one dispatch, `seconds=0` (single pass),
`tick_s=60`, `verify_every=1`, fence 5000 ms, init watchdog 5000 ms, no
teardown calls and `log_every=1` (`payloads/vram-pattern/src/config.h`).
`size_mib` is clamped to
1..64; a request above 32 MiB is allowed for measuring the threshold but writes
a warning record, because castation's `gpu_memory.cpp` saw 1 MiB work while
32 MiB made every submission time out with the dispatch held identical.
`alloc=direct|main` (default `direct`) selects the direct-memory entry point;
`main` uses `sceKernelAllocateMainDirectMemory` and records
`wall_mib=32-64 result=beaten|refused` above 32 MiB.

```bash
cat > /tmp/vram-pattern.conf <<'EOF'
size_mib=4
seconds=3600
tick_s=60
verify_every=1
seed=24242
fence_timeout_ms=5000
init_timeout_ms=5000
teardown_call=0
log_every=60
EOF
put /data/ps5-hw-probe/vram-pattern.conf /tmp/vram-pattern.conf
```

For a long run, use `tools/vram-burn-in.sh configs/vram-soak-1h.conf` or
`configs/vram-soak-8h.conf`; it uploads the profile, appends a run marker,
launches the payload, prints ticks, and checks the final `RESULT:` line and
transcript header inside its own run block. The profiles set
`log_mode=truncate`, so each run starts clean while the marker keeps it
identifiable; a second run is refused until the first has a verdict or its
`seconds` plus margin has elapsed (section 1.6).

**Run and fetch.**

```bash
truncate_log /data/probe-vram-pattern.log
tools/run.sh payloads/vram-pattern/vram-pattern.elf --host "$HOST" --out transcripts || true
wait_log /data/probe-vram-pattern.log /tmp/vram-pattern.log 600
cat /tmp/vram-pattern.log
```

**Expected duration.** Not measured. At defaults the payload makes one
submission covering 4096 groups of 64 words, then verifies 1 MiB from the CPU.
A stalled call is deadline-covered at `init_timeout_ms` (5 s) and produces
`RESULT: SKIP submit stalled` (`docs/02-architecture.md`, "GPU path"). The 600 s
wait is a guard, not an expectation.

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | every round fenced and `mismatches=0` for the whole region, with no submit errors and no timeout |
| `RESULT: FAIL n errors` | a mismatch, a submit error, or a fence timeout; `bad dispatch=... offset=... expected=... got=...` and `histogram ... count=...` say where (`payloads/vram-pattern/src/vram.c`) |
| `RESULT: SKIP ...` | the test did not run: busy marker, modules/entry points missing, shader binary missing or too large, allocation or map refused, AGC init refused, or `AGC init stalled` / `submit stalled` from the watchdog |

**What a PASS would not prove.** It would prove GPU writes across the tested
allocation at one word per thread, verified by the CPU. It would not exercise
GPU **reads** of that surface, compiled shaders or draws, or regions larger than
the `size_mib` actually allocated. A soak PASS proves sustained traffic over that
one allocation, not every address on the console. The crash evidence includes GPU
read faults as well as write faults (`01-evidence.md:49-59`), so a PASS here
would not close the whole GPU question even after it runs.

**Lines that matter.**

| line | why |
|---|---|
| `config=size_mib=... dispatches=... seed=... fence_timeout_ms=... init_timeout_ms=... teardown_call=...` | what ran |
| `pattern=seed=0x... formula=seed+index` | the pattern the shader writes |
| `gpu-busy=set` | the lifecycle guard is active |
| `watchdog=armed phase=submit timeout_ms=...` | every driver call has a deadline |
| `agc_init=0x00000000` | init succeeded |
| `alloc size_mib=... rc=...` | the allocation ladder (`common/gpu-lifecycle.c`) |
| `surface=allocate=...` / `surface=map=...` | the pattern surface exists |
| `control=allocate=...` / `control=map=...` | shader, parameters and command words exist separately |
| `shader=bytes=... builder=llvm-mc-18` | the embedded shader is present |
| `dispatch_plan groups=... words=... threads_per_group=64 seconds=... tick_s=... verify_every=... log_every=...` | how many words and groups, the soak schedule and the log interval |
| `submit dispatch=<n> rc=pending` | written before the call; if this is the last line, this is the call that blocked |
| `dispatch=<n> groups=... size_mib=... submit=0x... suspend=0x... fence_us=... verified=<0\|1> mismatches=...` | one submission: call results, completion time and (when verified) mismatch count |
| `bad dispatch=... offset=... expected=... got=...` | the first eight failing words |
| `histogram dispatch=... bucket=... offset=...-... count=...` | a wandering fault or a single region; written on a mismatch and once at the end, never per clean verify |
| `tick elapsed_s=... dispatches=... bytes=... mismatches=...` | cumulative progress every `tick_s`, so a hang leaves a readable tail |
| `summary dispatches=... completed=... size_mib=... groups=... mismatches=... submit_errors=... fence_timeout=... sampled=1/<n>` | the run totals and the per-iteration sampling interval |
| `soak=size_mib=... dispatches=... bytes=... verified_bytes=... seconds=... throughput_mib_s=... mismatches=...` | the final totals and measured dispatch throughput |
| `gpu-busy=kept reason=fence-timeout` | the stack may be wedged; reboot |
| `RESULT: ...` | the verdict |

### 2.7 `vram-frame-soak`

**Status: new in #45; no hardware transcript yet.** It exists to answer the one
question the compute-only tests cannot: do the same sustained dispatches stay
clean when every one of them is followed by a VideoOut flip and vblank wait, the
way a title presents frames? It is not a game and does not use a game's
allocations, so a clean run would not close the title-path question; it would
remove "presentation alone" from the list of triggers.

**Exercises.** The proven `vram-pattern` compute dispatch plus a VideoOut frame
loop. Per frame it CPU-prefills the `size_mib` region with the complement of the
expected pattern, dispatches the same compute shader, calls
`sceAgcSuspendPoint`, waits on a bounded GPU completion marker, flips a
registered 1920x1080 buffer and waits for the next vblank. The whole pattern
region is verified on the CPU every `verify_every` frames and always after the
last one (`payloads/vram-frame-soak/src/main.c`).

VideoOut is **not optional**. If the open or registration fails, the payload
prints `RESULT: SKIP videout open=<rc>` or `RESULT: SKIP videout register=<rc>`
and stops; it does not fall back to the non-presenting path, because the frame
loop is the experiment (#45). The VideoOut sequence is castation's
`gpu_probe_present.hpp` `show_triangle()` (the `-DGPU_TRIANGLE` build of
`gpu_submit.cpp`), with the frame allocation and flip cadence from
`demo_renderer.cpp`; see `NOTICE.md`.

**Build.** The compute shader is vram-pattern's, assembled in the reference
container with `llvm-mc-18` / `llvm-objcopy-18` and embedded with `.incbin`.
`make check` stays host-only.

```bash
make docker-build
make docker-shell
make -C payloads/vram-frame-soak
```

**Check the marker first**, exactly as for the other GPU payloads (section 1.3).

**Configure.** Defaults are 4 MiB, `seconds=60`, `frames=0` (no frame-count
limit), `tick_s=60`, `verify_every=1`, `flip_timeout_s=5`, fence 5000 ms, init
watchdog 5000 ms, no teardown calls and `log_every=1`
(`payloads/vram-frame-soak/src/config.h`). `size_mib` is clamped to 1..32.
`seconds` and `frames` are two independent limits; the run stops at whichever
comes first. `frames=0` and `seconds=0` together mean one frame, never an
unbounded run.

```bash
cat > /tmp/vram-frame-soak.conf <<'EOF'
size_mib=4
seconds=600
tick_s=30
frames=0
verify_every=1
flip_timeout_s=5
seed=24242
fence_timeout_ms=5000
init_timeout_ms=5000
teardown_call=0
log_every=10
EOF
put /data/ps5-hw-probe/vram-frame-soak.conf /tmp/vram-frame-soak.conf
```

For the acceptance run and the long run, use
`tools/vram-frame-burn-in.sh configs/vram-frame-soak-10m.conf` or
`configs/vram-frame-soak-1h.conf`. It keeps the run-id marker and the overlap
refusal from #41: it uploads the profile, appends `run=<epoch>-<pid>
profile=... size_mib=... seconds=...`, launches the payload, prints the newest
tick and frame lines, and accepts a `RESULT:` only inside its own run block.
The profiles set `log_mode=truncate`.

**Run and fetch.**

```bash
truncate_log /data/probe-vram-frame-soak.log
tools/run.sh payloads/vram-frame-soak/vram-frame-soak.elf --host "$HOST" --out transcripts || true
wait_log /data/probe-vram-frame-soak.log /tmp/vram-frame-soak.log 600
cat /tmp/vram-frame-soak.log
```

**Expected duration.** About the configured `seconds` plus the time to drain
the logs; there is no hardware run yet. A stalled AGC or flip call is
deadline-covered and produces `RESULT: SKIP submit stalled` or
`RESULT: SKIP flip stalled`; a fence timeout keeps the busy marker.

**Verdicts for this test.**

| verdict | meaning here |
|---|---|
| `RESULT: PASS` | every frame fenced, every flip was accepted, and every verified region had `mismatches=0` |
| `RESULT: SKIP videout open=<rc>` / `RESULT: SKIP videout register=<rc>` | VideoOut could not be opened or the frame buffer could not be registered; nothing about the frame loop was measured |
| `RESULT: FAIL n errors` | a mismatch, a submit error, a flip error, or a fence timeout; `bad frame=... offset=... expected=... got=...` and `histogram frame=... count=...` say where |
| `RESULT: SKIP ...` (other) | the test did not run: busy marker, modules/entry points missing, shader missing, allocation/map refused, AGC init refused, or the watchdog reported a stalled stage |

**What a PASS would not prove.** It would prove that this payload's pattern
region stays correct across sustained compute dispatches with a registered
VideoOut buffer flipping every frame. It would not prove that a title's own
render targets, shaders, swapchain or allocation layout are sound, and it would
not exercise GPU *reads* at title scale. The crash evidence includes read faults
and implausible virtual addresses (`01-evidence.md:49-59`); a clean frame soak
does not explain those.

**Lines that matter.**

| line | why |
|---|---|
| `config=size_mib=... seconds=... frames=... verify_every=... flip_timeout_s=...` | what ran |
| `gpu-busy=set` / `watchdog=armed ...` | the lifecycle guard is active |
| `agc_init=0x00000000` | init succeeded |
| `surface=allocate=...` / `surface=map=...` | the pattern region exists |
| `control=allocate=...` / `control=map=...` | shader, parameters and command words exist separately |
| `videout_open=0x...` | the VideoOut handle; a negative value is a SKIP, not a fallback |
| `videout_frame=allocate=...` / `videout_frame=map=...` | the 2 x 16 MiB frame region |
| `videout_register=0x...` | frame registration; non-zero is a SKIP |
| `submit frame=... slot=... rc=pending` | written before the driver call; if it is the last line, this is the call that blocked |
| `dispatch frame=... slot=... submit=... suspend=... fence_us=... fenced=...` | one queued dispatch and its own bounded fence |
| `frame=... submit=... suspend=... fence_us=... flip=... mismatches=... queue=... dispatches=...` | one frame's aggregated call results, longest fence and verify result |
| `histogram frame=... bucket=... offset=...-... count=...` | written on a mismatch and once at the end, never for every clean verify |
| `summary ... kernel=... present=... queue_depth=... sampled=1/<n>` | which kernel ran, whether VideoOut ran, how deep the queue was and the sampling interval |
| `bad frame=... offset=... expected=... got=...` | the first eight failing words |
| `tick elapsed_s=... frames=... bytes=... mismatches=... fps=...` | cumulative progress every `tick_s`, so a hang leaves a readable tail |
| `frame_soak=frames=... bytes=... verified_bytes=... seconds=... fps=... mismatches=...` | the final totals and measured frame rate |
| `gpu-busy=kept reason=fence-timeout` | the stack may be wedged; reboot |
| `RESULT: ...` | the verdict |

### 2.8 Power-targeted session (issue #50)

**Status: new in #50; no hardware transcript yet.** This is not another memory
test. It exists to load the console in the regime the crashing titles occupy:
about **197 W** by the 1 Hz recorder (`09-findings.md` §8), rather than the
104-131 W that post-crash `metrics.prom` snapshots suggested. Every earlier
payload ran at ~25 W. The memory verifier still runs, but a clean result here is
a statement about load, not new coverage of the address space.

The #50 payloads reached about **40 W**, a factor of five short of real load.
That factor applies to these payloads, not to the project's current capability:
the later Vulkan stress title reached **234-257 W** (`09-findings.md` §10).
Power at the moment of a fault is only measured by `tools/fault-recorder.py`
while the title runs; an exporter read after the title has exited is a
post-mortem sample, not load.

**What runs.** `vram-frame-soak` with `kernel=burn`: a dependent integer and FP
loop with LDS and a strided global read/write walk per thread, repeated
`burn_iters` times. `queue_depth=2` submits two dispatches back to back per
frame, and `present=0` skips VideoOut entirely so the run does not spend its
time in vblank. The whole 32 MiB region is still verified against
`seed + index` after every frame.

**Preconditions.** The exporter on port `9100` must be running before the run
starts; the harness samples it, and starting it after a hang is too late. The
GPU stack is one-shot per boot, so run one GPU payload, read the verdict, and
reboot (section 1.3).

**Profile.** `configs/vram-power-1h.conf` is 32 MiB, `kernel=burn`,
`burn_iters=1000`, `present=0`, `queue_depth=2`, `seconds=3600`. It declares
`target_watts=110`, which makes the harness print a warning before starting.
That 110 W target is below the ~197 W real load; a run at 110 W does not
reproduce the title's regime.

```text
vram-frame-burn-in.sh: WARNING: profile targets 110 W, above 90 W.
vram-frame-burn-in.sh: sustained maximum load is a stress test on the owner hardware; the
vram-frame-burn-in.sh: run is bounded by seconds/frames and aborts above 85 C (temp_cpu).
vram-frame-burn-in.sh: stay with the console for the whole run.
```

**Run.**

```bash
tools/vram-frame-burn-in.sh configs/vram-power-1h.conf --host 192.168.8.170
```

Each poll prints the newest tick with the exporter sample appended:

```text
  tick elapsed_s=60 frames=64 bytes=4294967296 mismatches=0 fps=1 power_w=108.144 fan=0.1006 temp_cpu=34
```

If the exporter is down the same line carries `power=unknown`; the run
continues and is not failed for it. The final summary prints

```text
vram-frame-burn-in.sh: power_peak_w=112.680 power_mean_w=104.220 samples=60
```

That ~104 W is the payload's own output in this example, not a title load
measurement; do not compare it with the ~197 W real load. The transcript copy
under `captures/` gets a `power summary` line plus one `power ts=...` line per
sample. The payload records `present=0` in its `config=` line and `kernel=burn`
in its `shader=` and `summary` lines, so a transcript that says `present=1` or
`kernel=fill` is not a power run.

**What a peak below 90 W means.** It is a finding about the load, not a
hardware verdict. The synthetic load did not reach the ~197 W real load, so a
clean result from it cannot be compared with the crashing titles' failures. That
~40 W ceiling is a factor of five below real load, but it is a property of these
payloads, not a current project limit: the later Vulkan stress title reached
234-257 W (`09-findings.md` §10). Check, in this order:

1. `shader=kernel=burn` and `summary ... present=0 queue_depth=2` in the log.
   A `kernel=fill` run is the old 25 W test with a new label.
2. `fence_us` and `fps`. If `fps` is high and `fence_us` is low, the dispatches
   are finishing quickly; raise `burn_iters`, then `queue_depth` (maximum 4).
3. The exporter itself. `ps5_power_watts` is the console's measurement, but a
   sample taken during a frame gap is not the sustained draw. Compare peak and
   mean; a peak far above the mean means the sampling missed the load.
4. Only then treat the ceiling as a property of this workload. Report the
   measured peak and mean, and do not describe it as "the console cannot draw
   more than N watts".

**Thermal abort.** If `temp_cpu` rises above 85 °C the harness stops polling
and writes `ABORT thermal temp_cpu=... threshold_c=85` into the transcript,
then exits 3. The payload keeps running on the console because the host cannot
kill it; the owner should treat the run as finished, let it stop at `seconds`,
and reboot before the next GPU payload. A thermal abort is not a memory
failure.

**What a PASS would not prove.** It would prove that the burn workload stayed
inside the tested allocations without a mismatch and without exceeding 85 °C.
It would not reproduce a title's command stream, allocation layout, shaders or
render targets, and it would not by itself explain the crash. Its value is the
power measurement attached to a known workload.

### 2.9 Recording a real crash (issue #57)

A payload cannot reach the regime where this console fails: the #50 payload
ceiling is about **40 W**, while real load at fault is about **197 W**
(196.5-199.0 W, mean 197.6, in the first 1 Hz capture; 197-218 W across
captures). That is a factor of five for the payloads, not a current project
ceiling: the later Vulkan stress title reached 234-257 W (`09-findings.md`
§10). The fault therefore has to be observed while a real title runs.
`tools/fault-recorder.py` is the only correct instrument for load at the moment
of a fault - a `ps5_power_watts` read after the title has exited is a
post-mortem sample, not load. The recorder is **read-only** — it scrapes the
exporter on :9100 and reads the klog stream on :3232, and it never opens the
loader, FTP, a block device, or another process — so it cannot interfere with a
burn-in.

Start with the exporter and `klogsrv` already loaded, before launching the
title. Both channels must be live before the crash; starting one afterwards
does not capture the fault.

```bash
# 1. Confirm the exporter answers and the console is idle.
tools/ps5-status.sh --host 192.168.8.170
curl -fsS http://192.168.8.170:9100/metrics | grep ps5_game_running

# 2. Start the recorder. It samples at 1 Hz, streams the klog, and is bounded
#    by --seconds (default 1800).
tools/fault-recorder.py --host 192.168.8.170 --seconds 1800

# 3. In the console UI, launch the title and play until it dies. Do not touch
#    the power button for a clean (Mode A) crash.

# 4. Let the recorder finish. It stops on the fault itself, or on Ctrl-C after
#    the screen freezes. A hard freeze is Mode B; the recorder still has the
#    timeline and klog up to the last line the host received.
```

The recorder watches for three signals:

1. `ps5_game_running` changing from `1` to `0`.
2. A klog line containing `0xa0d0c005`, `Unmapped page access`, or
   `gc_check_gc_busy_with_block`.
3. The exporter starting to fail mid-run after it had been answering; this is
   recorded as `console_unreachable` at a timestamp, not written as a silent
   end of file.

A `1 -> 0` transition is a **trigger, not proof of a crash**. The operator may
have quit the title. Confirm the title actually died (the `CE-108255-1` dialog,
a matching klog exception, or the freeze) before calling the capture a fault.

The capture lands in `captures/fault-<UTC>/`:

| file | contents |
|---|---|
| `timeline.jsonl` | one JSON record per poll: host timestamp, power, every temperature sensor, every SoC clock domain, fan duty, CPU usage, game-running state, and any fault/unreachable event |
| `klog.log` | every klog line prefixed with a host timestamp, flushed as it arrives |
| `report.txt` | the fault block, the 30 s pre-fault table, the 10 s trends, the fault VAs parsed from the klog block, the hint, and the machine-readable line |

The report ends with one line in this shape:

```text
fault= code= va= power_at_fault= power_min_10s= temp_slope= clocks_changed=
```

The hint is one of `power_sag_before_fault`, `clock_drop_before_fault`,
`flat_power_and_clocks`, `fault_after_minutes`, or `insufficient_evidence` when
the signals conflict. It is printed with the numbers that produced it, and it
is **a hint, never a verdict**: it describes the capture, does not identify a
cause, and does not prove a part is faulty.

Exit codes are part of the contract:

| exit | meaning |
|---|---|
| `0` | a capture was written: a fault was observed, or the deadline elapsed with no fault |
| `2` | the exporter was unreachable at start; nothing was recorded and no capture directory was created |
| `4` | the console stopped answering mid-run; the capture records `console_unreachable` |
| `130` / `143` | Ctrl-C / SIGTERM with no fault observed; the capture is still written |

Re-run the analysis of a saved capture without a console:

```bash
tools/fault-recorder.py --replay captures/fault-<UTC>/timeline.jsonl
```

That writes the same `report.txt` and prints it. It is useful when the capture
needs to be re-read with a different `--bracket` or `--trend-window`.

**What a capture does not prove.** It does not prove the title crashed, does not
prove the fault is hardware, and does not separate bad memory from address
translation or a driver defect. It brackets the event in time and records what
the exporter and klog could see. The recorded captures are summarised in
`docs/09-findings.md` §8; the first one brackets a genuine `0xa0d0c005` fault at
**196.5-199.0 W** (mean **197.6 W**) in the 10 s before it.

---

## 3. Results so far

Only the runs below are recorded. There is no hardware transcript for
`hello-log`, `gpu-soak` or `vram-pattern`, and `vram-frame-soak` is new. Do not
fill the gaps by assumption.

| test | firmware | date (UTC) | size / parameters | bytes verified | verdict | source |
|---|---|---|---|---|---|---|
| `hello-log` | - | - | - | 0 (not a memory test) | **no hardware transcript recorded** | #2; `payloads/hello-log/src/main.c` |
| `ram-pattern` run 1 | 13.60 | 2026-12-06 | 512 MiB, 4 passes, 4 patterns, seed 24242 | ~8 GiB | **PASS**, 0 mismatches | `01-evidence.md:114-117`; #4 |
| `ram-pattern` run 2 | 13.60 | 2026-12-06 | 2048 MiB, 2 passes, 4 patterns, seed 24242 | ~16 GiB | **PASS**, 0 mismatches | `01-evidence.md:117`; #4 |
| `ram-soak` 60 s | 13.60 | 2026-12-06 | 256 MiB, 60 s, `mode=mixed` | 40.8 GB, 648 MiB/s | **PASS**, 0 errors | `01-evidence.md:118`; #5 |
| `ram-soak` 1 h | 13.60 | 2026-12-06 | 2048 MiB, 3600 s, `mode=all`, `tick_s=60` | 304.9 GB, 141 full passes | **PASS**, 0 errors | `01-evidence.md:119-126`; #19 |
| `gpu-smoke` | 13.60 | 2026-12-06 | 1 MiB direct, 1 iteration, fence 3000 ms, `value_seed=24242` | 8 B (one 64-bit marker) | **PASS**, fence 15.5 ms | `01-evidence.md:151-167`; #7 |
| `gpu-soak` | - | - | - | - | **not run on hardware** | #23 |
| `vram-pattern` | 13.60 | 2026-12-07 | attempt: 8 MiB, 256 markers; stalled inside submit | 0 (no verdict) | **BLOCKED**, no `RESULT:` | #26; #27; `02-architecture.md:116-123` |
| `vram-frame-soak` | - | - | - | - | **not run on hardware** | #45 |

The dates are the UTC dates on which the results were recorded in the issue
comments and commits: #4 (2026-12-06 06:32Z), #7 (2026-12-06 13:29Z), #19
(2026-12-06 13:08Z) and #26 (2026-12-07 00:46Z).
The payload log itself has no timestamp (`common/probe.c:54`); `tools/run.sh`
adds one to its own header (`tools/run.sh:99-108`). The firmware for every
hardware row is 13.60, as stated in `01-evidence.md:112` and, where a result was
recorded in an issue comment, in that comment.

The 1-hour run is the one that carries weight: 2 GiB rewritten and re-verified
through all four patterns 141 times, 304.9 GB verified, no mismatched word
(`01-evidence.md:121-126`). Its boundary is stated there and matters here: it
says the cells return what the CPU writes, not that the GPU's page tables are
sound (`01-evidence.md:128-145`).

`gpu-smoke` is the capability proof, not a stress result: AGC initialised, one
1 MiB region was allocated and mapped, one `WRITE_DATA` pair fenced in 15.5 ms,
and the value read back exactly (`01-evidence.md:151-167`). It says nothing
about sustained submission or a large surface.

---

## 4. Interpreting the matrix

This expands the table in `04-delivery-plan.md:62-72` into what you actually
see in a log and what to do next. The first column is the observation; the
second is the implication; the third is the next action.

| observation | what it implicates | what to do next |
|---|---|---|
| `ram-pattern`: `pattern=... pass=0`, `mismatch offset=...`; the offsets differ between runs | GDDR6 cells or the memory controller (`04-delivery-plan.md:66`; `02-architecture.md:76-78`) | Save both logs. Re-run with the same seed and size. Offsets that move are corruption; a single mismatch is already a result. Then run a longer `ram-soak` and compare. |
| `ram-pattern`: the same offset and the same expected/got repeat across runs | a specific failing cell, or a code path that writes there (`04-delivery-plan.md:67`) | Re-run with a different seed and a different allocation size. If the offset tracks the allocation base, suspect the code path; if it stays at the same offset within the region, suspect the cell. Compare `first=` and every `mismatch` line. |
| `ram-soak`: clean for 60 s but the console or a game still crashes | not a plain CPU-visible memory fault; the GPU path remains (`04-delivery-plan.md:68`) | Keep the clean log as a boundary, not a clean bill of health. Run the GPU tests. Do not conclude that memory is fine (`01-evidence.md:128-145`). |
| `gpu-smoke`: `iter=0 fence=timeout` and `readback=timeout` | the GPU hang the games hit, reproduced under control (`04-delivery-plan.md:69`; `02-architecture.md:100-102`) | Preserve the log, reboot, and treat it as a positive diagnostic. The payload leaves the mapping allocated on timeout (`payloads/gpu-smoke/src/main.c:341-347`), so do not run another GPU payload in this boot. |
| `gpu-smoke`: fence completes but `readback=mismatch got=... expected=...` | the GPU wrote the wrong data: memory or the fabric, not scheduling (`04-delivery-plan.md:70`) | Record the two values and the iteration. Reboot and repeat. If it repeats, `vram-pattern` is the next test. Note that the implementation checks one 64-bit marker, not a full surface. |
| `gpu-soak`: timeouts on the first submissions | the completion path is broken at rest, not only under load (#7 comment) | Compare with `gpu-smoke`. If both fail early, the command/completion path is the fault. Do not hammer it: `max_timeouts` stops the run (`payloads/gpu-soak/src/config.h:42-45`). |
| `gpu-soak`: thousands of submissions complete, then a timeout | a sustained-traffic fault (#7 comment; `01-evidence.md:173-177`) | Quote the iteration, elapsed time and `max_fence_us`; rebuild and rerun with a longer `seconds`. This is the case the test exists for. |
| `vram-pattern`: `markers_ok` is less than `markers`, or `stray_writes` is non-zero, while `ram-pattern` passes | the fault is on the GPU side of the memory controller (`04-delivery-plan.md:71`) | Save `bad offset=... kind=marker` or `kind=stray` and the histogram. A bad marker means the GPU did not write what it was told; a stray write means it wrote where it was not told. That difference is diagnostic. |
| `vram-pattern`: `fence=timeout` | the submission did not complete; this is not yet a data verdict | Reboot. The marker is kept (`gpu-busy=kept`), so the next run will refuse until the console is power-cycled (`payloads/vram-pattern/src/main.c:546-554`). |
| `vram-frame-soak`: `RESULT: SKIP videout open=...` or `videout register=...` | VideoOut could not be opened or the frame buffer could not be registered; the frame loop never ran | This is not a memory result. Check the display is connected and the console booted normally, then reboot before retrying (#45). |
| `vram-frame-soak`: `frame=... flip=0x...` non-zero, or `RESULT: SKIP flip stalled` | the presentation side stopped accepting or completing flips while compute continued | Preserve the log. The busy marker is kept for a stalled flip; reboot and compare with the last `frame=` line (#45). |
| every test clean, repeatedly | the fault is above the memory layer: driver, firmware or a title-specific path (`04-delivery-plan.md:72-77`) | Read the all-tests-pass subsection below before writing a conclusion. |

### 4.1 Which pattern failed

The four patterns are not interchangeable; each is aimed at a different failure
(`02-architecture.md:51-58`; `configs/README.md:25-31`).

| pattern | what it is designed to catch | first thing to check |
|---|---|---|
| `address-in-address` | aliasing, a stuck address bit, a swapped line | whether the bad word reads back as another word's address |
| `walking-ones` | a stuck data bit or a shorted lane | whether the bad bit position is stable |
| `prng` | random single-bit flips under sustained traffic | whether the offset moves between runs |
| `block-xor` | coupling between adjacent cells | whether the bad offsets are adjacent within a 64 B block |

`first=` and `mismatch offset=` are offsets **within the allocation**, not
physical addresses (`payloads/ram-pattern/src/main.c:130-139`;
`payloads/vram-pattern/src/vram.c:58-99`). Do not compare an offset from a
512 MiB run with one from a 2 GiB run as if they were the same address.

### 4.2 The all-tests-pass case

`04-delivery-plan.md:72-77` already gives the honest answer: if every test is
clean repeatedly, the hardware passes these component tests and the failure
lives in the driver, firmware or a title-specific path. That is a different
repair conversation from "replace the board". Three qualifications matter before
anyone writes that conclusion:

1. **"Every test" is not true yet.** `vram-pattern` has no completed long
   hardware run and the `vram-soak` profiles have no recorded run (#38). Today
   the accurate statement is: CPU-side memory passes (`ram-pattern`,
   `ram-soak`), the compute dispatch path passes repeated submissions, and the
   GPU-side long soak is untested. Do not promote that to "all tests pass".
2. **The coverage is bounded even when every test passes.** The recorded memory
   runs own 2 GiB, 12.5% of a 16 GiB console (`configs/README.md:38-46`); they
   repeat one allocation rather than covering every address. `vram-pattern`
   writes and the CPU verifies; it does not exercise the GPU read path that the
   page-fault evidence also shows (`01-evidence.md:49-59`). None of the tests
   draws or runs a shader.
3. **A clean matrix is a negative result for these tests, not a positive
   diagnosis.** It does not prove the console is healthy, does not identify a
   replaceable part, and does not justify repasting: thermal and power were
   already ruled out by the measurements in `01-evidence.md:22` and `81-97`.
   A console that still crashes with a clean matrix is telling you the fault is
   not a plain CPU-visible memory fault and not a single-submission GPU hang;
   the next evidence to collect is a real crash with `klogsrv` and the exporter
   (section 2.9), not another repetition of the same test.

If all tests pass but the console still crashes, the honest conclusion is:
**these component tests pass; the failure is above the layer they measure.** It
is not "the hardware is fine".

---

## 5. When the console hangs during a test

The console is allowed to hang. These payloads exercise the failing component,
so a hang is data, not an anomaly (`02-architecture.md:208-229`). What matters
is that you preserve the evidence before you power-cycle and that you do not
convert one hang into several by retrying (`02-architecture.md:219-224`).

### 5.1 Before touching the power button

1. **Stop and record.** Note the time, the test, the config (especially
   `size_mib`, `seconds`, `mode`, `batch`, seed), the last line in the log, and
   whether a `RESULT:` line exists.
2. **Try to fetch the log immediately.** FTP may still answer even when the
   loader or GPU is wedged; `ps5-status.sh` treats the ports separately
   (`tools/ps5-status.sh:52-95`). Fetch the exact path from the test section.
3. **Check the GPU marker.** `get /data/ps5-hw-probe/gpu-busy /tmp/gpu-busy`
   and test `-s /tmp/gpu-busy`. Presence means a GPU payload did not complete a
   clean teardown (`common/gpu.c`). Read `boot_mono` too: a value ahead of this
   boot's uptime is from an earlier boot, and the next GPU payload clears it
   automatically.
4. **Save any live kernel log.** If `klogsrv` was already streaming on 3232,
   keep the tail. The useful lines name the exception, for example
   `0xa0d0c00c` (`GPU_FAULT_SUSPENDPOINT_TIMEOUT_IN_RUN_ASYNC`), `0xa0d0c00d`,
   `0xa0d0c005` (`GPU_FAULT_PAGE_FAULT_ASYNC`), `SIGSEGV`, or
   `suspendPoint() is not called for 45 seconds`
   (`01-evidence.md:20-34`; `06-investigation-log.md:56-75`). Do not start a new
   capture after the freeze and pretend it is the fault.
5. **Save the exporter's last pre-fault sample** if it was running. The rail
   power collapse happens *after* the fault; it is the load disappearing, not
   the cause (`01-evidence.md:79-85`; `06-investigation-log.md:104-117`). A
   sample pulled after the crash is a post-mortem value, not load; only the
   1 Hz recorder running during the title measures load at the moment of a
   fault.
6. **Note the crash mode** if you can see it: a dialog and a live console is
   Mode A; a locked screen requiring the power button is Mode B
   (`01-evidence.md:8-14`). In Mode B the southbridge records the reset
   (`80C00140`), not the fault (`06-investigation-log.md:21-40`).
7. **Do not retry.** A silent console most likely needs a power cycle, and a
   retry hides the event (`02-architecture.md:219-224`).

### 5.2 What survives

| thing | survives? | why |
|---|---|---|
| records already written | yes | `probe_record()` flushes every line (`common/probe.c:64-80`) |
| the verdict, if it was reached | yes | `probe_result()` writes it, flushes, `fsync`s and closes (`common/probe.c:82-115`) |
| `tools/run.sh` transcript header | yes | host, port, ELF, size, sha256, builder, SDK, firmware, status and timestamp are written before the send |
| the `gpu-busy` marker | yes, if a GPU payload did not tear down | it is written before the first AGC call and removed only after a clean teardown (`02-architecture.md:127-133`; `common/gpu.c:63-85`) |
| kernel log | only if it was being streamed or the ring still holds the tail | `klogsrv` is a ring buffer, not a persistent file (`06-investigation-log.md:56-58`) |
| coredumps | only if a capture was already running | they are deleted within seconds; a later directory walk sees stale dirents, not the files (`06-investigation-log.md:228-239`) |
| the previous run's log | yes, unless something truncates it | `probe_open()` appends by default; the header records `log=append`. A payload or a profile can ask for `log_mode=truncate`, which truncates once at open and records `log=truncated`; the burn-in profiles do, and keep only the current run plus the runner's trailing `run=` marker |

The "previous log survives" rule is now the default. Still copy a log out when
it is evidence you care about: an operator or a runner that explicitly truncates
the target will replace it.

### 5.3 What must be cleared

- **The wedged graphics stack: a power cycle.** There is no in-payload reset
  that the project trusts, which is why the rule is one GPU payload per boot
  (`02-architecture.md:173-176`).
- **The `gpu-busy` marker.** A clean run clears it (`common/gpu.c`). After a
  reboot, the next GPU payload detects the old `boot_mono` as stale, records
  `gpu-busy=stale ... action=cleared` and removes it; an empty file counts as
  absent. A marker without `boot_mono` (an older format or a damaged file) is
  treated as this boot's and still refuses, so delete it over FTP after the
  reboot. Deleting a marker while the stack is actually wedged defeats the
  guard, so do that only when you are certain the stack is fresh.
- **The old log.** It is appended to by default, so save or move it first if you
  want a one-run file. The burn-in profiles set `log_mode=truncate`, which
  discards earlier runs at payload open; `hello-log` and the other payloads
  append. Copy out anything you need before starting a truncating run.
- **One variable at a time.** Keep the config that hung and change one key per
  attempt. If you change size, seed and timeout together, you cannot tell which
  one mattered.
- **Do not clear the kernel log or the southbridge errlog until you have saved
  the tail you need.** The southbridge errlog is a separate instrument and must
  be cleared before you read it, or you are reading your own resets
  (`06-investigation-log.md:38-40`, `207-208`).

### 5.4 Wedged driver or failed test?

| what you see | what it means | what to do |
|---|---|---|
| `RESULT: SKIP graphics stack previously wedged; reboot the console or delete /data/ps5-hw-probe/gpu-busy` | a GPU run in **this** boot left the marker; this run refused before touching AGC (`payloads/gpu-smoke/src/main.c`; `payloads/gpu-soak/src/main.c`; `payloads/vram-pattern/src/main.c`) | Reboot or delete the marker, then rerun. A reboot is enough for a marker with `boot_mono`: the next run records `gpu-busy=stale` and clears it. Nothing was measured. |
| `gpu-busy=stale stored_mono=... current_mono=... action=cleared` | the marker was from an earlier boot, so this run discarded it and continued (`common/gpu.c`) | No action needed; this is the automatic recovery. If `action=clear-failed`, delete `/data/ps5-hw-probe/gpu-busy` over FTP before the next run. |
| `RESULT: SKIP AGC init stalled` | the watchdog fired because `sceAgcInit` did not return within `init_timeout_ms`; the process `_exit(3)`d (`02-architecture.md:136-149`; `common/gpu-lifecycle.c:51-67`) | The stack is wedged. Reboot. Do not treat it as a memory failure. |
| `RESULT: SKIP submit stalled` | the watchdog fired inside `sceAgcDriverSubmitDcb`; the last `submit i=... rc=pending` names the call (`payloads/vram-pattern/src/main.c:437-460`) | The stack is wedged. Reboot. |
| `RESULT: FAIL n errors` with a full set of records | the test ran and measured something: a mismatch, a submit error, a fence timeout, or a verify error | This is a test result. Preserve it and interpret it with section 4. Reboot only if the test says a submission may still be in flight (a fence timeout) or if a GPU payload was involved. |
| no `RESULT:` and the marker is present | the process or console died before a verdict; the stack is marked wedged | Reboot. The last record names how far it got. |
| no `RESULT:` and the marker is absent | it died before the marker (config, module load) or the whole console froze | Check the kernel log. Reboot and investigate the last record; this is not a `SKIP` because no verdict was written. |
| `run.sh` prints `UNKNOWN (console stopped responding)` | no `RESULT:` arrived on the loader socket | Check the log file before believing this: stdout is not relayed (`02-architecture.md:180-186`), so this is the normal message for a healthy payload. It only means the socket produced no verdict. |

The distinction that matters: a `SKIP` with `wedged` or `stalled` is a
**lifecycle refusal** - the test deliberately did not run because the driver
might be unsafe. A `FAIL` is a **measurement** - the test ran and found
something. Do not report a wedge as a hardware failure, and do not report a
failure as a wedge.

---

## 6. Reproducing a reported result

A transcript is only useful if it names its builder. `03-conventions.md:99-107`
requires three things, and this runbook adds the config and ELF identity needed
to replay the run.

| thing | how to capture it | why it matters |
|---|---|---|
| builder | `tools/run.sh` fills `builder=` from `PS5_BUILDER`, the container build-environment file, the `ps5-hw-probe-build` image id, or `clang --version`. Override it when you know a build came from somewhere else. | a host clang 23 build is `UNIX - FreeBSD`, entry `0x0`; the container's clang 18 build is `UNIX - System V`, entry `0x64`, and only the latter resembles a published payload (`03-conventions.md:84-97`) |
| SDK release | `sdk=` comes from `PS5_PAYLOAD_SDK` (or the usual install locations). `sdk_version=` is `--sdk-version` / `PS5_SDK_VERSION` first, then the SDK's `VERSION`/`version.txt`, then `git describe`, then the bundled clang. The header records the winner in `sdk_version_source=`. | a verdict built against a different SDK is not the same run |
| firmware | `firmware=` is `--firmware` / `PS5_FIRMWARE` first, then `ps5_info` from `ps5-exporter` on 9100, then an explicit version line from `klogsrv` on 3232, then `/data/ps5-hw-probe/firmware[.txt]` over FTP. The header records the winner in `firmware_source=` and every channel tried in `firmware_probe=`. | a verdict compared across firmware without it is meaningless (`03-conventions.md:99-107`; `02-architecture.md:237`) |

The order is a precedence: the first source that yields a value wins, and an
explicit `--firmware` / `--sdk-version` (or the matching environment variable)
always wins over derivation. Nothing is guessed:

| field | precedence (first that yields a value) | header source |
|---|---|---|
| `sdk_version` | `--sdk-version V` / `PS5_SDK_VERSION=V` | `flag` |
| | `VERSION`, `version.txt`, `version`, `.ps5-sdk-version` in the SDK | `file` |
| | `git -C "$PS5_PAYLOAD_SDK" describe --always --dirty` | `git` |
| | `$PS5_PAYLOAD_SDK/bin/clang --version` (then `host/bin`, `toolchain/bin`) | `toolchain` |
| | nothing | `none` (`sdk_version=unknown`) |
| `firmware` | `--firmware V` / `PS5_FIRMWARE=V` | `flag` |
| | `ps5_info{firmware="..."}` from `ps5-exporter` on 9100 | `metrics` |
| | an explicit firmware / system-software version line in `/dev/klog` on 3232 | `klog` |
| | `/data/ps5-hw-probe/firmware` or `firmware.txt` over FTP 2121 | `file` |
| | nothing | `none` (`firmware=unknown`) |

No stock console file is documented to contain the firmware version verbatim,
so the file channel is a one-line file the owner can create once over FTP:

```bash
printf '13.60\n' > /tmp/firmware
$FTP -Q "*MKD /data/ps5-hw-probe" -T /tmp/firmware \
    "ftp://$HOST:2121/data/ps5-hw-probe/firmware"
```

The metrics channel is the reliable one when `ps5-exporter` is running;
`klogsrv` forwards new `/dev/klog` messages and sends no per-connection banner,
so the klog scan can only report what the console happens to print while
connected. When nothing answers, the header says `firmware=unknown` and
`firmware_probe=metrics:no klog:no file:no`; supply the value by hand rather
than guessing it.

A burn-in whose hardware verdict is `RESULT: PASS` but whose provenance is
incomplete still exits 3, and prints the verdict and the summary first:

```text
vram-burn-in.sh: RESULT: PASS
summary verdict=PASS provenance=INCOMPLETE missing=sdk_version,firmware
vram-burn-in.sh: transcript header sdk_version is missing or unknown
...
```

Re-check a saved transcript without a console:

```bash
tools/burn-in.sh --check-evidence captures/<run>.transcript.log
tools/vram-burn-in.sh --check-evidence captures/<run>.transcript.log
tools/vram-frame-burn-in.sh --check-evidence captures/<run>.transcript.log
```

`--check-evidence` exits 0 for a complete header and 3 for an incomplete one.

Also record:

- the ELF path and `sha256` (`tools/run.sh:99-108`);
- the config keys actually used and the seed; every payload prints them
  (`payloads/ram-pattern/src/main.c:70-72`;
  `payloads/ram-soak/src/main.c:74-78`;
  `payloads/gpu-smoke/src/main.c:180-183`;
  `payloads/gpu-soak/src/main.c:284-290`;
  `payloads/vram-pattern/src/main.c:212-218`);
- the host address and the date/time.

A transcript header that can be reproduced looks like this:

```text
host=192.168.8.170
port=9021
elf=payloads/ram-pattern/ram-pattern.elf
size=...
sha256=...
builder=image=ps5-hw-probe-build id=sha256:..., clang 18.1.8, lld 18.1.8
sdk=/opt/ps5-payload-sdk
sdk_version=<release tag, or unknown>
sdk_version_source=file|git|toolchain|flag|none
firmware=13.60
firmware_source=metrics|klog|file|flag|none
firmware_probe=metrics:yes
status=ready
timestamp=2026-12-06T...
```

`tools/run.sh` writes all of it; `--header-only` writes the same header without
contacting a console (add `--probe` to try the firmware channels anyway). The payload's own header is `probe=<name>
version=<semver>` followed by `log=append|truncated path=<resolved path>`, so the
payload says which file it wrote while the transcript says which builder and
console produced it. If a value cannot be named, it is `unknown`; a transcript
with `unknown` is honest, not reproducible.

When comparing runs, compare within one firmware version first; then compare the
same builder, the same config and the same seed. The `first=` and `offset=`
values are offsets within the allocation, not physical addresses
(`payloads/ram-pattern/src/main.c:130-139`), so a different allocation size
changes what the same offset means. A run with a different seed is a different
run; the seed is printed so it can be replayed (`00-brief.md:34`).

---

## 7. What this runbook does not cover

- **`vram-soak` hardware evidence.** The soak mode now lives in
  `payloads/vram-pattern`, with 1-hour and 8-hour profiles in `configs/` and
  `tools/vram-burn-in.sh` to run them, but no completed long hardware run has
  been recorded yet (#38). The delivery plan lists it as the last M4 test
  (`04-delivery-plan.md:29`).
- **`vram-frame-soak` hardware evidence.** The frame loop is implemented and has
  10-minute and 1-hour profiles plus `tools/vram-frame-burn-in.sh`, but it has
  no hardware run yet (#45). Until it does, it cannot distinguish "presentation
  is a trigger" from "presentation is not enough".
- **Drawing and shaders.** None of the current tests compile or run a shader;
  `gpu-smoke` and `gpu-soak` submit `WRITE_DATA` packets only
  (`02-architecture.md:104-112`; #7). A shader test would need
  `amdllpc -gfxip=10.1.3` and is out of scope here.
- **Repair advice.** This document interprets tests; it does not decide whether
  to open the console or replace a part. The thermal and power evidence in
  `01-evidence.md` is the input to that decision, not this runbook.
