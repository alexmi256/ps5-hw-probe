#!/usr/bin/env bash
#
# vram-burn-in.sh — run a long vram-pattern soak profile on the console.
#
# Uploads the profile to /data/ps5-hw-probe/vram-pattern.conf (creating the
# directory with FTP MKD, ignoring "already exists"), truncates the previous
# /data/probe-vram-pattern.log, then sends payloads/vram-pattern/vram-pattern.elf
# through tools/run.sh. The payload's verdict arrives via the log file, not the
# loader socket, so this script polls the log every --poll seconds, prints the
# newest tick line, and stops at a RESULT line, a silent console, or the overall
# deadline.
#
# The console's GPU stack is one-shot per boot. Run one GPU payload, read its
# verdict, then reboot before the next one. A fence timeout leaves the busy
# marker behind; the next run refuses until the console is power-cycled.
#
# This script also checks the evidence it captured: the log must end in exactly
# one valid RESULT line, and the tools/run.sh transcript must name its builder,
# SDK, SDK version and firmware (the header added in #31).
#
# Usage: vram-burn-in.sh <profile.conf> [--host H] [--size-mib N]
#                                       [--seconds N] [--poll S]
#                                       [--firmware V]
#
# Exit codes:
#   0  a valid RESULT line and a named transcript were captured
#   3  no valid RESULT/evidence (console stopped answering, run outlasted its
#      deadline, or the transcript/header was incomplete)
#   64 usage error, 66 a required file is missing

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"

HOST=192.168.8.170
FTP_PORT=2121
POLL=60
SIZE_OVERRIDE=
SECONDS_OVERRIDE=
FIRMWARE=${PS5_FIRMWARE:-}

PROFILE=
ELF="$ROOT/payloads/vram-pattern/vram-pattern.elf"
CAPTURES="$ROOT/captures"

CONFIG_DIR="/data/ps5-hw-probe"
CONFIG_REMOTE="$CONFIG_DIR/vram-pattern.conf"
LOG_REMOTE="/data/probe-vram-pattern.log"

# Defaults for keys a profile omits; these match the payload's own config
# defaults (payloads/vram-pattern/src/config.h).
DEF_SIZE_MIB=1
DEF_SECONDS=0
DEF_TICK_S=60
DEF_VERIFY_EVERY=1
DEF_SEED=24242
DEF_DISPATCHES=1

usage() {
    printf 'usage: %s <profile.conf> [--host H] [--size-mib N] [--seconds N] [--poll S] [--firmware V]\n' \
        "$(basename "$0")"
    printf '  --host H       console address (default %s)\n' "$HOST"
    printf '  --size-mib N   override the profile size_mib for this run\n'
    printf '  --seconds N    override the profile seconds (0 = single pass)\n'
    printf '  --poll S       poll the remote log every S seconds (default %s)\n' "$POLL"
    printf '  --firmware V   console firmware for the transcript header\n'
    printf '\nExit: 0 = valid RESULT + named transcript, 3 = no valid evidence.\n'
}

is_uint() {
    case "$1" in
        ''|*[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST=${2:?vram-burn-in.sh: --host needs a value}; shift 2 ;;
        --size-mib) SIZE_OVERRIDE=${2:?vram-burn-in.sh: --size-mib needs a value}; shift 2 ;;
        --seconds) SECONDS_OVERRIDE=${2:?vram-burn-in.sh: --seconds needs a value}; shift 2 ;;
        --poll) POLL=${2:?vram-burn-in.sh: --poll needs a value}; shift 2 ;;
        --firmware) FIRMWARE=${2:?vram-burn-in.sh: --firmware needs a value}; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        -*) usage >&2; exit 64 ;;
        *)
            if [ -n "$PROFILE" ]; then
                printf 'vram-burn-in.sh: unexpected argument: %s\n' "$1" >&2
                exit 64
            fi
            PROFILE=$1
            shift
            ;;
    esac
done

[ -n "$PROFILE" ] || { usage >&2; exit 64; }
[ -f "$PROFILE" ] || { printf 'vram-burn-in.sh: no such profile: %s\n' "$PROFILE" >&2; exit 66; }
[ -r "$PROFILE" ] || { printf 'vram-burn-in.sh: not readable: %s\n' "$PROFILE" >&2; exit 66; }

for flag in --size-mib --seconds --poll; do
    case "$flag" in
        --size-mib) val=$SIZE_OVERRIDE ;;
        --seconds) val=$SECONDS_OVERRIDE ;;
        --poll) val=$POLL ;;
    esac
    if [ -n "$val" ] && ! is_uint "$val"; then
        printf 'vram-burn-in.sh: %s expects a non-negative integer\n' "$flag" >&2
        exit 64
    fi
done
if ! is_uint "$POLL" || [ "$POLL" -eq 0 ]; then
    printf 'vram-burn-in.sh: --poll expects a positive integer\n' >&2
    exit 64
fi

# Read one key=value line from the profile, printing the value or a fallback.
cfg_get() {
    local key=$1 file=$2 def=$3 val
    val="$(sed -nE "s/^[[:space:]]*${key}[[:space:]]*=[[:space:]]*([^[:space:]#;]+).*/\1/p" \
        "$file" | tail -n1)"
    printf '%s' "${val:-$def}"
}

SIZE_MIB=${SIZE_OVERRIDE:-$(cfg_get size_mib "$PROFILE" "$DEF_SIZE_MIB")}
RUN_SECONDS=${SECONDS_OVERRIDE:-$(cfg_get seconds "$PROFILE" "$DEF_SECONDS")}
TICK_S=$(cfg_get tick_s "$PROFILE" "$DEF_TICK_S")
VERIFY_EVERY=$(cfg_get verify_every "$PROFILE" "$DEF_VERIFY_EVERY")
SEED=$(cfg_get seed "$PROFILE" "$DEF_SEED")
DISPATCHES=$(cfg_get dispatches "$PROFILE" "$DEF_DISPATCHES")

if ! is_uint "$SIZE_MIB" || [ "$SIZE_MIB" -eq 0 ]; then
    printf 'vram-burn-in.sh: size_mib must be a positive integer (got "%s")\n' "$SIZE_MIB" >&2
    exit 64
fi
if ! is_uint "$RUN_SECONDS"; then
    printf 'vram-burn-in.sh: seconds must be a non-negative integer (got "%s")\n' "$RUN_SECONDS" >&2
    exit 64
fi
if ! is_uint "$TICK_S" || [ "$TICK_S" -eq 0 ]; then
    printf 'vram-burn-in.sh: tick_s must be a positive integer (got "%s")\n' "$TICK_S" >&2
    exit 64
fi
if ! is_uint "$VERIFY_EVERY" || [ "$VERIFY_EVERY" -eq 0 ]; then
    printf 'vram-burn-in.sh: verify_every must be a positive integer (got "%s")\n' "$VERIFY_EVERY" >&2
    exit 64
fi
if ! is_uint "$SEED" || ! is_uint "$DISPATCHES" || [ "$DISPATCHES" -eq 0 ]; then
    printf 'vram-burn-in.sh: seed/dispatches must be non-negative (dispatches > 0)\n' >&2
    exit 64
fi

tmp_conf="$(mktemp)"
tmp_empty="$(mktemp)"
tmp_log="$(mktemp)"
run_transcripts="$(mktemp -d)"
trap 'rm -f "$tmp_conf" "$tmp_empty" "$tmp_log"; rm -rf "$run_transcripts"' EXIT

# Probe before use. A refused loader port is a normal state, not an exception:
# refuse to start rather than half-configure a console we cannot reach.
set +e
status_out="$(bash "$HERE/ps5-status.sh" --host "$HOST")"
status_rc=$?
set -e
if [ "$status_rc" -ne 0 ]; then
    printf 'vram-burn-in.sh: console %s is not ready (ps5-status exit %s)\n' \
        "$HOST" "$status_rc" >&2
    printf '%s\n' "$status_out" >&2
    exit "$status_rc"
fi

printf 'vram-burn-in.sh: console %s ready\n' "$HOST"
printf 'vram-burn-in.sh: profile=%s size_mib=%s seconds=%s tick_s=%s verify_every=%s poll=%ss\n' \
    "$(basename "$PROFILE")" "$SIZE_MIB" "$RUN_SECONDS" "$TICK_S" \
    "$VERIFY_EVERY" "$POLL"

command -v curl >/dev/null 2>&1 \
    || { printf 'vram-burn-in.sh: curl is required for FTP transfer\n' >&2; exit 66; }

# The effective config: the profile's keys with any overrides applied, written
# as clean key=value lines.
printf 'size_mib=%s\nseconds=%s\ntick_s=%s\nverify_every=%s\nseed=%s\ndispatches=%s\n' \
    "$SIZE_MIB" "$RUN_SECONDS" "$TICK_S" "$VERIFY_EVERY" "$SEED" \
    "$DISPATCHES" > "$tmp_conf"

CURL=(curl -sS --connect-timeout 5 --max-time 20 --ftp-method nocwd)

ftp_url() { printf 'ftp://%s:%s' "$HOST" "$FTP_PORT"; }

# Upload a local file. With $3 set, MKD that directory first, ignoring the
# "already exists" error (the "*" prefix tells curl to continue past a failed
# quote command). --ftp-method nocwd sends full paths because the console's
# ftpsrv v0.22 does not implement CWD.
ftp_put() {
    local local_path=$1 remote_path=$2 mkdir_dir=$3 rc=0 err
    local -a quote=()
    if [ -n "$mkdir_dir" ]; then
        quote=(-Q "*MKD $mkdir_dir")
    fi
    err="$("${CURL[@]}" "${quote[@]}" -T "$local_path" \
        "$(ftp_url)${remote_path}" 2>&1)" || rc=$?
    if [ "$rc" -ne 0 ]; then
        printf 'vram-burn-in.sh: FTP upload %s failed: %s\n' "$remote_path" "$err" >&2
        return 1
    fi
}

ftp_get() {
    local remote_path=$1 out_path=$2 rc=0 err
    err="$("${CURL[@]}" "$(ftp_url)${remote_path}" -o "$out_path" 2>&1)" || rc=$?
    if [ "$rc" -ne 0 ]; then
        printf 'vram-burn-in.sh: FTP fetch %s failed: %s\n' "$remote_path" "$err" >&2
        return 1
    fi
}

mkdir -p "$CAPTURES"

# 1. Upload the config (creating /data/ps5-hw-probe if needed).
if ! ftp_put "$tmp_conf" "$CONFIG_REMOTE" "$CONFIG_DIR"; then
    exit 3
fi

# 2. Truncate the previous log so the poll below only sees this run's records.
: > "$tmp_empty"
if ! ftp_put "$tmp_empty" "$LOG_REMOTE" ""; then
    exit 3
fi

# 3. Launch the payload. run.sh writes a transcript header naming the builder,
#    SDK and firmware; keep it in a private directory until the header is
#    checked, then copy the log next to the captured payload log.
[ -f "$ELF" ] || { printf 'vram-burn-in.sh: no such payload: %s (build it first)\n' "$ELF" >&2; exit 66; }
printf 'vram-burn-in.sh: launching %s on %s\n' "$ELF" "$HOST"
run_args=(--host "$HOST" --timeout 30 --out "$run_transcripts")
if [ -n "$FIRMWARE" ]; then
    run_args+=(--firmware "$FIRMWARE")
fi
set +e
bash "$HERE/run.sh" "$ELF" "${run_args[@]}" >/dev/null 2>&1
set -e

# 4. Poll the log. The overall deadline is the payload's own duration plus a
#    120 s margin, so a console that goes silent cannot hang the poll forever.
start_epoch=$(date +%s)
if [ "$RUN_SECONDS" -gt 0 ]; then
    expected_s=$RUN_SECONDS
else
    expected_s=300
fi
end_epoch=$(( start_epoch + expected_s + 120 ))

verdict=""
result_rc=3

while :; do
    if ! ftp_get "$LOG_REMOTE" "$tmp_log"; then
        # The fetch failed. If the console stopped answering entirely, stop for
        # good; otherwise wait a poll interval and try again (still bounded).
        set +e
        bash "$HERE/ps5-status.sh" --host "$HOST" >/dev/null 2>&1
        s_rc=$?
        set -e
        if [ "$s_rc" -eq 3 ]; then
            verdict="UNKNOWN (console stopped answering)"
            break
        fi
    elif grep -q '^RESULT:' "$tmp_log"; then
        verdict="$(grep -m1 '^RESULT:' "$tmp_log")"
        result_rc=0
        break
    else
        tick_line="$(awk '/^tick / { last=$0 } END { print last }' "$tmp_log")"
        dispatch_line="$(awk '/^dispatch=/ { last=$0 } END { print last }' "$tmp_log")"
        if [ -n "$tick_line" ]; then printf '  %s\n' "$tick_line"; fi
        if [ -n "$dispatch_line" ]; then printf '  %s\n' "$dispatch_line"; fi
    fi

    if [ "$(date +%s)" -ge "$end_epoch" ]; then
        verdict="UNKNOWN (no RESULT within ${expected_s}s + margin)"
        break
    fi
    sleep "$POLL"
done

if [ "$result_rc" -ne 0 ]; then
    printf 'vram-burn-in.sh: %s\n' "$verdict" >&2
    exit 3
fi

ts="$(date +%Y%m%d-%H%M%S)"
base="$(basename "$PROFILE")"
base="${base%.conf}"
dest="$CAPTURES/${ts}-${base}.log"
cp "$tmp_log" "$dest"

transcript="$(find "$run_transcripts" -type f -name '*-vram-pattern.log' -print -quit 2>/dev/null || true)"
if [ -n "$transcript" ] && [ -f "$transcript" ]; then
    dest_transcript="$CAPTURES/${ts}-${base}.transcript.log"
    cp "$transcript" "$dest_transcript"
else
    dest_transcript=
fi

# 5. Check the evidence. The payload log must end in one valid RESULT line; the
#    run.sh header must name builder, SDK, SDK version and firmware rather than
#    "unknown". An unnamed transcript is not reproducible evidence.
evidence_ok=1

result_count="$(grep -c '^RESULT:' "$tmp_log" || true)"
last_line="$(awk 'NF { last=$0 } END { print last }' "$tmp_log")"
case "$last_line" in
    "RESULT: PASS"|"RESULT: FAIL "*|"RESULT: SKIP "*) : ;;
    *)
        printf 'vram-burn-in.sh: last log line is not a valid RESULT: %s\n' \
            "$last_line" >&2
        evidence_ok=0
        ;;
esac
if [ "$result_count" -ne 1 ]; then
    printf 'vram-burn-in.sh: log has %s RESULT lines, want exactly 1\n' \
        "$result_count" >&2
    evidence_ok=0
fi

if [ -z "$dest_transcript" ]; then
    printf 'vram-burn-in.sh: no run.sh transcript found; header cannot be checked\n' >&2
    evidence_ok=0
else
    for key in builder sdk sdk_version firmware; do
        value="$(sed -nE "s/^${key}=(.*)$/\1/p" "$dest_transcript" | head -n1)"
        if [ -z "$value" ] || [ "$value" = unknown ]; then
            printf 'vram-burn-in.sh: transcript header %s is missing or unknown\n' \
                "$key" >&2
            evidence_ok=0
        fi
    done
fi

soak_line="$(awk '/^soak=/{ print; exit }' "$tmp_log")"
verified="$(printf '%s\n' "$soak_line" \
    | sed -nE 's/.* verified_bytes=([0-9]+).*/\1/p')"
printf 'vram-burn-in.sh: %s\n' "$verdict"
printf 'vram-burn-in.sh: verified_bytes=%s\n' "${verified:-0}"
printf 'vram-burn-in.sh: log -> %s\n' "$dest"
if [ -n "$dest_transcript" ]; then
    printf 'vram-burn-in.sh: transcript -> %s\n' "$dest_transcript"
fi

if [ "$evidence_ok" -eq 1 ]; then
    exit 0
fi
exit 3
