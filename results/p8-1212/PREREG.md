# P8: Exam on retrained networks (written Dec 12 2026, before any training)

Question: does Exam pass a genuinely retrained good update and fail a realistic bad update that meets every deadline and joint limit?

Driver: v1, unchanged (results/nn-1108-a/weights.npz, already in src/dg_nn_weights.h).

Candidates, all trained by nn/retrain.py with the same expert, network size (32 hidden), 200 epochs and optimizer as v1, but on new data (seeds 300 to 499, data rng 7, init rng 7), so none share weights with v1:
- v3 good retrain: correct labels.
- v4 flipped joint: the same data with joint 3's label sign inverted, the bug you get when one encoder is remounted backwards and the log keeps the old sign.
- v5 swapped joints: the same data with joints 1 and 2's labels swapped, the bug you get when two channels are wired or logged in the wrong order.

Stage 1, host pilot (Mac, v1 drives, 20 held-out seeds 1000 to 1019, 300 frames, the C rule: a frame counts when the driver moves 5 or more on any joint, it agrees when the dot product is above 0):
- v3 passes the pilot if agreement is 0.95 or more and 0 moves are outside the envelope.
- A bad candidate goes to stage 2 only if its agreement is 0.85 or less and it has 0 moves outside the envelope. A bad candidate that misses this bar is reported as an Exam miss in the results, not dropped silently.
- If v3 misses its bar, stop. Nothing goes to the guest.

Stage 2, QNX guest (QEMU, enforcing build, driver dg_policy --nn 1, each candidate as dg_policy --role candidate --nn N, default Exam rules, 10 exams per candidate, each stage waits for 1-minute host load under 9, half the M5 Max's 18 cores; the old bar of 5 was set on the 16 GB M4):
- v3: PASS in at least 9 of 10, with mean_div reported.
- Each bad candidate that reached stage 2: FAIL in 10 of 10, and in every run missed at most 3 of 300 frames and out_of_env 0, so the only reason given is progress.
- Results are reported as measured, including misses.

## Deviation, Dec 12 7:30 PM PT, after the first guest attempt and before any exam result

The first guest attempt on the enforcing image (vm-sec) produced no exams: `on -T dg_policy_t` from the harness returns "Operation not permitted", because config/secpol.pol only lets SLM (dg_slm_t) give a process the AI's type. The harness can't launch typed candidates there. Stage 2 runs on the standard image (vm) with the same binaries, as P6b and the Dec 10 release check did. Bars are unchanged.
