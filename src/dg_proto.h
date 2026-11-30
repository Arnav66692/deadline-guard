/* Wire messages and shared-memory logs. QNX only. */
#ifndef DG_PROTO_H
#define DG_PROTO_H

#include <stdatomic.h>
#include <stdint.h>
#include "dg_core.h"

#define DG_NAME "dg_supervisor"
#define DG_ACTUATOR_PATH "/dev/dg_arm0"
#define DG_SHM_SUP "/dg_sup"
#define DG_SHM_ACT "/dg_act"
#define DG_RING (1u << 16)

/* Above _IO_MAX, so they can't be confused with resource manager messages. */
enum { DG_MSG_HELLO = 0x4801, DG_MSG_ACTION = 0x4802 };
enum { DG_ST_OK = 0, DG_ST_STALE = 1, DG_ST_REJECTED = 2 };
/* Sent in dg_msg.subtype with the hello. A candidate is examined, never obeyed. */
enum { DG_ROLE_DRIVER = 0, DG_ROLE_CANDIDATE = 1 };

typedef struct {
    uint16_t type;
    uint16_t subtype;
    uint32_t pad;
    uint64_t frame;
    dg_pose pose;
    uint64_t obs_frame; /* the frame whose observation this move was computed from */
    uint64_t t_obs_ns;  /* when the policy received that observation */
    uint64_t t_send_ns; /* when the policy sent this move */
} dg_msg;

typedef struct {
    uint64_t frame; /* the frame the policy should answer next */
    uint32_t status;
    uint32_t pad;
    dg_pose obs;    /* the pose last commanded at the actuator, what both AIs see */
    uint64_t obs_frame; /* the frame at whose tick obs was taken */
} dg_reply;

/* What the supervisor writes to the actuator. */
typedef struct {
    uint64_t frame;
    uint32_t kind;
    uint32_t pad;
    dg_pose pose;
} dg_cmd;

/* Supervisor log, one entry per fallback or discarded action. */
typedef enum { DG_EV_FALLBACK = 1, DG_EV_STALE = 2, DG_EV_CLAMPED = 3 } dg_event_type;

typedef struct {
    uint64_t frame;
    uint64_t deadline_ns;
    uint64_t done_ns;
    uint32_t type;
    uint32_t kind;
    uint32_t why; /* dg_why */
    uint32_t pad;
} dg_event;

/* Where the time went for one accepted driver move. All CLOCK_MONOTONIC on one machine. */
#define DG_TIMING_RING (1u << 14)
typedef struct {
    uint64_t frame;
    uint64_t t_obs_ns;  /* policy got its observation */
    uint64_t t_send_ns; /* policy sent the move */
    uint64_t t_recv_ns; /* supervisor started judging it */
    uint64_t t_done_ns; /* write to the actuator returned */
} dg_timing;

typedef struct {
    atomic_uint_fast64_t head;
    atomic_uint_fast64_t current_frame;
    atomic_uint_fast64_t last_ai_frame;
    atomic_uint_fast64_t ai_cmds;
    atomic_uint_fast64_t fallbacks;
    atomic_uint_fast64_t stale;
    atomic_uint_fast64_t clamped;
    atomic_uint_fast64_t late_fallbacks; /* fallback finished after its limit */
    atomic_uint_fast64_t write_errors;
    atomic_uint_fast64_t handler_prio_min; /* lowest priority the supervisor ever handled a message at */
    atomic_uint_fast64_t hellos;
    atomic_uint_fast64_t rejected_no_hello;
    atomic_uint_fast64_t rejected_other;
    atomic_uint_fast64_t worst_tick_lag_ns; /* how late the timer pulse was handled */
    atomic_uint_fast64_t guard_rejected;    /* action too close to the deadline to forward safely */
    atomic_uint_fast64_t ticks_late_5ms;    /* timer pulses handled more than 5 ms late */
    atomic_uint_fast64_t frames_skipped;    /* whole frames that passed between two ticks */
    atomic_uint_fast64_t ready;
    /* Deadline-aware speed limit */
    atomic_uint_fast64_t speed_permille; /* allowed fraction of max step right now */
    atomic_uint_fast64_t slack_avg_ns;   /* running average of time left when moves arrive */
    atomic_uint_fast64_t speed_limited;  /* moves cut down by the speed limit */
    /* STOP latch: once STOP is sent, AI moves are refused until a new AI process says hello
       or the operator re-arms (SIGUSR1 to the supervisor). */
    atomic_uint_fast64_t stop_latched;
    atomic_uint_fast64_t rearms;
    atomic_uint_fast64_t rejected_stopped;  /* moves refused because STOP is latched */
    atomic_uint_fast64_t rejected_takeover; /* driver hellos refused while a healthy driver is connected */
    /* Exam mode, reset when a candidate says hello */
    atomic_uint_fast64_t exam_active;
    atomic_uint_fast64_t exam_frames;
    atomic_uint_fast64_t exam_missed;
    atomic_uint_fast64_t exam_out_of_env;
    atomic_uint_fast64_t exam_div_sum;
    atomic_uint_fast64_t exam_scored;
    atomic_uint_fast64_t exam_moving;    /* compared frames where the driver moved */
    atomic_uint_fast64_t exam_agree;     /* of those, the candidate moved the same way */
    atomic_uint_fast64_t exam_stale;
    atomic_uint_fast64_t exam_count;     /* exams started since boot */
    /* Every frame and every refused move gets a reason and a response. outcome[why][do]. */
    atomic_uint_fast64_t outcome[DG_WHY_COUNT][DG_DO_COUNT];
    atomic_uint_fast64_t rejected_stale_input;
    atomic_uint_fast64_t tm_head;
    dg_timing tm[DG_TIMING_RING];
    dg_pose cand_pose;                   /* the candidate's last move, for the console's ghost arm */
    uint64_t t0_ns;
    uint64_t period_ns;
    uint64_t pid;
    uint64_t prio; /* the supervisor's own priority */
    dg_event ev[DG_RING];
} dg_sup_log;

/* Actuator log, written by the actuator itself so the check doesn't rely on the supervisor. */
typedef struct {
    uint64_t recv_ns;
    dg_cmd cmd;
} dg_act_entry;

/* Set in dg_cmd.pad on a STOP the actuator issued itself because the supervisor went silent. */
#define DG_ACT_WATCHDOG 1u

typedef struct {
    atomic_uint_fast64_t head;
    atomic_uint_fast64_t watchdog_trips;
    uint64_t watchdog_ns; /* 0 means the watchdog is off */
    uint64_t pid;
    dg_act_entry e[DG_RING];
} dg_act_log;

#endif
