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
    grep -qx 'firmware=13.60' "$hdr_log" \
        || fail "transcript header missing firmware"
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
fi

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

if [ "$failures" -eq 0 ]; then
    printf 'tools: ps5-status + run.sh + burn-in.sh + vram-burn-in.sh + vram-frame-burn-in.sh smoke test OK\n'
    exit 0
fi
printf '%d check(s) failed\n' "$failures" >&2
exit 1
