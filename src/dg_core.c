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
        if (v < lo) v = lo;
        if (v > hi) v = hi;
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
    if (now_ns <= t0_ns) return 0;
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

dg_cmd_kind dg_fallback_kind(uint32_t consecutive, uint32_t stop_after) {
    return consecutive < stop_after ? DG_CMD_HOLD : DG_CMD_STOP;
}

dg_verdict dg_classify(int client_ok, uint64_t current_frame, uint64_t action_frame, int served) {
    if (!client_ok) return DG_NO_HELLO;
    if (action_frame < current_frame) return DG_STALE;
    if (action_frame > current_frame) return DG_FUTURE;
    return served ? DG_DUPLICATE : DG_ACCEPT;
}
