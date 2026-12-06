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

if [ "$failures" -eq 0 ]; then
    printf 'tools: ps5-status + run.sh + burn-in.sh smoke test OK\n'
    exit 0
fi
printf '%d check(s) failed\n' "$failures" >&2
exit 1
