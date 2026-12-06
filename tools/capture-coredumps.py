#!/usr/bin/env python3
"""Watch the console for coredumps and copy them the moment they exist.

Coredumps are deleted quickly, and a deleted entry can still linger in a
directory's raw dirent block, so discovering them later is unreliable. Poll the
directory and copy at first sight.

    tools/capture-coredumps.py --host 192.168.8.170 --seconds 900

Requires an FTP server that supports directory listing (ftpsrv v1.16-ng does;
v0.22 does not). Files land in captures/<dump-dir>/, one directory each.
"""
import argparse
import io
import os
import sys
import time
from datetime import datetime, timezone
from ftplib import FTP, error_perm, error_temp

ROOT = "/devlog/system/sce_coredumps.0"


def connect(host, port, user, password):
    f = FTP()
    f.connect(host, port, timeout=10)
    f.login(user, password)
    return f


def listing(ftp, path):
    """Names in a directory, or [] if it vanished between calls."""
    try:
        ftp.cwd(path)
        return [n for n in ftp.nlst() if n not in (".", "..")]
    except (error_perm, error_temp, OSError):
        return []


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--host", default="192.168.8.170")
    ap.add_argument("--port", type=int, default=2121)
    ap.add_argument("--user", default="anonymous")
    ap.add_argument("--password", default="x@x")
    ap.add_argument("--seconds", type=float, default=900)
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--out", default="captures")
    ap.add_argument("--with-video", action="store_true",
                    help="also fetch the -crash-video.webm (screen recording, no fault data)")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    ftp = connect(args.host, args.port, args.user, args.password)
    print(f"watching {ROOT} on {args.host}:{args.port} every {args.interval:g}s "
          f"for {args.seconds:g}s", flush=True)

    done, end = set(), time.time() + args.seconds
    while time.time() < end:
        for d in listing(ftp, ROOT):
            if d in done:
                continue
            files = listing(ftp, f"{ROOT}/{d}")
            if not files:
                continue                      # vanished between listing and cwd
            dest = os.path.join(args.out, d)
            os.makedirs(dest, exist_ok=True)
            got = 0
            for name in files:
                if name.endswith(".webm") and not args.with_video:
                    continue
                if not name.endswith((".prosperodmp", ".txt", ".json", ".log")):
                    continue
                try:
                    with open(os.path.join(dest, name), "wb") as fh:
                        ftp.retrbinary(f"RETR {ROOT}/{d}/{name}", fh.write)
                    got += 1
                except (error_perm, error_temp, OSError) as e:
                    print(f"  ! {d}/{name}: {e}", flush=True)
            if got:
                done.add(d)
                stamp = datetime.now(timezone.utc).strftime("%H:%M:%SZ")
                print(f"[{stamp}] captured {d}: {got} file(s) -> {dest}", flush=True)
        time.sleep(args.interval)

    print(f"done; {len(done)} dump director{'y' if len(done) == 1 else 'ies'} captured")
    ftp.quit()
    return 0


if __name__ == "__main__":
    sys.exit(main())
