#!/usr/bin/env python3
"""emc-report.py — decode and tally PS5 EMC error-log captures.

The console's embedded microcontroller keeps a ring buffer of "how the last
sessions ended". On a jailbroken console it is read over UART with the
checksummed `errlog NN` command (see tools/ in ps5debug) and commonly captured
as:

    errlog 00:0B
    OK 00000000 80800000 1C172528 81BF0005 10010000 2013 003E 2B25 17BE:17

After the status word each reply carries eight fields:

    1  shutdown / power reason code      <- decoded with data/emc-codes.json
    2  monotonic counter (decreases with age; newest entry first)
    3  EMC status word                   <- NOT the PS5 error-code space
    4  flags
    5  power-state word                  <- correlates with the shutdown class
    6..8 further state words

This tool decodes field 1, reports the field 1 / field 3 / field 5 pairing,
and makes no claim about the remaining words, which are not publicly decoded.

Usage:
    emc-report.py <capture.raw|dir> [...] [--codes data/emc-codes.json] [--json]

Exit codes: 0 ok, 2 a capture could not be read, 3 no decodable entries.
"""

from __future__ import annotations

import argparse
import collections
import json
import os
import re
import sys

ENTRY_RE = re.compile(
    r"OK\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s+"
    r"([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{8})\s+([0-9A-Fa-f]{4})\s+"
    r"([0-9A-Fa-f]{4})\s+([0-9A-Fa-f]{4})\s+([0-9A-Fa-f]{4})"
)

EMPTY = "FFFFFFFF"


def load_codes(path: str) -> dict[str, str]:
    with open(path, encoding="utf-8") as fh:
        blob = json.load(fh)
    table: dict[str, str] = {}
    for console in ("PlayStation5", "PlayStation4", "PlayStation3"):
        node = blob.get(console, {})
        for entry in node.get("ErrorCodes", []) if isinstance(node, dict) else []:
            ident = str(entry.get("ID", "")).upper()
            msg = entry.get("Message", "")
            if ident and ident not in table:
                table[ident] = msg
    return table


def parse_capture(path: str) -> list[dict[str, str]]:
    rows: list[dict[str, str]] = []
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = ENTRY_RE.search(line.strip())
            if not m:
                continue
            status, code, ctr, err, flags, f5, f6, f7, f8 = m.groups()
            rows.append(
                {
                    "status": status.upper(),
                    "code": code.upper(),
                    "counter": ctr.upper(),
                    "err": err.upper(),
                    "flags": flags.upper(),
                    "f5": f5.upper(),
                    "f6": f6.upper(),
                    "f7": f7.upper(),
                    "f8": f8.upper(),
                }
            )
    return rows


def describe(code: str, codes: dict[str, str]) -> str:
    if code == EMPTY:
        return "No Errors (empty slot)"
    return codes.get(code, "(code not in table)")


def report(captures: list[tuple[str, list[dict[str, str]]]], codes: dict[str, str]) -> dict:
    out: dict = {"captures": [], "totals": {}}
    all_rows: list[dict[str, str]] = []

    for name, rows in captures:
        live = [r for r in rows if r["code"] != EMPTY]
        all_rows.extend(live)
        by_code = collections.Counter(r["code"] for r in live)
        out["captures"].append(
            {
                "capture": name,
                "entries": len(rows),
                "non_empty": len(live),
                "reasons": [
                    {"code": c, "count": n, "description": describe(c, codes)}
                    for c, n in by_code.most_common()
                ],
            }
        )

    tot = collections.Counter(r["code"] for r in all_rows)
    out["totals"] = {
        "entries": len(all_rows),
        "reasons": [
            {"code": c, "count": n, "description": describe(c, codes)}
            for c, n in tot.most_common()
        ],
        "pairing": [
            {"reason": c, "status_word": e, "state_word": f5, "count": n,
             "description": describe(c, codes)}
            for (c, e, f5), n in collections.Counter(
                (r["code"], r["err"], r["f5"]) for r in all_rows
            ).most_common()
        ],
    }
    return out


def print_human(rep: dict, codes: dict[str, str]) -> None:
    for cap in rep["captures"]:
        print(f"\n== {cap['capture']}  ({cap['non_empty']} of {cap['entries']} slots used)")
        if not cap["reasons"]:
            print("   (no entries)")
        for r in cap["reasons"]:
            print(f"   {r['code']} x{r['count']:<3} {r['description']}")

    tot = rep["totals"]
    print(f"\n== totals across {len(rep['captures'])} capture(s): {tot['entries']} entries")
    for r in tot["reasons"]:
        print(f"   {r['code']} x{r['count']:<3} {r['description']}")

    print("\n== pairing (reason + EMC status word + power-state word)")
    for p in tot["pairing"]:
        print(
            f"   {p['reason']} + {p['status_word']} + {p['state_word']} x{p['count']:<3}"
            f" {p['description'][:70]}"
        )

    unknown = [r["code"] for r in tot["reasons"] if r["code"] not in codes]
    if unknown:
        print("\n   codes missing from the table: " + ", ".join(sorted(set(unknown))))
    print(
        "\nNote: fields 2-8 beyond the reason code are not publicly documented; this\n"
        "report decodes only the reason code and shows the pairings for correlation."
    )


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="Decode and tally PS5 EMC error-log captures.")
    ap.add_argument("paths", nargs="+", help="capture .raw files or directories")
    ap.add_argument("--codes", default=os.path.join(os.path.dirname(__file__), "..", "data", "emc-codes.json"),
                    help="error-code table (default: data/emc-codes.json)")
    ap.add_argument("--json", action="store_true", help="emit JSON instead of text")
    args = ap.parse_args(argv)

    if not os.path.exists(args.codes):
        print(f"emc-report.py: code table not found: {args.codes}", file=sys.stderr)
        return 2
    codes = load_codes(args.codes)

    files: list[str] = []
    for p in args.paths:
        if os.path.isdir(p):
            files.extend(
                sorted(os.path.join(p, f) for f in os.listdir(p) if f.endswith(".raw"))
            )
        elif os.path.exists(p):
            files.append(p)
        else:
            print(f"emc-report.py: not found: {p}", file=sys.stderr)
            return 2

    captures = []
    for f in files:
        try:
            captures.append((os.path.basename(f), parse_capture(f)))
        except OSError as exc:
            print(f"emc-report.py: cannot read {f}: {exc}", file=sys.stderr)
            return 2

    rep = report(captures, codes)
    if rep["totals"]["entries"] == 0:
        print("emc-report.py: no decodable entries", file=sys.stderr)
        return 3

    if args.json:
        print(json.dumps(rep, indent=1))
    else:
        print_human(rep, codes)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
