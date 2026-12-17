#!/usr/bin/env python3
"""Prints the crashed thread of macOS crash reports (.ips) of roost's binaries.

Usage: macos_crash_summary.py REPORTS_DIR [COPY_TO]

macOS has no gdb step like Linux's: QtTest prints no stack there. ReportCrash
writes ~/Library/Logs/DiagnosticReports/<binary>-<date>.ips a few seconds after
a process dies of a signal, already symbolicated from the binary's symbol table
(file and line too when the build has -g). Only our binaries are taken: the
tests (*_test*), roost and roostd. A process that ctest kills on a timeout gets
no report: SIGKILL is not a crash.

Exit status is 0 always; the files that were found are copied to COPY_TO, for the
artifact.
"""
import fnmatch
import json
import os
import shutil
import sys

PATTERNS = ["*_test*.ips", "roost-*.ips", "roostd-*.ips"]


def Frame(frame, images):
    image = images[frame["imageIndex"]].get("name", "?") if "imageIndex" in frame else "?"
    symbol = frame.get("symbol", "<no symbol>").splitlines()[0]
    where = ""
    if "sourceFile" in frame:
        where = " (%s:%s)" % (frame["sourceFile"], frame.get("sourceLine", "?"))
    return "  %-28s %s +%s%s" % (image, symbol, frame.get("symbolLocation", frame.get("imageOffset", "?")), where)


def Summarize(path):
    with open(path, encoding="utf-8") as f:
        _, body = f.read().split("\n", 1)
    report = json.loads(body)
    images = report.get("usedImages", [])
    exc = report.get("exception", {})
    print("::group::crash report %s" % os.path.basename(path))
    print("%s pid %s: %s %s" % (report.get("procName"), report.get("pid"),
                                exc.get("type"), exc.get("signal")))
    threads = report.get("threads", [])
    crashed = report.get("faultingThread")
    for number, thread in enumerate(threads):
        if thread.get("triggered") or number == crashed:
            print("crashed thread %d:" % number)
            for frame in thread.get("frames", [])[:40]:
                print(Frame(frame, images))
    print("::endgroup::")


def main():
    reports, copy_to = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else None)
    names = sorted(n for n in os.listdir(reports)
                   if any(fnmatch.fnmatch(n, p) for p in PATTERNS))
    if not names:
        print("no crash reports of roost binaries in %s" % reports)
        return 0
    if copy_to:
        os.makedirs(copy_to, exist_ok=True)
    for name in names:
        path = os.path.join(reports, name)
        if copy_to:
            shutil.copy(path, copy_to)
        try:
            Summarize(path)
        except (ValueError, KeyError, OSError) as e:
            print("cannot read %s: %s" % (name, e))
    return 0


if __name__ == "__main__":
    sys.exit(main())
