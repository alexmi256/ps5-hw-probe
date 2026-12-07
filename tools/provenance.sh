#!/usr/bin/env bash
#
# provenance.sh — derive the two transcript fields the tools cannot remember:
# the SDK version the payload was built against, and the firmware of the console
# it ran on.
#
# The rules are in docs/03-conventions.md. The short version:
#
#   * an explicit operator value always wins (source=flag);
#   * otherwise derive it from an artefact that already exists;
#   * never guess — "unknown" stays "unknown", and the channels that were tried
#     are recorded so the next person does not repeat the search.
#
# SDK version precedence (tools/run.sh calls provenance_sdk_version):
#
#   1. PS5_SDK_VERSION / --sdk-version          -> source=flag
#   2. $PS5_PAYLOAD_SDK/VERSION, version.txt    -> source=file
#   3. git -C $PS5_PAYLOAD_SDK describe ...      -> source=git
#   4. $PS5_PAYLOAD_SDK/bin/clang --version      -> source=toolchain
#   5. otherwise unknown                         -> source=none
#
# Firmware precedence (tools/run.sh calls provenance_firmware):
#
#   1. PS5_FIRMWARE / --firmware                 -> source=flag
#   2. ps5_info{firmware="13.60"} on :9100       -> source=metrics
#   3. an explicit version line in /dev/klog     -> source=klog
#   4. /data/ps5-hw-probe/firmware[.txt] on FTP  -> source=file
#   5. otherwise unknown                         -> source=none
#
# The klog channel is best effort: klogsrv forwards /dev/klog and sends no
# per-connection banner, so the probe scans a short window of the stream for a
# line that names a firmware or system software version. If the console does
# not emit one while connected, the answer is "no", never a guess.
#
# The file channel is owner-maintained: no stock console file is documented to
# contain the firmware version verbatim, so the probe looks for a one-line file
# the owner can create once over FTP. See docs/08-runbook.md.
#
# Every probe has a deadline. A missing console, a closed port or a silent
# stream degrades to "no" and the caller keeps going.

PROVENANCE_TIMEOUT=${PS5_PROVENANCE_TIMEOUT:-2}
case "$PROVENANCE_TIMEOUT" in
    ''|*[!0-9]*) PROVENANCE_TIMEOUT=2 ;;
esac

# The function results. Callers read these immediately after the call; each
# function documents the globals it sets.
PROVENANCE_SDK_VERSION=unknown
PROVENANCE_SDK_VERSION_SOURCE=none
PROVENANCE_FIRMWARE=unknown
PROVENANCE_FIRMWARE_SOURCE=none
PROVENANCE_FIRMWARE_PROBE=skipped

# Strip a trailing CR and surrounding whitespace. Values come from files and
# from socket streams, so a CR from an FTP transfer is normal.
provenance_trim() {
    printf '%s' "$1" | tr -d '\r' | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//'
}

# A console firmware value is "13.60", "04.03" and so on: digits with at least
# one dot. This rejects "unknown", empty strings and text scraped from an
# unrelated log line.
provenance_version_ok() {
    case "$1" in
        ''|.*|*.|*..*|*[!0-9.]*) return 1 ;;
        *.*) return 0 ;;
        *) return 1 ;;
    esac
}

# provenance_sdk_version PATH
# Sets PROVENANCE_SDK_VERSION and PROVENANCE_SDK_VERSION_SOURCE.
provenance_sdk_version() {
    local path=$1 f line compiler

    PROVENANCE_SDK_VERSION=unknown
    PROVENANCE_SDK_VERSION_SOURCE=none

    # 1. The operator's explicit value. A flag or environment variable is a
    #    statement about the build, not a guess, so it outranks derivation.
    if [ -n "${PS5_SDK_VERSION:-}" ]; then
        PROVENANCE_SDK_VERSION=$(provenance_trim "$PS5_SDK_VERSION")
        PROVENANCE_SDK_VERSION_SOURCE=flag
        return 0
    fi

    [ -n "$path" ] && [ "$path" != unknown ] && [ -d "$path" ] || return 0

    # 2. A release file. VERSION is the documented name; the others are the
    #    spellings older SDK drops used.
    for f in "$path/VERSION" "$path/version.txt" "$path/version" \
             "$path/.ps5-sdk-version"; do
        [ -f "$f" ] && [ -r "$f" ] || continue
        line=$(head -n1 "$f" 2>/dev/null) || line=
        line=$(provenance_trim "$line")
        if [ -n "$line" ] && [ "$line" != unknown ]; then
            PROVENANCE_SDK_VERSION=$line
            PROVENANCE_SDK_VERSION_SOURCE=file
            return 0
        fi
    done

    # 3. A git checkout of the SDK. --dirty matters: an unreported local change
    #    means the build no longer matches the tag it prints.
    if command -v git >/dev/null 2>&1 \
        && git -C "$path" rev-parse --git-dir >/dev/null 2>&1; then
        line=$(git -C "$path" describe --always --dirty 2>/dev/null) || line=
        line=$(provenance_trim "$line")
        if [ -n "$line" ]; then
            PROVENANCE_SDK_VERSION=$line
            PROVENANCE_SDK_VERSION_SOURCE=git
            return 0
        fi
    fi

    # 4. The compiler the SDK bundles. This identifies the toolchain rather
    #    than the release tag, which is why the source is recorded separately.
    for compiler in "$path/bin/clang" "$path/host/bin/clang" \
                    "$path/toolchain/bin/clang"; do
        [ -x "$compiler" ] || continue
        line=$("$compiler" --version 2>/dev/null | head -n1) || line=
        line=$(provenance_trim "$line")
        [ -n "$line" ] || continue
        if [[ $line == clang\ version\ * ]]; then
            # Rebuild "clang 18.1.8" without the trailing target/date text.
            line=${line#clang version }
            line="clang ${line%% *}"
        fi
        PROVENANCE_SDK_VERSION=$line
        PROVENANCE_SDK_VERSION_SOURCE=toolchain
        return 0
    done

    return 0
}

# Print the value of an exact key from a key=value file, or nothing.
provenance_key() {
    local key=$1 file=$2
    sed -nE "s/^${key}=(.*)\$/\1/p" "$file" 2>/dev/null | head -n1
}

# provenance_missing_keys FILE
# Prints a comma-separated list of the header fields that are absent or
# "unknown". Empty output means the transcript is complete. The order is the
# order the fields appear in the header, so the message is stable.
provenance_missing_keys() {
    local file=$1 key value out=

    for key in builder sdk sdk_version firmware; do
        value=$(provenance_key "$key" "$file") || value=
        value=$(provenance_trim "$value")
        if [ -z "$value" ] || [ "$value" = unknown ]; then
            out="${out:+$out,}$key"
        fi
    done
    printf '%s' "$out"
}

# Turn the payload's verdict line into the word used by the summary.
provenance_verdict_word() {
    case "$1" in
        'RESULT: PASS') printf 'PASS' ;;
        'RESULT: FAIL'*) printf 'FAIL' ;;
        'RESULT: SKIP'*) printf 'SKIP' ;;
        '') printf 'UNKNOWN' ;;
        *) printf '%s' "$1" ;;
    esac
}

# provenance_report PROG TRANSCRIPT VERDICT
#
# Prints the run's verdict line, then the provenance summary, then one message
# per missing header field. The summary comes first on purpose: a correct
# hardware verdict must not be buried under header complaints (#48).
#
# Returns 0 when provenance is complete, 3 when it is not.
provenance_report() {
    local prog=$1 transcript=$2 verdict=$3 missing word probe
    local -a keys
    local key

    if [ -n "$transcript" ] && [ -f "$transcript" ]; then
        missing=$(provenance_missing_keys "$transcript")
    else
        missing=builder,sdk,sdk_version,firmware
    fi

    word=$(provenance_verdict_word "$verdict")
    printf '%s: %s\n' "$prog" "$verdict"
    if [ -z "$missing" ]; then
        printf 'summary verdict=%s provenance=OK\n' "$word"
    else
        printf 'summary verdict=%s provenance=INCOMPLETE missing=%s\n' \
            "$word" "$missing"
    fi

    if [ -z "$transcript" ] || [ ! -f "$transcript" ]; then
        printf '%s: no run.sh transcript found; header cannot be checked\n' \
            "$prog"
        printf '%s: pass --firmware V or set PS5_FIRMWARE=V for the firmware,\n' \
            "$prog"
        printf '%s: and --sdk-version V or PS5_SDK_VERSION=V for the SDK\n' \
            "$prog"
        return 3
    fi

    IFS=',' read -r -a keys <<< "$missing"
    for key in "${keys[@]}"; do
        [ -n "$key" ] || continue
        printf '%s: transcript header %s is missing or unknown\n' "$prog" "$key"
        case "$key" in
            firmware)
                probe=$(provenance_key firmware_probe "$transcript") || probe=
                probe=$(provenance_trim "$probe")
                printf '%s: firmware not derived (probe: %s); pass --firmware V or set PS5_FIRMWARE=V\n' \
                    "$prog" "${probe:-not recorded}"
                ;;
            sdk_version)
                printf '%s: SDK version not derived; pass --sdk-version V or set PS5_SDK_VERSION=V\n' \
                    "$prog"
                ;;
        esac
    done

    if [ -z "$missing" ]; then
        return 0
    fi
    return 3
}

# provenance_firmware_metrics HOST PORT TIMEOUT
# Reads ps5-exporter's /metrics and takes the firmware label from ps5_info.
provenance_firmware_metrics() {
    local host=$1 port=$2 timeout=$3 body value

    command -v curl >/dev/null 2>&1 || return 1
    body=$(curl -fsS --connect-timeout "$timeout" --max-time "$timeout" \
        "http://$host:$port/metrics" 2>/dev/null) || return 1
    value=$(printf '%s\n' "$body" | sed -nE \
        's/^ps5_info\{[^}]*firmware="([^"]+)"[^}]*\}.*$/\1/p' | head -n1)
    value=$(provenance_trim "$value")
    provenance_version_ok "$value" || return 1
    printf '%s' "$value"
}

# provenance_firmware_klog HOST PORT TIMEOUT
# Connects to klogsrv and scans a short window of /dev/klog for a line that
# names a firmware or system software version. There is no banner protocol:
# klogsrv only forwards new kernel messages, so silence means "no".
provenance_firmware_klog() {
    local host=$1 port=$2 timeout=$3 text value

    # The +1 is for the outer timeout, so a stream that never closes still
    # returns before the caller's next probe starts. dd is deliberate: its
    # writes are unbuffered, so bytes that arrived before the deadline survive
    # the SIGTERM that ends the read.
    if ! text=$(timeout "$((timeout + 1))" bash -c '
        exec 3<>/dev/tcp/"$1"/"$2" 2>/dev/null || exit 1
        dd bs=4096 count=32 <&3 2>/dev/null
    ' _ "$host" "$port" 2>/dev/null); then
        :
    fi

    value=$(printf '%s\n' "$text" | sed -nE \
        's/.*(firmware|system software|system version)[^0-9]{0,40}([0-9]+\.[0-9]+).*/\2/Ip' \
        | head -n1)
    value=$(provenance_trim "$value")
    provenance_version_ok "$value" || return 1
    printf '%s' "$value"
}

# provenance_firmware_file HOST PORT TIMEOUT
# Reads the owner-maintained one-line version file over FTP. Two names are
# accepted so a file written by hand as firmware.txt still works.
provenance_firmware_file() {
    local host=$1 port=$2 timeout=$3 path body value

    command -v curl >/dev/null 2>&1 || return 1
    for path in /data/ps5-hw-probe/firmware /data/ps5-hw-probe/firmware.txt; do
        body=$(curl -fsS --connect-timeout "$timeout" --max-time "$timeout" \
            --ftp-method nocwd "ftp://$host:$port$path" 2>/dev/null) || continue
        value=$(printf '%s\n' "$body" | head -n1)
        value=$(provenance_trim "$value")
        value=${value#firmware=}
        value=$(provenance_trim "$value")
        provenance_version_ok "$value" || continue
        printf '%s' "$value"
        return 0
    done
    return 1
}

# provenance_firmware HOST METRICS_PORT KLOG_PORT FTP_PORT [TIMEOUT]
# Sets PROVENANCE_FIRMWARE, PROVENANCE_FIRMWARE_SOURCE and
# PROVENANCE_FIRMWARE_PROBE. The probe string names every channel tried and
# whether it produced a value, for example:
#
#   metrics:no klog:no file:no
#
# The search stops at the first channel that answers; an untried channel is
# not listed. A value supplied by flag records "flag" and contacts nothing.
provenance_firmware() {
    local host=$1 metrics_port=$2 klog_port=$3 ftp_port=$4
    local timeout=${5:-$PROVENANCE_TIMEOUT} value

    PROVENANCE_FIRMWARE=unknown
    PROVENANCE_FIRMWARE_SOURCE=none
    PROVENANCE_FIRMWARE_PROBE=

    if [ -n "${PS5_FIRMWARE:-}" ]; then
        PROVENANCE_FIRMWARE=$(provenance_trim "$PS5_FIRMWARE")
        PROVENANCE_FIRMWARE_SOURCE=flag
        PROVENANCE_FIRMWARE_PROBE=flag
        return 0
    fi

    value=$(provenance_firmware_metrics "$host" "$metrics_port" "$timeout") \
        || value=
    if [ -n "$value" ]; then
        PROVENANCE_FIRMWARE=$value
        PROVENANCE_FIRMWARE_SOURCE=metrics
        PROVENANCE_FIRMWARE_PROBE=metrics:yes
        return 0
    fi
    PROVENANCE_FIRMWARE_PROBE=metrics:no

    value=$(provenance_firmware_klog "$host" "$klog_port" "$timeout") \
        || value=
    if [ -n "$value" ]; then
        PROVENANCE_FIRMWARE=$value
        PROVENANCE_FIRMWARE_SOURCE=klog
        PROVENANCE_FIRMWARE_PROBE="metrics:no klog:yes"
        return 0
    fi
    PROVENANCE_FIRMWARE_PROBE="metrics:no klog:no"

    value=$(provenance_firmware_file "$host" "$ftp_port" "$timeout") \
        || value=
    if [ -n "$value" ]; then
        PROVENANCE_FIRMWARE=$value
        PROVENANCE_FIRMWARE_SOURCE=file
        PROVENANCE_FIRMWARE_PROBE="metrics:no klog:no file:yes"
        return 0
    fi
    PROVENANCE_FIRMWARE_PROBE="metrics:no klog:no file:no"
    return 0
}
