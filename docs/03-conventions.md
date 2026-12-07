# Conventions

## Toolchain (pinned, and why)

| component | version | note |
|---|---|---|
| `clang` / `lld` | **18** | the SDK is validated against LLVM 18; newer LLVM emits different payload bytes and some tooling refuses them outright |
| `ps5-payload-sdk` | latest release zip | installed to `/opt/ps5-payload-sdk`, `PS5_PAYLOAD_SDK` exported |
| host compiler | any C11 compiler | only for `tests/host`, never for payloads |
| `python3` + `pyelftools` | optional | used by the SDK's packaging steps and by `tools/` |

Do not "upgrade" the compiler because a newer one exists. The pin tracks what
the upstream SDK ships against; bump only when the SDK itself moves.

### Build

```bash
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make -C payloads/hello            # produces payloads/hello/hello.elf
make check                        # host unit tests, no console needed
PS5_HOST=192.168.x.x tools/run.sh payloads/hello/hello.elf
```

`make check` must pass before any push. It never contacts a console, so it runs
in CI.

## Build environments

Two paths are supported. **The container is the reference**: if a result matters,
it was produced there. A host build is a convenience for quick iteration.

### Container (reference)

```bash
make docker-build        # builds ps5-hw-probe-build from docker/Dockerfile
make docker-info         # prints the clang/lld/SDK versions baked in
make docker-shell        # shell in the image, repo mounted at /work
make docker-sample       # builds the upstream hello_world sample inside
```

Why a container when a host clang works:

- **Reproducibility.** The host is EndeavourOS (rolling). clang moves 23 → 24 →
  25 without notice and the SDK wrappers are not guaranteed to survive it. A
  pinned base makes last month's build repeatable.
- **Root without consequence.** The SDK's tooling wants to install things; here
  that costs nothing on the host.
- **CI parity.** The same image runs locally and in Actions, so a build cannot
  differ between the two.

**Byte-identical output is not a goal.** Newer compilers are preferred; the only
requirement is that the resulting payload runs on the console, which is what the
hardware checkpoint decides.

Base image: `debian:trixie-slim`, distro `clang`/`lld` (currently 19), `make`,
`git`, `python3-pyelftools`, plus the payload SDK unpacked to
`/opt/ps5-payload-sdk`. Override `PS5_SDK_URL` at build time to pin a specific
SDK release; the default tracks `releases/latest`.

### Native host build

Verified on the development machine (`alex-um780`, EndeavourOS/Arch, kernel 7.3,
user `alex`):

| item | state |
|---|---|
| `clang` / `lld` | 23.1.5 (system packages) |
| `llvm18` / `clang18` / `lld18` | **do not exist** — absent from the official repos *and* the AUR |
| SDK | `~/ps5build/ps5-payload-sdk`, from the release zip |
| docker | 29.10.1, usable by `alex` |
| opencode | v2.4.3, server on `127.0.0.1:49374` |
| `sudo` | needs a password, so nothing installs to `/opt` as that user |

```bash
wget -q -O /tmp/sdk.zip \
  https://github.com/ps5-payload-dev/sdk/releases/latest/download/ps5-payload-sdk.zip
unzip -q /tmp/sdk.zip -d ~/ps5build
export PS5_PAYLOAD_SDK=~/ps5build/ps5-payload-sdk
make -C "$PS5_PAYLOAD_SDK/samples/hello_world"
```

Do not attempt `yay -S llvm18`; there is no such package.

**The host build produces a different ELF than the container, and the container is
right.** Measured on the same SDK and source:

| builder | OS/ABI | entry point |
|---|---|---|
| host, clang 23.1.5 | `UNIX - FreeBSD` | `0x0` |
| container, clang 18.1.8 | `UNIX - System V` | `0x64` |
| published `ftpsrv-ps5.elf` v0.22 (known to run) | `UNIX - System V` | `0x7c98` |

clang 23 does not honour the SDK's `--target=x86_64-sie-ps5` the way 18 does, so
the host build silently produces a payload that does not look like any published
one. It compiles, and that is exactly the trap: **a host build is for iteration,
never for evidence.** Pin the container, or a hardware result will be measuring
the compiler.

### Reproducing a reported result

A transcript is only useful if it names its builder. Every run records:

1. the image digest (`make docker-info`) **or** `clang --version` for a host build;
2. the SDK release used;
3. the firmware version of the console.

`tools/run.sh` writes all three into the log header as `builder=`, `sdk=` /
`sdk_version=` and `firmware=`. The builder comes from `PS5_BUILDER`, the
container build-environment file, the `ps5-hw-probe-build` image id, or
`clang --version`. The SDK version and the firmware are derived by
`tools/provenance.sh`; an explicit operator value always wins over derivation.

**SDK version precedence** (first row that yields a value wins):

| # | source | recorded as |
|---|---|---|
| 1 | `--sdk-version V` or `PS5_SDK_VERSION=V` | `sdk_version_source=flag` |
| 2 | `VERSION`, `version.txt`, `version` or `.ps5-sdk-version` in `$PS5_PAYLOAD_SDK` | `sdk_version_source=file` |
| 3 | `git -C "$PS5_PAYLOAD_SDK" describe --always --dirty` when the SDK is a git tree | `sdk_version_source=git` |
| 4 | the bundled compiler, `$PS5_PAYLOAD_SDK/bin/clang --version` (then `host/bin/clang`, `toolchain/bin/clang`) | `sdk_version_source=toolchain` |
| 5 | nothing | `sdk_version=unknown`, `sdk_version_source=none` |

**Firmware precedence** (first row that yields a value wins):

| # | channel | recorded as |
|---|---|---|
| 1 | `--firmware V` or `PS5_FIRMWARE=V` | `firmware_source=flag` |
| 2 | `ps5_info{firmware="13.60"}` from `ps5-exporter` on port 9100 | `firmware_source=metrics` |
| 3 | an explicit firmware or system-software version line in `/dev/klog` on port 3232 | `firmware_source=klog` |
| 4 | a one-line `/data/ps5-hw-probe/firmware` or `firmware.txt` fetched over FTP port 2121 | `firmware_source=file` |
| 5 | nothing | `firmware=unknown`, `firmware_source=none` |

Nothing is guessed. When the firmware cannot be derived, `firmware_probe=` lists
every channel tried and whether it answered, for example
`firmware_probe=metrics:no klog:no file:no`, and the tools say how to override
it. The channels are tried in the order above and the search stops at the first
one that answers; an untried channel is not listed.

- **metrics** is the reliable channel: `ps5-exporter` publishes the kernel's
  firmware version in the `ps5_info` labels. It is optional, so a console without
  it reports `metrics:no`.
- **klog** is best effort. `klogsrv` forwards new `/dev/klog` messages and sends
  no banner when a client connects, so the probe scans a short window of the
  stream for a line that explicitly names a firmware or system-software version.
  Silence is `klog:no`.
- **file** is owner-maintained. No stock console file is documented to contain
  the firmware version verbatim, so the channel reads a one-line file the owner
  can create once over FTP (`docs/08-runbook.md`).

`tools/run.sh --header-only` writes the same header without contacting a
console; add `--probe` when you want it to try the metrics, klog and FTP
channels anyway. Any value that cannot be determined is written as `unknown`,
never guessed.

**A PASS with incomplete provenance still exits 3.** The hardware verdict is the
payload's `RESULT:` line, not the provenance. When that verdict is PASS but a
required header field is missing, a burn-in runner exits 3 (evidence incomplete)
and prints the verdict and a one-line summary before the header complaints:

```text
vram-burn-in.sh: RESULT: PASS
summary verdict=PASS provenance=INCOMPLETE missing=sdk_version,firmware
vram-burn-in.sh: transcript header sdk_version is missing or unknown
vram-burn-in.sh: SDK version not derived; pass --sdk-version V or set PS5_SDK_VERSION=V
vram-burn-in.sh: transcript header firmware is missing or unknown
vram-burn-in.sh: firmware not derived (probe: metrics:no klog:no file:no); pass --firmware V or set PS5_FIRMWARE=V
```

The summary is first so a correct run is never buried under header complaints.
`tools/burn-in.sh --check-evidence FILE`, `tools/vram-burn-in.sh
--check-evidence FILE` and `tools/vram-frame-burn-in.sh --check-evidence FILE`
run the same check against a saved transcript without a console.

## Code rules

- C11, no C++ for payloads. The SDK's runtime is small and exceptions/RTTI cost
  space that a diagnostic does not need.
- One binary per component. Sharing `common/` is required; sharing *state*
  between tests is forbidden.
- No `exit()`, no `atexit`: return from `main`. The native CRT's exit path has
  known problems on this platform.
- Every allocation is checked and every test prints the size it actually got.
  A test that silently fell back to 8 MiB proves nothing about 512 MiB.
- Print with `printf`/`dprintf` to stdout only. No log levels, no colours.
- All user-visible strings are English and stable: a downstream script greps the
  verdict line.

## Output contract

```
probe=<name> version=<semver>
log=<append|truncated> path=<resolved-path>
<record lines, one per line, key=value>
RESULT: PASS | RESULT: FAIL <n> errors | RESULT: SKIP <reason>
```

A run's config record carries the seed (for example `config=... seed=24242`).
The console firmware and builder belong to the transcript header written by
`tools/run.sh`, not to the payload, which cannot determine them.

- `RESULT:` is always the last line and always present, including on refusal.
- Numeric values are decimal; addresses and hashes are lowercase hex with a
  `0x` prefix.
- A test that cannot run (no GPU context, allocation refused) prints
  `RESULT: SKIP <reason>` and exits 0 — a skip is a result, not a failure.

### Log budget

A per-iteration record group is O(1) lines: one `submit … rc=pending` marker
per queued call, one result line per dispatch, and one aggregated
`frame=`/`dispatch=` line. The group's size does not grow with the run, the
region size, or the mismatch count. A full-region verify adds sixteen histogram
lines only when that verify found mismatches, and exactly once at the end of the
run whatever the outcome.

A clean run is therefore quiet. A zero histogram for every frame says the same
thing as the single zero histogram at the end, but costs flash writes and
formatting time on a payload whose job is to load the console. The final
histogram is the evidence that the whole run verified clean; the per-frame
copies are not.

`log_every=N` (default 1) samples the per-iteration record group: every Nth
iteration is written, and the final iteration is always written whatever `N`
is, so the tail is never empty. Ticks, bad offsets and histograms are not
sampled. The summary line records `sampled=1/N` so a reader knows the interval
without opening the config.

Measured clean-run cost, using the #53 frame run's 92,509 frames/h and the VRAM
result's 14,419 dispatches in 10 minutes (about 86,514/h). Fixed setup records
add about 2 KB per run.

| payload | records per iteration | bytes/h at `log_every=1` | bytes/h sampled | profile |
|---|---|---|---|---|
| `vram-frame-soak` | submit + dispatch + frame (about 238 B) | about 22 MB | about 0.37 MB at `log_every=60` | 1-hour frame profiles; the 10-minute profile uses 10 and is about 0.37 MB total |
| `vram-pattern` | submit + dispatch (about 147 B) | about 13 MB | about 0.22 MB at `log_every=60`; about 0.37 MB total for the 8-hour run at 300 | 1-hour and 8-hour VRAM profiles |

The one-hour frame soak that prompted #53 wrote 105,686,172 bytes. With this
layout a clean one-hour run at `log_every=60` is about 0.37 MB, and the
10-minute clean acceptance run at `log_every=10` is about 0.37 MB, below 1 MB.
A mismatch still writes its first eight bad offsets plus one 16-bucket histogram
at that iteration, so sampling reduces routine bookkeeping, never the failure
detail.

### Run identity and log mode

The log is append-only by default, so one file can hold several runs. To keep a
verdict attributable to the run that produced it, the burn-in runners append a
marker before they launch:

```
run=<epoch>-<pid> profile=<path> size_mib=<n> seconds=<n>
```

A run's block is everything after that marker up to the next `run=` line. The
runner searches for `RESULT:` only inside its own block; an earlier verdict
cannot satisfy it and a later run's records cannot bury it. A marker with no
`RESULT:` after it means that run is still in flight, hung, or was never
launched.

`log_mode` in a payload config selects how the payload opens its file:

| value | behaviour | use |
|---|---|---|
| `append` (default) | open with `O_APPEND`; earlier runs survive | a direct send, or any run where a hang must keep the records already written (`#31`) |
| `truncate` | `O_TRUNC` once at open; earlier runs are discarded | a long burn-in that should start from a clean file |

The payload records the decision in its `log=append|truncated path=...` line.
Truncate removes earlier records but keeps the last `run=` marker the runner
left, so the new file still identifies its run; truncation happens once at
open, never mid-run. The default stays `append`: destroying the previous log is
the exception, and a hung run is exactly when its records are worth most.

The burn-in profiles under `configs/` set `log_mode=truncate`. Their scripts
still fetch the log before launching and refuse to start when the newest marker
has no `RESULT:` and its own `seconds` plus a 120 s margin has not elapsed:

```
burn-in.sh: refusing to start: a run is still in flight
burn-in.sh:   run=... profile=... size_mib=64 seconds=3600
```

That is exit `75`. `--force` overrides it for the deliberate case, but does not
make the overlap safe: both runs share one console and one log, so the
in-flight verdict may be overwritten or lost. The refusal text says this.
`burn-in.sh --check-log FILE [--now EPOCH] [--force]` runs the same check
against a saved log without a console; `--dry-run` prints the effective config
and exits.

## Git and review

- Conventional Commits: `feat(ram-pattern): add address-in-address pass`.
- One issue per branch: `issue-<n>-<slug>`.
- A PR states which component it exercises, the console evidence (transcript
  line), and what it does not prove.
- Never commit: console captures, ELF binaries, decrypted modules, keys, or
  anything under `out/`.

## Definition of done

An issue is done when all of these are true:

1. `make check` passes.
2. The binary builds with the pinned SDK and `make -C payloads/<name>` is clean.
3. The transcript from a real console run is pasted into the issue, including the
   `RESULT:` line and the firmware version.
4. The test's own failure mode has been exercised on the host (the verifier was
   made to fail deliberately at least once) — otherwise "PASS" is untested code.
5. The README's test table is updated if the binary is new.

## Safety rules that are not negotiable

- Never write to a block device, a raw partition, `/system_data`, `/user`,
  `/dev`, or the disc drive.
- Never modify the jailbreak, its kernel patches, or another process.
- Never run a test that is unbounded by default.
- Never run anything on the console without the owner present — the console is
  the artefact under test and its state is evidence.