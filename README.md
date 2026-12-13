# Deadline Guard

Deadline Guard runs on QNX OS 8.0 and supervises the AI controller for a simulated robot arm. It checks each command against a 33 ms deadline and joint limits. When the AI fails, the guard can HOLD then STOP, or hand control to a bounded backup controller. The actuator has its own watchdog, and a QNX security policy blocks direct access from the AI.

In the Dec 10 release test, a frozen AI answered on time in all 300 frames, and Exam still failed it because it never moved the arm. A deadline monitor alone would have passed it ([release log](results/release-check-2026-12-10-786ddbb.log), line 233).

Exam also catches a real training bug, not just a scripted one. I retrained the network from scratch on new data: once cleanly, and once with joints 1 and 2's labels swapped, as if two channels were logged in the wrong order. With the security policy enforced and every candidate running under the AI's type, the clean retrain passed 10 of 10 exams and the buggy one failed 10 of 10 for not moving the arm the way the task needs. The buggy one stayed inside the joint limits and within Exam's timing rule in every run, so a timing and limits check would have passed it every time ([enforcing run](results/p8-sec-1212/README.md), [standard image run](results/p8-1212/README.md), where it failed 9 of 10).

On Dec 12 the same Exam ran again in one recorded take of the operator console on the enforcing guest. The good candidate passed, the frozen one failed with 0 of 300 deadlines missed, and after a kill, SLM restarted the AI as a new process that `pidin` lists as `dg_policy_t` ([live take](results/live-console-2026-12-12/README.md)).

Built for the QNX Global Hackathon, Robotics & Medical. The tested target is x86-64 QEMU with a simulated actuator. Physical braking and hardware timing remain unmeasured.

## Quick start

Run these commands after completing the [QNX SDP 8.0 and QEMU setup](docs/RUNBOOK.md#one-time-setup).

```bash
scripts/qnx.sh secure
scripts/demo.sh --secure
```

Open the [operator console](http://127.0.0.1:8765). Click **Kill the AI** to see the backup take over and SLM restart the policy. Then run **Exam a good candidate** and **Exam a frozen AI** to compare a pass with a failure for lack of movement. [Detailed checks](docs/RUNBOOK.md#enforced-security-policy) · [Dec 10 results](#latest-results)

## Two modes

**Guard mode** fences the AI while it drives. It also has a deadline-aware speed limit. The supervisor watches how much time the AI leaves before each deadline, and the closer it cuts it, the smaller the step it may take: full speed with 20 ms or more to spare, down to 20% at the 2 ms guard band, and straight to 20% after a missed frame. So the robot slows down while the AI is struggling, before it fails, not only after. It limits how far each command may move a joint. It isn't a model of braking distance or force, it's a simple rule that trades speed for timing margin.

**Exam mode** tests a new AI before it's allowed to drive. A candidate AI connects as an examinee and gets the same frame and the same view of the arm as the driving AI. Its moves are scored every frame and never reach the motors, and its security type can't reach the actuator either. After 300 frames it gets a report card that doesn't change afterwards: PASS, or FAIL with reasons (too many missed or late frames, moves outside the envelope, not moving the arm the way the task needs, or too few frames where it could be compared with the trusted AI at all). The guard never knows the task, so it judges progress from what it sees: whenever the trusted AI moves at least half a degree, the candidate has to move the same way in at least 90% of those frames. It doesn't have to copy the trusted AI, so a gentler or quicker model can pass and a frozen one fails. It's a screening test against the AI that's already trusted, not a proof that the new model is safe. This is for teams shipping new models to robots and vehicles over the air: the model has to pass on the real-time target before it touches the hardware.

## Why

Robots increasingly take their moves from AI models, and those models crash, freeze, answer late and sometimes answer nonsense. They are also too large and change too fast to safety-certify. The practical answer is to fence the AI in with something small that can be trusted. Deadline Guard is that fence, and it leans on what QNX does well: message passing with deadlines, strict priorities, process isolation and security policies.

## How it works

Five programs, each its own QNX process:

| Program | Role |
|---|---|
| `dg_status` | Read-only view of both logs for the operator console. |
| `dg_supervisor` | The only process allowed to command the actuator. Top priority, pinned to CPU 1 by default (`-c`, the actuator shares that core and the AI is left unpinned), memory locked. Checks every move against the frame deadline and the envelope, clamps moves that go out of bounds, and sends HOLD or STOP when a move is missing or late. STOP latches until an operator re-arm (SIGUSR1) or a new AI process's hello. A second AI can't take over while a healthy one is driving. A restarted supervisor starts from the arm's last pose in the actuator's log, not from zero. Each move carries the frame of the pose it was planned from, and a move planned from an older pose is refused. Every frame is labelled with why the guard stepped in (missed, guard band, stale input, limits, speed, latched, handoff) and what it did (pass, clamp, hold, stop). With `-R 1` it also checks stopping room: taking speed as the difference between the last two commands, the arm must be able to brake at 0.5 degrees per frame per frame and stop at least 1 degree before its end stop, or the move is clamped. With `-F 1`, a frame the AI can't drive goes to the guard's own trusted controller instead of HOLD: one careful step toward a stored safe pose (`-H`, the centre by default), through the same checks, and the AI drives again on its next good move. The guard never knows the task, so only the AI can make progress on it. There's no STOP latch for AI faults in this mode. |
| `dg_actuator` | The motor driver, as a QNX resource manager at `/dev/dg_arm0`. Logs every command with its own timestamp, and stops by itself if the supervisor goes silent. |
| `dg_policy` | The AI. With `--nn 1` a small neural network picks each move (`src/dg_nn.c`, weights from `nn/train.py`), without it a scripted stand-in does. Sends one move per frame, and can crash, hang, answer late, go out of bounds, hog the CPU, think slowly, drift, or try to bypass the supervisor, on command. Runs as the driver or as an exam candidate (`--role candidate`). |
| `dg_torture` | Breaks the AI on purpose, many times per fault, and checks the guard held, from both the supervisor's log and the actuator's own log. |

Joints are in units of 0.1 degree (`DG_UNITS_PER_DEGREE` in `src/dg_core.h`), named shoulder lift, shoulder turn, elbow and wrist. The default envelope in `dg_envelope_default` is plus or minus 100 degrees per joint and at most 5 degrees per 33 ms frame, about 150 degrees per second. That sits inside the limits of a common collaborative arm, the Universal Robots UR5e, whose datasheet lists plus or minus 360 degrees and 180 degrees per second on every joint ([UR5e datasheet](https://www.universal-robots.com/manuals/latest/en/datasheets/ur5e/), updated November 2026). A rehab arm would set a tighter envelope per patient, and the guard takes any envelope.

More detail in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## QNX features used, and where

| QNX feature | Where |
|---|---|
| Message passing with a named channel | `name_attach` in `src/dg_supervisor.c` `main`, `MsgSend` in `src/dg_policy.c` |
| Reply-blocked clients as a frame clock | `on_tick` and `on_action` in `src/dg_supervisor.c`: the AI stays blocked until the next frame, and its reply carries the frame it must answer |
| Timer pulses for deadlines | `arm_next` in `src/dg_supervisor.c` (one-shot at each absolute frame boundary) |
| Priority and CPU pinning | `dg_set_rt` and `dg_pin_cpu` (`ThreadCtl(_NTO_TCTL_RUNMASK)`) in `src/dg_os.h`. The supervisor's channel is created with `_NTO_CHF_FIXED_PRIORITY` and handed to `name_attach` through `dispatch_create_channel`, so the kernel never lends it the AI's lower priority while it handles a move. The `prio` stage checks the lowest priority it ever handled a message at |
| Resource manager | `src/dg_actuator.c`: `resmgr_attach`, `io_write` |
| Watchdog with a pulse and a timer | `pulse_attach`, `arm_watchdog` and `on_watchdog` in `src/dg_actuator.c` |
| Security policy (secpol) | `config/secpol.pol`: the AI's type `dg_policy_t` may connect only to `dg_supervisor_t`, and only `dg_supervisor_t` may connect to `dg_actuator_t`. `try_actuator` in `src/dg_policy.c` tests the bypass |
| System Launch and Monitor (SLM) | `config/slm-policy-typed.xml` restarts a dead AI under its security type. The supervisor trusts it again only after a clean hello |

## Build and run

You need QNX SDP 8.0 (free for non-commercial use through QNX Everywhere) on an x86_64 Linux host. On an Apple Silicon Mac it runs inside Docker. See [docs/RUNBOOK.md](docs/RUNBOOK.md).

Target: QNX OS 8.0, x86_64, in QEMU. Toolchain: `qcc -Vgcc_ntox86_64` from SDP 8.0. An aarch64 build (`qcc -Vgcc_ntoaarch64le`) is there for a Raspberry Pi but hasn't been run on one yet.

```bash
scripts/qnx.sh bins          # build with qcc
scripts/qnx.sh image         # QEMU image with ssh
scripts/qnx.sh start         # boot it
scripts/qnx.sh push          # copy the programs to /tmp/dg
scripts/qnx.sh guard         # start actuator and supervisor
scripts/qnx.sh ssh 'cd /tmp/dg && ./dg_torture --trials 100 --out /tmp/dg/results/run1'
scripts/qnx.sh fetch run1
```

On a Raspberry Pi 4 or 5 running QNX OS 8.0, build for ARM and point the same script at the board. Images and mutants are QEMU only.

```bash
ARCH=aarch64le scripts/qnx.sh bins
TARGET_HOST=<board ip> TARGET_PORT=22 ARCH=aarch64le scripts/qnx.sh push
TARGET_HOST=<board ip> TARGET_PORT=22 scripts/qnx.sh guard
```

The console takes the same `TARGET_HOST`, `TARGET_PORT`, `TARGET_USER` and `TARGET_KEY` settings.

### The neural network

`nn/train.py` trains the network with numpy on any laptop and writes `src/dg_nn_weights.h`. It learns from a simple controller that moves each joint 30% of the way to a goal pose, capped at 4.5 degrees, and the goal changes every 60 frames. `nn/check_c.py` checks the C forward pass against numpy. Both versions are in the header: `--nn 1` is the main model, `--nn 2` is the same network trained on a quarter of the data. `dg_torture --policy-nn 1` runs every stage with the network driving.

```bash
python3 nn/train.py --out results/nn-run1
python3 nn/check_c.py --run results/nn-run1
```

## Operator console

`scripts/demo.sh --secure` boots the enforced image, sets the actuator watchdog to 150 ms for QEMU (see Limits), starts the guard with SLM owning the AI, and opens a live console at `http://127.0.0.1:8765`. It shows the arm as commanded at the actuator, the last 300 frames (AI move, HOLD, STOP, actuator stopped alone), counters, and a plain-language log. A table shows why the guard stepped in and what it did, frame by frame since start. Open it as `http://127.0.0.1:8765/?present`, or press `p`, for presentation mode, which hides the measured timing numbers for recordings. Buttons kill, freeze, delay, slow down or corrupt the AI, hog both CPUs, try the bypass, kill or restart the supervisor, and run an exam on a good, bad or frozen candidate. The dashed arm shows the candidate’s proposed position.

The console reads `dg_status`, which maps the shared logs read-only and prints one JSON line every 50 ms. The server (`console/server.py`) is Python standard library only.

Host unit tests for the pure logic run anywhere:

```bash
cc -std=c11 -Isrc tests/test_core.c src/dg_core.c -o /tmp/dg_test_core && /tmp/dg_test_core
```

## Hazards and what handles each one

Written for the rehab-arm case: the AI moves a patient's arm through an exercise. Each row names the code that handles the hazard, the torture stage that checks it, and the broken build that proves the stage would notice if the handling were gone.

| What goes wrong | Hazard to the patient | What the guard does | Where | Test stage | Broken build it catches |
|---|---|---|---|---|---|
| AI crashes | Arm keeps going on its last command | At the frame deadline, HOLD then STOP, or with `-F 1` one careful step toward the safe pose | `on_tick`, `issue_fallback`, `trusted_pose` in `src/dg_supervisor.c` | `kill`, `simplex` | `no_fallback`, `no_simplex` |
| AI hangs | Same, with no crash to notice | Same, a missing move is a missing move | same | `hang`, `simplex` | `no_fallback`, `no_simplex` |
| AI answers late | A move meant for an earlier moment lands now | A move after the deadline minus the guard band is refused | `dg_action_in_time` in `src/dg_core.c` | `late`, `why` | `forward_stale` |
| AI plans from an old view of the arm | A move that fit where the arm was, not where it is | A move stamped with an older observation frame is refused | `on_action` in `src/dg_supervisor.c` | `why` | `no_fresh_check` |
| AI asks for too much | Joint pushed past a safe range or moved too fast | Clamped to the envelope and to one step from the last pose | `dg_envelope_apply` in `src/dg_core.c` | `bad`, `why` | `no_clamp` |
| AI drives fast toward an end stop | Arm can't brake in time | With `-R 1`, a move that leaves too little stopping room is cut back | `apply_room` in `src/dg_supervisor.c`, `jt_room_ok_kin` in `src/dg_joint.c` | `room` | `no_stop_room` |
| AI hogs the CPU | Guard starved, no fallback in time | Guard at top priority, pinned, on a fixed-priority channel | `dg_set_rt`, `dg_pin_cpu` in `src/dg_os.h`, `ChannelCreate` in `src/dg_supervisor.c` | `hog`, `prio` | `no_fixed_priority`, `low_priority` |
| AI slows down but stays on time | Big steps with no time left to correct them | Allowed step shrinks as the AI's slack shrinks | `dg_speed_permille` in `src/dg_core.c` | `speed` | none yet |
| Frozen AI wakes up after a STOP | Arm lurches back into motion on its own | STOP latches until an operator re-arms | `issue_fallback` and `on_action` in `src/dg_supervisor.c` | `latch` | `no_latch` |
| A second AI tries to drive | Two controllers fight over the arm | A new driver is refused while a healthy one is driving | the hello check in `main`, `src/dg_supervisor.c` | `latch` | `takeover` |
| AI tries to reach the motors directly | Every check above is skipped | The security policy only lets the guard's type connect to the motor driver | `config/secpol.pol`, `try_actuator` in `src/dg_policy.c` | secure-image bypass check | none |
| Guard itself dies | Nobody is checking the arm | Motor driver stops on its own when the guard goes quiet, and a restarted guard starts from the last pose the motor driver was commanded to | `on_watchdog` in `src/dg_actuator.c`, restart pose in `main`, `src/dg_supervisor.c` | `supervisor` | `no_restore` |
| A new model version is worse | Unsafe model reaches the patient after an update | Exam mode runs the candidate beside the driver and fails it before it gets the motors | `dg_exam_verdict` in `src/dg_core.c` | `exam` | none yet |
| Motor driver process dies or hangs | Nothing in software can stop the arm | Not handled here, see Limits | | | |

## How it is tested

- `dg_torture` stages: `kill`, `hang`, `late`, `hog`, `bad`, `slm`, `supervisor` (also checks that the replacement supervisor's first command is a legal step from where the arm stopped), `exam` (good candidates must pass, bad ones must fail with a reason), `latch` (a second driver is refused, STOP holds after the frozen AI wakes up, and the AI moves again only after a re-arm), `why` (late answers, moves planned from an old pose and out-of-bounds moves each get the right reason, and a clean drive stays under 1% interventions), `prio` (the lowest priority the supervisor ever handled a message at must be its own, never the AI's), `room` (an AI drives every joint at the nearer end stop, and with `-R 1` every command checked from the actuator's own log must leave stopping room), `simplex` (with `-F 1` the AI is frozen for 40 frames, the trusted controller must keep every joint heading to the safe pose with no HOLD or STOP, and the AI must drive again within 10 frames of waking), `timing` (where a frame's time goes: release, inference, handoff, guard to actuator, write return and slack, reported, not scored) and `speed` (the same AI thinking fast, then slowly, must be allowed smaller steps when slow). Each stage checks every frame from the actuator's own log: exactly one command per frame, on time, inside the envelope, and no unexpected watchdog stop. The run fails on any miss, and fails instead of hanging if the supervisor stops advancing.
- `tests/run_mutants.sh` builds deliberately broken supervisors (no clamping, no fallback, forwarding stale moves, no STOP latch, driver takeover, forgetting the pose on restart, no check for moves planned from an old pose, a stopping-room flag that does nothing, a trusted-controller flag that does nothing, an ordinary channel instead of a fixed-priority one, running below the AI's priority) and requires the torture run to catch every one. The real guard must pass the same stages.
- The security-policy test compares actuator access for the same binary under the AI and authorized supervisor types. [Reproduce the comparison](docs/RUNBOOK.md#enforced-security-policy).

### Latest results

Dec 10 release run on QNX 8.0 in x86-64 QEMU with a simulated actuator. These results measure the behavior of Deadline Guard on that target. [Tested source at `786ddbb`](https://github.com/Arnav66692/deadline-guard/tree/786ddbbea1edcf1ec7615c0708f7f615efcd2de5)

| Check | Observed result |
| --- | --- |
| AI killed, hung, late, out of bounds or hogging a CPU | 10/10 passed for each fault |
| Supervisor killed | The watchdog sent STOP in 10/10 trials. The replacement resumed from the last commanded pose. |
| Backup controller | 5/5 freeze trials moved toward the resting pose and returned control to the AI. |
| Actuator access and recovery | Under the enforced policy, the AI type opened the actuator 0/100 times and the supervisor-type control opened it 100/100 times. Backup commands preceded commands from the SLM-restarted AI. |
| Exam | The secure demo’s good candidate passed. The frozen candidate failed for lack of movement with zero missed frames. An out-of-envelope proposal after scoring left the finished verdict unchanged in the scripted check. |
| Stopping room | With the rule removed, 5/149 commands lacked stopping room. With it enabled, 0/149 did and the guard clamped six commands under the same simulated braking assumption. |
| Mutation sweep | Detected 12/12 broken variants. The combined reason-logging control failed and passed when rerun separately in a fresh guest. |

Two earlier QEMU runs provide additional coverage.

- Nov 28 full regression: `kill`, `hang`, `late`, `bad` 30 of 30 each, `supervisor` 10 of 10 with no restart jumps, `latch` 5 of 5, `simplex` 10 of 10, `room` 149 commands checked with none left without stopping room, `prio` lowest handled priority 100 (the supervisor's own).
- Nov 30 run on a quiet host: `exam` good 10 of 10 pass and bad 10 of 10 fail, all five `exam-subtle` cases right 10 of 10, `exam-p6` gentler candidate 10 of 10 pass (the old distance rule would have failed it 10 of 10), `exam-nn` v1 10 of 10, `hog` 30 of 30, and the mutation check caught 11 of 11 broken guards with both controls passing.

Most raw logs stay out of the repo (`results/` is gitignored). The Dec 10 release log, the Nov 30 progress-rule log and the Dec 12 recorded shell session are committed so the numbers above can be checked.

## Limits, said plainly

- The actuator is simulated. HOLD and STOP are commands in a log, not a physical brake.
- The freshness check trusts the frame number the AI stamps on its own move (`obs_frame`, checked in `on_action`). Deadlines use the guard's own clock and the pose the AI is shown comes from the guard, but an AI that lies about which frame it planned from could pass a move computed from old data. Fixing that means the guard checking the move against data the AI can't fake, for example a token it hands out with each frame.
- With the backup controller on (`-F 1`), an AI that is only sometimes late makes the arm switch back and forth. The AI gets the arm back on its very next good move, so an AI late on every third move switched between the AI and the backup 26 times in 80 frames, every trial (Nov 30, QEMU). Each command was safe, but on a rehab arm that back and forth is the jerky motion you don't want. A fix that waits for several good moves in a row before handing back is on the branch `dwell-p7`. Its test didn't pass cleanly (a bug in my own test stage, and a control run spoiled by host load), so it isn't in this build.
- Every check is per joint. There's no check in XYZ space, so a move that's on time and inside every joint limit could still send a link into the table or into another link. A coarse Cartesian check (forward kinematics and a cylinder per link) is the obvious next layer.
- QEMU is not a real-time platform. Timing behavior on real hardware is not established yet.
- A fault is only visible at a frame deadline, so the time from the fault itself to the fallback can be up to about three frames, not one.
- The envelope is hard-coded in `src/dg_core.c`.
- The network is small and learned from a simple controller, so it is a real learned policy, not a large or frontier model. It answers in well under a millisecond, so the Slow thinking button still adds the delay on purpose.
- The exam judges progress against the driving AI's direction, so a model that heads the right way but moves badly in some way the guard can't see would still pass. A planned smoothness rule was dropped because a deliberately jumpy network wasn't jerky enough to set its threshold from (qnx-2026/p3/P6-EXAM-PREREG.md). The second network (`--nn 2`) agrees with the first to within 0.1 degree, so the exam can't tell those two apart.
- If the actuator process itself dies, nothing here stops the motors. Real hardware needs its own fail-safe for that.
- If the actuator process itself hangs after taking a command, the supervisor's write waits until it answers. A kernel timeout (`TimerTimeout`) doesn't help here: a resource manager's channel has to acknowledge the unblock, and a hung one never does. The actuator's watchdog runs in that same process, so on a real board a hung actuator needs a hardware watchdog. Tried and measured on Nov 23, parked on the branch `write-timeout`.
- In QEMU the emulated CPU sometimes stalls for longer than the 70 ms watchdog when the host is busy, and the actuator then stops on its own even though the supervisor is fine. That errs toward stopping. So the QEMU demo (`scripts/demo.sh`) runs the watchdog at 150 ms, while the tests keep 70 ms. Override with `DG_WD_MS`. On hardware the watchdog should be set from the supervisor's measured worst case.
- The same stalls can make a healthy AI miss 3 frames in a row. With STOP latched, the arm would then stay stopped until someone presses re-arm. So `scripts/demo.sh` starts the supervisor with `-L 0 -R 1 -F 1`: latching off, stopping room on, and the trusted controller driving any frame the AI misses, so a frozen AI shows the arm carrying on under BACKUP. Every test and the P2 run keep latching on. Override with `DG_SUP_ARGS`.

## License

Apache-2.0. QNX, the SDP and the target image are not included. Get your own license at qnx.com/getqnx.
