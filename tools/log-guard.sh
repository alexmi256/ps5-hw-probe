# shellcheck shell=bash
#
# log-guard.sh — shared run-identity and overlap checks for the burn-in tools.
#
# A burn-in run appends its identity to the payload log before it launches:
#
#   run=<epoch>-<pid> profile=<path> size_mib=<n> seconds=<n>
#
# Records and the verdict that follow belong to that run until the next run=
# line. The functions here are pure text operations so tests/host/test_tools.sh
# can exercise them against a synthetic log; the scripts own the FTP transfer
# and the console probe.
#
# Sourced by tools/burn-in.sh and tools/vram-burn-in.sh. Not executable on its
# own.

# log_guard_marker <run-id> <profile> <size-mib> <seconds>
log_guard_marker() {
    printf 'run=%s profile=%s size_mib=%s seconds=%s\n' "$1" "$2" "$3" "$4"
}

# log_guard_last_run <file> — print the last run= line, or nothing.
log_guard_last_run() {
    local file=$1

    [ -r "$file" ] || return 0
    awk '/^run=/ { last = $0 } END { if (last != "") print last }' "$file"
}

# log_guard_line_of <file> <run-id> — line number of the last marker for that
# id, or nothing. A run id contains only digits and a dash, so the pattern is
# safe as an ERE.
log_guard_line_of() {
    local file=$1 id=$2

    [ -r "$file" ] || return 0
    grep -nE "^run=${id}([[:space:]]|$)" "$file" 2>/dev/null \
        | tail -n1 | cut -d: -f1 || true
}

# log_guard_block <file> <run-id> — print this run's records: everything after
# its last marker, stopping at the next run= marker. A different run's RESULT
# is therefore never mistaken for this one's.
log_guard_block() {
    local file=$1 id=$2 start

    start=$(log_guard_line_of "$file" "$id")
    [ -n "$start" ] || return 1
    awk -v start="$start" '
        NR > start {
            if ($0 ~ /^run=/) exit
            print
        }
    ' "$file"
}

# log_guard_verdict <file> <run-id> — print the first RESULT line inside this
# run's block. Returns 1 when the block has no verdict (still running, hung, or
# the marker is not there yet).
log_guard_verdict() {
    local file=$1 id=$2 block

    block=$(log_guard_block "$file" "$id") || return 1
    [ -n "$block" ] || return 1
    printf '%s\n' "$block" | grep -m1 '^RESULT:' || return 1
}

# log_guard_has_result_after <file> <line-text> — 0 when a RESULT line follows
# the last occurrence of <line-text>.
log_guard_has_result_after() {
    local file=$1 marker=$2 start

    start=$(grep -nF -x -- "$marker" "$file" 2>/dev/null \
        | tail -n1 | cut -d: -f1 || true)
    [ -n "$start" ] || return 1
    awk -v start="$start" '
        NR > start && /^RESULT:/ { found = 1 }
        END { exit(found ? 0 : 1) }
    ' "$file"
}

# log_guard_overlap <file> <now> <margin-s> <default-expected-s>
#
# Prints the run marker and returns 0 when the newest run has no RESULT and its
# own duration plus the margin has not fully elapsed. Returns 1 when the log is
# clean, the newest run finished, or that window has passed. <now> is passed in
# so the decision is testable without a clock.
log_guard_overlap() {
    local file=$1 now=$2 margin=$3 default_expected=$4
    local marker epoch seconds expected

    marker=$(log_guard_last_run "$file")
    [ -n "$marker" ] || return 1
    if log_guard_has_result_after "$file" "$marker"; then
        return 1
    fi

    epoch=$(printf '%s\n' "$marker" \
        | sed -nE 's/^run=([0-9]+)-[0-9]+([[:space:]]|$).*/\1/p')
    seconds=$(printf '%s\n' "$marker" \
        | sed -nE 's/.* seconds=([0-9]+)([[:space:]]|$).*/\1/p')

    case "$epoch" in
        ''|*[!0-9]*) return 1 ;; # malformed marker: do not block forever
    esac
    case "$seconds" in
        ''|*[!0-9]*) seconds=$default_expected ;;
    esac
    [ "$seconds" -gt 0 ] || seconds=$default_expected

    expected=$((seconds + margin))
    if [ "$now" -ge $((epoch + expected)) ]; then
        return 1
    fi

    printf '%s\n' "$marker"
    return 0
}

# log_guard_refuse <program> <marker> <now> <margin-s> <default-expected-s>
#
# Print the refusal an operator sees when a run is still inside its own window.
# The text names the run and says exactly what --force does.
log_guard_refuse() {
    local program=$1 marker=$2 now=$3 margin=$4 default_expected=$5
    local epoch seconds expected elapsed

    epoch=$(printf '%s\n' "$marker" \
        | sed -nE 's/^run=([0-9]+)-[0-9]+([[:space:]]|$).*/\1/p')
    seconds=$(printf '%s\n' "$marker" \
        | sed -nE 's/.* seconds=([0-9]+)([[:space:]]|$).*/\1/p')
    case "$epoch" in ''|*[!0-9]*) epoch=0 ;; esac
    case "$seconds" in ''|*[!0-9]*) seconds=$default_expected ;; esac
    [ "$seconds" -gt 0 ] || seconds=$default_expected

    expected=$((seconds + margin))
    elapsed=$((now - epoch))
    [ "$elapsed" -ge 0 ] || elapsed=0

    printf '%s: refusing to start: a run is still in flight\n' "$program" >&2
    printf '%s:   %s\n' "$program" "$marker" >&2
    printf '%s:   no RESULT after that marker; only %ss of its %ss + %ss margin has elapsed\n' \
        "$program" "$elapsed" "$seconds" "$margin" >&2
    printf '%s: --force starts anyway: the two runs share one console and one log,\n' \
        "$program" >&2
    printf '%s: and starting now may overwrite or lose the in-flight verdict.\n' \
        "$program" >&2
}

# log_guard_cfg_get <key> <file> <default> — last key=value value in a profile.
log_guard_cfg_get() {
    local key=$1 file=$2 def=$3 val

    val=$(sed -nE "s/^[[:space:]]*${key}[[:space:]]*=[[:space:]]*([^[:space:]#;]+).*/\1/p" \
        "$file" | tail -n1)
    printf '%s' "${val:-$def}"
}

# log_guard_mode_ok <value> — 0 only for the two config spellings.
log_guard_mode_ok() {
    case "$1" in
        append|truncate) return 0 ;;
        *) return 1 ;;
    esac
}
