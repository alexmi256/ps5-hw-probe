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
#                              [--firmware V] [--sdk-version V]
#                              [--header-only] [--probe|--no-probe]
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
FIRMWARE_ARG=
SDK_VERSION_ARG=
HEADER_ONLY=0
PROBE_MODE=auto
ELF=

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# shellcheck source=provenance.sh
. "$HERE/provenance.sh"

usage() {
    printf 'usage: %s <payload.elf> [--host H] [--port P] [--out DIR] [--timeout S]\n' \
        "$(basename "$0")"
    printf '                              [--firmware V] [--sdk-version V]\n'
    printf '                              [--header-only] [--probe|--no-probe]\n'
    printf '  --host H       console address (default %s)\n' "$HOST"
    printf '  --port P       loader port (default %s)\n' "$PORT"
    printf '  --out DIR      transcript directory (default %s)\n' "$OUT"
    printf '  --timeout S    read deadline in seconds (default %s)\n' "$DEADLINE"
    printf '  --firmware V   console firmware (default: derive from the console)\n'
    printf '  --sdk-version V  SDK release (default: derive from PS5_PAYLOAD_SDK)\n'
    printf '  --header-only  write the header and exit without contacting the console\n'
    printf '  --probe        probe the console channels even with --header-only\n'
    printf '  --no-probe     skip the console firmware probe\n'
    printf '\nExit: 0 = transcript has a RESULT line, 2 = loader not open,\n'
    printf '      3 = no RESULT (console stopped responding).\n'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST=${2:?run.sh: --host needs a value}; shift 2 ;;
        --port) PORT=${2:?run.sh: --port needs a value}; shift 2 ;;
        --out) OUT=${2:?run.sh: --out needs a value}; shift 2 ;;
        --timeout) DEADLINE=${2:?run.sh: --timeout needs a value}; shift 2 ;;
        --firmware) FIRMWARE_ARG=${2:?run.sh: --firmware needs a value}; shift 2 ;;
        --sdk-version) SDK_VERSION_ARG=${2:?run.sh: --sdk-version needs a value}; shift 2 ;;
        --header-only) HEADER_ONLY=1; shift ;;
        --probe) PROBE_MODE=1; shift ;;
        --no-probe) PROBE_MODE=0; shift ;;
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

# An explicit operator value wins over derivation; provenance_sdk_version and
# provenance_firmware record that as source=flag. Keep the variables in the
# environment-shaped form the library reads.
if [ -n "$FIRMWARE_ARG" ]; then
    PS5_FIRMWARE=$FIRMWARE_ARG
fi
if [ -n "$SDK_VERSION_ARG" ]; then
    PS5_SDK_VERSION=$SDK_VERSION_ARG
fi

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

BUILDER=$(detect_builder)
SDK_PATH=$(detect_sdk_path)

# Derive the SDK version and the console firmware before touching the loader.
# The firmware probe has a deadline per channel and degrades to "unknown"; it
# never turns a missing service into a guessed version (#48).
provenance_sdk_version "$SDK_PATH"
SDK_VERSION=$PROVENANCE_SDK_VERSION
SDK_VERSION_SOURCE=$PROVENANCE_SDK_VERSION_SOURCE

# Derive the console firmware. The probe has a deadline per channel and
# degrades to "unknown"; it never turns a missing service into a guessed
# version (#48). --header-only stays console-free unless --probe is explicit.
if [ "$PROBE_MODE" = auto ]; then
    if [ "$HEADER_ONLY" -eq 1 ]; then
        PROBE_MODE=0
    else
        PROBE_MODE=1
    fi
fi

resolve_firmware() {
    if [ "$PROBE_MODE" -eq 1 ]; then
        provenance_firmware "$HOST" 9100 3232 2121
        FIRMWARE=$PROVENANCE_FIRMWARE
        FIRMWARE_SOURCE=$PROVENANCE_FIRMWARE_SOURCE
        FIRMWARE_PROBE=$PROVENANCE_FIRMWARE_PROBE
    elif [ -n "${PS5_FIRMWARE:-}" ]; then
        FIRMWARE=$PS5_FIRMWARE
        FIRMWARE_SOURCE=flag
        FIRMWARE_PROBE=flag
    else
        FIRMWARE=unknown
        FIRMWARE_SOURCE=none
        FIRMWARE_PROBE=skipped
    fi
}

# Say exactly what was tried and how to override it, rather than writing a
# guess. The header also carries firmware_probe=, but the operator sees stderr.
report_missing_firmware() {
    if [ "$FIRMWARE" = unknown ] && [ "$PROBE_MODE" -eq 1 ]; then
        printf 'run.sh: firmware not derived (tried: %s)\n' "$FIRMWARE_PROBE" >&2
        printf 'run.sh: pass --firmware V or set PS5_FIRMWARE=V; the version is in\n' >&2
        printf 'run.sh: Settings > System > System Software on the console\n' >&2
    fi
}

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
        printf 'sdk_version_source=%s\n' "$SDK_VERSION_SOURCE"
        printf 'firmware=%s\n' "$FIRMWARE"
        printf 'firmware_source=%s\n' "$FIRMWARE_SOURCE"
        printf 'firmware_probe=%s\n' "$FIRMWARE_PROBE"
        printf 'status=%s\n' "$reachability"
        printf 'timestamp=%s\n' "$(date +%Y-%m-%dT%H:%M:%S%z)"
        printf '\n'
    } > "$log"
}

# --header-only exists so the host test can pin the header without a console.
if [ "$HEADER_ONLY" -eq 1 ]; then
    reachability=header-only
    resolve_firmware
    report_missing_firmware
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

# The loader is up, so the console is worth asking for its firmware. If no
# channel answers, say exactly what was tried and how to override it rather
# than writing a guess.
resolve_firmware
report_missing_firmware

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
