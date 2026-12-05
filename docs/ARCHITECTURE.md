# Architecture

## The frame loop

Time is cut into frames of P = 33 ms. Frame k runs from t0 + kP to t0 + (k+1)P.

1. At each frame boundary a timer pulse wakes `dg_supervisor` (`on_tick`). It re-arms a one-shot timer at the next absolute boundary (`arm_next`), so a stall can't leave the clock permanently out of phase.
2. If the frame that just ended had no accepted move, the supervisor issues a fallback for it (`issue_fallback`): HOLD the last pose for the first 3 missed frames, then STOP.
3. The AI (`dg_policy`) is reply-blocked on its last `MsgSend`. The supervisor releases it with a reply carrying the new frame number. The AI must send its move for that frame before the deadline.
4. A move arriving for an old frame is stale and dropped. A move arriving within 2 ms of the deadline (the guard band) is refused, and the frame gets its fallback instead. A move outside the envelope is clamped (`dg_envelope_apply`).
5. Accepted moves go straight to the actuator with `write()` on `/dev/dg_arm0`.

## Deadline-aware speed limit

On every accepted move the supervisor records the slack, the time left before the frame's deadline, and keeps a running average (`g_slack_avg_ns`, weight 1/4 for the newest). `dg_speed_permille` turns it into an allowed fraction of the max step: 100% at 20 ms or more, 20% at the 2 ms guard band, linear in between. A missed frame sets the average to zero. The move is first clamped to the envelope, then to the scaled step (`dg_envelope_apply_scaled`). Turn it off with `dg_supervisor -v 0`.

## Exam mode

A client whose hello carries `DG_ROLE_CANDIDATE` becomes the examinee (`on_candidate`). It is reply-blocked and released each frame exactly like the driver, with the same frame number and the same observation, the pose last commanded at the actuator. Its move is checked against the envelope from that observation and stored. It is never written to the actuator. At each tick the supervisor scores the frame that closed: missed if no on-time move, otherwise whether the candidate moved the same way as the driver whenever the driver moved at least half a degree (`dg_step_agrees`). The distance from the driver (`dg_pose_distance`) is still recorded but not scored. Scoring, including envelope misses, stops at the end of the 300-frame window, so a verdict never changes once given. `dg_exam_verdict` applies the rules. A new candidate hello starts a fresh exam.

## Trust

- The supervisor only accepts moves from the connection that sent a clean hello first. When that connection disconnects, trust goes with it. A restarted AI has to say hello again.
- QNX message passing normally lends a server its client's priority. The supervisor's channel is created with `_NTO_CHF_FIXED_PRIORITY`, so the kernel never lowers it to the AI's priority, even for a moment. The `prio` torture stage fails if it ever handles a message below its own priority.

## Isolation

`config/secpol.pol` was generated with `secpolgenerate` while every program ran under its own type, then enforced with `--secpol=secure`. The relevant rules:

- `dg_policy_t` has `channel_connect:dg_supervisor_t` and nothing else that reaches the actuator.
- `dg_supervisor_t` has `channel_connect:dg_actuator_t`.
- `dg_actuator_t` may attach `/dev/dg_arm0`.

The device node is mode 0666 on purpose, so file permissions aren't what keeps the AI out. The policy is.

## Failure of the guard itself

- AI dies: SLM restarts it (`config/slm-policy-typed.xml`), and the supervisor covers the gap with fallbacks.
- Supervisor dies: the actuator re-arms a 70 ms one-shot timer on every command (`arm_watchdog`). If it fires, the actuator records a STOP by itself (`on_watchdog`).
- Actuator dies: not handled here. Real hardware needs its own fail-safe below this layer.

## Evidence

`dg_actuator` writes every command with its own receive timestamp into shared memory (`/dg_act`). `dg_supervisor` writes its fallbacks, stale drops and clamps into `/dg_sup`. `dg_torture` checks the actuator's log independently of the supervisor's claims, so a supervisor bug can't hide itself.
