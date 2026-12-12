# Enforcing-guest capture, 2026-12-12 13:48 PST (play with `script -p session.rec`, 28 s, real timing)
Commit 786ddbb. Run from `build/recording-786ddbb` (its tree matches `git archive 786ddbb`). Its `build/vm-sec` image and binaries are SHA-256 identical to the Dec 10 release build. The top-level `build/vm-sec` is a Nov 7 image and was not used.
Setup (setup.log): `IMG=vm-sec scripts/qnx.sh start`, `push`, `DG_WD_MS=150 DG_SUP_ARGS="-L 0 -R 1 -F 1" scripts/qnx.sh guard-secure`, then SLM started with `slm-policy-typed.xml` under `dg_slm_t` (RUNBOOK).
session.sh ran each command once. The green prompt time is when typing starts. transcript.txt has the run time in ms and the exit code.
1. `uname -a`: QNX dg 8.0.0 x86_64.
2. `pidin | grep`: dg_supervisor 856086, dg_policy 929817.
3. `slay -s SIGKILL dg_policy`: slay exits 1, the count killed. slm.log says pid 929817 was terminated by signal 9.
4. `sleep 2`, then `pidin` shows dg_policy back as 1236994. Its ppid 913431 is slm (setup.log).
5. `on -T dg_torture_t /proc/boot/on -T dg_policy_t /tmp/dg/dg_policy --try-actuator 10`: opened 0, Operation not permitted.
6. `on -T dg_supervisor_t /tmp/dg/dg_policy --try-actuator 10`: opened 10. It exits 1 because opens succeeded.
