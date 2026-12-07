# AGENTS.md

Instructions for any coding agent working in this repository. Read
`docs/09-findings.md` first for what has already been established and ruled
out, then `docs/00-brief.md` and `docs/03-conventions.md` before your first
change.

## What this repository is

Non-destructive hardware component tests for a PS5, built as payloads with
`ps5-payload-sdk`. One binary per component. No jailbreak, no exploit, no Sony
binaries, no game data.

## Hard rules

1. **Never write outside memory you allocated.** No block devices, no
   `/system_data`, no `/user`, no `/dev`, no disc drive, no other process.
2. **Never run anything on the console.** The owner runs tests; you produce
   binaries and a command line. If an issue seems to need console access, stop
   and leave a comment.
3. **`make check` must pass.** Host tests run without a console and without the
   SDK; they are the only CI signal.
4. **No `exit()` / `atexit`** in payload code — return from `main`.
5. **Build in the container for anything you report.** `make docker-build &&
   make docker-shell` is the reference environment. A host build with clang 23
   produces a different ELF (OS/ABI FreeBSD, entry 0x0) than both the container
   and published payloads (System V, non-zero entry), so host output is for
   iteration only. Every result pasted into an issue names its builder.
6. **One component per binary.** Reusing `common/` is required; reusing state
   between tests is forbidden.

## Build and test

```bash
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk   # or ~/ps5build/ps5-payload-sdk
make -C payloads/<name>      # build one payload
make check                   # host unit tests (no console)
```

If the SDK is missing, fetch the release zip and install it; do not vendor it
into the repo.

## Output contract

The last line of every run is `RESULT: PASS`, `RESULT: FAIL <n> errors` or
`RESULT: SKIP <reason>`. Record lines above it are `key=value`. Downstream
tooling greps for exactly that.

## Definition of done

`docs/03-conventions.md` carries the checklist. In short: host tests pass, the
binary builds with the pinned SDK, a real console transcript is pasted into the
issue with the firmware version, and the verifier has been made to fail
deliberately at least once so "PASS" means something.

## Working with issues

- One issue per branch: `issue-<n>-<slug>`.
- PR description: which component, the transcript, and what the result does
  **not** prove.
- Do not close an issue without the console evidence attached.

## Things that will get a change rejected

- Adding a dependency the SDK does not ship without discussing it first.
- A test that runs unbounded by default.
- Any code path that writes to a device or a system partition.
- Reporting "PASS" from a test whose failure mode has never been triggered.
- Copying GPL code from another PS5 project without its licence header and a
  note in `NOTICE.md`.
