#!/usr/bin/env bash
#
# vram-frame-burn-in.sh — run a long vram-frame-soak profile on the console.
#
# Uploads the profile to /data/ps5-hw-probe/vram-frame-soak.conf (creating the
# directory with FTP MKD, ignoring "already exists"), appends a run marker to
# /data/probe-vram-frame-soak.log, then sends
# payloads/vram-frame-soak/vram-frame-soak.elf through tools/run.sh. The
# payload's verdict arrives via the log file, not the loader socket, so this
# script polls the log every --poll seconds, prints the newest tick and frame
# lines, and looks for a RESULT line only inside its own run block.
#
# The marker is:
#
#   run=<epoch>-<pid> profile=<path> size_mib=<n> seconds=<n>
#
# It is written before the launch and survives truncate mode, so a second run
# can tell that the first is still in flight. If the newest run has no RESULT
# and its own seconds plus a 120 s margin has not elapsed, the script refuses
# to start; --force overrides that for the deliberate case. A refusal names the
# run and says what --force does.
#
# The console's GPU stack is one-shot per boot. Run one GPU payload, read its
# verdict, then reboot before the next one. A fence timeout leaves the busy
# marker behind; the next run refuses until the console is power-cycled.
#
# This script also checks the evidence it captured: the run block must end in
# exactly one valid RESULT line, and the tools/run.sh transcript must name its
# builder, SDK, SDK version and firmware (the header added in #31).
#
# Usage: vram-frame-burn-in.sh <profile.conf> [--host H] [--size-mib N]
#                                             [--seconds N] [--frames N]
#                                             [--flip-timeout-s S] [--poll S]
#                                             [--firmware V] [--force]
#                                             [--dry-run]
#       vram-frame-burn-in.sh --check-log FILE [--now EPOCH] [--force]
#       vram-frame-burn-in.sh --check-evidence FILE [--verdict V]
#
# Exit codes:
#   0  a valid RESULT line and a named transcript were captured, or --dry-run
#      printed the effective config, or --check-log found no run in flight
#   3  no valid RESULT/evidence (console stopped answering, run outlasted its
#      deadline, or the transcript/header was incomplete)
#   64 usage error, 66 a required file is missing
#   75 refused: another run is still in flight (override with --force)

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
PROG="$(basename "$0")"

# shellcheck source=log-guard.sh
. "$HERE/log-guard.sh"
# shellcheck source=provenance.sh
. "$HERE/provenance.sh"

HOST=192.168.8.170
FTP_PORT=2121
POLL=60
SIZE_OVERRIDE=
SECONDS_OVERRIDE=
FRAMES_OVERRIDE=
FLIP_TIMEOUT_OVERRIDE=
FIRMWARE=${PS5_FIRMWARE:-}
FORCE=0
DRY_RUN=0
CHECK_LOG=
CHECK_EVIDENCE=
EVIDENCE_VERDICT='RESULT: PASS'
EVIDENCE_VERDICT_SET=0
NOW_OVERRIDE=
MARGIN_S=120
DEFAULT_EXPECTED_S=300

PROFILE=
ELF="$ROOT/payloads/vram-frame-soak/vram-frame-soak.elf"
CAPTURES="$ROOT/captures"

CONFIG_DIR="/data/ps5-hw-probe"
CONFIG_REMOTE="$CONFIG_DIR/vram-frame-soak.conf"
LOG_REMOTE="/data/probe-vram-frame-soak.log"

# Defaults for keys a profile omits; these match the payload's own config
# defaults (payloads/vram-frame-soak/src/config.h).
DEF_SIZE_MIB=4
DEF_SECONDS=60
DEF_TICK_S=60
DEF_FRAMES=0
DEF_VERIFY_EVERY=1
DEF_FLIP_TIMEOUT_S=5
DEF_SEED=24242
DEF_LOG_MODE=append

usage() {
    printf 'usage: %s <profile.conf> [--host H] [--size-mib N] [--seconds N]\n' \
        "$PROG"
    printf '       [--frames N] [--flip-timeout-s S] [--poll S] [--firmware V]\n' \
        "$PROG"
    printf '       %s --check-log FILE [--now EPOCH] [--force]\n' "$PROG"
    printf '  --host H       console address (default %s)\n' "$HOST"
    printf '  --size-mib N   override the profile size_mib for this run\n'
    printf '  --seconds N    override the profile seconds (0 = no time limit)\n'
    printf '  --frames N     override the profile frames (0 = no frame limit)\n'
    printf '  --flip-timeout-s S  override the per-flip deadline in seconds\n'
    printf '  --poll S       poll the remote log every S seconds (default %s)\n' "$POLL"
    printf '  --firmware V   console firmware for the transcript header\n'
    printf '  --force        start even if a run marker has no RESULT yet; the two\n'
    printf '                 runs share one console and one log, so the in-flight\n'
    printf '                 verdict may be overwritten or lost\n'
    printf '  --dry-run      print the effective config and exit (no console)\n'
    printf '  --check-log F  apply the overlap check to a saved log and exit (no console)\n'
    printf '  --check-evidence F  check a saved run.sh transcript and print the\n'
    printf '                 provenance summary (no console)\n'
    printf '  --verdict V    verdict for --check-evidence (default "RESULT: PASS")\n'
    printf '  --now EPOCH    clock for --check-log (default: now)\n'
    printf '\nExit: 0 = valid RESULT + named transcript, 3 = no valid evidence,\n'
    printf '75 = another run is still in flight (use --force to override).\n'
}

is_uint() {
    case "$1" in
        ''|*[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST=${2:?$PROG: --host needs a value}; shift 2 ;;
        --size-mib) SIZE_OVERRIDE=${2:?$PROG: --size-mib needs a value}; shift 2 ;;
        --seconds) SECONDS_OVERRIDE=${2:?$PROG: --seconds needs a value}; shift 2 ;;
        --frames) FRAMES_OVERRIDE=${2:?$PROG: --frames needs a value}; shift 2 ;;
        --flip-timeout-s) FLIP_TIMEOUT_OVERRIDE=${2:?$PROG: --flip-timeout-s needs a value}; shift 2 ;;
        --poll) POLL=${2:?$PROG: --poll needs a value}; shift 2 ;;
        --firmware) FIRMWARE=${2:?$PROG: --firmware needs a value}; shift 2 ;;
        --force) FORCE=1; shift ;;
        --dry-run) DRY_RUN=1; shift ;;
        --check-log) CHECK_LOG=${2:?$PROG: --check-log needs a value}; shift 2 ;;
        --check-evidence) CHECK_EVIDENCE=${2:?$PROG: --check-evidence needs a value}; shift 2 ;;
        --verdict) EVIDENCE_VERDICT=${2:?$PROG: --verdict needs a value}; EVIDENCE_VERDICT_SET=1; shift 2 ;;
        --now) NOW_OVERRIDE=${2:?$PROG: --now needs a value}; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        -*) usage >&2; exit 64 ;;
        *)
            if [ -n "$PROFILE" ]; then
                printf '%s: unexpected argument: %s\n' "$PROG" "$1" >&2
                exit 64
            fi
            PROFILE=$1
            shift
            ;;
    esac
done

if [ -n "$NOW_OVERRIDE" ] && [ -z "$CHECK_LOG" ]; then
    printf '%s: --now is only valid with --check-log\n' "$PROG" >&2
    exit 64
fi
if [ "$EVIDENCE_VERDICT_SET" -eq 1 ] && [ -z "$CHECK_EVIDENCE" ]; then
    printf '%s: --verdict is only valid with --check-evidence\n' "$PROG" >&2
    exit 64
fi
if [ -n "$NOW_OVERRIDE" ] && ! is_uint "$NOW_OVERRIDE"; then
    printf '%s: --now expects a non-negative integer\n' "$PROG" >&2
    exit 64
fi

# --check-evidence is the console-free form of the header gate. It is what the
# host test uses to pin the summary order and the per-field messages.
if [ -n "$CHECK_EVIDENCE" ]; then
    [ -f "$CHECK_EVIDENCE" ] || { printf '%s: no such transcript: %s\n' "$PROG" "$CHECK_EVIDENCE" >&2; exit 66; }
    [ -r "$CHECK_EVIDENCE" ] || { printf '%s: not readable: %s\n' "$PROG" "$CHECK_EVIDENCE" >&2; exit 66; }
    rc=0
    provenance_report "$PROG" "$CHECK_EVIDENCE" "$EVIDENCE_VERDICT" || rc=$?
    exit "$rc"
fi

# --check-log is the console-free form of the pre-flight check. It is what the
# host test and an operator inspecting a saved log both use.
if [ -n "$CHECK_LOG" ]; then
    [ -f "$CHECK_LOG" ] || { printf '%s: no such log: %s\n' "$PROG" "$CHECK_LOG" >&2; exit 66; }
    [ -r "$CHECK_LOG" ] || { printf '%s: not readable: %s\n' "$PROG" "$CHECK_LOG" >&2; exit 66; }
    now=${NOW_OVERRIDE:-$(date +%s)}
    rc=0
    if inflight=$(log_guard_overlap "$CHECK_LOG" "$now" "$MARGIN_S" "$DEFAULT_EXPECTED_S"); then
        if [ "$FORCE" -eq 1 ]; then
            printf '%s: --force: a run is still in flight, starting anyway\n' "$PROG" >&2
            printf '%s:   %s\n' "$PROG" "$inflight" >&2
        else
            log_guard_refuse "$PROG" "$inflight" "$now" "$MARGIN_S" "$DEFAULT_EXPECTED_S"
            rc=75
        fi
    else
        printf '%s: no run is in flight in %s\n' "$PROG" "$CHECK_LOG"
    fi
    exit "$rc"
fi

[ -n "$PROFILE" ] || { usage >&2; exit 64; }
[ -f "$PROFILE" ] || { printf '%s: no such profile: %s\n' "$PROG" "$PROFILE" >&2; exit 66; }
[ -r "$PROFILE" ] || { printf '%s: not readable: %s\n' "$PROG" "$PROFILE" >&2; exit 66; }

for flag in --size-mib --seconds --frames --flip-timeout-s --poll; do
    case "$flag" in
        --size-mib) val=$SIZE_OVERRIDE ;;
        --seconds) val=$SECONDS_OVERRIDE ;;
        --frames) val=$FRAMES_OVERRIDE ;;
        --flip-timeout-s) val=$FLIP_TIMEOUT_OVERRIDE ;;
        --poll) val=$POLL ;;
    esac
    if [ -n "$val" ] && ! is_uint "$val"; then
        printf '%s: %s expects a non-negative integer\n' "$PROG" "$flag" >&2
        exit 64
    fi
done
if ! is_uint "$POLL" || [ "$POLL" -eq 0 ]; then
    printf '%s: --poll expects a positive integer\n' "$PROG" >&2
    exit 64
fi

# Read one key=value line from the profile, printing the value or a fallback.
cfg_get() {
    log_guard_cfg_get "$@"
}

SIZE_MIB=${SIZE_OVERRIDE:-$(cfg_get size_mib "$PROFILE" "$DEF_SIZE_MIB")}
RUN_SECONDS=${SECONDS_OVERRIDE:-$(cfg_get seconds "$PROFILE" "$DEF_SECONDS")}
FRAMES=${FRAMES_OVERRIDE:-$(cfg_get frames "$PROFILE" "$DEF_FRAMES")}
TICK_S=$(cfg_get tick_s "$PROFILE" "$DEF_TICK_S")
VERIFY_EVERY=$(cfg_get verify_every "$PROFILE" "$DEF_VERIFY_EVERY")
FLIP_TIMEOUT_S=${FLIP_TIMEOUT_OVERRIDE:-$(cfg_get flip_timeout_s "$PROFILE" "$DEF_FLIP_TIMEOUT_S")}
SEED=$(cfg_get seed "$PROFILE" "$DEF_SEED")
LOG_MODE=$(cfg_get log_mode "$PROFILE" "$DEF_LOG_MODE")

if ! is_uint "$SIZE_MIB" || [ "$SIZE_MIB" -eq 0 ]; then
    printf '%s: size_mib must be a positive integer (got "%s")\n' "$PROG" "$SIZE_MIB" >&2
    exit 64
fi
if ! is_uint "$RUN_SECONDS"; then
    printf '%s: seconds must be a non-negative integer (got "%s")\n' "$PROG" "$RUN_SECONDS" >&2
    exit 64
fi
if ! is_uint "$FRAMES"; then
    printf '%s: frames must be a non-negative integer (got "%s")\n' "$PROG" "$FRAMES" >&2
    exit 64
fi
if ! is_uint "$TICK_S" || [ "$TICK_S" -eq 0 ]; then
    printf '%s: tick_s must be a positive integer (got "%s")\n' "$PROG" "$TICK_S" >&2
    exit 64
fi
if ! is_uint "$VERIFY_EVERY" || [ "$VERIFY_EVERY" -eq 0 ]; then
    printf '%s: verify_every must be a positive integer (got "%s")\n' "$PROG" "$VERIFY_EVERY" >&2
    exit 64
fi
if ! is_uint "$FLIP_TIMEOUT_S" || [ "$FLIP_TIMEOUT_S" -eq 0 ]; then
    printf '%s: flip_timeout_s must be a positive integer (got "%s")\n' "$PROG" "$FLIP_TIMEOUT_S" >&2
    exit 64
fi
if ! is_uint "$SEED"; then
    printf '%s: seed must be a non-negative integer (got "%s")\n' "$PROG" "$SEED" >&2
    exit 64
fi
if ! log_guard_mode_ok "$LOG_MODE"; then
    printf '%s: log_mode must be append or truncate (got "%s")\n' "$PROG" "$LOG_MODE" >&2
    exit 64
fi

# Effective config, with overrides applied. Printed by --dry-run and uploaded
# verbatim for a real run.
effective_config() {
    printf 'size_mib=%s\nseconds=%s\ntick_s=%s\nframes=%s\nverify_every=%s\nflip_timeout_s=%s\nseed=%s\nlog_mode=%s\n' \
        "$SIZE_MIB" "$RUN_SECONDS" "$TICK_S" "$FRAMES" "$VERIFY_EVERY" \
        "$FLIP_TIMEOUT_S" "$SEED" "$LOG_MODE"
}

if [ "$DRY_RUN" -eq 1 ]; then
    effective_config
    exit 0
fi

tmp_conf="$(mktemp)"
tmp_log="$(mktemp)"
tmp_block="$(mktemp)"
run_transcripts="$(mktemp -d)"
trap 'rm -f "$tmp_conf" "$tmp_log" "$tmp_block"; rm -rf "$run_transcripts"' EXIT

# Probe before use. A refused loader port is a normal state, not an exception:
# refuse to start rather than half-configure a console we cannot reach.
set +e
status_out="$(bash "$HERE/ps5-status.sh" --host "$HOST")"
status_rc=$?
set -e
if [ "$status_rc" -ne 0 ]; then
    printf '%s: console %s is not ready (ps5-status exit %s)\n' \
        "$PROG" "$HOST" "$status_rc" >&2
    printf '%s\n' "$status_out" >&2
    exit "$status_rc"
fi

printf '%s: console %s ready\n' "$PROG" "$HOST"
printf '%s: profile=%s size_mib=%s seconds=%s frames=%s tick_s=%s verify_every=%s flip_timeout_s=%s log_mode=%s poll=%ss\n' \
    "$PROG" "$(basename "$PROFILE")" "$SIZE_MIB" "$RUN_SECONDS" "$FRAMES" \
    "$TICK_S" "$VERIFY_EVERY" "$FLIP_TIMEOUT_S" "$LOG_MODE" "$POLL"

command -v curl >/dev/null 2>&1 \
    || { printf '%s: curl is required for FTP transfer\n' "$PROG" >&2; exit 66; }

effective_config > "$tmp_conf"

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
        printf '%s: FTP upload %s failed: %s\n' "$PROG" "$remote_path" "$err" >&2
        return 1
    fi
}

ftp_get() {
    local remote_path=$1 out_path=$2 rc=0 err
    err="$("${CURL[@]}" "$(ftp_url)${remote_path}" -o "$out_path" 2>&1)" || rc=$?
    if [ "$rc" -ne 0 ]; then
        printf '%s: FTP fetch %s failed: %s\n' "$PROG" "$remote_path" "$err" >&2
        return 1
    fi
}

# Fetch the remote log. A missing file is not an error: the first run has no
# log yet, so an empty local file is the correct starting point. Any other
# failure aborts before a write, because overwriting a log we could not read
# would destroy evidence.
ftp_get_log() {
    local out_path=$1 rc=0 err
    err="$("${CURL[@]}" "$(ftp_url)$LOG_REMOTE" -o "$out_path" 2>&1)" || rc=$?
    case "$rc" in
        0) return 0 ;;
        78) : > "$out_path"; return 0 ;; # no such remote file yet
        *)
            printf '%s: FTP fetch %s failed: %s\n' "$PROG" "$LOG_REMOTE" "$err" >&2
            return 1
            ;;
    esac
}

append_run_marker() {
    local file=$1
    # Never glue the marker onto a partial final line.
    if [ -s "$file" ] && [ "$(tail -c 1 "$file" | wc -l)" -eq 0 ]; then
        printf '\n' >> "$file"
    fi
    printf '%s\n' "$RUN_MARKER" >> "$file"
}

mkdir -p "$CAPTURES"

# 1. Fetch the log and check for an overlap before changing anything.
if ! ftp_get_log "$tmp_log"; then
    exit 3
fi

now=$(date +%s)
overlap_rc=0
if inflight=$(log_guard_overlap "$tmp_log" "$now" "$MARGIN_S" "$DEFAULT_EXPECTED_S"); then
    if [ "$FORCE" -eq 1 ]; then
        printf '%s: --force: a run is still in flight, starting anyway\n' "$PROG" >&2
        printf '%s:   %s\n' "$PROG" "$inflight" >&2
    else
        log_guard_refuse "$PROG" "$inflight" "$now" "$MARGIN_S" "$DEFAULT_EXPECTED_S"
        overlap_rc=75
    fi
fi
if [ "$overlap_rc" -ne 0 ]; then
    exit "$overlap_rc"
fi

# 2. Upload the config (creating /data/ps5-hw-probe if needed).
if ! ftp_put "$tmp_conf" "$CONFIG_REMOTE" "$CONFIG_DIR"; then
    exit 3
fi

# 3. Append this run's marker and upload the log. The payload may truncate the
#    file at open (log_mode=truncate); probe_open_flags() keeps this marker, so
#    the run stays identifiable either way.
RUN_ID="$(date +%s)-$$"
RUN_MARKER="$(log_guard_marker "$RUN_ID" "$PROFILE" "$SIZE_MIB" "$RUN_SECONDS")"
append_run_marker "$tmp_log"
if ! ftp_put "$tmp_log" "$LOG_REMOTE" ""; then
    exit 3
fi

# 4. Launch the payload. run.sh writes a transcript header naming the builder,
#    SDK and firmware; keep it in a private directory until the header is
#    checked, then copy the log next to the captured payload log.
[ -f "$ELF" ] || { printf '%s: no such payload: %s (build it first)\n' "$PROG" "$ELF" >&2; exit 66; }
printf '%s: launching %s on %s (run=%s)\n' "$PROG" "$ELF" "$HOST" "$RUN_ID"
run_args=(--host "$HOST" --timeout 30 --out "$run_transcripts")
if [ -n "$FIRMWARE" ]; then
    run_args+=(--firmware "$FIRMWARE")
fi
set +e
bash "$HERE/run.sh" "$ELF" "${run_args[@]}" >/dev/null 2>&1
set -e

# 5. Poll the log. The overall deadline is the payload's own duration plus a
#    120 s margin, so a console that goes silent cannot hang the poll forever.
start_epoch=$(date +%s)
if [ "$RUN_SECONDS" -gt 0 ]; then
    expected_s=$RUN_SECONDS
else
    expected_s=$DEFAULT_EXPECTED_S
fi
end_epoch=$(( start_epoch + expected_s + 120 ))

verdict=""
result_rc=3

while :; do
    if ! ftp_get_log "$tmp_log"; then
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
    elif verdict=$(log_guard_verdict "$tmp_log" "$RUN_ID"); then
        result_rc=0
        break
    else
        verdict=""
        log_guard_block "$tmp_log" "$RUN_ID" > "$tmp_block" 2>/dev/null \
            || : > "$tmp_block"
        tick_line="$(awk '/^tick / { last=$0 } END { print last }' "$tmp_block")"
        frame_line="$(awk '/^frame=/ { last=$0 } END { print last }' "$tmp_block")"
        if [ -n "$tick_line" ]; then printf '  %s\n' "$tick_line"; fi
        if [ -n "$frame_line" ]; then printf '  %s\n' "$frame_line"; fi
    fi

    if [ "$(date +%s)" -ge "$end_epoch" ]; then
        verdict="UNKNOWN (no RESULT within ${expected_s}s + margin)"
        break
    fi
    sleep "$POLL"
done

if [ "$result_rc" -ne 0 ]; then
    printf '%s: %s\n' "$PROG" "$verdict" >&2
    exit 3
fi

log_guard_block "$tmp_log" "$RUN_ID" > "$tmp_block" 2>/dev/null \
    || : > "$tmp_block"

ts="$(date +%Y%m%d-%H%M%S)"
base="$(basename "$PROFILE")"
base="${base%.conf}"
dest="$CAPTURES/${ts}-${base}.log"
cp "$tmp_log" "$dest"

transcript="$(find "$run_transcripts" -type f -name '*-vram-frame-soak.log' -print -quit 2>/dev/null || true)"
if [ -n "$transcript" ] && [ -f "$transcript" ]; then
    dest_transcript="$CAPTURES/${ts}-${base}.transcript.log"
    cp "$transcript" "$dest_transcript"
else
    dest_transcript=
fi

# 6. Check the evidence inside this run's block. It must end in one valid
#    RESULT line; the run.sh header must name builder, SDK, SDK version and
#    firmware rather than "unknown". An unnamed transcript is not reproducible
#    evidence.
evidence_ok=1

result_count="$(grep -c '^RESULT:' "$tmp_block" || true)"
last_line="$(awk 'NF { last=$0 } END { print last }' "$tmp_block")"
block_bad=0
case "$last_line" in
    "RESULT: PASS"|"RESULT: FAIL "*|"RESULT: SKIP "*) : ;;
    *) block_bad=1; evidence_ok=0 ;;
esac
count_bad=0
if [ "$result_count" -ne 1 ]; then
    count_bad=1
    evidence_ok=0
fi

# The verdict line and the provenance summary come first: a correct hardware
# verdict must not be buried under header complaints (#48). provenance_report
# then names every missing field and says how to override it.
provenance_report "$PROG" "$dest_transcript" "$verdict" || evidence_ok=0

if [ "$block_bad" -eq 1 ]; then
    printf '%s: last line of run %s is not a valid RESULT: %s\n' \
        "$PROG" "$RUN_ID" "$last_line" >&2
fi
if [ "$count_bad" -eq 1 ]; then
    printf '%s: run %s has %s RESULT lines, want exactly 1\n' \
        "$PROG" "$RUN_ID" "$result_count" >&2
fi

soak_line="$(awk '/^frame_soak=/{ print; exit }' "$tmp_block")"
verified="$(printf '%s\n' "$soak_line" \
    | sed -nE 's/.* verified_bytes=([0-9]+).*/\1/p')"
printf '%s: verified_bytes=%s\n' "$PROG" "${verified:-0}"
printf '%s: log -> %s\n' "$PROG" "$dest"
if [ -n "$dest_transcript" ]; then
    printf '%s: transcript -> %s\n' "$PROG" "$dest_transcript"
fi

if [ "$evidence_ok" -eq 1 ]; then
    exit 0
fi
exit 3
