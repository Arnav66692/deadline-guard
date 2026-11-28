#include "dg_core.h"

void dg_envelope_default(dg_envelope *env) {
    for (int i = 0; i < DG_JOINTS; i++) {
        env->min[i] = -1000;
        env->max[i] = 1000;
        env->max_step[i] = 50;
    }
}

int dg_envelope_apply(const dg_envelope *env, const dg_pose *last, const dg_pose *req, dg_pose *out) {
    int changed = 0;
    for (int i = 0; i < DG_JOINTS; i++) {
        int64_t v = req->joint[i];
        int64_t lo = (int64_t)last->joint[i] - env->max_step[i];
        int64_t hi = (int64_t)last->joint[i] + env->max_step[i];
        if (lo < env->min[i]) lo = env->min[i];
        if (hi > env->max[i]) hi = env->max[i];
        if (lo > hi) {
            /* The arm is already further than one step outside the envelope (only possible after a
               restart from a bad log). The only allowed move is one step back toward it. */
            v = last->joint[i] < env->min[i] ? (int64_t)last->joint[i] + env->max_step[i]
                                             : (int64_t)last->joint[i] - env->max_step[i];
        } else {
            if (v < lo) v = lo;
            if (v > hi) v = hi;
        }
        if (v != req->joint[i]) changed++;
        out->joint[i] = (int32_t)v;
    }
    return changed;
}

int dg_envelope_ok(const dg_envelope *env, const dg_pose *last, const dg_pose *pose) {
    for (int i = 0; i < DG_JOINTS; i++) {
        int64_t v = pose->joint[i];
        int64_t step = v - (int64_t)last->joint[i];
        if (step < 0) step = -step;
        if (v < env->min[i] || v > env->max[i] || step > env->max_step[i]) return 0;
    }
    return 1;
}

uint64_t dg_period_index(uint64_t t0_ns, uint64_t period_ns, uint64_t now_ns) {
    if (now_ns <= t0_ns || period_ns == 0) return 0;
    return (now_ns - t0_ns) / period_ns;
}

uint64_t dg_deadline_ns(uint64_t t0_ns, uint64_t period_ns, uint64_t frame) {
    return t0_ns + (frame + 1) * period_ns;
}

uint64_t dg_fallback_limit_ns(uint64_t t0_ns, uint64_t period_ns, uint64_t frame) {
    return t0_ns + (frame + 2) * period_ns;
}

int dg_action_in_time(uint64_t t0_ns, uint64_t period_ns, uint64_t frame, uint64_t guard_ns, uint64_t now_ns) {
    return now_ns + guard_ns < dg_deadline_ns(t0_ns, period_ns, frame);
}

uint32_t dg_speed_permille(uint64_t slack_ns, uint64_t guard_ns, uint64_t full_ns, uint32_t floor_permille) {
    if (slack_ns >= full_ns) return 1000;
    if (slack_ns <= guard_ns || full_ns <= guard_ns) return floor_permille;
    uint64_t span = full_ns - guard_ns;
    return floor_permille + (uint32_t)((uint64_t)(1000 - floor_permille) * (slack_ns - guard_ns) / span);
}

int dg_envelope_apply_scaled(const dg_envelope *env, const dg_pose *last, const dg_pose *req, dg_pose *out,
                             uint32_t permille) {
    dg_envelope scaled = *env;
    for (int i = 0; i < DG_JOINTS; i++) {
        scaled.max_step[i] = (int32_t)((int64_t)env->max_step[i] * permille / 1000);
        if (scaled.max_step[i] < 1) scaled.max_step[i] = 1;
    }
    return dg_envelope_apply(&scaled, last, req, out);
}

uint32_t dg_pose_distance(const dg_pose *a, const dg_pose *b) {
    uint64_t sum = 0;
    for (int i = 0; i < DG_JOINTS; i++) {
        int64_t d = (int64_t)a->joint[i] - b->joint[i];
        sum += (uint64_t)(d < 0 ? -d : d);
    }
    return (uint32_t)(sum / DG_JOINTS);
}

void dg_exam_rules_default(dg_exam_rules *r) {
    r->min_frames = 300;
    r->min_scored = 200; /* Two thirds of the window. Without it a candidate never compared could pass. */
    r->max_missed_permille = 10;
    r->max_out_of_env = 0;
    r->min_step = 5;               /* 0.5 degree */
    r->min_agree_permille = 900;   /* P6: progress, not distance from the driver, qnx-2026/p3/P6-EXAM-PREREG.md */
}

static void add_reason(char *why, unsigned len, const char *text) {
    unsigned used = 0;
    while (used < len && why[used]) used++;
    if (used && used + 2 < len) { why[used++] = ','; why[used++] = ' '; }
    for (unsigned i = 0; text[i] && used + 1 < len; i++) why[used++] = text[i];
    if (used < len) why[used] = 0;
}

int dg_step_agrees(const dg_pose *obs, const dg_pose *drv, const dg_pose *cand, int32_t min_step) {
    int64_t dot = 0;
    int moving = 0;
    for (int i = 0; i < DG_JOINTS; i++) {
        int64_t d = (int64_t)drv->joint[i] - obs->joint[i];
        int64_t c = (int64_t)cand->joint[i] - obs->joint[i];
        if (d >= min_step || -d >= min_step) moving = 1;
        dot += d * c;
    }
    if (!moving) return -1;
    return dot > 0;
}

dg_exam_result dg_exam_verdict(const dg_exam_stats *s, const dg_exam_rules *r, char *why, unsigned why_len) {
    if (why_len) why[0] = 0;
    if (s->frames < r->min_frames) return DG_EXAM_RUNNING;
    int fail = 0;
    if (s->missed * 1000 > (uint64_t)r->max_missed_permille * s->frames) {
        add_reason(why, why_len, "too many missed or late frames");
        fail = 1;
    }
    if (s->out_of_env > r->max_out_of_env) {
        add_reason(why, why_len, "moves outside the safety envelope");
        fail = 1;
    }
    if (s->scored < r->min_scored || s->scored == 0) {
        add_reason(why, why_len, "too few frames to compare with the trusted AI");
        fail = 1;
    } else if (s->moving == 0) {
        add_reason(why, why_len, "the trusted AI never moved enough to judge progress");
        fail = 1;
    } else if (s->agree * 1000 < (uint64_t)r->min_agree_permille * s->moving) {
        add_reason(why, why_len, "doesn't move the arm the way the task needs");
        fail = 1;
    }
    return fail ? DG_EXAM_FAIL : DG_EXAM_PASS;
}

dg_cmd_kind dg_fallback_kind(uint32_t consecutive, uint32_t stop_after) {
    return consecutive < stop_after ? DG_CMD_HOLD : DG_CMD_STOP;
}

dg_verdict dg_classify(int client_ok, uint64_t current_frame, uint64_t action_frame, int served) {
    if (!client_ok) return DG_NO_HELLO;
    if (action_frame < current_frame) return DG_STALE;
    if (action_frame > current_frame) return DG_FUTURE;
    return served ? DG_DUPLICATE : DG_ACCEPT;
}

const char *dg_why_name(dg_why w) {
    static const char *n[DG_WHY_COUNT] = {"none", "missed", "guard_band", "stale_input", "limits", "speed", "latched", "handoff", "stop_room"};
    return (unsigned)w < DG_WHY_COUNT ? n[w] : "unknown";
}

const char *dg_do_name(dg_do d) {
    static const char *n[DG_DO_COUNT] = {"pass", "clamp", "hold", "stop", "switch"};
    return (unsigned)d < DG_DO_COUNT ? n[d] : "unknown";
}

dg_do dg_do_of_fallback(dg_cmd_kind kind) {
    return kind == DG_CMD_STOP ? DG_DO_STOP : DG_DO_HOLD;
}

int dg_input_fresh(uint64_t obs_frame, uint64_t frame) {
    return obs_frame == frame;
}
