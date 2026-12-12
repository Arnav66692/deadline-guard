# Runbook: QNX 8.0 in QEMU from an Apple Silicon Mac

QNX SDP 8.0 doesn't run on macOS or ARM hosts, so the host tools run in an x86_64 Docker container. The SDP and the activated license live on a Docker volume named `qnx-home`.

## One-time setup

1. Get the free QNX 8.0 non-commercial license (qnx.com/getqnx) and download the QNX Software Center installer for Linux.
2. Install the SDP headless into the volume: `tools/qnx-docker/install.sh`. It finds the newest `qnx-setup-*-linux.run` in `~/Downloads` and asks for your myQNX login and license key in hidden prompts. Nothing is saved to the repo.
3. Build the host image: `docker build -t qnx-host --platform linux/amd64 -f tools/qnx-docker/host.Dockerfile tools/qnx-docker` (Ubuntu 24.04 plus make, file, cpio, openssh-client).
4. Install QEMU on the Mac: `brew install qemu`.

Start Docker with a timeout, since a plain launch can leave its VM down:

```bash
perl -e 'alarm shift; exec @ARGV' 200 docker desktop start --timeout 180
```

Stop Docker again before long QEMU runs. They compete for memory.

## Secure demo

Build the programs and enforcing image with QNX SDP 8.0, then start the guest and console.

```bash
scripts/qnx.sh secure
scripts/demo.sh --secure
```

Open [the console](http://127.0.0.1:8765/?present). Kill the AI to observe backup frames and SLM recovery. To reproduce the exam verdicts, run the good candidate and then the frozen candidate. The frozen candidate returns commands on time and fails the progress check. Stop the guest and console with Ctrl-C.

## Images

| Command | Image | Use |
|---|---|---|
| `scripts/qnx.sh image` | `build/vm` | Plain image with ssh |
| `scripts/qnx.sh gen` | `build/vm-gen` | Security policy learning mode (`--secpol=open`) |
| `scripts/qnx.sh secure` | `build/vm-sec` | Enforces `config/secpol.pol` |

SDP 8.0's image template copies `sshd-session` but not `sshd-auth`, so sshd exits at boot. `scripts/build-in-container.sh` adds it back with an image snippet and restarts sshd once the system is up.

## Plain run

```bash
scripts/qnx.sh image && scripts/qnx.sh start && scripts/qnx.sh push && scripts/qnx.sh guard
scripts/qnx.sh ssh 'cd /tmp/dg && ./dg_torture --trials 100 --fault kill,hang,late,hog,bad --out /tmp/dg/results/RUN1'
scripts/qnx.sh fetch RUN1
scripts/qnx.sh stop
```

Use a new run id every time. `fetch` refuses to overwrite an existing results folder.

## Enforced security policy

```bash
IMG=vm-sec scripts/qnx.sh start && scripts/qnx.sh push && scripts/qnx.sh guard-secure
scripts/qnx.sh ssh 'on -T dg_torture_t /tmp/dg/dg_torture --trials 100 --policy-type dg_policy_t --out /tmp/dg/results/SEC1'
```

With the enforcing guest and actuator running, try the same actuator open under the AI type and the authorized supervisor type.

```bash
scripts/qnx.sh ssh 'on -T dg_torture_t /proc/boot/on -T dg_policy_t /tmp/dg/dg_policy --try-actuator 100'
scripts/qnx.sh ssh 'on -T dg_supervisor_t /tmp/dg/dg_policy --try-actuator 100'
```

The Dec 10 QEMU run reported `opened: 0` under the AI type and `opened: 100` under the supervisor type. Check the JSON count. This probe returns status 1 when any open succeeds. A direct root-shell probe was also denied by the enforcing image.

## SLM restart

```bash
scripts/qnx.sh ssh 'cd /tmp/dg; nohup on -T dg_slm_t /system/bin/slm -n /dev/slm-dg -R 600/min -s all -x all /tmp/dg/slm-policy-typed.xml >slm.log 2>&1 </dev/null & sleep 3'
scripts/qnx.sh ssh 'on -T dg_torture_t /tmp/dg/dg_torture --trials 50 --fault slm --out /tmp/dg/results/SLM1'
```

## Supervisor death

```bash
scripts/qnx.sh ssh 'cd /tmp/dg && ./dg_torture --trials 50 --fault supervisor --out /tmp/dg/results/SUP1'
```

Under the enforced policy this also needs the torture type to be allowed to start `dg_supervisor_t`, which the current policy doesn't grant. Relearn the policy with `gen` first.

## Changing the code under the enforced policy

The policy only allows what was seen during learning. After any change that opens new paths or channels, rebuild `gen`, exercise everything under its type, read the policy with `ssh ... cat /dev/secpolgenerate/policy` (scp won't copy it correctly), remove test-only types, then rebuild `secure`.

## Gotchas

- Keep long guest commands detached (`nohup ... >file 2>&1 </dev/null &`) or ssh waits on them.
- QEMU's temporary overlay and swap can eat several GB of host disk during long runs. Watch `df -h ~` and stop QEMU when done.
- QEMU uses TCG on Apple Silicon, so guest timing depends on how busy the Mac is. Close heavy apps before timing runs.
