#!/usr/bin/env bash
# Host test for tools/emc-report.py — decodes a fixture capture with no console
# and no UART. Pins the parts that matter for evidence: the reason codes, the
# pairing table, the "do not over-claim" wording, and the exit codes.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
TOOL="$ROOT/tools/emc-report.py"
CODES="$ROOT/data/emc-codes.json"
FIXTURE="$SCRIPT_DIR/fixtures/emc/example.raw"

fail() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
pass() { printf 'emc-report: %s OK\n' "$*"; }

[[ -f "$TOOL" ]] || fail "tools/emc-report.py missing"
[[ -f "$CODES" ]] || fail "data/emc-codes.json missing"
[[ -f "$FIXTURE" ]] || fail "fixture capture missing"

out="$(python3 "$TOOL" "$FIXTURE")"

# The fixture is the 2026-12-07 capture: six APU halts and two kernel panics.
grep -q "80C00140 x6" <<<"$out" || fail "expected six APU-halt entries"
grep -q "APU Halt (No Response)" <<<"$out" || fail "APU-halt reason not decoded"
grep -q "80800000 x2" <<<"$out" || fail "expected two kernel-panic entries"
grep -q "Kernel Panic Shutdown" <<<"$out" || fail "kernel-panic reason not decoded"

# Pairing must be reported, and the empty slot must not be counted as a reason.
grep -q "80C00140 + 15000005 + 217B" <<<"$out" || fail "pairing line missing"
grep -q "FFFFFFFF x" <<<"$out" && fail "empty slot counted as a shutdown reason"

# The tool must state its limits rather than implying it decoded every field.
grep -q "not publicly documented" <<<"$out" || fail "limits note missing from output"
pass "decoding and pairing"

# JSON mode is machine-readable and carries the same totals.
json="$(python3 "$TOOL" "$FIXTURE" --json)"
python3 - "$json" <<'PY' || exit 1
import json, sys
blob = json.loads(sys.argv[1])
tot = blob["totals"]
assert tot["entries"] == 8, tot["entries"]
codes = {r["code"]: r["count"] for r in tot["reasons"]}
assert codes.get("80C00140") == 6, codes
assert codes.get("80800000") == 2, codes
assert any(p["reason"] == "80C00140" and p["status_word"] == "15000005" for p in tot["pairing"])
PY
pass "json output"

# Exit codes: missing path is 2, an undecodable capture is 3.
if python3 "$TOOL" /nonexistent/capture.raw >/dev/null 2>&1; then
    fail "missing path should exit non-zero"
else
    [[ $? -eq 2 ]] || fail "missing path should exit 2"
fi

tmp="$(mktemp)"
printf 'errlog 00:00\nNG E0000004:4E\n' >"$tmp"
if python3 "$TOOL" "$tmp" >/dev/null 2>&1; then
    fail "undecodable capture should exit non-zero"
else
    [[ $? -eq 3 ]] || fail "undecodable capture should exit 3"
fi
rm -f "$tmp"
pass "exit codes"

printf 'emc-report: all checks passed\n'
