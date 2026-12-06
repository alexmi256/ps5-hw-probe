#!/usr/bin/env bash
#
# burn-in.sh — run a long ram-soak profile on the console and capture the log.
#
# Uploads the profile to /data/ps5-hw-probe/ram-soak.conf (creating the
# directory with FTP MKD, ignoring "already exists"), truncates the previous
# /data/probe-ram-soak.log, then sends payloads/ram-soak/ram-soak.elf through
# tools/run.sh. The verdict arrives via the log file, not the loader socket, so
# this script polls /data/probe-ram-soak.log every --poll seconds and prints the
# newest tick line and a one-line summary until a RESULT line appears, the
# console stops answering (ps5-status exit 3), or the overall deadline passes.
#
# It never retries after a silence and every wait has a deadline: the console
# under test freezes hard, and a harness that assumes otherwise hangs the
# operator's terminal at the worst moment.
#
# Usage: burn-in.sh <profile.conf> [--host H] [--size-mib N] [--seconds N]
#                                    [--poll S]
#
# Exit codes:
#   0  a RESULT line was captured (PASS, FAIL or SKIP)
#   3  no RESULT (console stopped answering, or the run outlasted its deadline)
#   64 usage error, 66 a required file is missing

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"

HOST=192.168.8.170
FTP_PORT=2121
POLL=60
SIZE_OVERRIDE=
SECONDS_OVERRIDE=

PROFILE=
ELF="$ROOT/payloads/ram-soak/ram-soak.elf"
CAPTURES="$ROOT/captures"

CONFIG_DIR="/data/ps5-hw-probe"
CONFIG_REMOTE="$CONFIG_DIR/ram-soak.conf"
LOG_REMOTE="/data/probe-ram-soak.log"

# Defaults for keys a profile omits; these match the payload's own config
# defaults (payloads/ram-soak/src/config.h).
DEF_SIZE_MIB=256
DEF_SECONDS=60
DEF_MODE=mixed
DEF_TICK_S=1
DEF_SEED=24242

usage() {
    printf 'usage: %s <profile.conf> [--host H] [--size-mib N] [--seconds N] [--poll S]\n' \
        "$(basename "$0")"
    printf '  --host H       console address (default %s)\n' "$HOST"
    printf '  --size-mib N   override the profile size_mib for this run\n'
    printf '  --seconds N    override the profile seconds for this run\n'
    printf '  --poll S       poll the remote log every S seconds (default %s)\n' "$POLL"
    printf '\nExit: 0 = RESULT captured, 3 = no RESULT (console stopped answering\n'
    printf 'or the run outlasted its deadline).\n'
}

is_uint() {
    case "$1" in
        ''|*[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST=${2:?burn-in.sh: --host needs a value}; shift 2 ;;
        --size-mib) SIZE_OVERRIDE=${2:?burn-in.sh: --size-mib needs a value}; shift 2 ;;
        --seconds) SECONDS_OVERRIDE=${2:?burn-in.sh: --seconds needs a value}; shift 2 ;;
        --poll) POLL=${2:?burn-in.sh: --poll needs a value}; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        -*) usage >&2; exit 64 ;;
        *)
            if [ -n "$PROFILE" ]; then
                printf 'burn-in.sh: unexpected argument: %s\n' "$1" >&2
                exit 64
            fi
            PROFILE=$1
            shift
            ;;
    esac
done

[ -n "$PROFILE" ] || { usage >&2; exit 64; }
[ -f "$PROFILE" ] || { printf 'burn-in.sh: no such profile: %s\n' "$PROFILE" >&2; exit 66; }
[ -r "$PROFILE" ] || { printf 'burn-in.sh: not readable: %s\n' "$PROFILE" >&2; exit 66; }

for flag in --size-mib --seconds --poll; do
    case "$flag" in
        --size-mib) val=$SIZE_OVERRIDE ;;
        --seconds) val=$SECONDS_OVERRIDE ;;
        --poll) val=$POLL ;;
    esac
    if [ -n "$val" ] && ! is_uint "$val"; then
        printf 'burn-in.sh: %s expects a non-negative integer\n' "$flag" >&2
        exit 64
    fi
done
if ! is_uint "$POLL" || [ "$POLL" -eq 0 ]; then
    printf 'burn-in.sh: --poll expects a positive integer\n' >&2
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
MODE=$(cfg_get mode "$PROFILE" "$DEF_MODE")
TICK_S=$(cfg_get tick_s "$PROFILE" "$DEF_TICK_S")
SEED=$(cfg_get seed "$PROFILE" "$DEF_SEED")

if ! is_uint "$SIZE_MIB" || [ "$SIZE_MIB" -eq 0 ]; then
    printf 'burn-in.sh: size_mib must be a positive integer (got "%s")\n' "$SIZE_MIB" >&2
    exit 64
fi
if ! is_uint "$RUN_SECONDS" || [ "$RUN_SECONDS" -eq 0 ]; then
    printf 'burn-in.sh: seconds must be a positive integer (got "%s")\n' "$RUN_SECONDS" >&2
    exit 64
fi

tmp_conf="$(mktemp)"
tmp_empty="$(mktemp)"
tmp_log="$(mktemp)"
trap 'rm -f "$tmp_conf" "$tmp_empty" "$tmp_log"' EXIT

# Probe before use. A refused loader port is a normal state, not an exception:
# refuse to start rather than half-configure a console we cannot reach.
set +e
status_out="$(bash "$HERE/ps5-status.sh" --host "$HOST")"
status_rc=$?
set -e
if [ "$status_rc" -ne 0 ]; then
    printf 'burn-in.sh: console %s is not ready (ps5-status exit %s)\n' \
        "$HOST" "$status_rc" >&2
    printf '%s\n' "$status_out" >&2
    exit "$status_rc"
fi

printf 'burn-in.sh: console %s ready\n' "$HOST"
printf 'burn-in.sh: profile=%s size_mib=%s seconds=%s mode=%s tick_s=%s poll=%ss\n' \
    "$(basename "$PROFILE")" "$SIZE_MIB" "$RUN_SECONDS" "$MODE" "$TICK_S" "$POLL"

command -v curl >/dev/null 2>&1 \
    || { printf 'burn-in.sh: curl is required for FTP transfer\n' >&2; exit 66; }

# The effective config: the profile's keys with any --size-mib/--seconds
# override applied, written as clean key=value lines.
printf 'size_mib=%s\nseconds=%s\nmode=%s\ntick_s=%s\nseed=%s\n' \
    "$SIZE_MIB" "$RUN_SECONDS" "$MODE" "$TICK_S" "$SEED" > "$tmp_conf"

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
        printf 'burn-in.sh: FTP upload %s failed: %s\n' "$remote_path" "$err" >&2
        return 1
    fi
}

ftp_get() {
    local remote_path=$1 out_path=$2 rc=0 err
    err="$("${CURL[@]}" "$(ftp_url)${remote_path}" -o "$out_path" 2>&1)" || rc=$?
    if [ "$rc" -ne 0 ]; then
        printf 'burn-in.sh: FTP fetch %s failed: %s\n' "$remote_path" "$err" >&2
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

# 3. Launch the payload. The verdict reaches us via the log file, not the
#    loader socket, so run.sh's exit code is not the verdict; it is bounded by
#    run.sh's own --timeout and can never hang us here.
[ -f "$ELF" ] || { printf 'burn-in.sh: no such payload: %s (build it first)\n' "$ELF" >&2; exit 66; }
printf 'burn-in.sh: launching %s on %s\n' "$ELF" "$HOST"
set +e
bash "$HERE/run.sh" "$ELF" --host "$HOST" --timeout 30 --out "$ROOT/transcripts" \
    >/dev/null 2>&1
set -e

# 4. Poll the log. The overall deadline is the payload's own duration plus a
#    120 s margin, so a console that goes silent cannot hang the poll forever.
start_epoch=$(date +%s)
end_epoch=$(( start_epoch + RUN_SECONDS + 120 ))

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
        pass_line="$(awk '/^pass=/ { last=$0 } END { print last }' "$tmp_log")"
        if [ -n "$tick_line" ]; then printf '  %s\n' "$tick_line"; fi
        if [ -n "$pass_line" ]; then printf '  %s\n' "$pass_line"; fi
    fi

    if [ "$(date +%s)" -ge "$end_epoch" ]; then
        verdict="UNKNOWN (no RESULT within ${RUN_SECONDS}s + margin)"
        break
    fi
    sleep "$POLL"
done

if [ "$result_rc" -eq 0 ]; then
    ts="$(date +%Y%m%d-%H%M%S)"
    base="$(basename "$PROFILE")"
    base="${base%.conf}"
    dest="$CAPTURES/${ts}-${base}.log"
    cp "$tmp_log" "$dest"

    soak_line="$(awk '/^soak=/{ print; exit }' "$tmp_log")"
    verified="$(printf '%s\n' "$soak_line" \
        | sed -nE 's/.* verified=([0-9]+).*/\1/p')"
    printf 'burn-in.sh: %s\n' "$verdict"
    printf 'burn-in.sh: bytes_verified=%s\n' "${verified:-0}"
    printf 'burn-in.sh: log -> %s\n' "$dest"
    exit 0
fi

printf 'burn-in.sh: %s\n' "$verdict" >&2
exit 3
