#!/usr/bin/env bash
#
# ps5-status.sh — probe the console's TCP ports without ever blocking past a
# deadline.
#
# The console under test freezes hard, sometimes without writing a log. A
# refused connection and a timeout mean different things — a refused connection
# proves the host is up and only that service is down, while a timeout proves
# nothing except that the host did not answer — so this script reports them
# separately and picks an exit code the runner can act on.
#
# Usage: ps5-status.sh [--host H] [--wait SECONDS]
#
# Exit codes:
#   0  loader port 9021 is open
#   2  the host answers, but 9021 is closed
#   3  nothing answers at all (timeout or no route)
#
# Every probe carries its own deadline (timeout(1)); nothing here can block
# indefinitely, and a silent port is never retried on its own.

set -euo pipefail

HOST=192.168.8.170
WAIT=
DEADLINE=2   # seconds, per port
POLL=2       # seconds between --wait polls

usage() {
    printf 'usage: %s [--host H] [--wait SECONDS]\n' "$(basename "$0")"
    printf '  --host H          console address (default %s)\n' "$HOST"
    printf '  --wait SECONDS    poll every %ss until ready or the deadline\n' "$POLL"
    printf '\nProbes 9021 (loader), 2121 (ftp), 3232 (klog), 9100 (metrics).\n'
    printf 'Exit: 0 = ready, 2 = loader-closed, 3 = unreachable.\n'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --host) HOST=${2:?ps5-status: --host needs a value}; shift 2 ;;
        --wait) WAIT=${2:?ps5-status: --wait needs a value}; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 64 ;;
    esac
done

if [ -n "$WAIT" ]; then
    case "$WAIT" in
        *[!0-9]*) printf 'ps5-status: --wait expects seconds (a non-negative integer)\n' >&2; exit 64 ;;
    esac
fi

# Probe one host:port. Prints exactly one of: open, refused, timeout.
# The deadline is enforced by timeout(1) so a hung console cannot stall us.
probe() {
    local host=$1 port=$2 err
    if err="$(timeout "$DEADLINE" bash -c 'exec 3<>/dev/tcp/$1/$2' _ "$host" "$port" 2>&1)"; then
        printf 'open'
        return
    fi
    case "$err" in
        *refused*|*Refused*) printf 'refused' ;;
        *) printf 'timeout' ;;
    esac
}

# Human-facing state word for a single port. "closed" is what the runner keys
# on; the parenthetical records whether the host refused (up, service down) or
# timed out (down / hung).
render() {
    case "$1" in
        open)    printf 'open' ;;
        refused) printf 'closed (refused)' ;;
        *)       printf 'closed (timeout)' ;;
    esac
}

# Scan all four ports and set STATE_*, STATUS and CODE (globals).
scan() {
    STATE_LOADER="$(probe "$HOST" 9021)"
    STATE_FTP="$(probe "$HOST" 2121)"
    STATE_KLOG="$(probe "$HOST" 3232)"
    STATE_METRICS="$(probe "$HOST" 9100)"

    local state any_answer=0
    for state in "$STATE_LOADER" "$STATE_FTP" "$STATE_KLOG" "$STATE_METRICS"; do
        case "$state" in open|refused) any_answer=1 ;; esac
    done

    if [ "$STATE_LOADER" = open ]; then
        STATUS=ready; CODE=0
    elif [ "$any_answer" -eq 1 ]; then
        STATUS=loader-closed; CODE=2
    else
        STATUS=unreachable; CODE=3
    fi
}

print_report() {
    printf '%-8s %s %s\n' loader  9021 "$(render "$STATE_LOADER")"
    printf '%-8s %s %s\n' ftp     2121 "$(render "$STATE_FTP")"
    printf '%-8s %s %s\n' klog    3232 "$(render "$STATE_KLOG")"
    printf '%-8s %s %s\n' metrics 9100 "$(render "$STATE_METRICS")"
    printf 'status: %s\n' "$STATUS"
}

if [ -n "$WAIT" ]; then
    end=$(( $(date +%s) + WAIT ))
    while :; do
        scan
        if [ "$CODE" -eq 0 ]; then
            print_report
            exit 0
        fi
        now=$(date +%s)
        if [ "$now" -ge "$end" ]; then
            print_report
            exit "$CODE"
        fi
        printf 'ps5-status: %s:9021 not ready (%ss left)\n' "$HOST" "$(( end - now ))" >&2
        sleep "$POLL"
    done
fi

scan
print_report
exit "$CODE"
