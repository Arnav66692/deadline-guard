#!/usr/bin/env python3
"""Bar 2: the C forward pass must match numpy within 1 unit on 1,000 random inputs.

Also checks the C goal schedule matches Python exactly, since driver and candidate rely on it.

    python3 nn/check_c.py --run results/nn-<id>  [--versions 3,4,5]
"""
import argparse
import json
import pathlib
import subprocess
import tempfile

import numpy as np

import train

ROOT = pathlib.Path(__file__).resolve().parent.parent


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", required=True)
    ap.add_argument("--versions", default="1,2")
    args = ap.parse_args()
    run = pathlib.Path(args.run)
    w = np.load(run / "weights.npz")
    versions = [int(v) for v in args.versions.split(",")]
    nets = {v: {k: w[f"v{v}_{k}"] for k in ("w1", "b1", "w2", "b2", "w3", "b3")} for v in versions}

    with tempfile.TemporaryDirectory() as tmp:
        exe = pathlib.Path(tmp) / "c_check"
        subprocess.run(["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'src'}",
                        "-o", str(exe), str(ROOT / "nn/c_check.c"), str(ROOT / "src/dg_nn.c"), "-lm"], check=True)
        rng = np.random.default_rng(7)
        cases, lines = [], []
        for i in range(1000):
            v = versions[i % len(versions)]
            pose = rng.integers(-1000, 1001, 4)
            g = rng.integers(-900, 901, 4)
            cases.append((v, pose, g))
            lines.append(f"{v} " + " ".join(map(str, pose)) + " " + " ".join(map(str, g)))
        goal_cases = [(int(rng.integers(0, 2 ** 32)), int(rng.integers(0, 2 ** 40))) for _ in range(1000)]
        lines += [f"goal {s} {f}" for s, f in goal_cases]
        out = subprocess.run([str(exe)], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True)
    rows = [list(map(int, r.split())) for r in out.stdout.strip().splitlines()]

    worst, over = 0, 0
    for (v, pose, g), c in zip(cases, rows[:1000]):
        diff = int(np.max(np.abs(train.nn_move(nets[v], pose, g) - np.array(c))))
        worst = max(worst, diff)
        over += diff > 1
    goal_mismatch = sum(list(train.goal(s, f)) != c for (s, f), c in zip(goal_cases, rows[1000:]))
    passed = over == 0 and goal_mismatch == 0 and len(rows) == 2000
    report = {"cases": 1000, "worst_diff": worst, "over_1": over, "goal_cases": 1000,
              "goal_mismatch": goal_mismatch, "bar2_pass": passed}
    (run / "bar2.json").write_text(json.dumps(report, indent=2))
    print(f"worst difference {worst}, cases over 1 unit {over}, goal mismatches {goal_mismatch}")
    print("BAR 2 " + ("PASS" if passed else "FAIL"))


if __name__ == "__main__":
    main()
