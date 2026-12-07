#!/usr/bin/env python3
"""Record a real title crash from the console exporter and the live klog.

A payload cannot reach the power regime where this console fails, so the fault
has to be observed while a real title runs. This tool is read-only against the
console: it scrapes ``http://HOST:9100/metrics`` once a second and reads the
kernel-log stream on ``HOST:3232``. It never opens the loader, FTP, or a block
device, so it can run beside a burn-in without changing its state.

    tools/fault-recorder.py --host 192.168.8.170 --seconds 1800

On an observed fault (``ps5_game_running`` 1 -> 0, a matching klog line, or the
console becoming unreachable mid-run) or on Ctrl-C, the recorder writes a
capture directory under ``captures/`` with ``timeline.jsonl``, ``klog.log`` and
``report.txt``. Both live files are flushed as they are written; the report is
added at the end.

The report's hint is a hint, never a verdict. A ``1 -> 0`` transition is a
trigger, not proof that the title crashed, and power/clock shapes do not name a
faulty part.

Replay a saved timeline without a console:

    tools/fault-recorder.py --replay captures/fault-.../timeline.jsonl

Exit codes:
    0    a capture was written (a fault was observed, or the deadline elapsed)
    2    the exporter was unreachable at start; nothing was recorded
    4    the console stopped answering mid-run; the capture says so
    130  interrupted by SIGINT with no fault observed (capture still written)
    143  interrupted by SIGTERM with no fault observed (capture still written)
"""
import argparse
import json
import math
import os
import queue
import re
import signal
import socket
import sys
import threading
import time
from datetime import datetime, timezone
from urllib import error as urlerror
from urllib import request as urlrequest

# Fault families known from the crash records (docs/01-evidence.md). The first
# token is the stable value written to the machine-readable line; the regex is
# deliberately case-insensitive because the kernel log is not consistent.
FAULT_PATTERNS = (
    ("0xa0d0c005", re.compile(r"0xa0d0c005", re.I)),
    ("unmapped_page_access", re.compile(r"unmapped\s+page\s+access", re.I)),
    ("gc_check_gc_busy_with_block",
     re.compile(r"gc_check_gc_busy_with_block", re.I)),
)

METRICS_TEMPERATURE = "ps5_temperature_celsius"
METRICS_CLOCK = "ps5_soc_clock_hertz"
METRICS_POWER = "ps5_power_watts"
METRICS_FAN = "ps5_fan_duty_ratio"
METRICS_CPU = "ps5_cpu_usage_ratio"
METRICS_GAME = "ps5_game_running"

_LABEL_RE = re.compile(r'([A-Za-z_][A-Za-z0-9_]*)\s*=\s*"((?:[^"\\]|\\.)*)"')
_METRIC_LINE_RE = re.compile(
    r"^([A-Za-z_:][A-Za-z0-9_:]*)(?:\{(.*)\})?\s+(\S+)(?:\s+\d+)?\s*$")
_KLOG_PREFIX_RE = re.compile(r"^(\S+) (.*)$")
_EPS = 1e-9
_KEY_LABELS = ("sensor", "clock", "domain", "name", "cpu", "core", "id",
               "device", "instance")

# Label patterns for the crash block. A value without a label is not a fault
# VA; the exception code is never allowed to be mistaken for a VA.
_VA_PATTERNS = (
    re.compile(r"(?i)\b(?:fault[\s_-]*)?va\)?\s*(?:=|:)?\s*(0x[0-9a-f]+)"),
    re.compile(r"(?i)\bvaddr\b\s*(?:=|:)?\s*(0x[0-9a-f]+)"),
    re.compile(r"(?i)\bvirtual[\s_-]*address\b\s*(?:=|:)?\s*"
               r"(0x[0-9a-f]+)"),
    re.compile(r"(?i)\baddress\b\s*(?:=|:)?\s*(0x[0-9a-f]+)"),
)
_PERMISSION_RE = re.compile(
    r"(?i)\b(?:permission|perm)\b\s*(?:=|:)?\s*(0x[0-9a-f]+)")
_RAW_RE = re.compile(
    r"(?i)\braw(?:[\s_-]*(?:fault[\s_-]*)?(?:info|word|value))?\b"
    r"\s*(?:=|:)?\s*(0x[0-9a-f]+)")
_ACCESS_RE = re.compile(r"(?i)\b(write|read)\b")


# ---------------------------------------------------------------------------
# Time and metric parsing (pure functions; exercised by the host tests)
# ---------------------------------------------------------------------------

def iso_utc(epoch=None):
    """Host timestamp in UTC with millisecond precision."""
    if epoch is None:
        epoch = time.time()
    dt = datetime.fromtimestamp(epoch, timezone.utc)
    return dt.strftime("%Y-%m-%dT%H:%M:%S.") + \
        f"{dt.microsecond // 1000:03d}Z"


def parse_iso_utc(text):
    """Parse the recorder's timestamp; return None when it is not one."""
    for fmt in ("%Y-%m-%dT%H:%M:%S.%fZ", "%Y-%m-%dT%H:%M:%SZ"):
        try:
            dt = datetime.strptime(text, fmt)
        except ValueError:
            continue
        return dt.replace(tzinfo=timezone.utc).timestamp()
    return None


def parse_number(value):
    """A finite float, or None for NaN/Inf and malformed values."""
    try:
        number = float(value)
    except (TypeError, ValueError):
        return None
    if not math.isfinite(number):
        return None
    return number


def _parse_labels(raw):
    labels = {}
    for match in _LABEL_RE.finditer(raw or ""):
        key, value = match.groups()
        value = value.replace('\\"', '"').replace("\\\\", "\\")
        value = value.replace("\\n", "\n")
        labels[key] = value
    return labels


def parse_metrics(text):
    """Prometheus exposition -> {metric: [(labels, float), ...]}."""
    families = {}
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        match = _METRIC_LINE_RE.match(line)
        if not match:
            continue
        name, label_text, value_text = match.groups()
        value = parse_number(value_text)
        if value is None:
            continue
        families.setdefault(name, []).append(
            (_parse_labels(label_text or ""), value))
    return families


def _series_key(labels, used):
    for key in _KEY_LABELS:
        if key in labels:
            base = labels[key]
            break
    else:
        if labels:
            base = ",".join(f"{k}={v}" for k, v in sorted(labels.items()))
        else:
            base = "value"
    candidate = base
    suffix = 2
    while candidate in used:
        candidate = f"{base}#{suffix}"
        suffix += 1
    used.add(candidate)
    return candidate


def _series_map(entries):
    values = {}
    used = set()
    for labels, value in entries:
        values[_series_key(labels, used)] = value
    return values


def _first_value(entries):
    return entries[0][1] if entries else None


def _scalar_or_map(entries):
    if not entries:
        return None
    if len(entries) == 1 and not entries[0][0]:
        return entries[0][1]
    return _series_map(entries)


def _game_value(entries):
    value = _first_value(entries)
    if value is None:
        return None
    try:
        return int(round(value))
    except (TypeError, ValueError):
        return None


def sample_from_metrics(text, epoch):
    """One timeline record at EPOCH from a metrics response."""
    families = parse_metrics(text)
    sample = {"ts": iso_utc(epoch), "epoch": epoch}
    sample[METRICS_POWER] = _first_value(families.get(METRICS_POWER))
    sample[METRICS_TEMPERATURE] = _series_map(
        families.get(METRICS_TEMPERATURE, []))
    sample[METRICS_CLOCK] = _series_map(families.get(METRICS_CLOCK, []))
    sample[METRICS_FAN] = _first_value(families.get(METRICS_FAN))
    sample[METRICS_CPU] = _scalar_or_map(families.get(METRICS_CPU, []))
    sample[METRICS_GAME] = _game_value(families.get(METRICS_GAME, []))
    info = families.get("ps5_info")
    if info:
        sample["ps5_info"] = info[0][0]
    return sample


def numeric(value):
    """JSON scalar -> finite float, or None. Dicts are not scalars."""
    if isinstance(value, bool) or isinstance(value, dict):
        return None
    return parse_number(value)


def sample_power(sample):
    return numeric(sample.get(METRICS_POWER))


def sample_game(sample):
    value = sample.get(METRICS_GAME)
    if isinstance(value, dict):
        value = next(iter(value.values()), None)
    number = numeric(value)
    if number is None:
        return None
    return int(round(number))


def sample_max_temperature(sample):
    temperatures = sample.get(METRICS_TEMPERATURE)
    if not isinstance(temperatures, dict):
        return None
    values = [numeric(v) for v in temperatures.values()]
    values = [v for v in values if v is not None]
    return max(values) if values else None


def sample_max_clock(sample):
    clocks = sample.get(METRICS_CLOCK)
    if not isinstance(clocks, dict):
        return None
    values = [numeric(v) for v in clocks.values()]
    values = [v for v in values if v is not None]
    return max(values) if values else None


def cpu_temperature(temperatures):
    if not isinstance(temperatures, dict):
        return None
    value = numeric(temperatures.get("cpu"))
    if value is not None:
        return value
    for key, raw_value in temperatures.items():
        if key.lower() == "cpu":
            return numeric(raw_value)
    return None


def sample_temperature(sample):
    """The CPU die sensor when present, otherwise the hottest sensor."""
    temperatures = sample.get(METRICS_TEMPERATURE)
    if not isinstance(temperatures, dict):
        return None, "none"
    cpu = cpu_temperature(temperatures)
    if cpu is not None:
        return cpu, "cpu"
    hottest = sample_max_temperature(sample)
    return hottest, "max"


# ---------------------------------------------------------------------------
# Windows and trends
# ---------------------------------------------------------------------------

def samples_in(samples, start, end):
    """Samples with start <= epoch <= end, both boundaries inclusive."""
    return [s for s in samples
            if isinstance(s.get("epoch"), (int, float))
            and start - _EPS <= s["epoch"] <= end + _EPS]


def window_before(samples, anchor, seconds):
    """The pre-fault window [anchor - seconds, anchor], inclusive."""
    return samples_in(samples, anchor - seconds, anchor)


def bracket_window(samples, anchor, half_width):
    """The fault bracket [anchor - half_width, anchor + half_width]."""
    return samples_in(samples, anchor - half_width, anchor + half_width)


def mean(values):
    values = [v for v in values if v is not None]
    return sum(values) / len(values) if values else None


def linear_slope(points):
    """Least-squares slope of (epoch, value) pairs, value units per second."""
    points = [(t, v) for t, v in points if v is not None]
    if len(points) < 2:
        return None
    t0 = points[0][0]
    xs = [t - t0 for t, _ in points]
    ys = [v for _, v in points]
    mean_x = sum(xs) / len(xs)
    mean_y = sum(ys) / len(ys)
    denominator = sum((x - mean_x) ** 2 for x in xs)
    if denominator == 0:
        return 0.0
    return sum((x - mean_x) * (y - mean_y)
               for x, y in zip(xs, ys)) / denominator


def power_points(samples):
    points = []
    for sample in samples:
        value = sample_power(sample)
        if value is not None:
            points.append((sample["epoch"], value))
    return points


def temperature_points(samples):
    """Points from one sensor source: cpu when available, else the hottest."""
    cpu_present = any(
        cpu_temperature(s.get(METRICS_TEMPERATURE)) is not None
        for s in samples)
    source = "cpu" if cpu_present else "max"
    points = []
    for sample in samples:
        if source == "cpu":
            value = cpu_temperature(sample.get(METRICS_TEMPERATURE))
        else:
            value = sample_max_temperature(sample)
        if value is not None:
            points.append((sample["epoch"], value))
    return points, source


def clock_changes(samples, start, end):
    """Changes observed inside [start, end], carrying the previous value."""
    history = {}
    changes = []
    for sample in samples:
        epoch = sample.get("epoch")
        if not isinstance(epoch, (int, float)) or epoch > end + _EPS:
            continue
        clocks = sample.get(METRICS_CLOCK)
        if not isinstance(clocks, dict):
            continue
        for domain, raw_value in clocks.items():
            value = numeric(raw_value)
            if value is None:
                continue
            previous = history.get(domain)
            if (previous is not None and value != previous
                    and epoch >= start - _EPS):
                if previous:
                    percent = (value - previous) / previous * 100.0
                else:
                    percent = None
                changes.append({
                    "ts": iso_utc(epoch),
                    "epoch": epoch,
                    "domain": domain,
                    "before": previous,
                    "after": value,
                    "pct": percent,
                })
            history[domain] = value
    return changes


def clock_peak_drops(samples, start, end, threshold=5.0):
    """Domains whose last value is at least THRESHOLD percent below the peak."""
    series = {}
    for sample in samples:
        epoch = sample.get("epoch")
        if not isinstance(epoch, (int, float)) or epoch > end + _EPS:
            continue
        clocks = sample.get(METRICS_CLOCK)
        if not isinstance(clocks, dict):
            continue
        for domain, raw_value in clocks.items():
            value = numeric(raw_value)
            if value is None:
                continue
            series.setdefault(domain, []).append((epoch, value))

    drops = []
    for domain, points in series.items():
        window = [(t, v) for t, v in points
                  if start - _EPS <= t <= end + _EPS]
        if len(window) < 2:
            continue
        peak_epoch, peak = max(window, key=lambda item: item[1])
        last_epoch, last = window[-1]
        if peak > 0 and last <= peak * (1.0 - threshold / 100.0):
            drops.append({
                "ts": iso_utc(last_epoch),
                "epoch": last_epoch,
                "domain": domain,
                "before": peak,
                "after": last,
                "pct": (last - peak) / peak * 100.0,
                "peak_ts": iso_utc(peak_epoch),
            })
    return drops


def clock_sample_count(samples):
    count = 0
    for sample in samples:
        clocks = sample.get(METRICS_CLOCK)
        if isinstance(clocks, dict) and clocks:
            count += 1
    return count


def count_changed_domains(changes):
    return len({change["domain"] for change in changes})


# ---------------------------------------------------------------------------
# Fault-line matching and fault VA parsing
# ---------------------------------------------------------------------------

def match_fault_line(line):
    """Return the stable fault token for a matching klog line, else None."""
    for token, pattern in FAULT_PATTERNS:
        if pattern.search(line):
            return token
    return None


def _first_group(patterns, line):
    for pattern in patterns:
        match = pattern.search(line)
        if match:
            return "0x" + match.group(1)[2:].lower()
    return None


def _access_from_line(line):
    match = _ACCESS_RE.search(line)
    return match.group(1).lower() if match else None


def parse_fault_details(lines):
    """Extract labelled va/permission/raw values from a klog block."""
    records = []
    current = None
    for line in lines:
        va = _first_group(_VA_PATTERNS, line)
        if va == "0xa0d0c005":
            va = None  # the exception code is not a fault VA
        permission = _first_group((_PERMISSION_RE,), line)
        raw = _first_group((_RAW_RE,), line)
        access = _access_from_line(line)

        if va:
            current = {
                "va": va,
                "permission": permission,
                "raw": raw,
                "access": access,
                "line": line,
            }
            records.append(current)
        elif current is None and (permission or raw or access):
            current = {
                "va": None,
                "permission": permission,
                "raw": raw,
                "access": access,
                "line": line,
            }
            records.append(current)

        if current is not None:
            if permission and not current["permission"]:
                current["permission"] = permission
            if raw and not current["raw"]:
                current["raw"] = raw
            if access and not current["access"]:
                current["access"] = access

    unique = []
    seen = set()
    for record in records:
        key = (record["va"], record["permission"], record["raw"],
               record["access"])
        if key in seen:
            continue
        seen.add(key)
        unique.append(record)
    return unique


def select_klog_block(entries, fault, half_width):
    """Lines around the fault, preferring a matching-line context block."""
    if not entries:
        return []
    matching = [i for i, entry in enumerate(entries)
                if match_fault_line(entry["text"])]

    if fault and fault.get("kind") == "klog_match":
        target = fault.get("line")
        index = next((i for i, entry in enumerate(entries)
                      if entry["text"] == target), None)
        if index is None and matching:
            index = matching[0]
        if index is not None:
            return entries[max(0, index - 10):index + 11]

    anchor = fault["at"] if fault else (
        entries[-1]["epoch"] if entries[-1]["epoch"] is not None
        else time.time())
    bracket = [entry for entry in entries
               if entry["epoch"] is not None
               and anchor - half_width - _EPS <= entry["epoch"]
               <= anchor + half_width + _EPS]
    if bracket:
        first_match = next((i for i, entry in enumerate(bracket)
                            if match_fault_line(entry["text"])), None)
        if first_match is not None:
            return bracket[max(0, first_match - 10):first_match + 11]
        return bracket

    if matching:
        index = matching[0]
        return entries[max(0, index - 10):index + 11]
    return entries


# ---------------------------------------------------------------------------
# Reading a capture and inferring the fault (also used by --replay)
# ---------------------------------------------------------------------------

def read_timeline(path):
    samples = []
    events = []
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if "event" in record:
                events.append(record)
            elif isinstance(record.get("epoch"), (int, float)):
                samples.append(record)
    samples.sort(key=lambda record: record["epoch"])
    events.sort(key=lambda record: record.get("epoch", 0))
    return samples, events


def read_klog(path):
    entries = []
    try:
        handle = open(path, "r", encoding="utf-8", errors="replace")
    except OSError:
        return entries
    with handle:
        for raw_line in handle:
            line = raw_line.rstrip("\n")
            if not line:
                continue
            match = _KLOG_PREFIX_RE.match(line)
            if match:
                epoch = parse_iso_utc(match.group(1))
                text = match.group(2)
            else:
                epoch = None
                text = line
            if text.startswith("# recorder:"):
                continue
            entries.append({"epoch": epoch, "text": text, "raw": line})
    return entries


def infer_fault(samples, events, klog_entries):
    """The earliest observed fault signal in a saved capture, or None."""
    candidates = []
    for event in events:
        epoch = event.get("epoch")
        if not isinstance(epoch, (int, float)):
            continue
        if event.get("event") == "fault":
            candidates.append({
                "kind": event.get("fault_kind", "fault"),
                "at": epoch,
                "ts": event.get("ts", iso_utc(epoch)),
                "code": event.get("code", "unknown"),
                "line": event.get("line"),
                "detail": event.get("detail", ""),
            })
        elif event.get("event") == "console_unreachable":
            candidates.append({
                "kind": "console_unreachable",
                "at": epoch,
                "ts": event.get("ts", iso_utc(epoch)),
                "code": "console_unreachable",
                "line": None,
                "detail": event.get("detail", ""),
            })

    previous_game = None
    for sample in samples:
        game = sample_game(sample)
        if previous_game == 1 and game == 0:
            candidates.append({
                "kind": "game_running_stop",
                "at": sample["epoch"],
                "ts": sample.get("ts", iso_utc(sample["epoch"])),
                "code": "game_running_1_to_0",
                "line": None,
                "detail": "ps5_game_running 1 -> 0",
            })
        if game in (0, 1):
            previous_game = game

    for entry in klog_entries:
        if entry["epoch"] is None:
            continue
        token = match_fault_line(entry["text"])
        if token:
            candidates.append({
                "kind": "klog_match",
                "at": entry["epoch"],
                "ts": iso_utc(entry["epoch"]),
                "code": token,
                "line": entry["text"],
                "detail": "matching klog line",
            })

    if not candidates:
        return None
    candidates.sort(key=lambda candidate: candidate["at"])
    unique = []
    seen = set()
    for candidate in candidates:
        key = (candidate["kind"], round(candidate["at"], 3),
               candidate.get("code"))
        if key in seen:
            continue
        seen.add(key)
        unique.append(candidate)
    return unique[0]


# ---------------------------------------------------------------------------
# Analysis and hint classification
# ---------------------------------------------------------------------------

def _baseline_power_points(samples, anchor, bracket, trend):
    points = power_points(samples_in(samples, anchor - bracket,
                                     anchor - trend))
    if len(points) >= 2:
        return points, "window"
    pre = power_points(window_before(samples, anchor, bracket))
    if len(pre) >= 2:
        return pre[:max(1, len(pre) // 2)], "first-half"
    return [], "none"


def analyse(samples, anchor, start_epoch, bracket, trend):
    """Everything the report and the hint need, computed once."""
    pre = window_before(samples, anchor, bracket)
    trend_samples = window_before(samples, anchor, trend)
    power = power_points(trend_samples)
    pre_power = power_points(pre)
    baseline_points, baseline_source = _baseline_power_points(
        samples, anchor, bracket, trend)
    temperatures, temperature_source = temperature_points(trend_samples)

    power_values = [value for _, value in power]
    baseline_values = [value for _, value in baseline_points]
    power_min = min(power_values) if power_values else None
    power_max = max(power_values) if power_values else None
    power_mean = mean(power_values)
    power_slope = linear_slope(power)
    baseline = mean(baseline_values)
    power_drop = (baseline - power_min
                  if baseline is not None and power_min is not None else None)
    power_at_fault = None
    for epoch, value in reversed(pre_power):
        if epoch <= anchor + _EPS:
            power_at_fault = value
            break

    temperature_values = [value for _, value in temperatures]
    temp_min = min(temperature_values) if temperature_values else None
    temp_max = max(temperature_values) if temperature_values else None
    temp_slope = linear_slope(temperatures)

    changes = clock_changes(samples, anchor - trend, anchor)
    peak_drops = clock_peak_drops(samples, anchor - trend, anchor)
    clock_samples = clock_sample_count(trend_samples)
    clocks_changed = (count_changed_domains(changes)
                      if clock_samples > 0 else None)

    power_sag_threshold = (max(5.0, abs(baseline) * 0.05)
                           if baseline is not None else 5.0)
    power_sag = (
        len(power_values) >= 3
        and ((power_slope is not None and power_slope <= -0.5)
             or (power_drop is not None
                 and power_drop >= power_sag_threshold)))
    clock_drop = bool(
        [change for change in changes
         if change["pct"] is not None and change["pct"] <= -5.0]
        or peak_drops)
    flat_power = (
        len(power_values) >= 3
        and power_max is not None and power_min is not None
        and power_max - power_min <= 5.0
        and power_slope is not None and abs(power_slope) <= 0.5)
    flat_clocks = clock_samples >= 2 and not changes
    data_sufficient = len(power_values) >= 3 and clock_samples >= 2

    hint = _classify_hint(
        anchor=anchor,
        start_epoch=start_epoch,
        power_values=power_values,
        power_min=power_min,
        power_max=power_max,
        power_mean=power_mean,
        power_slope=power_slope,
        baseline=baseline,
        baseline_source=baseline_source,
        power_drop=power_drop,
        power_sag_threshold=power_sag_threshold,
        power_sag=power_sag,
        clock_drop=clock_drop,
        changes=changes,
        peak_drops=peak_drops,
        clock_samples=clock_samples,
        flat_power=flat_power,
        flat_clocks=flat_clocks,
        data_sufficient=data_sufficient,
        temperature_min=temp_min,
        temperature_max=temp_max,
        temperature_slope=temp_slope,
        temperature_source=temperature_source,
        temperature_count=len(temperatures),
    )

    return {
        "pre": pre,
        "trend": trend_samples,
        "power": power,
        "power_min": power_min,
        "power_max": power_max,
        "power_mean": power_mean,
        "power_slope": power_slope,
        "power_at_fault": power_at_fault,
        "baseline": baseline,
        "baseline_source": baseline_source,
        "power_drop": power_drop,
        "power_sag_threshold": power_sag_threshold,
        "power_sag": power_sag,
        "temperature_min": temp_min,
        "temperature_max": temp_max,
        "temperature_slope": temp_slope,
        "temperature_source": temperature_source,
        "temperature_count": len(temperatures),
        "changes": changes,
        "peak_drops": peak_drops,
        "clock_samples": clock_samples,
        "clocks_changed": clocks_changed,
        "clock_drop": clock_drop,
        "flat_power": flat_power,
        "flat_clocks": flat_clocks,
        "data_sufficient": data_sufficient,
        "hint": hint,
    }


def _fmt(value, digits=3, signed=False):
    if value is None:
        return "unknown"
    return f"{value:+.{digits}f}" if signed else f"{value:.{digits}f}"


def _classify_hint(**values):
    """Pick one of the four hints, or insufficient_evidence when they conflict."""
    anchor = values["anchor"]
    elapsed_s = max(0.0, anchor - values["start_epoch"])
    elapsed_min = elapsed_s / 60.0

    lines = [
        f"elapsed={elapsed_min:.2f} min ({elapsed_s:.1f} s) from first sample "
        f"to fault",
    ]
    if values["power_values"]:
        lines.append(
            "power_w: n={} min={} mean={} max={} slope={} W/s "
            "baseline={} W ({}) drop={} W".format(
                len(values["power_values"]),
                _fmt(values["power_min"]),
                _fmt(values["power_mean"]),
                _fmt(values["power_max"]),
                _fmt(values["power_slope"], signed=True),
                _fmt(values["baseline"]),
                values["baseline_source"],
                _fmt(values["power_drop"]),
            ))
    else:
        lines.append("power_w: no numeric samples in the trend window")
    if values["temperature_count"]:
        lines.append(
            "temperature: source={} n={} min={} C max={} C slope={} C/s".format(
                values["temperature_source"],
                values["temperature_count"],
                _fmt(values["temperature_min"], 1),
                _fmt(values["temperature_max"], 1),
                _fmt(values["temperature_slope"], signed=True),
            ))
    else:
        lines.append("temperature: no numeric samples in the trend window")
    lines.append(
        "clocks: samples={} changed_domains={} change_events={} "
        "drop_events={}".format(
            values["clock_samples"],
            "unknown" if values["clock_samples"] == 0 else
            str(count_changed_domains(values["changes"])),
            len(values["changes"]),
            len([c for c in values["changes"]
                 if c["pct"] is not None and c["pct"] <= -5.0])
            + len(values["peak_drops"]),
        ))

    for change in values["changes"][:8]:
        lines.append(
            "  clock ts={} domain={} {} -> {} Hz ({})".format(
                change["ts"], change["domain"], int(change["before"]),
                int(change["after"]),
                "unknown" if change["pct"] is None
                else f"{change['pct']:+.2f}%"))
    for drop in values["peak_drops"][:8]:
        lines.append(
            "  clock peak-to-last domain={} peak={} last={} Hz ({:+.2f}%)".format(
                drop["domain"], int(drop["before"]), int(drop["after"]),
                drop["pct"]))

    if values["power_sag"] and values["clock_drop"]:
        name = "insufficient_evidence"
        lines.append(
            "conflict: power_sag={} (drop={} W >= threshold={} W) and "
            "clock_drop={} both fired".format(
                "yes", _fmt(values["power_drop"]),
                _fmt(values["power_sag_threshold"]), "yes"))
        lines.append(
            "neither signal can be ranked from this capture; do not choose "
            "one by eye")
    elif values["power_sag"]:
        name = "power_sag_before_fault"
        lines.append(
            "observation: power fell from baseline {} W to min {} W in the "
            "trend window (drop {} W, slope {} W/s)".format(
                _fmt(values["baseline"]), _fmt(values["power_min"]),
                _fmt(values["power_drop"]),
                _fmt(values["power_slope"], signed=True)))
    elif values["clock_drop"]:
        name = "clock_drop_before_fault"
        drops = [c for c in values["changes"]
                 if c["pct"] is not None and c["pct"] <= -5.0]
        if drops:
            first = drops[0]
            lines.append(
                "observation: {} clock fell {} -> {} Hz ({:+.2f}%) at {}".format(
                    first["domain"], int(first["before"]), int(first["after"]),
                    first["pct"], first["ts"]))
        else:
            first = values["peak_drops"][0]
            lines.append(
                "observation: {} clock peaked at {} Hz and was {} Hz at the "
                "fault ({:+.2f}%)".format(
                    first["domain"], int(first["before"]),
                    int(first["after"]), first["pct"]))
    elif values["flat_power"] and values["flat_clocks"]:
        name = "flat_power_and_clocks"
        lines.append(
            "observation: power held within {} W (min {} W, max {} W, "
            "slope {} W/s) and no clock domain changed in the trend "
            "window".format(
                _fmt(values["power_max"] - values["power_min"]),
                _fmt(values["power_min"]), _fmt(values["power_max"]),
                _fmt(values["power_slope"], signed=True)))
    elif not values["data_sufficient"]:
        name = "fault_after_minutes"
        lines.append(
            "observation: the fault arrived after {:.2f} min; pre-fault "
            "power/clock data were insufficient for a shape hint "
            "(power samples={}, clock samples={})".format(
                elapsed_min, len(values["power_values"]),
                values["clock_samples"]))
    else:
        name = "insufficient_evidence"
        lines.append(
            "observation: power and clocks were neither a clear sag/drop "
            "nor flat (power range={} W, slope={} W/s, change_events={})".format(
                _fmt(values["power_max"] - values["power_min"])
                if values["power_max"] is not None
                and values["power_min"] is not None else "unknown",
                _fmt(values["power_slope"], signed=True),
                len(values["changes"])))

    lines.append(
        "This is a hint, not a verdict. It describes the capture; it does "
        "not identify a cause or prove a component is faulty.")
    return {"name": name, "lines": lines}


# ---------------------------------------------------------------------------
# Report
# ---------------------------------------------------------------------------

def _fmt_ts(epoch):
    return iso_utc(epoch) if isinstance(epoch, (int, float)) else "-"


def _firmware(samples):
    for sample in samples:
        info = sample.get("ps5_info")
        if isinstance(info, dict) and info.get("firmware"):
            return info["firmware"]
    return None


def observed_interval(samples):
    epochs = sorted(sample["epoch"] for sample in samples
                    if isinstance(sample.get("epoch"), (int, float)))
    deltas = [later - earlier for earlier, later in zip(epochs, epochs[1:])
              if later > earlier]
    if not deltas:
        return None
    deltas.sort()
    return deltas[len(deltas) // 2]


def _table_rows(samples, anchor, fault):
    rows = []
    if not samples:
        return rows
    marked = None
    for sample in samples:
        if sample["epoch"] <= anchor + _EPS:
            marked = sample
    for sample in samples:
        game = sample_game(sample)
        cpu, _ = sample_temperature(sample)
        hottest = sample_max_temperature(sample)
        clock = sample_max_clock(sample)
        fan = numeric(sample.get(METRICS_FAN))
        cpu_usage = sample.get(METRICS_CPU)
        if isinstance(cpu_usage, dict):
            cpu_usage = next(iter(cpu_usage.values()), None)
        cpu_usage = numeric(cpu_usage)
        mark = "*" if fault is not None and sample is marked else " "
        rows.append(
            "{} {} {:>9} {:>9} {:>9} {:>7} {:>7} {:>13} {:>4}".format(
                sample["ts"],
                mark,
                _fmt(sample_power(sample)),
                "-" if cpu is None else f"{cpu:.1f}",
                "-" if hottest is None else f"{hottest:.1f}",
                _fmt(fan),
                _fmt(cpu_usage),
                "-" if clock is None else str(int(clock)),
                "-" if game is None else str(game),
            ))
    return rows


def _machine_line(fault, analysis, details):
    if fault:
        kind = fault["kind"]
        code = fault.get("code", "unknown")
    else:
        kind = "none"
        code = "none"
    vas = []
    for detail in details:
        if detail.get("va") and detail["va"] not in vas:
            vas.append(detail["va"])
    clocks = analysis["clocks_changed"]
    return (
        f"fault={kind} code={code} va={','.join(vas) if vas else '-'} "
        f"power_at_fault={_fmt(analysis['power_at_fault'])} "
        f"power_min_10s={_fmt(analysis['power_min'])} "
        f"temp_slope={_fmt(analysis['temperature_slope'], signed=True)} "
        f"clocks_changed={'unknown' if clocks is None else clocks}"
    )


def build_report(samples, klog_entries, fault, start_epoch, end_epoch,
                 host, metrics_port, klog_port, bracket, trend,
                 no_fault_reason="run deadline reached", source="live"):
    samples = sorted(samples, key=lambda sample: sample["epoch"])
    anchor = fault["at"] if fault else (
        samples[-1]["epoch"] if samples else end_epoch)
    interval = observed_interval(samples)
    analysis = analyse(samples, anchor, start_epoch, bracket, trend)
    if fault:
        block_lines = [entry["text"] for entry in
                       select_klog_block(klog_entries, fault, bracket)]
        details = parse_fault_details(block_lines)
    else:
        block_lines = []
        details = []

    lines = [
        "fault-recorder report",
        f"source={source}",
        f"host={host}",
        f"metrics=http://{host}:{metrics_port}/metrics",
        f"klog={host}:{klog_port}",
        f"started={_fmt_ts(start_epoch)}",
        f"ended={_fmt_ts(end_epoch)}",
        f"duration_s={max(0.0, end_epoch - start_epoch):.3f}",
        f"samples={len(samples)}",
        f"klog_lines={len(klog_entries)}",
    ]
    if interval is not None:
        lines.append(f"interval_s={interval:.3f}")
    firmware = _firmware(samples)
    if firmware:
        lines.append(f"firmware={firmware}")
    lines.append("")

    lines.extend(["Fault", "-----"])
    if fault:
        lines.append("observed=yes")
        lines.append(f"kind={fault['kind']}")
        lines.append(f"code={fault.get('code', 'unknown')}")
        lines.append(f"at={_fmt_ts(anchor)} (epoch={anchor:.3f})")
        lines.append(
            f"bracket={_fmt_ts(anchor - bracket)} .. "
            f"{_fmt_ts(anchor + bracket)} (+/-{bracket:g} s)")
        detail = fault.get("detail") or ""
        if detail:
            lines.append(f"detail={detail}")
        if fault.get("line"):
            lines.append(f"klog_match={fault['line']}")
        if fault["kind"] == "game_running_stop":
            lines.append(
                "note=ps5_game_running 1 -> 0 is a trigger, not proof that "
                "the title crashed; confirm the dialog or klog before "
                "calling it a fault")
        elif fault["kind"] == "console_unreachable":
            lines.append(
                "note=this records that the console stopped answering; it "
                "does not say why")
    else:
        lines.append("observed=no")
        lines.append(f"reason={no_fault_reason}")
        lines.append("detail=no ps5_game_running 1 -> 0 and no matching klog "
                     "line were observed")
    lines.append("")

    sampling = f"~{interval:g} s/poll" if interval is not None else "1 Hz nominal"
    if fault:
        lines.append(f"Pre-fault table ({bracket:g} s before fault, "
                     f"{sampling})")
    else:
        lines.append(f"Last {bracket:g} s of the run (no fault observed, "
                     f"{sampling})")
    lines.append(
        "ts                        m  power_w   temp_cpu  temp_max  fan     "
        "cpu      clock_max_hz game")
    rows = _table_rows(analysis["pre"], anchor, fault)
    if rows:
        lines.extend(rows)
    else:
        lines.append("(no samples in window)")
    lines.append("")

    trend_label = ("before fault" if fault else "before the end")
    lines.extend([f"Derived trends (last {trend:g} s {trend_label})", "-----"])
    if analysis["power"]:
        lines.append(
            "power_w: n={} min={} mean={} max={} slope={} W/s".format(
                len(analysis["power"]),
                _fmt(analysis["power_min"]),
                _fmt(analysis["power_mean"]),
                _fmt(analysis["power_max"]),
                _fmt(analysis["power_slope"], signed=True)))
        lines.append(
            "power baseline: value={} W source={} drop_to_min={} W "
            "sag_threshold={} W".format(
                _fmt(analysis["baseline"]), analysis["baseline_source"],
                _fmt(analysis["power_drop"]),
                _fmt(analysis["power_sag_threshold"])))
    else:
        lines.append("power_w: no numeric samples")
    if analysis["temperature_count"]:
        lines.append(
            "temperature: source={} n={} min={} C max={} C slope={} C/s".format(
                analysis["temperature_source"],
                analysis["temperature_count"],
                _fmt(analysis["temperature_min"], 1),
                _fmt(analysis["temperature_max"], 1),
                _fmt(analysis["temperature_slope"], signed=True)))
    else:
        lines.append("temperature: no numeric samples")
    lines.append(
        "clock changes: samples={} changed_domains={} events={}".format(
            analysis["clock_samples"],
            "unknown" if analysis["clocks_changed"] is None
            else analysis["clocks_changed"],
            len(analysis["changes"])))
    for change in analysis["changes"][:20]:
        lines.append(
            "  ts={} domain={} {} -> {} Hz ({})".format(
                change["ts"], change["domain"], int(change["before"]),
                int(change["after"]),
                "unknown" if change["pct"] is None
                else f"{change['pct']:+.2f}%"))
    for drop in analysis["peak_drops"][:20]:
        lines.append(
            "  peak-to-last domain={} peak={} last={} Hz ({:+.2f}%) at {}".format(
                drop["domain"], int(drop["before"]), int(drop["after"]),
                drop["pct"], drop["ts"]))
    if not analysis["changes"] and not analysis["peak_drops"]:
        lines.append("  (no clock change observed in the trend window)")
    lines.append("")

    lines.extend(["Fault VAs (parsed from the klog block)", "-----"])
    if details:
        for detail in details:
            lines.append(
                "va={} permission={} raw={} access={}".format(
                    detail.get("va") or "-",
                    detail.get("permission") or "-",
                    detail.get("raw") or "-",
                    detail.get("access") or "-"))
    else:
        lines.append(
            "none (no labelled va/permission/raw in the klog block)")
    codes = []
    for line in block_lines:
        token = match_fault_line(line)
        if token and token not in codes:
            codes.append(token)
    if codes:
        lines.append("klog_fault_codes=" + ",".join(codes))
    lines.append("")

    lines.extend(["Hints (observations, not verdicts)", "-----"])
    if fault:
        lines.append(f"hint={analysis['hint']['name']}")
        for line in analysis["hint"]["lines"]:
            lines.append(f"  {line}")
    else:
        lines.append("hint=none")
        lines.append("  no fault was observed, so no power/clock hint is "
                     "produced")
    lines.append("")

    lines.append(_machine_line(fault, analysis, details))
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------
# Live collection
# ---------------------------------------------------------------------------

def fetch_metrics(host, port, timeout):
    url = f"http://{host}:{port}/metrics"
    opener = urlrequest.build_opener(urlrequest.ProxyHandler({}))
    with opener.open(url, timeout=timeout) as response:
        body = response.read()
        charset = response.headers.get_content_charset() or "utf-8"
    return body.decode(charset, errors="replace")


def create_capture_dir(root, epoch):
    os.makedirs(root, exist_ok=True)
    base = "fault-" + datetime.fromtimestamp(
        epoch, timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    candidate = os.path.join(root, base)
    suffix = 2
    while True:
        try:
            os.makedirs(candidate)
            return candidate
        except FileExistsError:
            candidate = os.path.join(root, f"{base}-{suffix}")
            suffix += 1


def write_text_atomic(path, text):
    temporary = path + ".tmp"
    with open(temporary, "w", encoding="utf-8") as handle:
        handle.write(text)
        handle.flush()
        os.fsync(handle.fileno())
    os.replace(temporary, path)


class KlogStream(threading.Thread):
    """Read :3232 continuously and write one timestamped line at a time."""

    def __init__(self, host, port, path, stop_event, wake, events,
                 append_timeline):
        super().__init__(name="klog-stream", daemon=True)
        self.host = host
        self.port = port
        self.path = path
        self.stop_event = stop_event
        self.wake = wake
        self.events = events
        self.append_timeline = append_timeline
        self.line_count = 0

    def _write(self, handle, text, epoch=None):
        epoch = time.time() if epoch is None else epoch
        prefix = iso_utc(epoch)
        handle.write(f"{prefix} {text}\n")
        handle.flush()
        self.line_count += 1
        return prefix

    def _comment(self, handle, text):
        self._write(handle, f"# recorder: {text}")

    def _emit(self, handle, text, epoch=None):
        epoch = time.time() if epoch is None else epoch
        prefix = self._write(handle, text, epoch)
        token = match_fault_line(text)
        if token:
            event = {
                "kind": "klog_match",
                "at": epoch,
                "ts": prefix,
                "code": token,
                "line": text,
                "detail": "matching klog line",
            }
            self.events.put(event)
            self.append_timeline({
                "ts": prefix,
                "epoch": epoch,
                "event": "fault",
                "fault_kind": "klog_match",
                "code": token,
                "line": text,
            })
            self.wake.set()

    def run(self):
        try:
            handle = open(self.path, "a", encoding="utf-8", buffering=1)
        except OSError as exc:
            print(f"fault-recorder: cannot open klog log: {exc}",
                  file=sys.stderr)
            return

        with handle:
            while not self.stop_event.is_set():
                sock = None
                try:
                    sock = socket.create_connection(
                        (self.host, self.port), timeout=5.0)
                    sock.settimeout(1.0)
                    self._comment(handle, f"connected to {self.host}:"
                                          f"{self.port}")
                    buffer = b""
                    while not self.stop_event.is_set():
                        try:
                            chunk = sock.recv(65536)
                        except socket.timeout:
                            continue
                        except OSError:
                            break
                        if not chunk:
                            break
                        buffer += chunk
                        while b"\n" in buffer:
                            raw, buffer = buffer.split(b"\n", 1)
                            self._emit(
                                handle,
                                raw.decode("utf-8", "replace").rstrip("\r"))
                    if buffer and not self.stop_event.is_set():
                        self._emit(handle,
                                   buffer.decode("utf-8",
                                                 "replace").rstrip("\r"))
                except OSError as exc:
                    if not self.stop_event.is_set():
                        self._comment(handle, f"klog connect failed: {exc}")
                finally:
                    if sock is not None:
                        try:
                            sock.close()
                        except OSError:
                            pass
                if not self.stop_event.is_set():
                    self.stop_event.wait(2.0)


class Recorder:
    def __init__(self, args):
        self.args = args
        self.stop_event = threading.Event()
        self.wake = threading.Event()
        self.events = queue.Queue()
        self.timeline_lock = threading.Lock()
        self.timeline_handle = None
        self.klog_thread = None
        self.signal_name = None

    def _on_signal(self, signum, _frame):
        self.signal_name = signal.Signals(signum).name
        self.stop_event.set()
        self.wake.set()

    def append(self, record):
        with self.timeline_lock:
            if self.timeline_handle is None:
                return
            self.timeline_handle.write(
                json.dumps(record, sort_keys=True, separators=(",", ":"),
                           ensure_ascii=False) + "\n")
            self.timeline_handle.flush()

    def _pop_event(self):
        try:
            return self.events.get_nowait()
        except queue.Empty:
            return None

    def _fault_from_klog(self, event):
        return {
            "kind": "klog_match",
            "at": event["at"],
            "ts": event["ts"],
            "code": event["code"],
            "line": event.get("line"),
            "detail": "matching klog line",
        }

    def run(self):
        args = self.args
        signal.signal(signal.SIGINT, self._on_signal)
        signal.signal(signal.SIGTERM, self._on_signal)

        try:
            first_text = fetch_metrics(args.host, args.metrics_port,
                                       args.http_timeout)
        except (urlerror.URLError, OSError, ValueError) as exc:
            print(f"fault-recorder: exporter unreachable at "
                  f"http://{args.host}:{args.metrics_port}/metrics: {exc}",
                  file=sys.stderr)
            print("fault-recorder: nothing recorded; no capture directory "
                  "was written", file=sys.stderr)
            return 2

        start_epoch = time.time()
        sample = sample_from_metrics(first_text, start_epoch)
        try:
            capture_dir = create_capture_dir(args.out, start_epoch)
        except OSError as exc:
            print(f"fault-recorder: cannot create capture directory: {exc}",
                  file=sys.stderr)
            return 1

        timeline_path = os.path.join(capture_dir, "timeline.jsonl")
        klog_path = os.path.join(capture_dir, "klog.log")
        report_path = os.path.join(capture_dir, "report.txt")
        try:
            self.timeline_handle = open(timeline_path, "a",
                                        encoding="utf-8", buffering=1)
        except OSError as exc:
            print(f"fault-recorder: cannot open timeline: {exc}",
                  file=sys.stderr)
            return 1

        self.append(sample)
        last_game = sample_game(sample)
        runs = []
        run_start = None
        run_powers = []
        if not args.no_klog:
            self.klog_thread = KlogStream(
                args.host, args.klog_port, klog_path, self.stop_event,
                self.wake, self.events, self.append)
            self.klog_thread.start()
        else:
            try:
                open(klog_path, "a", encoding="utf-8").close()
            except OSError:
                pass

        print(f"fault-recorder: recording {args.host} to {capture_dir} "
              f"(1 Hz metrics, klog "
              f"{'off' if args.no_klog else 'on'})",
              file=sys.stderr, flush=True)

        fault = None
        failures = 0
        first_failure = None
        last_error = ""
        end_epoch = start_epoch + args.seconds
        post_fault_until = None
        next_tick = time.monotonic() + args.interval

        while not self.stop_event.is_set():
            event = self._pop_event()
            if event is not None and fault is None:
                fault = self._fault_from_klog(event)
                post_fault_until = min(end_epoch, event["at"] + args.post_fault)

            if time.time() >= end_epoch:
                break
            if post_fault_until is not None and time.time() >= post_fault_until:
                break

            if time.monotonic() >= next_tick:
                try:
                    text = fetch_metrics(args.host, args.metrics_port,
                                         args.http_timeout)
                    epoch = time.time()
                    sample = sample_from_metrics(text, epoch)
                    self.append(sample)
                    failures = 0
                    first_failure = None
                    game = sample_game(sample)
                    if game is not None:
                        if game == 1 and run_start is None:
                            run_start = epoch
                            run_powers = []
                        if game == 1:
                            power_now = sample_power(sample)
                            if power_now is not None:
                                run_powers.append(power_now)
                        if (last_game == 1 and game == 0 and fault is None):
                            # A title closing is not a fault unless klog carried a
                            # crash record: that path sets fault above and ends the
                            # capture on its own (#68).
                            run = {
                                "start": iso_utc(run_start) if run_start else None,
                                "end": iso_utc(epoch),
                                "seconds": round(epoch - run_start, 1) if run_start else None,
                                "samples": len(run_powers),
                                "power_min": round(min(run_powers), 1) if run_powers else None,
                                "power_mean": round(sum(run_powers) / len(run_powers), 1) if run_powers else None,
                                "power_max": round(max(run_powers), 1) if run_powers else None,
                            }
                            runs.append(run)
                            run_start = None
                            run_powers = []
                            self.append({
                                "ts": iso_utc(epoch),
                                "epoch": epoch,
                                "event": "title_exit",
                                "detail": "ps5_game_running 1 -> 0, no crash record in klog",
                                "run": run,
                            })
                            print(f"fault-recorder: title exited after {run['seconds']}s "
                                  f"(power mean {run['power_mean']} W); still recording",
                                  file=sys.stderr, flush=True)
                            if args.exit_on_title_exit:
                                fault = {
                                    "kind": "game_running_stop",
                                    "at": epoch,
                                    "ts": iso_utc(epoch),
                                    "code": "game_running_1_to_0",
                                    "detail": "ps5_game_running 1 -> 0",
                                }
                                self.append({
                                    "ts": iso_utc(epoch),
                                    "epoch": epoch,
                                    "event": "fault",
                                    "fault_kind": "game_running_stop",
                                    "code": "game_running_1_to_0",
                                    "detail": "ps5_game_running 1 -> 0",
                                })
                                post_fault_until = min(
                                    end_epoch, epoch + args.post_fault)
                        last_game = game
                except (urlerror.URLError, OSError, ValueError) as exc:
                    now = time.time()
                    failures += 1
                    last_error = str(exc)
                    if first_failure is None:
                        first_failure = now
                    if (fault is None
                            and now - first_failure >=
                            args.unreachable_grace):
                        detail = (
                            f"{failures} consecutive metric poll failures "
                            f"over {now - first_failure:.1f} s; last error: "
                            f"{last_error}")
                        fault = {
                            "kind": "console_unreachable",
                            "at": now,
                            "ts": iso_utc(now),
                            "code": "console_unreachable",
                            "detail": detail,
                        }
                        self.append({
                            "ts": iso_utc(now),
                            "epoch": now,
                            "event": "console_unreachable",
                            "code": "console_unreachable",
                            "failures": failures,
                            "detail": detail,
                        })
                        post_fault_until = min(
                            end_epoch, now + args.post_fault)
                next_tick += args.interval
                if next_tick < time.monotonic():
                    next_tick = time.monotonic() + args.interval

            if post_fault_until is not None:
                remaining = min(0.1, max(0.0,
                                         post_fault_until - time.time()))
            else:
                remaining = min(0.1, max(0.0,
                                         next_tick - time.monotonic()))
            self.wake.wait(remaining)
            self.wake.clear()

        end_epoch = time.time()
        self.stop_event.set()
        self.wake.set()
        if self.klog_thread is not None:
            self.klog_thread.join(timeout=5.0)

        event = self._pop_event()
        if event is not None and fault is None:
            fault = self._fault_from_klog(event)

        try:
            self.timeline_handle.flush()
            os.fsync(self.timeline_handle.fileno())
        except (OSError, ValueError):
            pass
        if self.timeline_handle is not None:
            self.timeline_handle.close()

        samples, _ = read_timeline(timeline_path)
        klog_entries = read_klog(klog_path)
        if fault is None and self.signal_name is not None:
            reason = self.signal_name
        else:
            reason = "run deadline reached"

        report = build_report(
            samples, klog_entries, fault, start_epoch, end_epoch,
            args.host, args.metrics_port, args.klog_port,
            args.bracket, args.trend_window,
            no_fault_reason=reason, source="live")
        try:
            write_text_atomic(report_path, report)
        except OSError as exc:
            print(f"fault-recorder: cannot write report: {exc}",
                  file=sys.stderr)
            return 1

        print(f"fault-recorder: report written to {report_path}",
              file=sys.stderr, flush=True)
        print(report, end="")
        if fault is not None:
            if fault["kind"] == "console_unreachable":
                return 4
            return 0
        if self.signal_name == "SIGINT":
            return 130
        if self.signal_name == "SIGTERM":
            return 143
        return 0


# ---------------------------------------------------------------------------
# Replay
# ---------------------------------------------------------------------------

def replay(args):
    path = os.path.abspath(args.replay)
    if os.path.isdir(path):
        timeline_path = os.path.join(path, "timeline.jsonl")
        klog_path = os.path.join(path, "klog.log")
        out_dir = path
    else:
        timeline_path = path
        klog_path = os.path.join(os.path.dirname(path), "klog.log")
        out_dir = os.path.dirname(path) or "."

    try:
        samples, events = read_timeline(timeline_path)
    except OSError as exc:
        print(f"fault-recorder: cannot read timeline {timeline_path}: {exc}",
              file=sys.stderr)
        return 2
    klog_entries = read_klog(klog_path)
    if not samples and not events:
        print(f"fault-recorder: {timeline_path} has no samples or events",
              file=sys.stderr)
        return 2

    fault = infer_fault(samples, events, klog_entries)
    epochs = [record["epoch"] for record in samples]
    epochs += [event["epoch"] for event in events
               if isinstance(event.get("epoch"), (int, float))]
    if fault is not None:
        epochs.append(fault["at"])
    start_epoch = min(epochs) if epochs else time.time()
    end_epoch = max(epochs) if epochs else start_epoch
    report = build_report(
        samples, klog_entries, fault, start_epoch, end_epoch,
        args.host, args.metrics_port, args.klog_port,
        args.bracket, args.trend_window, source="replay",
        no_fault_reason="no fault signal in the saved timeline")
    report_path = os.path.join(out_dir, "report.txt")
    try:
        write_text_atomic(report_path, report)
    except OSError as exc:
        print(f"fault-recorder: cannot write report {report_path}: {exc}",
              file=sys.stderr)
        return 1
    print(f"fault-recorder: report written to {report_path}",
          file=sys.stderr, flush=True)
    print(report, end="")
    return 0


# ---------------------------------------------------------------------------
# Command line
# ---------------------------------------------------------------------------

def build_parser():
    parser = argparse.ArgumentParser(
        description="Record a real title crash from ps5-exporter and klogsrv.")
    parser.add_argument("--host", default="192.168.8.170",
                        help="console address (default 192.168.8.170)")
    parser.add_argument("--metrics-port", type=int, default=9100,
                        help="ps5-exporter port (default 9100)")
    parser.add_argument("--klog-port", type=int, default=3232,
                        help="klogsrv port (default 3232)")
    parser.add_argument("--interval", type=float, default=1.0,
                        help="metrics sampling interval in seconds (default 1)")
    parser.add_argument("--seconds", type=float, default=1800.0,
                        help="bounded run length in seconds (default 1800)")
    parser.add_argument("--out", default="captures",
                        help="capture root directory (default captures)")
    parser.add_argument("--bracket", type=float, default=30.0,
                        help="fault bracket half-width in seconds "
                             "(default 30)")
    parser.add_argument("--trend-window", type=float, default=10.0,
                        help="trend window in seconds (default 10)")
    parser.add_argument("--post-fault", type=float, default=2.0,
                        help="seconds to keep recording after a fault "
                             "(default 2)")
    parser.add_argument("--exit-on-title-exit", action="store_true",
                        help="stop at the first title exit (pre-#68); "
                             "by default a clean exit is recorded and "
                             "recording continues")
    parser.add_argument("--unreachable-grace", type=float, default=5.0,
                        help="consecutive exporter failures before "
                             "console_unreachable (default 5)")
    parser.add_argument("--http-timeout", type=float, default=2.0,
                        help="per-request exporter timeout (default 2)")
    parser.add_argument("--no-klog", action="store_true",
                        help="do not read :3232 (metrics-only capture)")
    parser.add_argument("--replay", metavar="TIMELINE",
                        help="analyse a saved timeline.jsonl or capture "
                             "directory and write report.txt; no console "
                             "contact")
    return parser


def validate(parser, args):
    if args.interval <= 0:
        parser.error("--interval must be greater than zero")
    if args.seconds <= 0:
        parser.error("--seconds must be greater than zero; runs are bounded")
    if args.bracket <= 0:
        parser.error("--bracket must be greater than zero")
    if args.trend_window <= 0:
        parser.error("--trend-window must be greater than zero")
    if args.post_fault < 0:
        parser.error("--post-fault must not be negative")
    if args.unreachable_grace < 0:
        parser.error("--unreachable-grace must not be negative")
    if args.http_timeout <= 0:
        parser.error("--http-timeout must be greater than zero")
    if not (0 < args.metrics_port < 65536):
        parser.error("--metrics-port must be a valid port")
    if not (0 < args.klog_port < 65536):
        parser.error("--klog-port must be a valid port")


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    validate(parser, args)
    if args.replay:
        return replay(args)
    return Recorder(args).run()


if __name__ == "__main__":
    sys.exit(main())
