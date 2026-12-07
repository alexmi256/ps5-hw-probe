# shellcheck shell=bash
#
# Power sampling shared by tools/vram-burn-in.sh and
# tools/vram-frame-burn-in.sh (issue #50).
#
# The console's exporter exposes Prometheus metrics at :9100. The payload
# cannot reach that port, so the harness samples it on every poll and records
# the values next to the payload's progress. The metrics this relies on are:
#
#   ps5_power_watts 108.144
#   ps5_fan_duty_ratio 0.1006
#   ps5_temperature_celsius{sensor="cpu"} 34
#
# Nothing here fails a run when the exporter is down: an unreachable exporter
# is recorded as `power=unknown` and polling continues. The one thing the
# harness does act on is temperature: at or above POWER_THERMAL_LIMIT_C it
# stops the run and records the abort, because sustained maximum load is a
# stress test on the owner's hardware.

# Stop above this die temperature. The runbook says 85 °C; keep the comparison
# strict (`>`) so 85.0 exactly is still allowed.
POWER_THERMAL_LIMIT_C=${POWER_THERMAL_LIMIT_C:-85}

# Warn before starting a profile that declares a target above this.
POWER_WARN_W=${POWER_WARN_W:-90}

# Read a metrics response on stdin and print the fields appended to a tick
# line. The real exporter shape is:
#
#   ps5_power_watts 108.144
#   ps5_fan_duty_ratio 0.1006
#   ps5_temperature_celsius{sensor="cpu"} 34
#
# Missing metrics are printed as `unknown`; if none of the three are present,
# the whole sample is `power=unknown`.
power_parse_metrics() {
    LC_ALL=C awk '
        /^ps5_power_watts([ \t]|$)/ { w = $2 }
        /^ps5_fan_duty_ratio([ \t]|$)/ { f = $2 }
        /^ps5_temperature_celsius\{/ && /sensor="cpu"/ { t = $2 }
        END {
            if (w == "" && f == "" && t == "") {
                print "power=unknown"
                exit
            }
            printf "power_w=%s fan=%s temp_cpu=%s\n",
                   (w == "" ? "unknown" : w),
                   (f == "" ? "unknown" : f),
                   (t == "" ? "unknown" : t)
        }'
}

# Fetch metrics from HOST:9100 and format them. Always succeeds: an exporter
# that is down is a recording problem, not a hardware-run failure.
power_fetch_fields() {
    local host=$1
    local timeout=${2:-2}
    local metrics

    if ! command -v curl >/dev/null 2>&1; then
        printf 'power=unknown\n'
        return 0
    fi
    if ! metrics="$(curl -fsS --connect-timeout 2 --max-time "$timeout" \
        "http://${host}:9100/metrics" 2>/dev/null)"; then
        printf 'power=unknown\n'
        return 0
    fi
    printf '%s\n' "$metrics" | power_parse_metrics
}

# Extract one field from a formatted sample. Prints nothing when the sample is
# `power=unknown` or the field is absent.
power_field() {
    local fields=$1
    local key=$2

    printf '%s\n' "$fields" | tr ' ' '\n' | sed -n "s/^${key}=//p"
}

# True when the value is a plain non-negative decimal. Rejects `unknown`,
# `NaN`, `+Inf`, negative numbers and trailing junk.
power_is_number() {
    case "$1" in
        ''|*[!0-9.]*|*.*.*|.) return 1 ;;
        *) return 0 ;;
    esac
}

# Append the numeric watt value to FILE, which power_summary() later reduces.
# A missing or non-numeric value is skipped, never recorded as zero.
power_record_watts() {
    local file=$1
    local fields=$2
    local watts

    watts="$(power_field "$fields" power_w)"
    power_is_number "$watts" || return 0
    printf '%s\n' "$watts" >> "$file"
}

# Print peak and mean watts for a file of one numeric sample per line.
power_summary() {
    local file=$1

    if [ ! -f "$file" ]; then
        printf 'power_peak_w=unknown power_mean_w=unknown samples=0\n'
        return 0
    fi
    LC_ALL=C awk '
        BEGIN { n = 0; sum = 0; peak = 0 }
        {
            v = $1 + 0
            if (n == 0 || v > peak) peak = v
            sum += v
            n++
        }
        END {
            if (n == 0) {
                print "power_peak_w=unknown power_mean_w=unknown samples=0"
            } else {
                printf "power_peak_w=%.3f power_mean_w=%.3f samples=%d\n",
                       peak, sum / n, n
            }
        }' "$file"
}

# True when TEMP is above LIMIT. Non-numeric or missing data is not an abort:
# the exporter being unavailable must never end a hardware run.
power_temp_exceeded() {
    local temp=$1
    local limit=${2:-$POWER_THERMAL_LIMIT_C}

    power_is_number "$temp" || return 1
    LC_ALL=C awk -v t="$temp" -v l="$limit" 'BEGIN { exit !(t + 0 > l + 0) }'
}
