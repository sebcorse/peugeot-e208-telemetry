#!/usr/bin/env python3
"""Prints the 4G trial records of a diagnostic build (docs/modem-soft-start.md).

  tools/diag_report.py          the latest report, retained on the MQTT broker (tele/e2008/state)
  tools/diag_report.py --all    every report kept by tools/diag_collect.py on the server, merged
  tools/diag_report.py FILE     a saved report, or a JSON-lines file of them; '-' reads stdin

Several reports are merged (the latest version of each record wins) and summed up per way of switching
on, brown-out level and off time. Only the "dg" records and a few fields are printed, never a position.
The first two read the server of tools/local.env (tools/local.env.example) over SSH.
"""
import datetime
import json
import pathlib
import shlex
import subprocess
import sys

# Order of lib/telemetry_core/diag_core.h, encode(). "v":3 is the current one; "v":2 has no soft start (four
# fields before `at`), "v":1 no GPS window either (two fields before `at`).
FIELDS_V1 = ["seq", "variant", "level", "off_s", "step", "reached", "outcome", "csq", "v_idle", "v_rail_min",
             "rail_min_us", "rail_samples", "v_switch_min", "v_settle", "v_boot", "v_reg", "v_pdp", "v_https",
             "cbc_mv", "http", "up_ds", "at"]
FIELDS_V2 = FIELDS_V1[:-1] + ["v_gps", "gps_ds", "at"]
FIELDS_V3 = FIELDS_V2[:-1] + ["ramp_prog", "v_ramp_min", "ramp_min_prog", "ramp_end", "at"]
SOFT_ZERO = {"ramp_prog": 0, "v_ramp_min": 0, "ramp_min_prog": 0, "ramp_end": 0}
VARIANTS = {0: "base", 1: "retry", 2: "sleep", 3: "buck", 4: "80MHz", 5: "away", 6: "ramp", 7: "pulses"}
RAMP, PULSES = 6, 7
RAMP_NO_RMT, RAMP_TIMEOUT = 0xFFFF, 0xFFFE
LEVELS_V = {0: "2.43", 1: "2.48", 2: "2.58", 3: "2.62", 4: "2.67", 5: "2.70", 6: "2.77", 7: "2.80"}
STEPS = {0: "-", 1: "uart", 2: "rail-on", 3: "settle", 4: "pwrkey", 5: "boot", 6: "sim", 7: "setup",
         8: "register", 9: "pdp", 10: "https", 11: "ota", 12: "power-off", 13: "rail-off", 14: "gps-search"}
OUTCOMES = {0: "open", 1: "sent", 2: "FAILED", 3: "BROWN-OUT", 4: "CRASH", 5: "deadline", 6: "restart",
            7: "reset"}
CONTEXT = ("fw", "boot", "rst", "brownouts", "resets", "bus", "loc", "vbat_mv", "link", "csq")
RAIL_ON = 2


def server(command, timeout):
    """Output of a command on the server of tools/local.env; {NAME} is replaced by its setting."""
    path = pathlib.Path(__file__).with_name("local.env")
    if not path.exists():
        sys.exit("tools/local.env missing: copy tools/local.env.example")
    conf = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        name, sep, value = line.partition("=")
        if sep and not name.lstrip().startswith("#"):
            conf[name.strip()] = " ".join(shlex.split(value))
    ssh = ["ssh", "-n", "-p", conf.get("SSH_PORT", "22"), "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=10",
           "-o", "ServerAliveCountMax=3", conf["SSH_HOST"]]
    return subprocess.run(ssh + [command.format(**conf)], capture_output=True, text=True, timeout=timeout).stdout


def reports_from(text):
    out = []
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("{"):
            try:
                rep = json.loads(line)
            except ValueError:
                continue
            if isinstance(rep, dict):
                out.append(rep)
    return out


def load(argv):
    if len(argv) > 1 and argv[1] == "--all":
        text = server("cat {DIAG_FILE}", 60)
    elif len(argv) > 1:
        text = sys.stdin.read() if argv[1] == "-" else open(argv[1], encoding="utf-8").read()
    else:
        text = server("timeout 6 mosquitto_sub {MQTT_OPTS} -t tele/e2008/state -C 1 -W 5", 30)
    reports = reports_from(text)
    if not reports:
        sys.exit("no report read")
    return reports


def merge(reports):
    """Records by (seq, start time): the same trial appears in several reports, the latest wins."""
    recs = {}
    for rep in reports:
        dg = rep.get("dg")
        if not isinstance(dg, dict):
            continue
        for raw in dg.get("r", []):
            if not isinstance(raw, list):
                continue
            if len(raw) == len(FIELDS_V3):
                r = dict(zip(FIELDS_V3, raw))
            elif len(raw) == len(FIELDS_V2):
                r = dict(zip(FIELDS_V2, raw), **SOFT_ZERO)
            elif len(raw) == len(FIELDS_V1):
                r = dict(zip(FIELDS_V1, raw), v_gps=0, gps_ds=0, **SOFT_ZERO)
            else:
                continue
            recs[(r["seq"], r["at"])] = r
    return sorted(recs.values(), key=lambda r: (r["at"], r["seq"]))


def mv(v):
    return "-" if not v else str(v)


def clock(ts):
    return datetime.datetime.fromtimestamp(ts).strftime("%d/%m %H:%M") if ts else "-"


def off_class(off_s):
    if off_s < 0:
        return "?"
    if off_s <= 30:
        return "<30s"
    if off_s <= 90:
        return "1min"
    if off_s <= 150:
        return "2min"
    if off_s <= 450:
        return "3-7min"
    if off_s <= 900:
        return "10min"
    return ">15min"


def verdict(r):
    """Trip: brown-out during the switch-on at a raised level (a measure). Others as recorded."""
    if r["outcome"] == 3 and r["step"] == RAIL_ON and r["level"] > 0:
        return "trip"
    return OUTCOMES.get(r["outcome"], str(r["outcome"]))


def soft_cut(r):
    """The trial stopped during its soft start (before the final edge), which never ended."""
    return r["variant"] in (RAMP, PULSES) and r["step"] == RAIL_ON and r["outcome"] != 0 and r["ramp_end"] == 0


def where(r):
    """Where a trial stopped: its step, or 'soft' during a soft start."""
    return "soft" if soft_cut(r) else STEPS.get(r["step"], r["step"])


def soft(r):
    """Soft start: 'done 199.9 min 3990@90.1' (ms; lowest 18650 in mV at ms), 'cut 52.3' (ms, a reset
    during it); pulses: 'done', 'cut #2' (the pulse begun last), lowest after pulse #n."""
    if r["variant"] not in (RAMP, PULSES):
        return "-"
    end, prog = r["ramp_end"], r["ramp_prog"]
    if r["variant"] == RAMP:
        if end == RAMP_NO_RMT:
            return "no RMT"
        state = "STOPPED" if end == RAMP_TIMEOUT else (f"done {end / 10:.1f}" if end else f"cut {prog / 10:.1f}")
        low = f" min {r['v_ramp_min']}@{r['ramp_min_prog'] / 10:.1f}" if r["v_ramp_min"] else ""
    else:
        state = "done" if end else f"cut #{prog}"
        low = f" min {r['v_ramp_min']}@#{r['ramp_min_prog']}" if r["v_ramp_min"] else ""
    return state + low


def gps(r):
    """Position search: '12.3' s with a fix, 'none 60.0' without, '-' when there was none."""
    d = r["gps_ds"]
    if not d:
        return "-"
    return f"{d / 10:.1f}" if d > 0 else f"none {-d / 10:.1f}"


def table(recs):
    print("  #  variant thr V   off s  outcome    step       reached    idle  soft start                 "
          "rail min@us/n     switch settle  boot   reg   pdp https modem csq http  up s  gps s      v gps  start")
    for r in recs:
        off = "?" if r["off_s"] < 0 else str(r["off_s"])
        rail = "-" if not r["v_rail_min"] else f"{r['v_rail_min']}@{r['rail_min_us']}/{r['rail_samples']}"
        csq = "-" if r["csq"] == 99 else str(r["csq"])
        up = "-" if not r["up_ds"] else f"{r['up_ds'] / 10:.1f}"
        print(f"{r['seq']:>3}  {VARIANTS.get(r['variant'], r['variant']):<7} {LEVELS_V.get(r['level'], '?'):>5} "
              f"{off:>7}  {verdict(r):<10} {where(r):<10} "
              f"{STEPS.get(r['reached'], r['reached']):<9} {mv(r['v_idle']):>5}  {soft(r):<26} {rail:<16} "
              f"{mv(r['v_switch_min']):>6} {mv(r['v_settle']):>6} {mv(r['v_boot']):>5} {mv(r['v_reg']):>5} "
              f"{mv(r['v_pdp']):>5} {mv(r['v_https']):>5} {mv(r['cbc_mv']):>5} {csq:>3} {r['http'] or '-':>4} "
              f"{up:>5}  {gps(r):<9} {mv(r['v_gps']):>6}  {clock(r['at'])}")


def summary(recs):
    groups = {}
    for r in recs:
        if r["outcome"] == 0:
            continue                                   # still open: no verdict yet
        key = (r["variant"], r["level"], off_class(r["off_s"]))
        g = groups.setdefault(key, {})
        v = verdict(r)
        if v not in ("sent", "trip"):                  # where it stopped: soft start, switch-on, GPS, 4G...
            v = f"{v}@{where(r)}"
        g[v] = g.get(v, 0) + 1
    if not groups:
        return
    print("\nper way of switching on, level and off time (closed trials):")
    print("  variant thr V  off     n  sent  trip  other")
    for (variant, level, off) in sorted(groups):
        g = groups[(variant, level, off)]
        n = sum(g.values())
        other = ", ".join(f"{k} {c}" for k, c in sorted(g.items()) if k not in ("sent", "trip"))
        print(f"  {VARIANTS.get(variant, variant):<7} {LEVELS_V.get(level, '?'):>5}  {off:<5} {n:>3} "
              f"{g.get('sent', 0):>5} {g.get('trip', 0):>5}  {other}")


def main(argv):
    reports = load(argv)
    last = reports[-1]
    ctx = " ".join(f"{k}={last[k]}" for k in CONTEXT if k in last)
    print(f"{len(reports)} report(s); latest of {clock(last.get('ts'))} (box clock): {ctx}")
    dg = last.get("dg")
    if isinstance(dg, dict):
        print(f"trials done {dg.get('done')}, resets with the modem started {dg.get('cuts')}, "
              f"trials left {dg.get('left')}")
    recs = merge(reports)
    if not recs:
        print("no trial records")
        return
    table(recs)
    summary(recs)
    print("\nvoltages in mV (the 18650 through the board's divider; modem: its own AT+CBC); '-': not reached.")
    print("trip: brown-out at the switch-on at a raised level (the dip went below it); the modem had not "
          "started.")
    print("buck: a brown-out at rail-on with samples (n) above 0 came at the hand-back to the cell.")
    print("away: the away cycle at home, switch-on for the GPS window, position search (gps s: time to the "
          "fix, 'none': no fix), then 4G on the rail left on; retry: the 4G alone at once after a failure.")
    print("ramp, pulses: the away cycle, its switch-on preceded by a soft start: ramp = 12.5 ns "
          "IO12 pulses, the period shrinking from 400 to 5 us over 200 ms; pulses = LilyGO issue #61's 2, 5, "
          "10, 20, 20 us, 60 ms apart. '@soft': the brown-out came during the soft start, '@rail-on' at the "
          "final edge after it.")


if __name__ == "__main__":
    main(sys.argv)
