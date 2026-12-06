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
#
# Exit codes:
#   0  the transcript has a RESULT line
#   2  the loader port is not open (refused before sending)
#   3  no RESULT line (console stopped responding)

set -euo pipefail

HOST=192.168.8.170
PORT=9021
OUT=transcripts
DEADLINE=30
ELF=

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

usage() {
    printf 'usage: %s <payload.elf> [--host H] [--port P] [--out DIR] [--timeout S]\n' \
        "$(basename "$0")"
    printf '  --host H       console address (default %s)\n' "$HOST"
    printf '  --port P       loader port (default %s)\n' "$PORT"
    printf '  --out DIR      transcript directory (default %s)\n' "$OUT"
    printf '  --timeout S    read deadline in seconds (default %s)\n' "$DEADLINE"
    printf '\nExit: 0 = transcript has a RESULT line, 2 = loader not open,\n'
    printf '      3 = no RESULT (console stopped responding).\n'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST=${2:?run.sh: --host needs a value}; shift 2 ;;
        --port) PORT=${2:?run.sh: --port needs a value}; shift 2 ;;
        --out) OUT=${2:?run.sh: --out needs a value}; shift 2 ;;
        --timeout) DEADLINE=${2:?run.sh: --timeout needs a value}; shift 2 ;;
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

SIZE=$(stat -c %s "$ELF")
SHA256=$(sha256sum "$ELF")
SHA256=${SHA256%% *}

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

name=$(basename "$ELF")
name=${name%.elf}
ts=$(date +%Y%m%d-%H%M%S)
mkdir -p "$OUT"
log="$OUT/${ts}-${name}.log"

{
    printf 'host=%s\n' "$HOST"
    printf 'port=%s\n' "$PORT"
    printf 'elf=%s\n' "$ELF"
    printf 'size=%s\n' "$SIZE"
    printf 'sha256=%s\n' "$SHA256"
    printf 'status=%s\n' "$reachability"
    printf 'timestamp=%s\n' "$(date +%Y-%m-%dT%H:%M:%S%z)"
    printf '\n'
} > "$log"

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
