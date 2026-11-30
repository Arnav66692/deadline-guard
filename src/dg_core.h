/* Pure Deadline Guard logic. No OS calls, so it unit-tests on any host. */
#ifndef DG_CORE_H
#define DG_CORE_H

#include <stdint.h>

#define DG_JOINTS 4
/* One joint unit is 0.1 degree. The default envelope is +-100 degrees and 5 degrees per 33 ms frame
   (about 150 degrees per second), inside a UR5e cobot's own +-360 degrees and 180 degrees per second. */
#define DG_UNITS_PER_DEGREE 10

typedef struct {
    int32_t joint[DG_JOINTS];
} dg_pose;

typedef struct {
    int32_t min[DG_JOINTS];
    int32_t max[DG_JOINTS];
    int32_t max_step[DG_JOINTS];
} dg_envelope;

/* TRUSTED: the guard's own simple controller drove the frame (Simplex, -F 1). */
typedef enum { DG_CMD_AI = 0, DG_CMD_HOLD = 1, DG_CMD_STOP = 2, DG_CMD_TRUSTED = 3 } dg_cmd_kind;

typedef enum {
    DG_ACCEPT = 0,
    DG_STALE,     /* action for a frame that already ended */
    DG_DUPLICATE, /* second action for the current frame */
    DG_FUTURE,    /* frame the supervisor has not issued yet */
    DG_NO_HELLO   /* client has not completed a clean first message */
} dg_verdict;

/* The envelope every command must stay inside. */
void dg_envelope_default(dg_envelope *env);

/* Clamps req to the envelope and to max_step from last. Returns how many joints changed.
   If last is inside the envelope, the result is too. If last is more than one step outside,
   the result is one step from last toward the envelope, never further out. */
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

/* Why the guard stepped in on a frame, kept apart from what it did about it. */
typedef enum {
    DG_WHY_NONE = 0,    /* nothing wrong, the move passed */
    DG_WHY_MISSED,      /* no move arrived before the deadline */
    DG_WHY_GUARD_BAND,  /* a move arrived, but inside the time reserved for the guard */
    DG_WHY_STALE_INPUT, /* the move was computed from an older observation than this frame's */
    DG_WHY_LIMITS,      /* the move left the envelope or stepped too far */
    DG_WHY_SPEED,       /* the deadline-aware speed limit cut the step */
    DG_WHY_LATCHED,     /* STOP is latched, moves are refused */
    DG_WHY_HANDOFF,     /* the write to the actuator failed */
    DG_WHY_STOP_ROOM,   /* the joint couldn't brake before its end stop after this move */
    DG_WHY_COUNT
} dg_why;

typedef enum { DG_DO_PASS = 0, DG_DO_CLAMP, DG_DO_HOLD, DG_DO_STOP, DG_DO_SWITCH, DG_DO_COUNT } dg_do;

const char *dg_why_name(dg_why w);
const char *dg_do_name(dg_do d);

/* What a fallback command means as a response. */
dg_do dg_do_of_fallback(dg_cmd_kind kind);

/* True if a move computed from the observation of obs_frame may be used in frame. */
int dg_input_fresh(uint64_t obs_frame, uint64_t frame);

dg_verdict dg_classify(int client_ok, uint64_t current_frame, uint64_t action_frame, int served);

/* Deadline-aware speed limit. Returns the allowed fraction of max_step in permille:
   1000 at full_ns of slack or more, floor_permille at guard_ns or less, linear in between. */
uint32_t dg_speed_permille(uint64_t slack_ns, uint64_t guard_ns, uint64_t full_ns, uint32_t floor_permille);

/* Like dg_envelope_apply, with max_step scaled by permille. */
int dg_envelope_apply_scaled(const dg_envelope *env, const dg_pose *last, const dg_pose *req, dg_pose *out,
                             uint32_t permille);

/* Mean absolute per-joint difference between two poses. */
uint32_t dg_pose_distance(const dg_pose *a, const dg_pose *b);

/* Exam mode: what the supervisor counted for a candidate AI, and the rules it must meet. */
typedef struct {
    uint64_t frames;     /* frames observed since the exam started */
    uint64_t missed;     /* frames with no on-time move from the candidate */
    uint64_t out_of_env; /* moves outside the envelope */
    uint64_t div_sum;    /* sum of distance from the driving AI's move, over scored frames, reported only */
    uint64_t scored;     /* frames where both moves existed */
    uint64_t moving;     /* scored frames where the driving AI moved at least min_step on some joint */
    uint64_t agree;      /* of those, frames where the candidate moved the same way */
} dg_exam_stats;

typedef struct {
    uint64_t min_frames;  /* the exam window: scoring stops here and the verdict is final */
    uint64_t min_scored;  /* frames that must be compared with the driving AI, or the exam can't judge */
    uint32_t max_missed_permille;
    uint64_t max_out_of_env;
    int32_t min_step;              /* a driver step this large on some joint counts as moving */
    uint32_t min_agree_permille;   /* share of moving frames where the candidate must move the same way */
} dg_exam_rules;

typedef enum { DG_EXAM_RUNNING = 0, DG_EXAM_PASS = 1, DG_EXAM_FAIL = 2 } dg_exam_result;

void dg_exam_rules_default(dg_exam_rules *r);

/* Writes the reasons for a fail into why (comma separated). */
/* 1 if the candidate's step from obs points the same way as the driver's (dot product above 0),
   0 if not, -1 if the driver moved less than min_step on every joint, so the frame can't judge progress. */
int dg_step_agrees(const dg_pose *obs, const dg_pose *drv, const dg_pose *cand, int32_t min_step);

dg_exam_result dg_exam_verdict(const dg_exam_stats *s, const dg_exam_rules *r, char *why, unsigned why_len);

#endif
