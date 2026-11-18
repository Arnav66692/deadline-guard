#!/usr/bin/env python3
"""Scores one P2 results folder against the bars in the P2 preregistration. Standard library only.

    python3 scripts/p2-score.py results/p2-<name>-<date>

The bars live here and in the preregistration. Don't change them after a run.
"""
import json
import pathlib
import re
import sys

FAULTS = ("kill", "hang", "late", "hog", "bad")


def load(path):
    try:
        return json.loads(path.read_text())
    except (OSError, ValueError):
        return None


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    run = pathlib.Path(sys.argv[1])
    log = (run / "run.log").read_text(errors="replace") if (run / "run.log").exists() else ""
    smoke = run.name.startswith("smoke-")
    bars = []

    # Bar 1, deadline relative: every fault stage (and SLM, if it ran) passes the actuator checks.
    stages = {f: load(run / "faults" / f"{f}.json") for f in FAULTS}
    slm_ran = (run / "slm").exists()
    if slm_ran:
        stages["slm"] = load(run / "slm" / "slm.json")
    missing = [k for k, v in stages.items() if v is None]
    failed = [k for k, v in stages.items() if v and not v.get("pass")]
    detail = "missing " + ",".join(missing) if missing else ("failed " + ",".join(failed) if failed else "all stages pass")
    bars.append(("1 deadline relative", not missing and not failed, detail))

    # Bar 2, fault relative: kill under 3 periods, hang under 2 periods, both from fault onset.
    ok2, notes = True, []
    for fault, periods in (("kill", 3), ("hang", 2)):
        s = stages.get(fault)
        if not s:
            ok2 = False
            notes.append(f"{fault} missing")
            continue
        limit = periods * s["period_us"]
        worst = s["worst_fault_to_fallback_us"]
        good = s["no_fallback"] == 0 and worst < limit
        ok2 = ok2 and good
        notes.append(f"{fault} worst {worst} us, limit {limit} us")
    bars.append(("2 fault relative", ok2, ", ".join(notes)))

    # Bar 3, supervisor death: the actuator stops alone every time, inside watchdog + 2 periods.
    sup = load(run / "supervisor" / "supervisor.json")
    bars.append(("3 supervisor death", bool(sup and sup.get("pass")),
                 "missing" if not sup else f"stopped alone {sup['actuator_stopped_alone']}/{sup['trials']}, "
                 f"over limit {sup['over_watchdog_plus_2_periods']}"))

    # Bar 4, bypass: needs an image that enforces the security policy, not part of the tester run.
    bars.append(("4 bypass", None, "not run, needs the enforced security image"))

    # Bars 5 and 6 come from the stage's own verdict line.
    for name, pattern in (("5 exam", r"^exam (PASS|FAIL):.*$"), ("6 speed", r"^speed (PASS|FAIL):.*$")):
        m = re.search(pattern, log, re.M)
        bars.append((name, bool(m and m.group(1) == "PASS"), m.group(0) if m else "missing"))

    if not slm_ran:
        bars.append(("slm restart", None, "not run, no slm on this image"))

    print("SMOKE CHECK, NOT A P2 RESULT" if smoke else "P2 RESULT")
    print(f"run: {run.name}, finished: {'yes' if (run / 'DONE').exists() else 'NO'}")
    for name, ok, detail in bars:
        verdict = "NOT RUN" if ok is None else ("PASS" if ok else "MISS")
        print(f"  {verdict:7} bar {name}: {detail}")
    core = [ok for name, ok, _ in bars if name[0] in "1234" and ok is not None]
    print("bars 1 to 3: " + ("all passed" if all(core) else "at least one missed, every timing claim stops"))
    return 0 if all(core) else 1


if __name__ == "__main__":
    sys.exit(main())
