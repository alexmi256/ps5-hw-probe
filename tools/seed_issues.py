#!/usr/bin/env python3
"""Seed labels, milestones and issues for ps5-hw-probe.

Idempotent by title: re-running creates nothing that already exists and exits 0.
Prints a table of issue number -> title at the end, which is the source for the
issue map in docs/04-delivery-plan.md.

    GH=gh tools/seed_issues.py [--dry-run]
"""
import json
import os
import subprocess
import sys

REPO = os.environ.get("REPO", "alexmi256/ps5-hw-probe")
GH = os.environ.get("GH", "gh")
DRY = "--dry-run" in sys.argv

LABELS = {
    "area/toolchain": ("1d76db", "build, SDK, loader plumbing"),
    "area/memory": ("0e8a16", "GDDR6 / RAM tests"),
    "area/gpu": ("b60205", "GPU command path and GPU-side memory"),
    "area/docs": ("5319e7", "documentation and run book"),
    "type/test": ("fbca04", "a test payload"),
    "type/spike": ("d4c5f9", "time-boxed investigation, no production code"),
}

MILESTONES = [
    ("M1 toolchain", "A payload loads, prints and exits cleanly."),
    ("M2 CPU memory", "GDDR6 exercised from the CPU side with a verdict."),
    ("M3 GPU path", "AGC submissions complete and fence."),
    ("M4 GPU memory", "GDDR6 exercised from the GPU side with a verdict."),
    ("M5 evidence", "Results are interpretable by someone else."),
]

ISSUES = [
    {
        "title": "Build and run the upstream samples/hello_world payload",
        "milestone": "M1 toolchain",
        "labels": ["area/toolchain"],
        "blocked_by": [],
        "body": """## Context

Nothing else can be trusted until a payload built by this machine loads on the
console and returns cleanly. The SDK ships this sample; the point of the issue
is to prove the toolchain, not to write code.

## Scope

- [ ] Install `ps5-payload-sdk` from the release zip to `/opt/ps5-payload-sdk`
- [ ] `make -C samples/hello_world` with the pinned `clang-18` / `lld-18`
- [ ] Send it with the SDK's own `make test` (`PS5_HOST`, `PS5_PORT=9021`)
- [ ] Record: firmware version, SDK version, compiler version, full transcript
- [ ] Write the four commands into `docs/03-conventions.md` if they differ

## Acceptance criteria

- The sample prints its greeting in the loader transcript on a real console.
- The console returns to the loader prompt without a power cycle.
- The exact toolchain versions are in the issue as text.

## Dependencies

None. This is the root of the graph.
""",
    },
    {
        "title": "Repo build scaffold: shared common/ and a host test suite",
        "milestone": "M1 toolchain",
        "labels": ["area/toolchain"],
        "blocked_by": ["Build and run the upstream samples/hello_world payload"],
        "body": """## Context

Every later test needs the same three things: a pattern/verify library that can
be tested without a console, a standard output contract, and a top-level `make
check` that CI can run.

## Scope

- [ ] `common/patterns.{c,h}`: address-in-address, walking ones/zeros, seeded
      xorshift PRNG stream, block XOR — fill and verify functions
- [ ] `common/probe.{c,h}`: argument parsing, `probe=` header line, verdict line
- [ ] `tests/host/`: unit tests for `patterns.c` built with the host compiler
- [ ] Top-level `Makefile` with `check` (host only, no SDK, no console)
- [ ] CI workflow running `make check` on push and PR

## Acceptance criteria

- `make check` passes on a machine with no PS5 SDK installed.
- Each pattern's verifier is proven to catch its own failure mode: a test that
  flips one bit and asserts a mismatch, for every pattern.
- `common/` has no dependency on any SCE header.

## Dependencies

Depends on #1 (the toolchain must be proven before the shared code is built with
it).
""",
    },
    {
        "title": "tools/run.sh: send an ELF to :9021 and record the transcript",
        "milestone": "M1 toolchain",
        "labels": ["area/toolchain"],
        "blocked_by": ["Build and run the upstream samples/hello_world payload"],
        "body": """## Context

Every console run must produce a file that can be pasted into an issue and
diffed against the previous run. Doing that by hand with `nc` loses the header
(the verdict) exactly when a test crashes.

## Scope

- [ ] `tools/run.sh <elf> [--host H] [--out DIR]`: stream the ELF, tee output
- [ ] Always write `transcripts/<timestamp>-<name>.log`, even when the payload
      never prints
- [ ] Record firmware version and ELF sha256 in the log header
- [ ] Exit non-zero when the transcript has no `RESULT:` line

## Acceptance criteria

- Running against a console where the loader is closed writes a log with the
  connection error, not an empty file.
- The log's first lines identify what was run and where.

## Dependencies

Depends on #1.
""",
    },
    {
        "title": "ram-pattern: four patterns with address-localised mismatches",
        "milestone": "M2 CPU memory",
        "labels": ["area/memory", "type/test"],
        "blocked_by": ["Repo build scaffold: shared common/ and a host test suite"],
        "body": """## Context

This is the highest-information test in the repository: memory either returns
the bytes that were written or it does not, with no interpretation in between.
The failing console shows two different fault families sharing one memory pool,
which is why the pool is the first thing to measure.

## Scope

- [ ] `payloads/ram-pattern/`: allocate `--size-mib` (default 512), touch every
      page, run `--passes` (default 4) of each pattern from `common/patterns.c`
- [ ] Report the first N mismatches with address, expected, got, and XOR
- [ ] Print an address histogram bucket so a wandering fault is visible
- [ ] `--seed` echoed in the header for replay

## Acceptance criteria

- On the host, a deliberately corrupted buffer produces `RESULT: FAIL n errors`
  with sane addresses.
- On the console, a clean run prints `RESULT: PASS` and the size actually
  allocated.
- Failing runs localise to an address, not just a count.

## Dependencies

Depends on #2.
""",
    },
    {
        "title": "ram-soak: bounded sustained and random-access stress",
        "milestone": "M2 CPU memory",
        "labels": ["area/memory", "type/test"],
        "blocked_by": ["ram-pattern: four patterns with address-localised mismatches"],
        "body": """## Context

A single pass can miss a fault that needs sustained traffic or thermal drift.
The owner's crashes happen within seconds-to-minutes of load, so a 60-second
soak is long enough to be meaningful and short enough to be repeatable.

## Scope

- [ ] `--seconds` (default 60) and `--mode {sequential,random,mixed}`
- [ ] Re-verify a rolling window while writing, so a flip is caught near when it
      happens rather than at the end
- [ ] Report bytes/s and the time of the first error
- [ ] Never allocate more than `--size-mib`; default 256

## Acceptance criteria

- Runs to completion in the default configuration and prints throughput.
- An injected error (host build) aborts with the address and elapsed time.
- The test stops cleanly at the time limit and still prints a verdict.

## Dependencies

Depends on #4.
""",
    },
    {
        "title": "Spike: can AGC be driven from a payload, or does it need a native app?",
        "milestone": "M3 GPU path",
        "labels": ["area/gpu", "type/spike"],
        "blocked_by": [],
        "body": """## Context

Every GPU test depends on this answer and it is not documented anywhere. Public
AGC work (`ps5-agc-gears`) is a packaged native app (`PPSA99997`), not a payload.
If AGC needs a title context, `gpu-*` and `vram-*` ship as native apps and the
delivery plan changes shape.

## Scope

- [ ] Try AGC initialisation from a payload: open the device, allocate a
      context, submit a clear, wait on a fence
- [ ] Record where it fails if it fails (device open, context create, submit)
- [ ] Report whether VideoOut is needed for an offscreen target
- [ ] Time-boxed: report a negative result rather than working around it

## Acceptance criteria

- A written answer: payload works / payload cannot, with the failing call.
- If native app is required: the packaging path, signing requirement, and loader
  are named, and `docs/02-architecture.md` is corrected.

## Dependencies

None for the investigation itself; #2 supplies the harness if the payload path
works.
""",
    },
    {
        "title": "gpu-smoke: AGC init, clear submission, fence, readback",
        "milestone": "M3 GPU path",
        "labels": ["area/gpu", "type/test"],
        "blocked_by": ["Repo build scaffold: shared common/ and a host test suite",
                       "Spike: can AGC be driven from a payload, or does it need a native app?"],
        "body": """## Context

`GPU_FAULT_SUSPENDPOINT_TIMEOUT` is the console's signature failure: the GPU
stops advancing and a fence never retires. Reproducing a single submission that
either fences or hangs is the whole test.

## Scope

- [ ] Initialise AGC per the spike's conclusion
- [ ] Allocate a colour target through AGC direct memory
- [ ] Submit a clear that writes a known pattern; wait on the fence with a
      timeout of a few seconds
- [ ] Read the surface back through the CPU mapping and verify with
      `common/patterns.c`
- [ ] Print `submit=ok fence=ok readback=ok` or the failing stage

## Acceptance criteria

- On the console, the run prints a verdict and the surface matches the pattern.
- The fence timeout path is exercised on the host against a mock, so a hang is
  reported as `RESULT: FAIL` rather than hanging forever.
- No VideoOut presentation is required for the test to pass.

## Dependencies

Depends on #2 and #6.
""",
    },
    {
        "title": "gpu-soak: thousands of submissions without a ring timeout",
        "milestone": "M3 GPU path",
        "labels": ["area/gpu", "type/test"],
        "blocked_by": ["gpu-smoke: AGC init, clear submission, fence, readback"],
        "body": """## Context

One submission proves the path works once. The games fail after seconds to
minutes of continuous work, so the interesting test is repetition.

## Scope

- [ ] Loop the smoke submission `--iterations` (default 5000) or `--seconds`
- [ ] Verify a sample of readbacks, not all of them, to keep the loop honest
      about where time goes
- [ ] Report submissions/second, longest fence wait, and the iteration at which
      a timeout occurred
- [ ] Two frames in flight maximum, so resource lifetime stays tractable

## Acceptance criteria

- Default configuration completes and prints a steady submission rate.
- A forced timeout (mock) is reported with the iteration number.
- Memory does not grow across the run (report before/after allocation).

## Dependencies

Depends on #7.
""",
    },
    {
        "title": "vram-pattern: GPU-written surface verified byte-for-byte",
        "milestone": "M4 GPU memory",
        "labels": ["area/gpu", "area/memory", "type/test"],
        "blocked_by": ["gpu-smoke: AGC init, clear submission, fence, readback"],
        "body": """## Context

`ram-pattern` exercises GDDR6 through the CPU's path. The console's GPU pages
fault on writes to unmapped addresses, so the GPU's side of the same memory needs
its own pattern test: if `vram-pattern` fails while `ram-pattern` passes, the
fault is on the GPU side of the memory controller.

## Scope

- [ ] Allocate `--size-mib` (default 256) of AGC direct memory
- [ ] Write the four patterns with GPU commands (clear or copy), not the CPU
- [ ] Fence, then read back through the CPU mapping and verify
- [ ] Sweep sizes 16/64/256 MiB and report per size

## Acceptance criteria

- Mismatch records carry the offset within the allocation, expected and got.
- The same `common/patterns.c` verifier is used as in `ram-pattern`.
- A pass is impossible if the fence did not complete first (assert the order).

## Dependencies

Depends on #7.
""",
    },
    {
        "title": "vram-soak: sustained GPU-side traffic over the full allocation",
        "milestone": "M4 GPU memory",
        "labels": ["area/gpu", "area/memory", "type/test"],
        "blocked_by": ["vram-pattern: GPU-written surface verified byte-for-byte"],
        "body": """## Context

The games that fail are continuously touching GPU memory. A single fill proves
nothing about a memory that only misbehaves under sustained traffic.

## Scope

- [ ] Alternate read and write passes across the allocation for `--seconds`
      (default 60)
- [ ] Verify a rotating sample each pass, full verify at the end
- [ ] Report first error offset and elapsed time, and MiB/s
- [ ] Never exceed the allocation; never touch memory owned by another context

## Acceptance criteria

- Default run completes with a throughput figure.
- An injected error is reported with offset and elapsed time.
- The run leaves no allocated memory behind (report allocation before/after).

## Dependencies

Depends on #9.
""",
    },
    {
        "title": "Run book: firmware matrix, baseline runs, how to read a verdict",
        "milestone": "M5 evidence",
        "labels": ["area/docs"],
        "blocked_by": ["ram-pattern: four patterns with address-localised mismatches",
                       "gpu-smoke: AGC init, clear submission, fence, readback",
                       "vram-pattern: GPU-written surface verified byte-for-byte"],
        "body": """## Context

The project's output is a decision about a console. Someone else — or the owner
in three months — has to be able to read a transcript and know what it means,
including the case where everything passes.

## Scope

- [ ] `docs/06-runbook.md`: per test, the command, expected duration, what a
      pass/fail/skip means, and what it does *not* prove
- [ ] A results table with firmware version, date, and one row per run
- [ ] The interpretation matrix from `docs/04-delivery-plan.md`, expanded with
      real transcripts
- [ ] A short section on what to do when the console crashes *during* a test

## Acceptance criteria

- A reader with no context can run each test and interpret the result.
- Every claim in the run book cites a transcript in the repository or an issue.
- The "all tests pass" case has an explicit, honest conclusion.

## Dependencies

Depends on #4, #7, #9.
""",
    },
]


def run(args, capture=True):
    r = subprocess.run([GH] + args, capture_output=capture, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"gh {' '.join(args)} failed: {r.stderr.strip()[:300]}")
    return r.stdout


def main():
    if DRY:
        print("dry run: would ensure", len(LABELS), "labels,", len(MILESTONES),
              "milestones,", len(ISSUES), "issues")
        return 0

    for name, (color, desc) in LABELS.items():
        run(["label", "create", name, "--repo", REPO, "--color", color,
             "--description", desc, "--force"])

    have_ms = {m["title"]: m["number"] for m in
               json.loads(run(["api", f"repos/{REPO}/milestones?state=all&per_page=100"]))}
    for title, desc in MILESTONES:
        if title in have_ms:
            continue
        out = json.loads(run(["api", "-X", "POST", f"repos/{REPO}/milestones",
                              "-f", f"title={title}", "-f", f"description={desc}"]))
        have_ms[title] = out["number"]

    existing = json.loads(run(["issue", "list", "--repo", REPO, "--state", "all",
                               "--limit", "200", "--json", "number,title"]))
    by_title = {i["title"]: i["number"] for i in existing}

    for spec in ISSUES:
        if spec["title"] in by_title:
            continue
        args = ["issue", "create", "--repo", REPO, "--title", spec["title"],
                "--body", spec["body"], "--milestone", spec["milestone"]]
        for lbl in spec["labels"]:
            args += ["--label", lbl]
        url = run(args).strip().splitlines()[-1]
        num = int(url.rstrip("/").split("/")[-1])
        by_title[spec["title"]] = num
        print(f"#{num}  {spec['title']}")

    # dependency edges, best effort — the API rejects a duplicate edge
    for spec in ISSUES:
        num = by_title[spec["title"]]
        for dep_title in spec["blocked_by"]:
            dep = by_title.get(dep_title)
            if not dep:
                continue
            db_id = json.loads(run(["api", f"repos/{REPO}/issues/{dep}"]))["id"]
            r = subprocess.run([GH, "api", "-X", "POST",
                                f"repos/{REPO}/issues/{num}/dependencies/blocked_by",
                                "-F", f"issue_id={db_id}"],
                               capture_output=True, text=True)
            if r.returncode != 0 and "already" not in r.stderr.lower():
                print(f"  ! edge {num}<-{dep}: {r.stderr.strip()[:120]}")

    print("\n| # | issue | milestone |")
    print("|---|---|---|")
    for spec in ISSUES:
        print(f"| {by_title[spec['title']]} | {spec['title']} | {spec['milestone']} |")
    return 0


if __name__ == "__main__":
    sys.exit(main())
