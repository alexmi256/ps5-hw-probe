#!/usr/bin/env bash
#
# Smoke test for the runner tools. Exercises ps5-status.sh and run.sh against
# 127.0.0.1 only — never a real console. What is asserted here is deadlines and
# refusal, not any console behaviour.
#
# A port on loopback that nothing listens on is refused immediately, so
# ps5-status.sh must classify the loader as closed and exit 2 (or 3) without
# hanging, and run.sh must refuse to send rather than connect.
#
# The run-identity checks (section 5) are pure log operations: a synthetic log
# exercises the overlap refusal, --force, block-scoped verdict search and
# log_mode pass-through without a console or an FTP server.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

PS5_STATUS="$ROOT/tools/ps5-status.sh"
RUN="$ROOT/tools/run.sh"
BURN_IN="$ROOT/tools/burn-in.sh"
VRAM_BURN_IN="$ROOT/tools/vram-burn-in.sh"
FRAME_BURN_IN="$ROOT/tools/vram-frame-burn-in.sh"

# shellcheck source=../tools/power-metrics.sh
. "$ROOT/tools/power-metrics.sh"

failures=0

fail() {
    printf 'FAIL %s\n' "$1" >&2
    failures=$((failures + 1))
}

# 1. ps5-status against a host with every port closed. It must return 2 or 3
#    and must never hang (the surrounding timeout guards that).
set +e
out="$(timeout 20 bash "$PS5_STATUS" --host 127.0.0.1)"
rc=$?
set -e
case "$rc" in
    2|3) : ;;
    124) fail "ps5-status hung past 20s against 127.0.0.1" ;;
    *)   fail "ps5-status against 127.0.0.1 exited $rc (want 2 or 3)" ;;
esac

# The status line must be one of the two non-ready states, and all four ports
# must be reported.
status=""
while IFS= read -r line; do
    case "$line" in
        status:*) status=${line#status: } ;;
    esac
done <<< "$out"

case "$status" in
    loader-closed|unreachable) : ;;
    *) fail "ps5-status status '$status' (want loader-closed or unreachable)" ;;
esac

for label in loader ftp klog metrics; do
    case "$out" in
        *"$label"*) : ;;
        *) fail "ps5-status missing '$label' port line" ;;
    esac
done

# 2. run.sh must refuse (exit 2) when the loader port is closed, print a clear
#    message, and not create a transcript for a payload it never sent.
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
printf 'not an elf, just bytes for the smoke test\n' > "$tmp/fake.elf"

set +e
run_out="$(timeout 20 bash "$RUN" "$tmp/fake.elf" --host 127.0.0.1 \
    --out "$tmp/transcripts" 2>&1)"
rc=$?
set -e
case "$rc" in
    2) : ;;
    124) fail "run.sh hung past 20s when the loader is closed" ;;
    *)   fail "run.sh exited $rc when the loader is closed (want 2)" ;;
esac

case "$run_out" in
    *refus*) : ;;
    *) fail "run.sh refusal message does not say 'refus'" ;;
esac

if [ -e "$tmp/transcripts" ]; then
    fail "run.sh created a transcript directory despite refusing to send"
fi

# 2b. The transcript header must name its builder, SDK and firmware. run.sh
#     --header-only writes the header without contacting a console, so this
#     runs anywhere. Explicit identities must be echoed verbatim.
set +e
hdr_out="$(PS5_BUILDER='host clang test-builder' \
    PS5_PAYLOAD_SDK='/opt/test-sdk' \
    PS5_SDK_VERSION='sdk-1.2.3' \
    PS5_FIRMWARE='13.60' \
    timeout 20 bash "$RUN" "$tmp/fake.elf" --out "$tmp/header" \
    --header-only 2>&1)"
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "run.sh --header-only exited $rc (want 0)" ;;
esac

hdr_log="$(find "$tmp/header" -type f -name '*.log' -print -quit 2>/dev/null)"
if [ -z "$hdr_log" ] || [ ! -f "$hdr_log" ]; then
    fail "run.sh --header-only did not write a transcript header"
else
    grep -qx 'builder=host clang test-builder' "$hdr_log" \
        || fail "transcript header missing builder identity"
    grep -qx 'sdk=/opt/test-sdk' "$hdr_log" \
        || fail "transcript header missing SDK path"
    grep -qx 'sdk_version=sdk-1.2.3' "$hdr_log" \
        || fail "transcript header missing SDK version"
    grep -qx 'sdk_version_source=flag' "$hdr_log" \
        || fail "transcript header missing sdk_version_source=flag"
    grep -qx 'firmware=13.60' "$hdr_log" \
        || fail "transcript header missing firmware"
    grep -qx 'firmware_source=flag' "$hdr_log" \
        || fail "transcript header missing firmware_source=flag"
    grep -q '^host=' "$hdr_log" \
        || fail "transcript header lost host="
    grep -q '^sha256=' "$hdr_log" \
        || fail "transcript header lost sha256="
    grep -q '^timestamp=' "$hdr_log" \
        || fail "transcript header lost timestamp="
fi

# When the firmware cannot be determined, the header must say "unknown", not
# invent a version.
set +e
env -u PS5_FIRMWARE PS5_BUILDER='host clang test-builder' \
    timeout 20 bash "$RUN" "$tmp/fake.elf" --out "$tmp/header-unknown" \
    --header-only >/dev/null 2>&1
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "run.sh --header-only without firmware exited $rc (want 0)" ;;
esac

hdr_log="$(find "$tmp/header-unknown" -type f -name '*.log' -print -quit 2>/dev/null)"
if [ -z "$hdr_log" ] || [ ! -f "$hdr_log" ]; then
    fail "run.sh --header-only without firmware wrote no header"
else
    grep -qx 'firmware=unknown' "$hdr_log" \
        || fail "undetermined firmware must be written as unknown"
    grep -qx 'firmware_source=none' "$hdr_log" \
        || fail "undetermined firmware must record firmware_source=none"
    grep -qx 'firmware_probe=skipped' "$hdr_log" \
        || fail "console-free header must record that the probe was skipped"
fi

# 2c. Provenance is derived, not remembered (#48). SDK version: each source is
#     tried in order and recorded. The values are explicit so the test does not
#     depend on whichever SDK is installed on the machine.

# File: VERSION in the SDK directory.
mkdir -p "$tmp/sdk-file"
printf 'v9.9.9\n' > "$tmp/sdk-file/VERSION"
set +e
env -u PS5_SDK_VERSION PS5_PAYLOAD_SDK="$tmp/sdk-file" PS5_BUILDER=test \
    timeout 20 bash "$RUN" "$tmp/fake.elf" --out "$tmp/prov-file" \
    --header-only >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 0 ] || fail "run.sh --header-only (VERSION file) exited $rc (want 0)"
hdr_log="$(find "$tmp/prov-file" -type f -name '*.log' -print -quit 2>/dev/null)"
[ -n "$hdr_log" ] && [ -f "$hdr_log" ] || fail "no header for the VERSION-file SDK"
grep -qx 'sdk_version=v9.9.9' "$hdr_log" \
    || fail "sdk_version did not come from the SDK VERSION file"
grep -qx 'sdk_version_source=file' "$hdr_log" \
    || fail "sdk_version_source did not record the file method"

# Git: describe the SDK checkout.
if command -v git >/dev/null 2>&1; then
    mkdir -p "$tmp/sdk-git"
    git -C "$tmp/sdk-git" init -q
    git -C "$tmp/sdk-git" config user.email test@example.invalid
    git -C "$tmp/sdk-git" config user.name 'test'
    : > "$tmp/sdk-git/marker"
    git -C "$tmp/sdk-git" add marker
    git -C "$tmp/sdk-git" commit -qm 'sdk snapshot'
    git -C "$tmp/sdk-git" tag -a v0.4.0 -m 'sdk release'
    set +e
    env -u PS5_SDK_VERSION PS5_PAYLOAD_SDK="$tmp/sdk-git" PS5_BUILDER=test \
        timeout 20 bash "$RUN" "$tmp/fake.elf" --out "$tmp/prov-git" \
        --header-only >/dev/null 2>&1
    rc=$?
    set -e
    [ "$rc" -eq 0 ] || fail "run.sh --header-only (git SDK) exited $rc (want 0)"
    hdr_log="$(find "$tmp/prov-git" -type f -name '*.log' -print -quit 2>/dev/null)"
    [ -n "$hdr_log" ] && [ -f "$hdr_log" ] || fail "no header for the git SDK"
    grep -qx 'sdk_version=v0.4.0' "$hdr_log" \
        || fail "sdk_version did not come from git describe"
    grep -qx 'sdk_version_source=git' "$hdr_log" \
        || fail "sdk_version_source did not record the git method"
fi

# Toolchain: no version file and no git tree, so the bundled clang is asked.
mkdir -p "$tmp/sdk-tool/bin"
printf '#!/bin/sh\necho "clang version 18.1.8 (test build)"\n' > "$tmp/sdk-tool/bin/clang"
chmod +x "$tmp/sdk-tool/bin/clang"
set +e
env -u PS5_SDK_VERSION PS5_PAYLOAD_SDK="$tmp/sdk-tool" PS5_BUILDER=test \
    timeout 20 bash "$RUN" "$tmp/fake.elf" --out "$tmp/prov-tool" \
    --header-only >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 0 ] || fail "run.sh --header-only (toolchain SDK) exited $rc (want 0)"
hdr_log="$(find "$tmp/prov-tool" -type f -name '*.log' -print -quit 2>/dev/null)"
[ -n "$hdr_log" ] && [ -f "$hdr_log" ] || fail "no header for the toolchain SDK"
grep -qx 'sdk_version=clang 18.1.8' "$hdr_log" \
    || fail "sdk_version did not come from the bundled compiler"
grep -qx 'sdk_version_source=toolchain' "$hdr_log" \
    || fail "sdk_version_source did not record the toolchain method"

# Flag: an explicit PS5_SDK_VERSION wins over every derivable value.
set +e
env PS5_SDK_VERSION='sdk-from-flag' PS5_PAYLOAD_SDK="$tmp/sdk-file" \
    PS5_BUILDER=test timeout 20 bash "$RUN" "$tmp/fake.elf" \
    --out "$tmp/prov-flag" --header-only >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 0 ] || fail "run.sh --header-only (SDK flag) exited $rc (want 0)"
hdr_log="$(find "$tmp/prov-flag" -type f -name '*.log' -print -quit 2>/dev/null)"
[ -n "$hdr_log" ] && [ -f "$hdr_log" ] || fail "no header for the SDK flag"
grep -qx 'sdk_version=sdk-from-flag' "$hdr_log" \
    || fail "PS5_SDK_VERSION did not override the SDK file"
grep -qx 'sdk_version_source=flag' "$hdr_log" \
    || fail "sdk_version_source did not record the flag method"

# 2d. The firmware probe against a host with every channel closed must finish
#     and record the attempt list, not hang or invent a version.
set +e
env -u PS5_FIRMWARE PS5_BUILDER=test PS5_SDK_VERSION='sdk-test' \
    timeout 20 bash "$RUN" "$tmp/fake.elf" --host 127.0.0.1 \
    --out "$tmp/prov-probe" --header-only --probe >/dev/null 2>&1
rc=$?
set -e
case "$rc" in
    0) : ;;
    124) fail "run.sh --probe hung past 20s against 127.0.0.1" ;;
    *) fail "run.sh --probe against 127.0.0.1 exited $rc (want 0)" ;;
esac
hdr_log="$(find "$tmp/prov-probe" -type f -name '*.log' -print -quit 2>/dev/null)"
if [ -z "$hdr_log" ] || [ ! -f "$hdr_log" ]; then
    fail "run.sh --probe wrote no header"
else
    grep -qx 'firmware=unknown' "$hdr_log" \
        || fail "a closed console must leave firmware=unknown"
    grep -qx 'firmware_source=none' "$hdr_log" \
        || fail "a closed console must record firmware_source=none"
    grep -qx 'firmware_probe=metrics:no klog:no file:no' "$hdr_log" \
        || fail "the probe attempt list is not visible in the header"
fi

# 2e. The gate. A transcript with every field present passes; each missing
#     field fails with its own message; a PASS with incomplete provenance still
#     prints the verdict and the summary first. --check-evidence is the
#     console-free form of the same check the run performs (#48).
make_complete_header() {
    # make_complete_header OUTDIR [extra run.sh args...]
    local out=$1
    shift
    set +e
    env -u PS5_FIRMWARE PS5_BUILDER='host clang test-builder' \
        PS5_PAYLOAD_SDK='/opt/test-sdk' PS5_SDK_VERSION='sdk-gate' \
        timeout 20 bash "$RUN" "$tmp/fake.elf" --out "$out" --header-only \
        "$@" >/dev/null 2>&1
    local rc=$?
    set -e
    case "$rc" in
        0) : ;;
        *) fail "run.sh --header-only for the gate exited $rc (want 0)" ;;
    esac
    header_log="$(find "$out" -type f -name '*.log' -print -quit 2>/dev/null)"
}

make_complete_header "$tmp/gate-flag" --firmware 13.60
gate_log=$header_log
if [ -z "$gate_log" ] || [ ! -f "$gate_log" ]; then
    fail "no transcript for the --firmware gate test"
else
    cp "$gate_log" "$tmp/gate-complete.log"
    grep -qx 'firmware=13.60' "$gate_log" \
        || fail "--firmware did not reach the header"
    grep -qx 'firmware_source=flag' "$gate_log" \
        || fail "--firmware did not record firmware_source=flag"
fi

# The environment form of the override: PS5_FIRMWARE is read before any probe.
set +e
env -u PS5_FIRMWARE PS5_BUILDER='host clang test-builder' \
    PS5_PAYLOAD_SDK='/opt/test-sdk' PS5_SDK_VERSION='sdk-gate' \
    PS5_FIRMWARE='13.60' timeout 20 bash "$RUN" "$tmp/fake.elf" \
    --out "$tmp/gate-env2" --header-only >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 0 ] || fail "run.sh --header-only with PS5_FIRMWARE exited $rc (want 0)"
env_log="$(find "$tmp/gate-env2" -type f -name '*.log' -print -quit 2>/dev/null)"
if [ -z "$env_log" ] || [ ! -f "$env_log" ]; then
    fail "no transcript for the PS5_FIRMWARE gate test"
else
    grep -qx 'firmware=13.60' "$env_log" \
        || fail "PS5_FIRMWARE did not reach the header"
fi

if [ -f "$tmp/gate-complete.log" ]; then
    for script in "$BURN_IN" "$VRAM_BURN_IN" "$FRAME_BURN_IN"; do
        prog="$(basename "$script")"

        set +e
        gate_out="$(bash "$script" --check-evidence "$tmp/gate-complete.log" \
            --verdict 'RESULT: PASS' 2>&1)"
        rc=$?
        set -e
        case "$rc" in
            0) : ;;
            *) fail "$prog: a complete transcript exited $rc (want 0)" ;;
        esac
        case "$gate_out" in
            *'summary verdict=PASS provenance=OK'*) : ;;
            *) fail "$prog: a complete transcript did not report provenance=OK" ;;
        esac

        # Each field fails on its own, with a message naming it and a summary
        # that lists exactly that field.
        for key in builder sdk sdk_version firmware; do
            grep -v "^${key}=" "$tmp/gate-complete.log" > "$tmp/gate-$key.log"
            set +e
            gate_out="$(bash "$script" --check-evidence "$tmp/gate-$key.log" \
                --verdict 'RESULT: PASS' 2>&1)"
            rc=$?
            set -e
            case "$rc" in
                3) : ;;
                *) fail "$prog: missing $key exited $rc (want 3)" ;;
            esac
            case "$gate_out" in
                *"transcript header $key is missing or unknown"*) : ;;
                *) fail "$prog: missing $key has no message naming it" ;;
            esac
            case "$gate_out" in
                *"summary verdict=PASS provenance=INCOMPLETE missing=$key"*) : ;;
                *) fail "$prog: missing $key is not in the summary line" ;;
            esac
        done

        # Two missing fields: the exact summary the issue asks for, printed
        # before any header complaint.
        grep -v -e '^sdk_version=' -e '^firmware=' "$tmp/gate-complete.log" \
            > "$tmp/gate-two.log"
        set +e
        gate_out="$(bash "$script" --check-evidence "$tmp/gate-two.log" \
            --verdict 'RESULT: PASS' 2>&1)"
        rc=$?
        set -e
        case "$rc" in
            3) : ;;
            *) fail "$prog: PASS with two missing fields exited $rc (want 3)" ;;
        esac
        first_line="$(printf '%s\n' "$gate_out" | sed -n '1p')"
        [ "$first_line" = "$prog: RESULT: PASS" ] \
            || fail "$prog: the verdict is not the first summary line"
        second_line="$(printf '%s\n' "$gate_out" | sed -n '2p')"
        [ "$second_line" = 'summary verdict=PASS provenance=INCOMPLETE missing=sdk_version,firmware' ] \
            || fail "$prog: the summary line is '$second_line'"
        summary_no="$(printf '%s\n' "$gate_out" \
            | grep -n '^summary ' | cut -d: -f1 | head -n1)"
        header_no="$(printf '%s\n' "$gate_out" \
            | grep -n 'transcript header ' | cut -d: -f1 | head -n1)"
        if [ -n "$summary_no" ] && [ -n "$header_no" ] \
            && [ "$summary_no" -gt "$header_no" ]; then
            fail "$prog: header complaints are printed before the summary"
        fi
    done
fi

# --firmware and PS5_FIRMWARE satisfy the gate.
for source in "$gate_log" "$env_log"; do
    if [ -z "$source" ] || [ ! -f "$source" ]; then
        fail "a firmware override produced no transcript to check"
        continue
    fi
    for script in "$BURN_IN" "$VRAM_BURN_IN" "$FRAME_BURN_IN"; do
        set +e
        bash "$script" --check-evidence "$source" --verdict 'RESULT: PASS' \
            >/dev/null 2>&1
        rc=$?
        set -e
        case "$rc" in
            0) : ;;
            *) fail "$(basename "$script"): a firmware override did not satisfy the gate (exit $rc)" ;;
        esac
    done
done

# 3. burn-in.sh against a bogus host must exit promptly without hanging. Its
#    first action is the ps5-status probe, which against 127.0.0.1 reports the
#    loader closed (exit 2), so burn-in.sh must refuse before touching FTP or
#    the loader.
printf 'size_mib=64\nseconds=60\nmode=all\ntick_s=60\n' > "$tmp/burnin.conf"

set +e
burn_out="$(timeout 20 bash "$BURN_IN" "$tmp/burnin.conf" --host 127.0.0.1 \
    --poll 1 2>&1)"
rc=$?
set -e
case "$rc" in
    2|3) : ;;
    124) fail "burn-in.sh hung past 20s against 127.0.0.1" ;;
    *)   fail "burn-in.sh exited $rc against 127.0.0.1 (want 2 or 3)" ;;
esac

case "$burn_out" in
    *"not ready"*) : ;;
    *) fail "burn-in.sh refusal message does not explain the console is not ready" ;;
esac

# 4. vram-burn-in.sh has the same pre-flight contract: against a bogus host it
#    must refuse (2 or 3) before uploading, launching or polling.
printf 'size_mib=4\nseconds=60\ntick_s=60\nverify_every=1\n' > "$tmp/vram-burnin.conf"

set +e
vram_out="$(timeout 20 bash "$VRAM_BURN_IN" "$tmp/vram-burnin.conf" \
    --host 127.0.0.1 --poll 1 2>&1)"
rc=$?
set -e
case "$rc" in
    2|3) : ;;
    124) fail "vram-burn-in.sh hung past 20s against 127.0.0.1" ;;
    *)   fail "vram-burn-in.sh exited $rc against 127.0.0.1 (want 2 or 3)" ;;
esac

case "$vram_out" in
    *"not ready"*) : ;;
    *) fail "vram-burn-in.sh refusal message does not explain the console is not ready" ;;
esac

# 4b. vram-frame-burn-in.sh has the same pre-flight contract.
printf 'size_mib=4\nseconds=60\nframes=0\ntick_s=60\nverify_every=1\nflip_timeout_s=5\n' \
    > "$tmp/frame-burnin.conf"

set +e
frame_out="$(timeout 20 bash "$FRAME_BURN_IN" "$tmp/frame-burnin.conf" \
    --host 127.0.0.1 --poll 1 2>&1)"
rc=$?
set -e
case "$rc" in
    2|3) : ;;
    124) fail "vram-frame-burn-in.sh hung past 20s against 127.0.0.1" ;;
    *)   fail "vram-frame-burn-in.sh exited $rc against 127.0.0.1 (want 2 or 3)" ;;
esac

case "$frame_out" in
    *"not ready"*) : ;;
    *) fail "vram-frame-burn-in.sh refusal message does not explain the console is not ready" ;;
esac

# 5. Run identity and the overlap refusal. These are pure log operations, so
#    they need no console and no FTP. tools/log-guard.sh is the same code the
#    two burn-in scripts use; the scripts are exercised through --check-log,
#    which is the console-free form of their pre-flight.
# shellcheck source=../tools/log-guard.sh
. "$ROOT/tools/log-guard.sh"

# A synthetic log with two completed runs and a third still in flight.
cat > "$tmp/inflight.log" <<'EOF'
run=1700000000-100 profile=/tmp/old.conf size_mib=64 seconds=60
probe=ram-soak version=0.1.0
RESULT: PASS
run=1700000000-200 profile=/tmp/next.conf size_mib=64 seconds=60
probe=ram-soak version=0.1.0
RESULT: PASS
run=1700000000-300 profile=/tmp/current.conf size_mib=64 seconds=3600
probe=ram-soak version=0.1.0
tick elapsed_s=30 bytes=100 errors=0
EOF

# 5a. The newest run has no RESULT and its 3600 s + margin has not elapsed, so
#     both scripts must refuse, name the run, and say what --force does.
for script in "$BURN_IN" "$VRAM_BURN_IN" "$FRAME_BURN_IN"; do
    set +e
    refusal="$(bash "$script" --check-log "$tmp/inflight.log" \
        --now 1700000100 2>&1)"
    rc=$?
    set -e
    case "$rc" in
        75) : ;;
        *) fail "$(basename "$script"): in-flight log exited $rc (want 75)" ;;
    esac
    case "$refusal" in
        *refus*) : ;;
        *) fail "$(basename "$script"): refusal does not say 'refus'" ;;
    esac
    case "$refusal" in
        *"run=1700000000-300"*) : ;;
        *) fail "$(basename "$script"): refusal does not name the in-flight run" ;;
    esac
    case "$refusal" in
        *--force*) : ;;
        *) fail "$(basename "$script"): refusal does not explain --force" ;;
    esac
done

# 5b. --force proceeds for the deliberate case.
for script in "$BURN_IN" "$VRAM_BURN_IN" "$FRAME_BURN_IN"; do
    set +e
    forced="$(bash "$script" --check-log "$tmp/inflight.log" \
        --now 1700000100 --force 2>&1)"
    rc=$?
    set -e
    case "$rc" in
        0) : ;;
        *) fail "$(basename "$script"): --force exited $rc (want 0)" ;;
    esac
    case "$forced" in
        *--force*) : ;;
        *) fail "$(basename "$script"): --force path does not report the override" ;;
    esac
done

# 5c. Once the run's own seconds + margin has fully elapsed, a stale marker no
#     longer blocks a new run.
set +e
bash "$BURN_IN" --check-log "$tmp/inflight.log" --now 1700004000 \
    >/dev/null 2>&1
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "an expired in-flight marker still refused (exit $rc, want 0)" ;;
esac

# 5d. A verdict is found inside its own run block, even with earlier runs in
#     the file, and an earlier run's RESULT cannot satisfy a newer block.
cat > "$tmp/blocks.log" <<'EOF'
run=1000-1 profile=/tmp/a.conf size_mib=1 seconds=1
probe=ram-soak version=0.1.0
RESULT: PASS
run=2000-2 profile=/tmp/b.conf size_mib=1 seconds=1
probe=ram-soak version=0.1.0
tick elapsed_s=1 bytes=1 errors=0
EOF

v1="$(log_guard_verdict "$tmp/blocks.log" 1000-1 || true)"
v2="$(log_guard_verdict "$tmp/blocks.log" 2000-2 || true)"
[ "$v1" = "RESULT: PASS" ] \
    || fail "verdict for run 1000-1 is '$v1', want RESULT: PASS"
if [ -n "$v2" ]; then
    fail "run 2000-2 borrowed the earlier run's verdict: '$v2'"
fi
block2="$(log_guard_block "$tmp/blocks.log" 2000-2 || true)"
case "$block2" in
    *"run=1000-1"*|*"RESULT: PASS"*)
        fail "run 2000-2's block leaks an earlier run's lines" ;;
    *) : ;;
esac

# And a completed later run is found even when both runs passed.
cat >> "$tmp/blocks.log" <<'EOF'
RESULT: PASS
EOF
v2="$(log_guard_verdict "$tmp/blocks.log" 2000-2 || true)"
[ "$v2" = "RESULT: PASS" ] \
    || fail "verdict for run 2000-2 is '$v2' after its RESULT was appended"

# 5e. log_mode parses in the profiles and the scripts pass it through: append
#     (the default, preserving #31) and truncate (the burn-in profiles). The
#     payload side of these two modes is pinned by out/test_probe and the
#     ram-soak/vram-pattern config tests.
printf 'size_mib=64\nseconds=60\nmode=all\ntick_s=60\nlog_mode=truncate\n' \
    > "$tmp/mode-truncate.conf"
printf 'size_mib=64\nseconds=60\nmode=all\ntick_s=60\nlog_mode=append\n' \
    > "$tmp/mode-append.conf"
printf 'size_mib=64\nseconds=60\nmode=all\ntick_s=60\n' \
    > "$tmp/mode-default.conf"
printf 'size_mib=4\nseconds=60\ntick_s=60\nverify_every=1\nlog_mode=truncate\n' \
    > "$tmp/vram-mode.conf"

[ "$(log_guard_cfg_get log_mode "$tmp/mode-truncate.conf" append)" = truncate ] \
    || fail "log_mode=truncate did not parse"
[ "$(log_guard_cfg_get log_mode "$tmp/mode-append.conf" append)" = append ] \
    || fail "log_mode=append did not parse"
[ "$(log_guard_cfg_get log_mode "$tmp/mode-default.conf" append)" = append ] \
    || fail "a missing log_mode did not default to append"
log_guard_mode_ok truncate || fail "truncate rejected by log_guard_mode_ok"
log_guard_mode_ok append || fail "append rejected by log_guard_mode_ok"
if log_guard_mode_ok truncated; then
    fail "bad log_mode value accepted"
fi

set +e
dry_burn="$(bash "$BURN_IN" "$tmp/mode-truncate.conf" --dry-run 2>&1)"
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "burn-in.sh --dry-run exited $rc (want 0)" ;;
esac
case "$dry_burn" in
    *log_mode=truncate*) : ;;
    *) fail "burn-in.sh --dry-run lost log_mode=truncate" ;;
esac

set +e
dry_burn_append="$(bash "$BURN_IN" "$tmp/mode-append.conf" --dry-run 2>&1)"
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "burn-in.sh --dry-run (append) exited $rc (want 0)" ;;
esac
case "$dry_burn_append" in
    *log_mode=append*) : ;;
    *) fail "burn-in.sh --dry-run lost log_mode=append" ;;
esac

# Issue #58: the flexible pool and chunk size must survive --dry-run (and
# therefore the config uploaded before a real run).
printf 'pool=flexible\nchunk_mib=256\nsegments=8\nseconds=60\nmode=all\ntick_s=60\nlog_mode=truncate\n' \
    > "$tmp/flexible.conf"
set +e
dry_flexible="$(bash "$BURN_IN" "$tmp/flexible.conf" --dry-run 2>&1)"
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "burn-in.sh --dry-run (flexible) exited $rc (want 0)" ;;
esac
for want in pool=flexible chunk_mib=256 segments=8; do
    case "$dry_flexible" in
        *"$want"*) : ;;
        *) fail "burn-in.sh --dry-run lost $want" ;;
    esac
done

set +e
dry_vram="$(bash "$VRAM_BURN_IN" "$tmp/vram-mode.conf" --dry-run 2>&1)"
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "vram-burn-in.sh --dry-run exited $rc (want 0)" ;;
esac
case "$dry_vram" in
    *log_mode=truncate*) : ;;
    *) fail "vram-burn-in.sh --dry-run lost log_mode=truncate" ;;
esac

printf 'size_mib=4\nseconds=60\nframes=0\ntick_s=60\nverify_every=1\nflip_timeout_s=5\nlog_mode=truncate\n' \
    > "$tmp/frame-mode.conf"

set +e
dry_frame="$(bash "$FRAME_BURN_IN" "$tmp/frame-mode.conf" --dry-run 2>&1)"
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "vram-frame-burn-in.sh --dry-run exited $rc (want 0)" ;;
esac
case "$dry_frame" in
    *log_mode=truncate*) : ;;
    *) fail "vram-frame-burn-in.sh --dry-run lost log_mode=truncate" ;;
esac
case "$dry_frame" in
    *frames=0*) : ;;
    *) fail "vram-frame-burn-in.sh --dry-run lost frames=0" ;;
esac
case "$dry_frame" in
    *flip_timeout_s=5*) : ;;
    *) fail "vram-frame-burn-in.sh --dry-run lost flip_timeout_s=5" ;;
esac

# The issue #50 power profile must pass its load controls through unchanged.
set +e
dry_power="$(bash "$FRAME_BURN_IN" "$ROOT/configs/vram-power-1h.conf" \
    --dry-run 2>&1)"
rc=$?
set -e
case "$rc" in
    0) : ;;
    *) fail "vram-frame-burn-in.sh --dry-run (power profile) exited $rc" ;;
esac
for want in kernel=burn burn_iters=1000 present=0 queue_depth=2 target_watts=110; do
    case "$dry_power" in
        *"$want"*) : ;;
        *) fail "vram-frame-burn-in.sh --dry-run lost $want" ;;
    esac
done

# 5f. A verdict that arrives after the deadline is still a verdict (#54). A
#     mocked console makes the late write happen without waiting minutes: a
#     fake date advances past the deadline, and a fake curl appends RESULT on
#     the third fetch, which is the post-deadline read. The scripts under test
#     are copied with their real helpers; only the console-facing tools are
#     stubs.
make_burnin_mock() {
    local tag=$1 sb="$tmp/$1"

    mkdir -p "$sb/tools" "$sb/bin" "$sb/state" \
        "$sb/payloads/ram-soak" "$sb/payloads/vram-pattern" \
        "$sb/payloads/vram-frame-soak"
    cp "$ROOT/tools/burn-in.sh" "$ROOT/tools/vram-burn-in.sh" \
        "$ROOT/tools/vram-frame-burn-in.sh" "$ROOT/tools/log-guard.sh" \
        "$ROOT/tools/provenance.sh" "$ROOT/tools/power-metrics.sh" \
        "$sb/tools/"
    : > "$sb/payloads/ram-soak/ram-soak.elf"
    : > "$sb/payloads/vram-pattern/vram-pattern.elf"
    : > "$sb/payloads/vram-frame-soak/vram-frame-soak.elf"
    : > "$sb/state/remote.log"
    printf 'size_mib=4\nseconds=1\nframes=0\nmode=all\ntick_s=60\nverify_every=1\nflip_timeout_s=5\nlog_mode=append\n' \
        > "$sb/profile.conf"

    cat > "$sb/tools/ps5-status.sh" <<'EOF'
#!/usr/bin/env bash
printf 'status: ready\n'
printf 'loader: open\nftp: open\nklog: open\nmetrics: open\n'
exit 0
EOF

    cat > "$sb/tools/run.sh" <<'EOF'
#!/usr/bin/env bash
elf=$1
shift
out=
while [ $# -gt 0 ]; do
    case "$1" in
        --out) out=$2; shift 2 ;;
        --host|--timeout|--firmware) shift 2 ;;
        *) shift ;;
    esac
done
mkdir -p "$out"
name=$(basename "$elf" .elf)
{
    printf 'builder=host test-builder\n'
    printf 'sdk=/opt/test-sdk\n'
    printf 'sdk_version=test-sdk\n'
    printf 'firmware=13.60\n'
} > "$out/$(date +%Y%m%d-%H%M%S)-$name.log"
exit 0
EOF

    cat > "$sb/bin/date" <<'EOF'
#!/usr/bin/env bash
if [ "$#" -eq 1 ] && [ "$1" = '+%s' ]; then
    n=$(( $(cat "$STATE/date_calls" 2>/dev/null || echo 0) + 1 ))
    printf '%s\n' "$n" > "$STATE/date_calls"
    printf '%s\n' "$(( 1700000000 + n * 500 ))"
    exit 0
fi
exec "$REAL_DATE" "$@"
EOF

    cat > "$sb/bin/curl" <<'EOF'
#!/usr/bin/env bash
out=
upload=
url=
while [ $# -gt 0 ]; do
    case "$1" in
        -o) out=$2; shift 2 ;;
        -T) upload=$2; shift 2 ;;
        -Q) shift 2 ;;
        -*) shift ;;
        *) url=$1; shift ;;
    esac
done
case "$url" in
    http://*|https://*) exit 1 ;;
esac
case "$url" in
    *.log)
        remote="$STATE/remote.log"
        if [ -n "$upload" ]; then
            cp "$upload" "$remote"
            exit 0
        fi
        n=$(( $(cat "$STATE/fetch_calls" 2>/dev/null || echo 0) + 1 ))
        printf '%s\n' "$n" > "$STATE/fetch_calls"
        if [ "${SERVE_LATE:-0}" = 1 ] && [ "$n" -ge 3 ]; then
            printf '\nRESULT: PASS\n' >> "$remote"
        fi
        if [ -n "$out" ]; then
            cp "$remote" "$out"
        else
            cat "$remote"
        fi
        exit 0
        ;;
esac
exit 0
EOF

    chmod +x "$sb/bin/date" "$sb/bin/curl" "$sb/tools/ps5-status.sh" \
        "$sb/tools/run.sh"
}

run_burnin_mock() {
    local script=$1 sb=$2 serve=$3 grace=$4

    set +e
    mock_out="$(STATE="$sb/state" SERVE_LATE="$serve" REAL_DATE="$REAL_DATE" \
        PATH="$sb/bin:$PATH" timeout 30 bash "$sb/tools/$(basename "$script")" \
        "$sb/profile.conf" --host 127.0.0.1 --poll 1 --seconds 1 \
        --grace "$grace" --firmware 13.60 2>&1)"
    mock_rc=$?
    set -e
}

REAL_DATE="$(command -v date)"
export REAL_DATE

for script in "$BURN_IN" "$VRAM_BURN_IN" "$FRAME_BURN_IN"; do
    prog="$(basename "$script")"

    case "$(bash "$script" --help 2>&1)" in
        *'--grace N'*'(default 15)'*) : ;;
        *) fail "$prog: --help does not show the --grace default" ;;
    esac

    # The RESULT is written after the deadline; the final read must use it and
    # exit 0 with the late-arrival note.
    sb="$tmp/late-$prog"
    make_burnin_mock "late-$prog"
    run_burnin_mock "$script" "$sb" 1 15
    case "$mock_rc" in
        0) : ;;
        *) fail "$prog: a late RESULT exited $mock_rc (want 0)" ;;
    esac
    case "$mock_out" in
        *'RESULT: PASS'*) : ;;
        *) fail "$prog: a late RESULT was not reported as PASS" ;;
    esac
    case "$mock_out" in
        *'RESULT arrived '*'after the deadline'*) : ;;
        *) fail "$prog: a late RESULT has no after-the-deadline note" ;;
    esac

    # No RESULT even after the final read: still UNKNOWN, still exit 3, and the
    # message says how long the harness waited in total.
    sb="$tmp/none-$prog"
    make_burnin_mock "none-$prog"
    run_burnin_mock "$script" "$sb" 0 0
    case "$mock_rc" in
        3) : ;;
        *) fail "$prog: no RESULT exited $mock_rc (want 3)" ;;
    esac
    case "$mock_out" in
        *"UNKNOWN (no RESULT within "*) : ;;
        *) fail "$prog: a missing RESULT did not report UNKNOWN" ;;
    esac
    case "$mock_out" in
        *"waited "*"s total"*) : ;;
        *) fail "$prog: a missing RESULT does not say how long it waited" ;;
    esac
done

# 6. Power sampling (#50). The formatting is pure text work, so it is pinned
#    against the exporter's real shape without a console or an exporter.
printf 'ps5_power_watts 108.144\nps5_fan_duty_ratio 0.1006\nps5_temperature_celsius{sensor="cpu"} 34\n' \
    > "$tmp/metrics-full.txt"
fields="$(power_parse_metrics < "$tmp/metrics-full.txt")"
[ "$fields" = 'power_w=108.144 fan=0.1006 temp_cpu=34' ] \
    || fail "power formatting is '$fields', want power_w=108.144 fan=0.1006 temp_cpu=34"
[ "$(power_field "$fields" power_w)" = '108.144' ] \
    || fail "power_field power_w did not extract 108.144"
[ "$(power_field "$fields" temp_cpu)" = '34' ] \
    || fail "power_field temp_cpu did not extract 34"

# A metrics response with only some of the three: the absent fields are
# unknown, and the sample is still a sample.
printf 'ps5_power_watts 90\n' > "$tmp/metrics-partial.txt"
fields="$(power_parse_metrics < "$tmp/metrics-partial.txt")"
[ "$fields" = 'power_w=90 fan=unknown temp_cpu=unknown' ] \
    || fail "partial power formatting is '$fields'"

# No relevant metrics, or the exporter unreachable: power=unknown and no
# failure.
printf '# nothing here\n' > "$tmp/metrics-empty.txt"
fields="$(power_parse_metrics < "$tmp/metrics-empty.txt")"
[ "$fields" = 'power=unknown' ] \
    || fail "empty metrics formatted as '$fields', want power=unknown"
fields="$(power_fetch_fields 127.0.0.1 1)"
[ "$fields" = 'power=unknown' ] \
    || fail "a closed exporter formatted as '$fields', want power=unknown"

# Peak and mean over the numeric samples. Non-numeric values are skipped.
printf '100\n110.5\n90\n' > "$tmp/power-watts.txt"
summary="$(power_summary "$tmp/power-watts.txt")"
[ "$summary" = 'power_peak_w=110.500 power_mean_w=100.167 samples=3' ] \
    || fail "power summary is '$summary'"
printf '108.144\n' >> "$tmp/power-watts.txt"
power_record_watts "$tmp/power-watts.txt" 'power=unknown'
summary="$(power_summary "$tmp/power-watts.txt")"
[ "$summary" = 'power_peak_w=110.500 power_mean_w=102.161 samples=4' ] \
    || fail "unknown sample changed the power summary: '$summary'"
summary="$(power_summary "$tmp/power-none.txt")"
[ "$summary" = 'power_peak_w=unknown power_mean_w=unknown samples=0' ] \
    || fail "missing power file summary is '$summary'"

# The thermal guard is strict above the limit, and unknown data never aborts.
power_temp_exceeded 86 85 || fail "86 C did not exceed the 85 C limit"
if power_temp_exceeded 85 85; then
    fail "85 C was treated as above the 85 C limit"
fi
if power_temp_exceeded unknown 85; then
    fail "an unknown temperature aborted the thermal guard"
fi
if power_temp_exceeded '' 85; then
    fail "a missing temperature aborted the thermal guard"
fi

# 7. fault-recorder (#57). The Python test owns the fixtures and a local HTTP
#    server on 127.0.0.1; it never contacts a console. It covers the 1 -> 0
#    transition, fault-line matching, bracket window, trend arithmetic, the
#    synthetic power-sag report and the unreachable-console path.
if ! command -v python3 >/dev/null 2>&1; then
    fail "python3 is required for the fault-recorder host tests"
else
    set +e
    fault_out="$(python3 -B "$ROOT/tests/host/test_fault_recorder.py" 2>&1)"
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
        printf '%s\n' "$fault_out" >&2
        fail "fault-recorder host tests failed (exit $rc)"
    fi
fi

if [ "$failures" -eq 0 ]; then
    printf 'tools: ps5-status + run.sh + burn-in.sh + vram-burn-in.sh + vram-frame-burn-in.sh + fault-recorder smoke test OK\n'
    exit 0
fi
printf '%d check(s) failed\n' "$failures" >&2
exit 1
