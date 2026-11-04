/* Pure Deadline Guard logic. No OS calls, so it unit-tests on any host. */
#ifndef DG_CORE_H
#define DG_CORE_H

#include <stdint.h>

#define DG_JOINTS 4

typedef struct {
    int32_t joint[DG_JOINTS];
} dg_pose;

typedef struct {
    int32_t min[DG_JOINTS];
    int32_t max[DG_JOINTS];
    int32_t max_step[DG_JOINTS];
} dg_envelope;

typedef enum { DG_CMD_AI = 0, DG_CMD_HOLD = 1, DG_CMD_STOP = 2 } dg_cmd_kind;

typedef enum {
    DG_ACCEPT = 0,
    DG_STALE,     /* action for a frame that already ended */
    DG_DUPLICATE, /* second action for the current frame */
    DG_FUTURE,    /* frame the supervisor has not issued yet */
    DG_NO_HELLO   /* client has not completed a clean first message */
} dg_verdict;

/* The envelope every command must stay inside. */
void dg_envelope_default(dg_envelope *env);

/* Clamps req to the envelope and to max_step from last. Returns how many joints changed. */
int dg_envelope_apply(const dg_envelope *env, const dg_pose *last, const dg_pose *req, dg_pose *out);

/* True if pose is inside the limits and within max_step of last. */
int dg_envelope_ok(const dg_envelope *env, const dg_pose *last, const dg_pose *pose);

/* Control period index that now falls in. Frame k covers [t0 + k*p, t0 + (k+1)*p). */
uint64_t dg_period_index(uint64_t t0_ns, uint64_t period_ns, uint64_t now_ns);

/* An action for frame k must arrive before this time. */
uint64_t dg_deadline_ns(uint64_t t0_ns, uint64_t period_ns, uint64_t frame);

/* A fallback for frame k must be done before this time: one more control period. */
uint64_t dg_fallback_limit_ns(uint64_t t0_ns, uint64_t period_ns, uint64_t frame);

/* True if an action handled at now_ns can still reach the actuator before the frame's deadline,
   leaving guard_ns for the write itself. */
int dg_action_in_time(uint64_t t0_ns, uint64_t period_ns, uint64_t frame, uint64_t guard_ns, uint64_t now_ns);

/* Hold for the first stop_after consecutive fallbacks, then stop. */
dg_cmd_kind dg_fallback_kind(uint32_t consecutive, uint32_t stop_after);

dg_verdict dg_classify(int client_ok, uint64_t current_frame, uint64_t action_frame, int served);

#endif
