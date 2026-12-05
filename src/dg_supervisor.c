/*
 * dg_supervisor: the only process allowed to command the actuator.
 *
 * A timer pulse marks every frame boundary, so a missing AI action is
 * noticed because the timer fired, not because anything polled. The policy
 * stays reply-blocked between frames and is released at the next tick with the
 * frame number it must answer, which is how a late answer is recognised as stale.
 */
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/mman.h>
#include "dg_os.h"
#include "dg_joint.h"
#include "dg_proto.h"

#define DG_PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)

typedef union {
    struct _pulse pulse;
    struct _io_connect connect;
    uint16_t type;
    dg_msg msg;
} dg_rx;

static dg_sup_log *g_log;
static dg_envelope g_env;
static dg_pose g_last;
/* Stopping-room check (P3's guard G1, kinematic form), off unless -R 1. The actuator is exactly where it
   was last commanded, so speed is the difference between commands. Numbers are P3's stated assumptions. */
static int g_room_on;
/* Simplex (P5), off unless -F 1. On a frame the AI can't drive, the guard's own trusted controller steps
   the arm toward a stored safe pose (-H, the centre by default) through the same checks, and the AI drives
   again on its next good move. The guard never knows the task, so only the AI can make progress on it.
   No STOP latch for AI faults in this mode. */
static int g_simplex_on;
static dg_pose g_safe;
static const jt_room g_room = {.limit = 1000, .margin = 10, .vmax = 50, .up = 6, .brake = 5};
static dg_pose g_obs; /* the pose both AIs were shown at this frame's tick */
static uint64_t g_obs_frame; /* the frame at whose tick g_obs was taken */
static dg_why g_frame_why = DG_WHY_MISSED; /* why this frame would fall back if it ends unserved */
static int g_act_fd = -1;
static uint64_t g_frame;
static int g_started, g_served;
static int g_client_scoid = -1; /* The connection that sent a clean hello. */
static rcvid_t g_pending_rcvid = -1;
static int g_pending_scoid = -1;
static uint32_t g_consecutive, g_stop_after = 3;
static uint64_t g_guard_ns = 2000000; /* Two clock ticks. */
static timer_t g_timer;
static uint32_t g_pending_status = DG_ST_OK;

/* STOP latch. A STOP holds until a different AI connection says hello or the operator re-arms. */
static int g_latched;
static int g_latch_on = 1;
static int g_latched_scoid = -1;
static volatile sig_atomic_t g_rearm;
static void on_rearm(int sig) { (void)sig; g_rearm = 1; }
static dg_exam_rules g_rules;

static void clear_latch(void) {
    g_latched = 0;
    g_latched_scoid = -1;
    g_consecutive = 0;
    atomic_store(&g_log->stop_latched, 0);
}

/* Deadline-aware speed limit: the less time the AI leaves, the smaller the step it may take. */
static uint64_t g_speed_full_ns = 20000000, g_slack_avg_ns = 20000000;
static uint32_t g_speed_floor = 200;
static int g_speed_on = 1;

/* Exam mode: one candidate connection, scored every frame, never commanded. */
static int g_cand_scoid = -1, g_cand_served, g_drv_moved;
static rcvid_t g_cand_rcvid = -1;
static dg_pose g_cand_pose, g_drv_req;

/* One-shot at the next frame's absolute boundary. A periodic timer keeps any phase error
   it picks up from a stall forever, this one starts clean every frame. */
static void arm_next(uint64_t frame) {
    uint64_t next = g_log->t0_ns + (frame + 1) * g_log->period_ns;
    struct itimerspec its = {.it_value = {(time_t)(next / 1000000000ull), (long)(next % 1000000000ull)}};
    if (timer_settime(g_timer, TIMER_ABSTIME, &its, NULL) == -1) {
        perror("timer_settime");
        exit(1);
    }
}

static void count_outcome(dg_why why, dg_do what) {
    atomic_fetch_add(&g_log->outcome[why][what], 1);
}

static void log_event(uint32_t type, uint32_t kind, dg_why why, uint64_t frame, uint64_t deadline, uint64_t done) {
    uint64_t h = atomic_load_explicit(&g_log->head, memory_order_relaxed);
    dg_event *e = &g_log->ev[h % DG_RING];
    e->frame = frame;
    e->deadline_ns = deadline;
    e->done_ns = done;
    e->type = type;
    e->kind = kind;
    e->why = why;
    atomic_store_explicit(&g_log->head, h + 1, memory_order_release);
}

static int command(uint64_t frame, dg_cmd_kind kind, const dg_pose *pose) {
    dg_cmd c = {.frame = frame, .kind = kind, .pose = *pose};
    if (write(g_act_fd, &c, sizeof c) != (ssize_t)sizeof c) {
        atomic_fetch_add(&g_log->write_errors, 1);
        return -1;
    }
    g_last = *pose;
    return 0;
}

/* Clamps each joint so the arm can still brake before its end stop. Returns how many changed.
   The search runs between g_last and req, both inside the envelope after dg_envelope_apply, so the result is too. */
static int apply_room(const dg_pose *req, dg_pose *out) {
    int changed = 0;
    for (int j = 0; j < DG_JOINTS; j++) {
        int c;
        out->joint[j] = jt_room_clamp_kin(&g_room, g_last.joint[j], req->joint[j], &c);
        changed += c;
    }
    return changed;
}

static void set_speed(void) {
    uint32_t p = g_speed_on ? dg_speed_permille(g_slack_avg_ns, g_guard_ns, g_speed_full_ns, g_speed_floor) : 1000;
    atomic_store(&g_log->speed_permille, p);
    atomic_store(&g_log->slack_avg_ns, g_slack_avg_ns);
}

static int apply_room(const dg_pose *req, dg_pose *out);

/* The trusted controller: at most one envelope step toward the safe pose, then the stopping-room check. */
static dg_pose trusted_pose(void) {
    dg_pose out;
    dg_envelope_apply(&g_env, &g_last, &g_safe, &out);
    if (g_room_on) {
        dg_pose stepped = out;
        apply_room(&stepped, &out);
    }
    return out;
}

static void issue_fallback(uint64_t frame, dg_why why) {
    /* A missed frame means the AI is in trouble: restart from the slowest speed. */
    g_slack_avg_ns = 0;
    set_speed();
    if (g_simplex_on) {
        g_consecutive++;
        dg_pose p = trusted_pose();
        command(frame, DG_CMD_TRUSTED, &p);
        uint64_t done = dg_now_ns();
        if (done >= dg_fallback_limit_ns(g_log->t0_ns, g_log->period_ns, frame)) atomic_fetch_add(&g_log->late_fallbacks, 1);
        atomic_fetch_add(&g_log->fallbacks, 1);
        log_event(DG_EV_FALLBACK, DG_CMD_TRUSTED, why, frame, dg_deadline_ns(g_log->t0_ns, g_log->period_ns, frame), done);
        count_outcome(why, DG_DO_SWITCH);
        return;
    }
    dg_cmd_kind kind = g_latched ? DG_CMD_STOP : dg_fallback_kind(g_consecutive, g_stop_after);
    if (g_latched) why = DG_WHY_LATCHED;
    g_consecutive++;
    if (kind == DG_CMD_STOP && !g_latched && g_latch_on) {
        g_latched = 1;
        g_latched_scoid = g_client_scoid;
        atomic_store(&g_log->stop_latched, 1);
    }
    command(frame, kind, &g_last);
    uint64_t done = dg_now_ns();
    uint64_t deadline = dg_deadline_ns(g_log->t0_ns, g_log->period_ns, frame);
    if (done >= dg_fallback_limit_ns(g_log->t0_ns, g_log->period_ns, frame))
        atomic_fetch_add(&g_log->late_fallbacks, 1);
    atomic_fetch_add(&g_log->fallbacks, 1);
    log_event(DG_EV_FALLBACK, kind, why, frame, deadline, done);
    count_outcome(why, dg_do_of_fallback(kind));
}

static void reply_frame(rcvid_t rcvid, uint64_t frame, uint32_t status) {
    /* Always the pose from this frame's tick, so every AI answering this frame, whenever it
       asks, plans from the same pose it will be judged against. */
    dg_reply r = {.frame = frame, .status = status, .obs = g_obs, .obs_frame = g_obs_frame};
    MsgReply(rcvid, EOK, &r, sizeof r); /* The client may be gone already, that is fine. */
}

static void on_tick(void) {
    uint64_t now = dg_now_ns();
    uint64_t k = dg_period_index(g_log->t0_ns, g_log->period_ns, now);
    uint64_t lag = now - (g_log->t0_ns + k * g_log->period_ns);
    if (lag > atomic_load(&g_log->worst_tick_lag_ns)) atomic_store(&g_log->worst_tick_lag_ns, lag);
    if (lag > 5000000ull) atomic_fetch_add(&g_log->ticks_late_5ms, 1);
    if (g_started && k > g_frame + 1) atomic_fetch_add(&g_log->frames_skipped, k - g_frame - 1);
    if (!g_started) {
        g_started = 1;
    } else {
        if (k <= g_frame) {
            arm_next(g_frame);
            return;
        }
        /* Score the candidate on the frame that just closed. */
        /* Scoring stops at the end of the exam window, so the verdict is final once it's given. */
        if (g_cand_scoid != -1 && atomic_load(&g_log->exam_frames) < g_rules.min_frames) {
            uint64_t skipped = k > g_frame + 1 ? k - g_frame - 1 : 0;
            atomic_fetch_add(&g_log->exam_frames, 1 + skipped);
            if (!g_cand_served) {
                atomic_fetch_add(&g_log->exam_missed, 1);
            } else if (g_drv_moved) {
                atomic_fetch_add(&g_log->exam_div_sum, dg_pose_distance(&g_cand_pose, &g_drv_req));
                atomic_fetch_add(&g_log->exam_scored, 1);
                int agrees = dg_step_agrees(&g_obs, &g_drv_req, &g_cand_pose, g_rules.min_step);
                if (agrees >= 0) atomic_fetch_add(&g_log->exam_moving, 1);
                if (agrees > 0) atomic_fetch_add(&g_log->exam_agree, 1);
            }
            if (skipped) atomic_fetch_add(&g_log->exam_missed, skipped);
        }
        /* Normally one frame. More means the supervisor itself overran, and each
           extra fallback is then logged late and counted against us. */
        for (uint64_t f = g_frame; f < k; f++) {
            if (!(f == g_frame && g_served)) issue_fallback(f, f == g_frame ? g_frame_why : DG_WHY_MISSED);
        }
    }
    if (g_rearm) {
        g_rearm = 0;
        if (g_latched) atomic_fetch_add(&g_log->rearms, 1);
        clear_latch();
    }
    g_cand_served = 0;
    g_drv_moved = 0;
    g_obs = g_last;
    g_obs_frame = k;
    g_frame = k;
    g_served = 0;
    g_frame_why = DG_WHY_MISSED;
    atomic_store(&g_log->current_frame, k);
    arm_next(k);
    if (g_pending_rcvid != -1) {
        reply_frame(g_pending_rcvid, k, g_pending_status);
        g_pending_rcvid = -1;
        g_pending_status = DG_ST_OK;
    }
    if (g_cand_rcvid != -1) {
        reply_frame(g_cand_rcvid, k, DG_ST_OK);
        g_cand_rcvid = -1;
    }
}

/* The candidate's move is checked and scored, and never reaches the actuator. */
static void on_candidate(rcvid_t rcvid, const dg_msg *m) {
    switch (dg_classify(1, g_frame, m->frame, g_cand_served)) {
    case DG_ACCEPT:
        if (!dg_action_in_time(g_log->t0_ns, g_log->period_ns, g_frame, g_guard_ns, dg_now_ns())) {
            reply_frame(rcvid, g_frame, DG_ST_REJECTED); /* Counted as missed at the tick. */
            return;
        }
        /* Judged from the pose it was shown at the tick, not one the driver has moved since. */
        /* Only inside the exam window, so a verdict given at frame min_frames never changes. */
        if (atomic_load(&g_log->exam_frames) < g_rules.min_frames && !dg_envelope_ok(&g_env, &g_obs, &m->pose))
            atomic_fetch_add(&g_log->exam_out_of_env, 1);
        g_cand_pose = m->pose;
        g_log->cand_pose = m->pose;
        g_cand_served = 1;
        g_cand_rcvid = rcvid;
        return;
    case DG_STALE:
        atomic_fetch_add(&g_log->exam_stale, 1);
        reply_frame(rcvid, g_frame, DG_ST_STALE);
        return;
    default:
        reply_frame(rcvid, g_frame, DG_ST_REJECTED);
        return;
    }
}

static void on_action(rcvid_t rcvid, int scoid, const dg_msg *m) {
    uint64_t t_recv = dg_now_ns();
    /* The timer pulse lands up to one clock tick after the boundary. An action arriving
       in that gap is already past its deadline, so close the frame before judging it. */
    if (g_started && dg_now_ns() >= dg_deadline_ns(g_log->t0_ns, g_log->period_ns, g_frame)) on_tick();
    if (scoid == g_cand_scoid) {
        on_candidate(rcvid, m);
        return;
    }
    switch (dg_classify(scoid == g_client_scoid, g_frame, m->frame, g_served)) {
    case DG_ACCEPT: {
        if (g_latched) {
            /* STOP holds. The move is refused, and the AI waits for the next frame like any other. */
            atomic_fetch_add(&g_log->rejected_stopped, 1);
            g_frame_why = DG_WHY_LATCHED;
            if (g_pending_rcvid != -1) {
                reply_frame(rcvid, g_frame, DG_ST_REJECTED);
                return;
            }
            g_pending_rcvid = rcvid;
            g_pending_scoid = scoid;
            g_pending_status = DG_ST_REJECTED;
            return;
        }
        if (!dg_input_fresh(m->obs_frame, g_frame)) {
            /* Planned from an older pose than this frame's. The AI may retry this frame. */
            atomic_fetch_add(&g_log->rejected_stale_input, 1);
            g_frame_why = DG_WHY_STALE_INPUT;
            reply_frame(rcvid, g_frame, DG_ST_REJECTED);
            return;
        }
        if (!dg_action_in_time(g_log->t0_ns, g_log->period_ns, g_frame, g_guard_ns, dg_now_ns())) {
            /* Too close to the deadline to promise it arrives in time. The frame stays
               unserved, so the tick issues a fallback. */
            atomic_fetch_add(&g_log->guard_rejected, 1);
            g_frame_why = DG_WHY_GUARD_BAND;
            reply_frame(rcvid, g_frame, DG_ST_REJECTED);
            return;
        }
        uint64_t now = dg_now_ns();
        uint64_t slack = dg_deadline_ns(g_log->t0_ns, g_log->period_ns, g_frame) - now;
        g_slack_avg_ns = (3 * g_slack_avg_ns + slack) / 4;
        set_speed();
        dg_pose bounded, out;
        dg_why why = DG_WHY_NONE;
        if (dg_envelope_apply(&g_env, &g_last, &m->pose, &bounded) > 0) {
            atomic_fetch_add(&g_log->clamped, 1);
            log_event(DG_EV_CLAMPED, DG_CMD_AI, DG_WHY_LIMITS, m->frame, 0, now);
            why = DG_WHY_LIMITS;
        }
        if (dg_envelope_apply_scaled(&g_env, &g_last, &bounded, &out, (uint32_t)atomic_load(&g_log->speed_permille)) > 0) {
            atomic_fetch_add(&g_log->speed_limited, 1);
            if (why == DG_WHY_NONE) why = DG_WHY_SPEED;
        }
        g_drv_req = bounded;
        g_drv_moved = 1;
        if (g_room_on) {
            dg_pose sped = out;
            if (apply_room(&sped, &out) > 0 && why != DG_WHY_LIMITS) why = DG_WHY_STOP_ROOM;
        }
        if (command(g_frame, DG_CMD_AI, &out) == 0) {
            g_served = 1;
            g_consecutive = 0;
            atomic_fetch_add(&g_log->ai_cmds, 1);
            atomic_store(&g_log->last_ai_frame, g_frame);
            count_outcome(why, why == DG_WHY_NONE ? DG_DO_PASS : DG_DO_CLAMP);
            uint64_t h = atomic_load_explicit(&g_log->tm_head, memory_order_relaxed);
            g_log->tm[h % DG_TIMING_RING] = (dg_timing){.frame = g_frame, .t_obs_ns = m->t_obs_ns,
                                                         .t_send_ns = m->t_send_ns, .t_recv_ns = t_recv,
                                                         .t_done_ns = dg_now_ns()};
            atomic_store_explicit(&g_log->tm_head, h + 1, memory_order_release);
        } else {
            g_frame_why = DG_WHY_HANDOFF;
        }
        g_pending_rcvid = rcvid; /* Released at the next tick. */
        g_pending_scoid = scoid;
        return;
    }
    case DG_STALE:
        atomic_fetch_add(&g_log->stale, 1);
        log_event(DG_EV_STALE, DG_CMD_AI, DG_WHY_MISSED, m->frame, 0, dg_now_ns());
        reply_frame(rcvid, g_frame, DG_ST_STALE);
        return;
    case DG_NO_HELLO:
        atomic_fetch_add(&g_log->rejected_no_hello, 1);
        reply_frame(rcvid, g_frame, DG_ST_REJECTED);
        return;
    default:
        atomic_fetch_add(&g_log->rejected_other, 1);
        reply_frame(rcvid, g_frame, DG_ST_REJECTED);
        return;
    }
}

static int parse_int(const char *s) {
    return (int)strtol(s, NULL, 10);
}

int main(int argc, char **argv) {
    long period_ms = 33;
    int prio = 100, cpu = 1, opt;
    while ((opt = getopt(argc, argv, "p:P:c:s:g:v:L:R:F:H:")) != -1) {
        switch (opt) {
        case 'p': period_ms = parse_int(optarg); break;
        case 'P': prio = parse_int(optarg); break;
        case 'c': cpu = parse_int(optarg); break;
        case 's': g_stop_after = (uint32_t)parse_int(optarg); break;
        case 'g': g_guard_ns = (uint64_t)parse_int(optarg) * 1000000ull; break;
        case 'v': g_speed_on = parse_int(optarg) != 0; break;
        case 'L': g_latch_on = parse_int(optarg) != 0; break;
        case 'R': g_room_on = parse_int(optarg) != 0; break;
        case 'F': g_simplex_on = parse_int(optarg) != 0; break;
        case 'H':
            if (sscanf(optarg, "%d,%d,%d,%d", &g_safe.joint[0], &g_safe.joint[1], &g_safe.joint[2], &g_safe.joint[3]) != DG_JOINTS) {
                fprintf(stderr, "-H needs four joint values, like -H 0,0,0,0\n");
                return 2;
            }
            break;
        default:
            fprintf(stderr, "usage: dg_supervisor [-p period_ms] [-P prio] [-c cpu] [-s stop_after] [-g guard_ms] [-v 0|1 speed limit] [-L 0|1 latch STOP] [-R 0|1 stopping room] [-F 0|1 trusted controller] [-H safe pose j0,j1,j2,j3]\n");
            return 2;
        }
    }

    shm_unlink(DG_SHM_SUP);
    g_log = dg_shm(DG_SHM_SUP, sizeof *g_log, 1);
    if (!g_log) { perror("shm"); return 1; }
    memset(g_log, 0, sizeof *g_log);
    dg_envelope_default(&g_env);

    dg_pin_cpu(cpu);
    dg_set_rt(SCHED_FIFO, prio);
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) perror("mlockall (continuing)");

    /* QNX message passing normally lends a server its client's priority. A fixed-priority channel
       stops that, so the supervisor judges every move at its own priority, never the AI's. */
    int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
    if (chid == -1) { perror("ChannelCreate"); return 1; }
    dispatch_t *dpp = dispatch_create_channel(chid, 0);
    if (!dpp) { perror("dispatch_create_channel"); return 1; }
    name_attach_t *att = name_attach(dpp, DG_NAME, 0);
    if (!att) { perror("name_attach"); return 1; }

    for (int i = 0; i < 500 && g_act_fd == -1; i++) {
        g_act_fd = open(DG_ACTUATOR_PATH, O_WRONLY);
        if (g_act_fd == -1) dg_sleep_ms(10);
    }
    if (g_act_fd == -1) { perror("open actuator"); return 1; }

    /* Start from where the arm actually is. A restarted supervisor that assumed zero would
       command a jump with its first fallback. */
    const dg_act_log *act = dg_shm(DG_SHM_ACT, sizeof *act, 0);
    if (act) {
        uint64_t h = atomic_load(&act->head);
        if (h) g_last = act->e[(h - 1) % DG_RING].cmd.pose;
        munmap((void *)act, sizeof *act);
    } else {
        perror("actuator log (starting from the zero pose)");
    }
    g_obs = g_last;
    dg_exam_rules_default(&g_rules);
    struct sigaction sa = {.sa_handler = on_rearm};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL); /* operator re-arm, no SA_RESTART so MsgReceive returns EINTR */

    int coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { perror("ConnectAttach"); return 1; }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, DG_PULSE_TICK, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &g_timer) == -1) { perror("timer_create"); return 1; }

    uint64_t period_ns = (uint64_t)period_ms * 1000000ull;
    uint64_t t0 = dg_now_ns() + 100000000ull;
    g_log->period_ns = period_ns;
    g_log->t0_ns = t0;
    g_log->pid = (uint64_t)getpid();
    g_log->prio = (uint64_t)prio;
    atomic_store(&g_log->handler_prio_min, UINT64_MAX);
    set_speed();
    struct itimerspec its = {.it_value = {(time_t)(t0 / 1000000000ull), (long)(t0 % 1000000000ull)}};
    if (timer_settime(g_timer, TIMER_ABSTIME, &its, NULL) == -1) { perror("timer_settime"); return 1; }
    atomic_store(&g_log->ready, 1);

    for (;;) {
        dg_rx rx;
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(att->chid, &rx, sizeof rx, &info);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            perror("MsgReceive");
            return 1;
        }
        if (rcvid == 0) {
            switch (rx.pulse.code) {
            case DG_PULSE_TICK:
                on_tick();
                break;
            case _PULSE_CODE_UNBLOCK:
                /* A client died or was signalled while reply-blocked. Let it go. */
                if ((rcvid_t)rx.pulse.value.sival_long == g_pending_rcvid) g_pending_rcvid = -1;
                if ((rcvid_t)rx.pulse.value.sival_long == g_cand_rcvid) g_cand_rcvid = -1;
                MsgError((rcvid_t)rx.pulse.value.sival_long, EINTR);
                break;
            case _PULSE_CODE_DISCONNECT:
                if (rx.pulse.scoid == g_pending_scoid) {
                    g_pending_rcvid = -1;
                    g_pending_scoid = -1;
                }
                /* Only the connection that said hello loses trust: a replacement's hello
                   can get here before the old client's disconnect. */
                if (rx.pulse.scoid == g_client_scoid) g_client_scoid = -1;
                /* The connection that failed is gone. QNX may hand its id to the next client, so
                   forget it, or a fresh AI that gets the same id couldn't clear the STOP. */
                if (rx.pulse.scoid == g_latched_scoid) g_latched_scoid = -1;
                if (rx.pulse.scoid == g_cand_scoid) {
                    g_cand_scoid = -1;
                    g_cand_rcvid = -1;
                    atomic_store(&g_log->exam_active, 0);
                }
                ConnectDetach(rx.pulse.scoid);
                break;
            default:
                break;
            }
            continue;
        }
        struct sched_param now;
        int policy;
        if (pthread_getschedparam(pthread_self(), &policy, &now) == 0 &&
            (uint64_t)now.sched_curpriority < atomic_load(&g_log->handler_prio_min))
            atomic_store(&g_log->handler_prio_min, (uint64_t)now.sched_curpriority);
        if (info.srcmsglen < (long)sizeof rx.type) {
            MsgError(rcvid, EBADMSG);
            continue;
        }
        if ((rx.type == DG_MSG_HELLO || rx.type == DG_MSG_ACTION) && info.srcmsglen < (long)sizeof(dg_msg)) {
            MsgError(rcvid, EBADMSG); /* Too short to be one of ours. Never read past what was sent. */
            continue;
        }
        if (rx.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0); /* name_open() handshake */
            continue;
        }
        if (rx.type == DG_MSG_HELLO && rx.msg.subtype == DG_ROLE_CANDIDATE) {
            if (info.scoid == g_cand_scoid) {
                reply_frame(rcvid, g_frame, DG_ST_OK); /* The same candidate resyncing, same exam. */
                continue;
            }
            /* A new exam. Counters start from zero. It never becomes the driver. */
            g_cand_scoid = info.scoid;
            g_cand_served = 0;
            atomic_store(&g_log->exam_frames, 0);
            atomic_store(&g_log->exam_missed, 0);
            atomic_store(&g_log->exam_out_of_env, 0);
            atomic_store(&g_log->exam_div_sum, 0);
            atomic_store(&g_log->exam_scored, 0);
            atomic_store(&g_log->exam_moving, 0);
            atomic_store(&g_log->exam_agree, 0);
            atomic_store(&g_log->exam_stale, 0);
            atomic_fetch_add(&g_log->exam_count, 1);
            atomic_store(&g_log->exam_active, 1);
            reply_frame(rcvid, g_frame, DG_ST_OK);
            continue;
        }
        if (rx.type == DG_MSG_HELLO) {
            /* A clean first message. Only now will this client's actions count. */
            if (info.scoid == g_cand_scoid) {
                reply_frame(rcvid, g_frame, DG_ST_OK); /* A candidate resyncing stays a candidate. */
                continue;
            }
            if (g_client_scoid != -1 && info.scoid != g_client_scoid && g_consecutive == 0) {
                /* A healthy driver is connected. Nothing takes over a working AI. A replacement
                   only gets in once the old one is gone or has missed a frame. */
                atomic_fetch_add(&g_log->rejected_takeover, 1);
                reply_frame(rcvid, g_frame, DG_ST_REJECTED);
                continue;
            }
            /* A fresh AI process clears a latched STOP. The one that failed can't clear it itself. */
            if (g_latched && info.scoid != g_latched_scoid) clear_latch();
            g_client_scoid = info.scoid;
            atomic_fetch_add(&g_log->hellos, 1);
            reply_frame(rcvid, g_frame, DG_ST_OK);
            continue;
        }
        if (rx.type == DG_MSG_ACTION) {
            on_action(rcvid, info.scoid, &rx.msg);
            continue;
        }
        MsgError(rcvid, ENOSYS);
    }
}
