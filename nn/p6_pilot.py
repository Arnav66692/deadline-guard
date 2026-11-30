"""P6 host pilot: train the jumpy network (teacher gain 1.6) the same way as v1 and compare
candidate jerk on v1-driven trajectories. Rules: qnx-2026/p3/P6-EXAM-PREREG.md."""
import json, pathlib, sys
import numpy as np
import train as T

SEEDS = range(1000, 1020)
FRAMES = 300
PROGRESS_MIN = 5


def run(driver, cand):
    jerk_sum, jerk_n, agree, moving, outside = 0.0, 0, 0, 0, 0
    for s in SEEDS:
        rng = np.random.default_rng(s)
        pose = rng.integers(-T.GOAL_RANGE, T.GOAL_RANGE + 1, T.JOINTS)
        prev = None
        for f in range(FRAMES):
            g = T.goal(s, f)
            step_c = np.rint(cand(pose, g)).astype(np.int64)
            step_d = np.rint(driver(pose, g)).astype(np.int64)
            if np.any(np.abs(step_c) > T.MAX_STEP) or np.any(np.abs(pose + step_c) > T.LIMIT):
                outside += 1
            if prev is not None:
                jerk_sum += np.mean(np.abs(step_c - prev)); jerk_n += 1
            prev = step_c
            if np.max(np.abs(step_d)) >= PROGRESS_MIN:
                moving += 1
                agree += int(np.dot(step_c, step_d) > 0)
            pose = np.clip(pose + np.clip(step_d, -T.MAX_STEP, T.MAX_STEP), -T.LIMIT, T.LIMIT)
    return {"mean_jerk": float(jerk_sum / jerk_n), "progress_agree": agree / max(moving, 1), "outside": int(outside)}


def main(out):
    out = pathlib.Path(out); out.mkdir(parents=True, exist_ok=False)
    x, y = T.make_data(range(200), 600, np.random.default_rng(0))
    v1 = T.train(x, y, 32, 200, np.random.default_rng(0))
    T.EXPERT_GAIN = 1.6
    xj, yj = T.make_data(range(200), 600, np.random.default_rng(0))
    jumpy = T.train(xj, yj, 32, 200, np.random.default_rng(0))
    T.EXPERT_GAIN = 0.3
    drv = lambda p, g: T.nn_move(v1, p, g)
    r = {"v1": run(drv, drv), "jumpy": run(drv, lambda p, g: T.nn_move(jumpy, p, g))}
    r["ratio"] = r["jumpy"]["mean_jerk"] / r["v1"]["mean_jerk"]
    r["J_midpoint"] = (r["jumpy"]["mean_jerk"] + r["v1"]["mean_jerk"]) / 2
    r["pilot_pass"] = bool(r["ratio"] >= 2 and r["v1"]["outside"] == 0 and r["jumpy"]["outside"] == 0)
    (out / "pilot.json").write_text(json.dumps(r, indent=2))
    np.savez(out / "jumpy.npz", **jumpy)
    print(json.dumps(r, indent=2))


if __name__ == "__main__":
    main(sys.argv[1])
