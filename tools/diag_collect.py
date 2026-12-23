#!/usr/bin/env python3
"""Keeps the reports as they arrive: the trial records of a diagnostic build (docs/modem-soft-start.md), or the first
days of a new version. Runs on a machine that reaches the MQTT broker.

Each report carries only the latest 16 trials: this appends every report seen on tele/e2008/state to a JSON-lines
file, reduced to the fields tools/diag_report.py needs and the number of trace points, never a position.

  diag_collect.py OUTPUT.jsonl [options of mosquitto_sub, -h 127.0.0.1 by default]

For a campaign, as a transient systemd unit that stops by itself:

  sudo systemd-run --unit=e2008-diag-collect --uid=$USER -p RuntimeMaxSec=2d \\
      /usr/bin/python3 -u ~/e2008-diag/diag_collect.py ~/e2008-diag/reports.jsonl

Then read the file with tools/diag_report.py.
"""
import json
import os
import subprocess
import sys

KEEP = ("fw", "ts", "boot", "rst", "brownouts", "resets", "bus", "loc", "vbat_mv", "link", "csq",
        "lte_stage", "lte_http", "lte_fails", "fails", "deadline_hits", "awake_ms", "chg", "chg_test_mv", "rescues",
        "gps_ms", "gps_used", "fix_age_s", "live", "live_crashes", "heap_kb", "rail_rest_s", "rst_step", "rst_rest_s",
        "retry_1min", "retry_1min_failed", "rail_topup", "dg")


def main(argv):
    if len(argv) < 2:
        sys.exit("usage: diag_collect.py OUTPUT.jsonl [mosquitto_sub options]")
    os.umask(0o077)
    cmd = ["mosquitto_sub", *(argv[2:] or ["-h", "127.0.0.1"]), "-t", "tele/e2008/state"]
    with open(argv[1], "a", buffering=1, encoding="utf-8") as out, \
            subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True, bufsize=1) as sub:
        for line in sub.stdout:
            try:
                rep = json.loads(line)
            except ValueError:
                continue
            if isinstance(rep, dict):
                kept = {k: rep[k] for k in KEEP if k in rep}
                kept["trk_n"] = len(rep.get("trk") or [])
                out.write(json.dumps(kept, separators=(",", ":")) + "\n")
    return sub.returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv))
