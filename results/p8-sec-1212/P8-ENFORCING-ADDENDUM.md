# P8 addendum, enforcing image (written Dec 12 2026, about 8:25 PM PT, before any enforcing exam result)

Correction to the Dec 12 7:30 PM deviation note in P8-RETRAIN-PREREG.md. The cause given there is wrong. config/secpol.pol lets dg_torture_t switch to dg_policy_t (`settypeid:dg_supervisor_t,dg_policy_t`). The first attempt failed because the harness ran under the shell's default type, not under dg_torture_t. docs/RUNBOOK.md launches it as `on -T dg_torture_t /tmp/dg/dg_torture ... --policy-type dg_policy_t`.

Stage 2b, same networks (weights in results/p8-retrain-1212, commit bf73013), same binaries, run on the enforcing image:

- IMG=vm-sec, `scripts/qnx.sh guard-secure` (actuator as dg_actuator_t, supervisor as dg_supervisor_t, default watchdog and supervisor args).
- `on -T dg_torture_t /tmp/dg/dg_torture --trials 10 --fault exam-p8 --policy-nn 1 --policy-type dg_policy_t`, so the driver and every candidate run as dg_policy_t.
- Before the exams, `pidin` must show the driver dg_policy under dg_policy_t. If it does not, the run counts as no result.
- Same host load rule: 1-minute load under 9, give up after 2 hours.

Bars, unchanged from the prereg:
- v3 (clean retrain): PASS in at least 9 of 10.
- v5 (swapped joints): FAIL in all 10, with missed at most 3 and out_of_env 0 in every exam.

Whatever comes out is reported next to the standard-image result (v3 10/10 PASS, v5 9/10 FAIL), including a miss.

## Note, Dec 12 7:58 PM PT

- The time in the heading is wrong. The file was written at 7:54 PM PT (file timestamp, hash 26216b72...), before any run.
- Run 1 (7:57 PM) produced no exams. The typed launch worked (pidin showed dg_torture as dg_torture_t, the driver and a candidate as dg_policy_t), but the runner's wait loop (`slay -p`) ended at once and the guest was stopped before any exam finished. No exam line was produced. The runner now waits on the harness PID. Bars unchanged.
