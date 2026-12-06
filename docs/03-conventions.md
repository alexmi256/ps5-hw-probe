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

## Development machine

`alex-um780` (`192.168.8.216`), EndeavourOS / Arch, kernel 7.3, user `alex`.
Measured, not assumed:

| item | state |
|---|---|
| `clang` / `lld` | 23.1.5 (system packages) |
| `llvm18` / `clang18` / `lld18` | **do not exist** — absent from the official repos *and* the AUR (`pacman -Ss` and `yay -Ss` both return nothing) |
| SDK | `~/ps5build/ps5-payload-sdk`, from the release zip |
| `samples/hello_world` | builds clean with clang 23 → ELF64, x86-64, FreeBSD ABI, PIE |
| docker | 29.10.1, usable by `alex` |
| opencode | v2.4.3, server on `127.0.0.1:49374` |

The LLVM 18 pin has no native install path on this machine, so:

- clang 23 is the working configuration for now, and the sample builds with it.
  Whether the resulting payload *runs* is a console question (issue #1). Byte
  reproducibility across machines is not guaranteed with 23.
- When exact-18 output is required — reproducing another project's artefact, or
  bisecting something that only fails on 18 — use a container, not the AUR:
  `ubuntu:24.04` carries `clang-18` and `lld-18` in its own repositories, so it
  needs no third-party apt source and no source build.

Do not attempt `yay -S llvm18`; there is no such package.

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
probe=<name> version=<semver> fw=<version-or-unknown> seed=<hex> <key>=<value> ...
<record lines, one per line, key=value>
RESULT: PASS | RESULT: FAIL <n> errors | RESULT: SKIP <reason>
```

- `RESULT:` is always the last line and always present, including on refusal.
- Numeric values are decimal; addresses and hashes are lowercase hex with a
  `0x` prefix.
- A test that cannot run (no GPU context, allocation refused) prints
  `RESULT: SKIP <reason>` and exits 0 — a skip is a result, not a failure.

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
