#!/usr/bin/env bash
#
# Smoke test for the runner tools. Exercises ps5-status.sh and run.sh against
# 127.0.0.1 only — never a real console. What is asserted here is deadlines and
# refusal, not any console behaviour.
#
# A port on loopback that nothing listens on is refused immediately, so
# ps5-status.sh must classify the loader as closed and exit 2 (or 3) without
# hanging, and run.sh must refuse to send rather than connect.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

PS5_STATUS="$ROOT/tools/ps5-status.sh"
RUN="$ROOT/tools/run.sh"
BURN_IN="$ROOT/tools/burn-in.sh"
VRAM_BURN_IN="$ROOT/tools/vram-burn-in.sh"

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

if [ "$failures" -eq 0 ]; then
    printf 'tools: ps5-status + run.sh + burn-in.sh + vram-burn-in.sh smoke test OK\n'
    exit 0
fi
printf '%d check(s) failed\n' "$failures" >&2
exit 1
