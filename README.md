# Deadline Guard

A supervisor prototype for QNX OS 8.0 that checks actions from an unreliable robot policy and issues HOLD or STOP commands when actions are missing or late. The current policy is a fault-injecting stand-in, and the actuator is simulated. Real-time performance and physical stopping are not established.

Work in progress for the QNX Global Hackathon. See `src/` for the four programs: `dg_supervisor`, `dg_actuator`, `dg_policy` (a stand-in AI with fault injection) and `dg_torture`.

## Build and test

Pure logic, on any host:

```bash
cc -std=c11 -Isrc tests/test_core.c src/dg_core.c -o /tmp/dg_test_core && /tmp/dg_test_core
```

QNX target, with the QNX SDP 8.0 on a Docker volume `qnx-home` and QEMU on the host:

```bash
scripts/qnx.sh image
scripts/qnx.sh start
scripts/qnx.sh push
scripts/qnx.sh guard
scripts/qnx.sh ssh 'cd /tmp/dg && ./dg_torture --trials 1000'
```
