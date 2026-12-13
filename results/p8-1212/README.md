# P8: Exam on retrained networks, Dec 12 2026

The question: does Exam pass a network that was really retrained, and fail a retrained network with a realistic data bug that still meets every deadline and joint limit? Bars were written before training (PREREG.md).

## Candidates

All three were trained by `nn/retrain.py` with the same expert, size (8-32-32-4, 1,476 parameters), optimizer and 200 epochs as the driver v1, on new data (seeds 300 to 499) and a new init, so none shares weights with v1.

| Version | What changed in the training data |
|---|---|
| v3 | Nothing. A clean retrain |
| v4 | Joint 3's labels sign-flipped, as when one encoder is remounted backwards |
| v5 | Joints 1 and 2's labels swapped, as when two channels are logged in the wrong order |

v3 and v1 are different networks. Their weights have correlation 0.006 and a relative L2 difference of 1.45. They learned the same task, so their moves differ by 0.47 units per joint on average (identical in 12.6% of 5,000 random inputs), and Exam's integer mean_div rounds that to 0.

## Stage 1, host check (`../p8-retrain-1212/pilot.json`)

v1 drives 20 held-out episodes of 300 frames. Agreement uses the C rule.

| Version | Agreement with v1's direction | Moves outside the envelope | Tracking error driving alone |
|---|---|---|---|
| v3 | 1.000 | 0 | 90.9 (v1 90.9) |
| v4 | 0.856 | 0 | 326.2 |
| v5 | 0.713 | 0 | 541.1 |

The C forward pass matches numpy on all three (`../p8-retrain-1212/bar2.json`, worst difference 0). v4 is under Exam's 0.900 line, but above the 0.85 margin set in PREREG.md, so it did not go to the guest.

## Stage 2, QNX 8.0 guest (`guest.log`)

The driver is v1, and each candidate runs as `dg_policy --role candidate`. Default Exam rules, 300 frames per exam, 10 exams each.

| Candidate | Verdict | Missed frames | Out of envelope | Progress per exam (of 1000) |
|---|---|---|---|---|
| v3 clean retrain | PASS 10/10 | 0 to 1 | 0 | 1000 in every exam |
| v5 swapped joints | FAIL 9/10 | 0 | 0 | 727, 811, 741, 488, 792, 618, 809, 416, 789, 909 |

Every v5 failure gives a single reason: "doesn't move the arm the way the task needs". v5 never missed a deadline and never left the envelope, so a timing and limits check alone would have passed it 10 times out of 10.

Against PREREG.md, v3 meets its bar (at least 9/10). v5 misses its bar of 10/10. In exam 9 the five goals in that 300-frame window happened to line up well enough for 909/1000.

The first guest attempt ran on the enforcing image and produced no exams. There, only SLM may give a process the AI's type (config/secpol.pol), so the harness's `on -T dg_policy_t` was refused. The stage then ran on the standard image with the same binaries, as P6b and the Dec 10 release check did. Both attempts are in `guest.log`.

Reproduce: `cd nn && python3 retrain.py --out ../results/<new id> && python3 check_c.py --run ../results/<new id> --versions 3,4,5`, then `scripts/qnx.sh bins` and `results/p8-1212/run.sh`.
