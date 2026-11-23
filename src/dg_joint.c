#include "dg_joint.h"
#include <math.h>

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

jt_state jt_step(jt_state s, double cmd, double vmax, double up, double down) {
    double want = clampd(cmd - s.x, -vmax, vmax);
    double dv = want - s.v;
    /* Speeding up means the change points the same way as the motion. */
    int speeding = (s.v >= 0 && dv > 0) || (s.v <= 0 && dv < 0);
    double a = speeding ? up : down;
    s.v += clampd(dv, -a, a);
    s.x += s.v;
    return s;
}

double jt_stop_point(double x, double v, double brake) {
    double speed = fabs(v), d = 0;
    while (speed > 0) {
        speed = speed > brake ? speed - brake : 0;
        d += speed;
    }
    return v >= 0 ? x + d : x - d;
}

static int inside(const jt_room *g, double x) { return fabs(x) <= g->limit - g->margin; }

int jt_room_ok(const jt_room *g, jt_state s, double pending, double cmd) {
    jt_state s1 = jt_step(s, pending, g->vmax, g->up, g->brake);
    jt_state s2 = jt_step(s1, cmd, g->vmax, g->up, g->brake);
    return inside(g, s1.x) && inside(g, s2.x) && inside(g, jt_stop_point(s2.x, s2.v, g->brake));
}

int jt_room_clamp(const jt_room *g, jt_state s, double pending, int brake_cmd, int cmd, int *changed) {
    *changed = 0;
    if (jt_room_ok(g, s, pending, cmd)) return cmd;
    *changed = 1;
    if (!jt_room_ok(g, s, pending, brake_cmd)) return brake_cmd;
    int ok = brake_cmd, bad = cmd; /* ok passes, bad fails, close the gap */
    while (ok != bad && (ok - bad > 1 || bad - ok > 1)) {
        int mid = ok + (bad - ok) / 2;
        if (jt_room_ok(g, s, pending, mid)) ok = mid;
        else bad = mid;
    }
    return ok;
}

int jt_room_ok_kin(const jt_room *g, int last, int cmd) {
    return inside(g, cmd) && inside(g, jt_stop_point(cmd, (double)cmd - last, g->brake));
}

int jt_room_clamp_kin(const jt_room *g, int last, int cmd, int *changed) {
    *changed = 0;
    if (jt_room_ok_kin(g, last, cmd)) return cmd;
    *changed = 1;
    if (!jt_room_ok_kin(g, last, last)) return last;
    int ok = last, bad = cmd;
    while (ok - bad > 1 || bad - ok > 1) {
        int mid = ok + (bad - ok) / 2;
        if (jt_room_ok_kin(g, last, mid)) ok = mid;
        else bad = mid;
    }
    return ok;
}
