#!/usr/bin/env bash
#
# run.sh — send a payload ELF to the console loader and record the transcript.
#
# Probes the console with ps5-status.sh first and refuses to send if the loader
# port is not open. The ELF is streamed over TCP and the loader's reply is read
# until EOF or the deadline; the transcript is classified purely by whether it
# contains a line starting with "RESULT:". A silent console is recorded as
# UNKNOWN, never retried.
#
# Usage: run.sh <payload.elf> [--host H] [--port P] [--out DIR] [--timeout S]
#                              [--firmware V] [--header-only]
#
# Exit codes:
#   0  the transcript has a RESULT line (or --header-only wrote its header)
#   2  the loader port is not open (refused before sending)
#   3  no RESULT line (console stopped responding)

set -euo pipefail

HOST=192.168.8.170
PORT=9021
OUT=transcripts
DEADLINE=30
FIRMWARE=${PS5_FIRMWARE:-unknown}
HEADER_ONLY=0
ELF=

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

usage() {
    printf 'usage: %s <payload.elf> [--host H] [--port P] [--out DIR] [--timeout S]\n' \
        "$(basename "$0")"
    printf '                              [--firmware V] [--header-only]\n'
    printf '  --host H       console address (default %s)\n' "$HOST"
    printf '  --port P       loader port (default %s)\n' "$PORT"
    printf '  --out DIR      transcript directory (default %s)\n' "$OUT"
    printf '  --timeout S    read deadline in seconds (default %s)\n' "$DEADLINE"
    printf '  --firmware V   console firmware for the header (default %s)\n' \
        "${PS5_FIRMWARE:-unknown}"
    printf '  --header-only  write the header and exit without contacting the console\n'
    printf '\nExit: 0 = transcript has a RESULT line, 2 = loader not open,\n'
    printf '      3 = no RESULT (console stopped responding).\n'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST=${2:?run.sh: --host needs a value}; shift 2 ;;
        --port) PORT=${2:?run.sh: --port needs a value}; shift 2 ;;
        --out) OUT=${2:?run.sh: --out needs a value}; shift 2 ;;
        --timeout) DEADLINE=${2:?run.sh: --timeout needs a value}; shift 2 ;;
        --firmware) FIRMWARE=${2:?run.sh: --firmware needs a value}; shift 2 ;;
        --header-only) HEADER_ONLY=1; shift ;;
        -h|--help) usage; exit 0 ;;
        -*) usage >&2; exit 64 ;;
        *)
            if [ -n "$ELF" ]; then
                printf 'run.sh: unexpected argument: %s\n' "$1" >&2
                exit 64
            fi
            ELF=$1
            shift
            ;;
    esac
done

[ -n "$ELF" ] || { usage >&2; exit 64; }
[ -f "$ELF" ] || { printf 'run.sh: no such file: %s\n' "$ELF" >&2; exit 66; }
[ -r "$ELF" ] || { printf 'run.sh: not readable: %s\n' "$ELF" >&2; exit 66; }

case "$PORT" in
    *[!0-9]*|'') printf 'run.sh: --port expects a port number\n' >&2; exit 64 ;;
esac
case "$DEADLINE" in
    *[!0-9]*|'') printf 'run.sh: --timeout expects seconds (a non-negative integer)\n' >&2; exit 64 ;;
esac

[ -n "$FIRMWARE" ] || FIRMWARE=unknown

# Name the builder, SDK and firmware in the header. Each helper falls back to
# "unknown" rather than guessing: a transcript that claims the wrong builder is
# worse than one that admits it does not know (docs/03-conventions.md).
detect_builder() {
    local image id line

    if [ -n "${PS5_BUILDER:-}" ]; then
        printf '%s' "$PS5_BUILDER"
        return
    fi
    if [ -r /etc/ps5-hw-probe-buildenv.txt ]; then
        awk 'BEGIN { first = 1 }
             { if (!first) printf "; "; printf "%s", $0; first = 0 }
             END { print "" }' /etc/ps5-hw-probe-buildenv.txt
        return
    fi
    image=${PS5_BUILD_IMAGE:-ps5-hw-probe-build}
    if command -v docker >/dev/null 2>&1; then
        id=$(timeout 5 docker image inspect --format '{{.Id}}' "$image" \
            2>/dev/null) || id=
        if [ -n "$id" ]; then
            printf 'image=%s id=%s' "$image" "$id"
            return
        fi
    fi
    if command -v clang >/dev/null 2>&1; then
        line=$(clang --version 2>/dev/null | head -n1) || line=
        if [ -n "$line" ]; then
            printf '%s' "$line"
            return
        fi
    fi
    printf 'unknown'
}

detect_sdk_path() {
    if [ -n "${PS5_PAYLOAD_SDK:-}" ]; then
        printf '%s' "$PS5_PAYLOAD_SDK"
    elif [ -d /opt/ps5-payload-sdk ]; then
        printf '/opt/ps5-payload-sdk'
    elif [ -n "${HOME:-}" ] && [ -d "$HOME/ps5build/ps5-payload-sdk" ]; then
        printf '%s' "$HOME/ps5build/ps5-payload-sdk"
    else
        printf 'unknown'
    fi
}

detect_sdk_version() {
    local path=$1 f

    if [ -n "${PS5_SDK_VERSION:-}" ]; then
        printf '%s' "$PS5_SDK_VERSION"
        return
    fi
    if [ "$path" != unknown ]; then
        for f in "$path/.ps5-sdk-version" "$path/VERSION" "$path/version"; do
            if [ -r "$f" ]; then
                head -n1 "$f"
                return
            fi
        done
    fi
    printf 'unknown'
}

BUILDER=$(detect_builder)
SDK_PATH=$(detect_sdk_path)
SDK_VERSION=$(detect_sdk_version "$SDK_PATH")

SIZE=$(stat -c %s "$ELF")
SHA256=$(sha256sum "$ELF")
SHA256=${SHA256%% *}

name=$(basename "$ELF")
name=${name%.elf}
ts=$(date +%Y%m%d-%H%M%S)
log="$OUT/${ts}-${name}.log"

write_header() {
    {
        printf 'host=%s\n' "$HOST"
        printf 'port=%s\n' "$PORT"
        printf 'elf=%s\n' "$ELF"
        printf 'size=%s\n' "$SIZE"
        printf 'sha256=%s\n' "$SHA256"
        printf 'builder=%s\n' "$BUILDER"
        printf 'sdk=%s\n' "$SDK_PATH"
        printf 'sdk_version=%s\n' "$SDK_VERSION"
        printf 'firmware=%s\n' "$FIRMWARE"
        printf 'status=%s\n' "$reachability"
        printf 'timestamp=%s\n' "$(date +%Y-%m-%dT%H:%M:%S%z)"
        printf '\n'
    } > "$log"
}

# --header-only exists so the host test can pin the header without a console.
if [ "$HEADER_ONLY" -eq 1 ]; then
    reachability=header-only
    mkdir -p "$OUT"
    write_header
    cat "$log"
    exit 0
fi

# Probe before use. Refuse if the loader port is not open.
set +e
status_out="$(bash "$HERE/ps5-status.sh" --host "$HOST")"
status_rc=$?
set -e

reachability=unknown
while IFS= read -r line; do
    case "$line" in
        status:*) reachability=${line#status: } ;;
    esac
done <<< "$status_out"

if [ "$status_rc" -ne 0 ]; then
    printf 'run.sh: refusing to send %s: loader port %s on %s is not open (status: %s)\n' \
        "$ELF" "$PORT" "$HOST" "$reachability" >&2
    printf '%s\n' "$status_out" >&2
    exit 2
fi

mkdir -p "$OUT"
write_header

# Stream the ELF, then read the reply until EOF or the deadline. The loader
# reads the full ELF from its header, so it does not wait for us to half-close
# the socket before it replies.
if timeout "$DEADLINE" bash -c '
    host=$1; port=$2; elf=$3
    exec 3<>/dev/tcp/"$host"/"$port" || { echo "connect: cannot reach $host:$port" >&2; exit 69; }
    cat "$elf" >&3 || { echo "send: failed to send $elf" >&2; exit 70; }
    cat <&3
' sh "$HOST" "$PORT" "$ELF" >> "$log" 2>&1; then
    transfer_rc=0
else
    transfer_rc=$?
fi

has_result=0
while IFS= read -r line; do
    case "$line" in
        RESULT:*) has_result=1; break ;;
    esac
done < "$log"

if [ "$has_result" -eq 1 ]; then
    printf 'run.sh: %s -> %s (verdict recorded)\n' "$ELF" "$log" >&2
    cat "$log"
    exit 0
fi

printf 'result: UNKNOWN (console stopped responding)\n' >> "$log"
if [ "$transfer_rc" -ne 0 ]; then
    printf 'run.sh: transfer ended with status %s, no RESULT -> %s\n' "$transfer_rc" "$log" >&2
else
    printf 'run.sh: loader closed without a RESULT line -> %s\n' "$log" >&2
fi
cat "$log"
exit 3
