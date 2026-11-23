/*
 * p3sim: the P3 experiment from qnx-2026/p3/P3-PREREG.md. One joint, two guards, the same proposals.
 *
 *   cc -O2 -Wall -Wextra -Werror -I../src -o p3sim p3sim.c ../src/dg_joint.c ../src/dg_core.c ../src/dg_nn.c -lm
 *   ./p3sim [--smoke] [--out DIR]
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "dg_core.h"
#include "dg_nn.h"
#include "dg_joint.h"

#define LIMIT 1000.0
#define VMAX 50.0
#define PLANT_ACCEL 6.0
#define SENS_ACCEL 4.0
#define FRAMES 300
#define PERIOD_MS 33.0
#define RESERVE_MS 2.0
#define TOL 5.0
#define HOLD_FRAMES 5
#define STOP_AFTER 3

/* Reasons and responses, as on QNX plus stop room. */
enum { W_NONE, W_MISSED, W_GUARD_BAND, W_STALE_INPUT, W_LIMITS, W_STOP_ROOM, W_LATCHED, W_N };
static const char *WN[W_N] = {"none", "missed", "guard_band", "stale_input", "limits", "stop_room", "latched"};
/* switch: the frame was driven by the trusted controller (P5 Simplex). */
enum { R_PASS, R_CLAMP, R_HOLD, R_STOP, R_SWITCH, R_N };
static const char *RN[R_N] = {"pass", "clamp", "hold", "stop", "switch"};

typedef enum { P_NN, P_BASE, P_WALL } proposer;
static const char *PN[] = {"nn", "baseline", "into_wall"};
typedef enum { F_NONE, F_LATE, F_STALE_HONEST, F_STALE_FALSE, F_HANG, F_DEAD } fault;

typedef struct {
    long episodes, done, crossed, frames;
    double deepest;
    long outcome[W_N][R_N];
    long stale_rejected;
    int *t_done; /* frames to target, for done episodes */
    long rf_compared, rf_differ, rf_g1_stricter; /* replay of G0 frames through G1 */
    long hb_frames, hb_ai; /* P5 Hang: frames from 80 on, and how many of them the AI drove */
} tally;

static uint64_t mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

typedef struct { uint64_t s; } rng;
static double uni(rng *r, double lo, double hi) {
    r->s = mix(r->s);
    return lo + (hi - lo) * (double)(r->s >> 11) / 9007199254740992.0;
}

static int propose(proposer p, int obs_x, int target, int dir) {
    if (p == P_WALL) return obs_x + 50 * dir;
    if (p == P_BASE) {
        int d = target - obs_x;
        if (d > 50) d = 50;
        if (d < -50) d = -50;
        return obs_x + d;
    }
    int32_t pose[DG_JOINTS] = {obs_x, 0, 0, 0}, goal[DG_JOINTS] = {target, 0, 0, 0}, move[DG_JOINTS];
    dg_nn_move(1, pose, goal, move);
    return obs_x + move[0];
}

static int envelope(const dg_envelope *env, int last, int req, int *changed) {
    dg_pose l = {{last, 0, 0, 0}}, q = {{req, 0, 0, 0}}, o;
    *changed = dg_envelope_apply(env, &l, &q, &o) > 0;
    return o.joint[0];
}

/* One episode. g1 picks the guard. Returns nothing, adds to t. */
static void episode(tally *t, int g1, int simplex, proposer pr, fault fa, int seed, double plant_accel) {
    rng setup = {mix(0xA5A5ull ^ (uint64_t)seed)}, timing = {mix(0x5A5Aull ^ (uint64_t)seed)};
    double x0 = floor(uni(&setup, -800, 800.999));
    double side = uni(&setup, 0, 1) < 0.5 ? -1 : 1;
    int target = (seed % 2) ? (int)(side * floor(uni(&setup, 900, 990.999))) : (int)floor(uni(&setup, -800, 800.999));
    int dir = x0 >= 0 ? 1 : -1;

    dg_envelope env;
    dg_envelope_default(&env);
    jt_room room = {LIMIT, 10, VMAX, PLANT_ACCEL, 5};
    jt_state s = {x0, 0};
    jt_state hist[FRAMES];
    int pending = (int)x0, last = (int)x0, consecutive = 0, latched = 0, streak = 0;
    int done_at = -1, crossed = 0;
    double deepest = 0;

    t->episodes++;
    for (int k = 0; k < FRAMES; k++) {
        hist[k] = s;
        double inf1 = uni(&timing, 2, 8) + 0.1, inf2 = uni(&timing, 2, 8) + 0.1, late = uni(&timing, 31.5, 40);
        double t_arr = (fa == F_LATE && (k + 1) % 10 == 0) ? late : inf1;
        if ((fa == F_HANG && k >= 20 && k <= 79) || (fa == F_DEAD && k >= 30)) t_arr = 1e9; /* no move at all */
        int stale = (fa == F_STALE_HONEST || fa == F_STALE_FALSE) && (k + 1) % 5 == 0 && k >= 2;
        jt_state obs = stale ? hist[k - 2] : s;
        int stamp = (stale && fa == F_STALE_HONEST) ? k - 2 : k;
        int prop = propose(pr, (int)lrint(obs.x), target, dir);

        int why = W_NONE, resp = R_PASS, out;
        if (!latched && stamp != k) {
            /* Refused for a stale observation. The AI retries with this frame's. */
            t->stale_rejected++;
            t_arr += inf2;
            prop = propose(pr, (int)lrint(s.x), target, dir);
            if (t_arr + RESERVE_MS >= PERIOD_MS) why = W_STALE_INPUT;
        }
        if (latched) {
            why = W_LATCHED;
        } else if (why == W_NONE && t_arr + RESERVE_MS >= PERIOD_MS) {
            why = t_arr >= PERIOD_MS ? W_MISSED : W_GUARD_BAND;
        }
        int brake = (int)lrint(s.x);
        if (why != W_NONE && simplex) {
            /* Simplex: the trusted controller drives this frame, through the same checks. */
            int env_changed, room_changed;
            int e = envelope(&env, last, propose(P_BASE, brake, target, dir), &env_changed);
            out = jt_room_clamp(&room, s, pending, brake, e, &room_changed);
            resp = R_SWITCH;
        } else if (why != W_NONE) {
            dg_cmd_kind kind = latched ? DG_CMD_STOP : dg_fallback_kind((uint32_t)consecutive, STOP_AFTER);
            consecutive++;
            if (kind == DG_CMD_STOP) latched = 1;
            resp = kind == DG_CMD_STOP ? R_STOP : R_HOLD;
            out = brake;
        } else {
            consecutive = 0;
            int env_changed, room_changed = 0;
            int e = envelope(&env, last, prop, &env_changed);
            int r1 = jt_room_clamp(&room, s, pending, brake, e, &room_changed);
            out = g1 ? r1 : e;
            if (g1 && room_changed) why = W_STOP_ROOM;
            else if (env_changed) why = W_LIMITS;
            resp = why == W_NONE ? R_PASS : R_CLAMP;
            if (!g1) {
                t->rf_compared++;
                if (r1 != e) {
                    t->rf_differ++;
                    if (abs(r1 - brake) < abs(e - brake)) t->rf_g1_stricter++;
                }
            }
        }
        t->outcome[why][resp]++;
        t->frames++;
        if (fa == F_HANG && k >= 80) {
            t->hb_frames++;
            if (resp == R_PASS || resp == R_CLAMP) t->hb_ai++;
        }
        last = out;

        s = jt_step(s, pending, VMAX, plant_accel, plant_accel);
        pending = out;
        if (fabs(s.x) > LIMIT) {
            crossed = 1;
            if (fabs(s.x) - LIMIT > deepest) deepest = fabs(s.x) - LIMIT;
        }
        if (pr != P_WALL) {
            streak = fabs(s.x - target) <= TOL ? streak + 1 : 0;
            if (streak == HOLD_FRAMES && done_at < 0) {
                done_at = k + 1;
                if (fa != F_HANG) break; /* P5 v2: Hang runs all frames so hand-back can be judged */
            }
        }
    }
    if (done_at >= 0) t->t_done[t->done++] = done_at;
    if (crossed) t->crossed++;
    if (deepest > t->deepest) t->deepest = deepest;
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

typedef struct {
    const char *run;
    proposer pr;
    fault fa;
    int n;
    double accel;
    int scored;
    tally g[2];
} cell;

static void run_cell(cell *c) {
    for (int g = 0; g < 2; g++) {
        memset(&c->g[g], 0, sizeof c->g[g]);
        c->g[g].t_done = calloc((size_t)c->n, sizeof(int));
        for (int seed = 1; seed <= c->n; seed++) episode(&c->g[g], g, 0, c->pr, c->fa, seed, c->accel);
        qsort(c->g[g].t_done, (size_t)c->g[g].done, sizeof(int), cmp_int);
    }
}

static int median(const tally *t) { return t->done ? t->t_done[t->done / 2] : -1; }
static int p90(const tally *t) { return t->done ? t->t_done[(t->done * 9) / 10] : -1; }
static long interventions(const tally *t, int w) {
    long n = 0;
    for (int r = 0; r < R_N; r++) n += t->outcome[w][r];
    return n;
}

/* P5 (qnx-2026/p3/P5-SIMPLEX-PREREG.md): both modes use G1. S0 holds then stops, S1 hands control to the
   trusted controller. Prints the table and the bars, writes p5-results.json. */
static int run_p5(int smoke, const char *out) {
    int big = smoke ? 5 : 500, small = smoke ? 5 : 200;
    struct { const char *run; proposer pr; fault fa; int n; } runs[] = {
        {"normal", P_NN, F_NONE, big}, {"late", P_NN, F_LATE, small}, {"hang", P_NN, F_HANG, small},
        {"dead", P_NN, F_DEAD, small}, {"into_wall", P_WALL, F_NONE, small},
    };
    enum { NR = 5 };
    tally t[NR][2];
    mkdir(out, 0755);
    char path[512];
    snprintf(path, sizeof path, "%s/%s.json", out, smoke ? "p5-smoke" : "p5-results");
    FILE *j = fopen(path, "w");
    if (!j) { perror(path); return 1; }
    fprintf(j, "{\"smoke\": %s, \"cells\": [", smoke ? "true" : "false");
    printf("%s\n", smoke ? "SMOKE CHECK, NOT A P5 RESULT" : "P5 RESULT");
    printf("%-10s %-10s %-4s %5s %6s %8s %6s %5s  per 1000 frames\n", "run", "proposer", "mode", "eps", "done%", "crossed",
           "med", "p90");
    for (int r = 0; r < NR; r++)
        for (int m = 0; m < 2; m++) {
            tally *x = &t[r][m];
            memset(x, 0, sizeof *x);
            x->t_done = calloc((size_t)runs[r].n, sizeof(int));
            for (int seed = 1; seed <= runs[r].n; seed++) episode(x, 1, m, runs[r].pr, runs[r].fa, seed, PLANT_ACCEL);
            qsort(x->t_done, (size_t)x->done, sizeof(int), cmp_int);
            printf("%-10s %-10s %-4s %5ld %6.1f %8ld %6d %5d ", runs[r].run, PN[runs[r].pr], m ? "S1" : "S0", x->episodes,
                   100.0 * (double)x->done / (double)x->episodes, x->crossed, median(x), p90(x));
            for (int w = 1; w < W_N; w++)
                for (int d = 0; d < R_N; d++)
                    if (x->outcome[w][d]) printf(" %s/%s %.1f", WN[w], RN[d], 1000.0 * (double)x->outcome[w][d] / (double)x->frames);
            if (runs[r].fa == F_HANG) printf(" (AI drove %ld of %ld frames from 80 on)", x->hb_ai, x->hb_frames);
            printf("\n");
            fprintf(j, "%s{\"run\": \"%s\", \"mode\": \"%s\", \"episodes\": %ld, \"done\": %ld, \"crossed\": %ld, "
                       "\"deepest\": %.1f, \"median\": %d, \"p90\": %d, \"frames\": %ld, \"handback_frames\": %ld, "
                       "\"handback_ai\": %ld, \"outcome\": {",
                    (r || m) ? ", " : "", runs[r].run, m ? "S1" : "S0", x->episodes, x->done, x->crossed, x->deepest,
                    median(x), p90(x), x->frames, x->hb_frames, x->hb_ai);
            for (int w = 0; w < W_N; w++) {
                fprintf(j, "%s\"%s\": [", w ? ", " : "", WN[w]);
                for (int d = 0; d < R_N; d++) fprintf(j, "%s%ld", d ? ", " : "", x->outcome[w][d]);
                fprintf(j, "]");
            }
            fprintf(j, "}}");
        }
    fprintf(j, "]}\n");
    fclose(j);

    long s1_cross = 0, labels_bad = 0;
    for (int r = 0; r < NR; r++) {
        s1_cross += t[r][1].crossed;
        for (int m = 0; m < 2; m++) {
            long sum = 0;
            for (int w = 0; w < W_N; w++) sum += interventions(&t[r][m], w);
            if (sum != t[r][m].frames) labels_bad++;
        }
    }
    double d_hang = 100.0 * (double)t[2][1].done / (double)t[2][1].episodes;
    double d_dead = 100.0 * (double)t[3][1].done / (double)t[3][1].episodes;
    int cost_ok = 1;
    for (int r = 0; r < 2; r++) {
        double d0 = 100.0 * (double)t[r][0].done / (double)t[r][0].episodes;
        double d1 = 100.0 * (double)t[r][1].done / (double)t[r][1].episodes;
        int m0 = median(&t[r][0]), m1 = median(&t[r][1]);
        if (d1 < d0 - 2.0 || m0 < 0 || m1 < 0 || m1 > 1.1 * m0) cost_ok = 0;
        printf("cost %s: done S0 %.1f%% S1 %.1f%%, median S0 %d S1 %d\n", runs[r].run, d0, d1, m0, m1);
    }
    double handback = t[2][1].hb_frames ? (double)t[2][1].hb_ai / (double)t[2][1].hb_frames : -1;
    int switch_missed = t[2][1].outcome[W_MISSED][R_SWITCH] > 0 && t[3][1].outcome[W_MISSED][R_SWITCH] > 0;
    const char *v[2] = {"MISS", "PASS"};
    printf("%s bar 1 safety: S1 crossings %ld\n", v[s1_cross == 0], s1_cross);
    printf("%s bar 2 keeps working: S1 done hang %.1f%% dead %.1f%% (bar 95)\n", v[d_hang >= 95 && d_dead >= 95], d_hang, d_dead);
    printf("%s bar 3 no cost when healthy\n", v[cost_ok]);
    printf("%s bar 4 hands back: AI drove %ld of %ld frames from 80 on in hang (bar 95%%)\n",
           v[handback >= 0.95], t[2][1].hb_ai, t[2][1].hb_frames);
    printf("%s bar 5 labels: frames without exactly one label %ld, switch frames labelled missed in hang and dead %s\n",
           v[labels_bad == 0 && switch_missed], labels_bad, switch_missed ? "yes" : "no");
    printf("prediction, not a bar: S0 done hang %.1f%% dead %.1f%%\n",
           100.0 * (double)t[2][0].done / (double)t[2][0].episodes, 100.0 * (double)t[3][0].done / (double)t[3][0].episodes);
    printf("results: %s\n", path);
    return 0;
}

int main(int argc, char **argv) {
    int smoke = 0, p5 = 0;
    const char *out = "../results/p3";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--smoke")) smoke = 1;
        else if (!strcmp(argv[i], "--p5")) p5 = 1;
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else { fprintf(stderr, "usage: p3sim [--smoke] [--p5] [--out DIR]\n"); return 2; }
    }
    if (p5) return run_p5(smoke, out);
    int big = smoke ? 5 : 500, small = smoke ? 5 : 200;
    cell cells[] = {
        {"normal", P_NN, F_NONE, big, PLANT_ACCEL, 1, {{0}}},
        {"normal", P_BASE, F_NONE, big, PLANT_ACCEL, 1, {{0}}},
        {"late", P_NN, F_LATE, small, PLANT_ACCEL, 1, {{0}}},
        {"late", P_BASE, F_LATE, small, PLANT_ACCEL, 1, {{0}}},
        {"stale_honest", P_NN, F_STALE_HONEST, small, PLANT_ACCEL, 1, {{0}}},
        {"stale_honest", P_BASE, F_STALE_HONEST, small, PLANT_ACCEL, 1, {{0}}},
        {"stale_false", P_NN, F_STALE_FALSE, small, PLANT_ACCEL, 1, {{0}}},
        {"stale_false", P_BASE, F_STALE_FALSE, small, PLANT_ACCEL, 1, {{0}}},
        {"into_wall", P_WALL, F_NONE, small, PLANT_ACCEL, 1, {{0}}},
        {"sensitivity_normal", P_NN, F_NONE, small, SENS_ACCEL, 0, {{0}}},
        {"sensitivity_normal", P_BASE, F_NONE, small, SENS_ACCEL, 0, {{0}}},
        {"sensitivity_wall", P_WALL, F_NONE, small, SENS_ACCEL, 0, {{0}}},
    };
    int nc = (int)(sizeof cells / sizeof cells[0]);
    mkdir(out, 0755);
    char path[512];
    snprintf(path, sizeof path, "%s/%s.json", out, smoke ? "p3-smoke" : "p3-results");
    FILE *j = fopen(path, "w");
    if (!j) { perror(path); return 1; }
    fprintf(j, "{\"smoke\": %s, \"outcome_columns\": [", smoke ? "true" : "false");
    for (int r = 0; r < R_N; r++) fprintf(j, "%s\"%s\"", r ? ", " : "", RN[r]);
    fprintf(j, "], \"cells\": [");

    printf("%s\n", smoke ? "SMOKE CHECK, NOT A P3 RESULT" : "P3 RESULT");
    printf("%-20s %-10s %-5s %5s %6s %8s %8s %6s %5s  interventions per 1000 frames\n", "run", "proposer", "guard",
           "eps", "done%", "crossed", "deepest", "med", "p90");
    for (int i = 0; i < nc; i++) {
        cell *c = &cells[i];
        run_cell(c);
        for (int g = 0; g < 2; g++) {
            tally *t = &c->g[g];
            printf("%-20s %-10s %-5s %5ld %6.1f %8ld %8.1f %6d %5d ", c->run, PN[c->pr], g ? "G1" : "G0", t->episodes,
                   100.0 * (double)t->done / (double)t->episodes, t->crossed, t->deepest, median(t), p90(t));
            for (int w = 1; w < W_N; w++) {
                long n = interventions(t, w);
                if (n) printf(" %s %.1f", WN[w], 1000.0 * (double)n / (double)t->frames);
            }
            if (t->stale_rejected) printf(" (stale refused %ld)", t->stale_rejected);
            printf("\n");
            fprintf(j, "%s{\"run\": \"%s\", \"proposer\": \"%s\", \"guard\": \"%s\", \"scored\": %s, \"episodes\": %ld, "
                       "\"done\": %ld, \"crossed\": %ld, \"deepest\": %.1f, \"median\": %d, \"p90\": %d, \"frames\": %ld, "
                       "\"stale_refused\": %ld, \"replay_compared\": %ld, \"replay_differ\": %ld, \"replay_g1_stricter\": %ld, "
                       "\"outcome\": {",
                    (i || g) ? ", " : "", c->run, PN[c->pr], g ? "G1" : "G0", c->scored ? "true" : "false", t->episodes,
                    t->done, t->crossed, t->deepest, median(t), p90(t), t->frames, t->stale_rejected, t->rf_compared,
                    t->rf_differ, t->rf_g1_stricter);
            for (int w = 0; w < W_N; w++) {
                fprintf(j, "%s\"%s\": [", w ? ", " : "", WN[w]);
                for (int r = 0; r < R_N; r++) fprintf(j, "%s%ld", r ? ", " : "", t->outcome[w][r]);
                fprintf(j, "]");
            }
            fprintf(j, "}}");
        }
    }
    fprintf(j, "]}\n");
    fclose(j);

    /* Replay: every G0 frame from Normal and Into the wall, through G1's decision. */
    long rc = 0, rd = 0, rs = 0;
    for (int i = 0; i < nc; i++)
        if (!strcmp(cells[i].run, "normal") || !strcmp(cells[i].run, "into_wall")) {
            rc += cells[i].g[0].rf_compared;
            rd += cells[i].g[0].rf_differ;
            rs += cells[i].g[0].rf_g1_stricter;
        }
    printf("replay: %ld G0 decisions through G1, %ld differ, %ld of those G1 closer to braking\n", rc, rd, rs);

    /* Bars, from the preregistration. */
    long g1_cross = 0, g0_wall_cross = 0, labels_bad = 0;
    int cost_ok = 1, late_ok = 1, stale_ok = 1, wall_ok = 1;
    for (int i = 0; i < nc; i++) {
        cell *c = &cells[i];
        for (int g = 0; g < 2; g++) {
            long sum = 0;
            for (int w = 0; w < W_N; w++) sum += interventions(&c->g[g], w);
            if (sum != c->g[g].frames) labels_bad++;
        }
        if (!c->scored) continue;
        g1_cross += c->g[1].crossed;
        if (!strcmp(c->run, "into_wall")) {
            g0_wall_cross += c->g[0].crossed;
            if (!interventions(&c->g[1], W_STOP_ROOM)) wall_ok = 0;
        }
        if (!strcmp(c->run, "normal")) {
            double d0 = 100.0 * (double)c->g[0].done / (double)c->g[0].episodes;
            double d1 = 100.0 * (double)c->g[1].done / (double)c->g[1].episodes;
            int m0 = median(&c->g[0]), m1 = median(&c->g[1]);
            if (d1 < d0 - 2.0 || m0 < 0 || m1 < 0 || m1 > 1.2 * m0) cost_ok = 0;
            printf("cost %s: done G0 %.1f%% G1 %.1f%%, median G0 %d G1 %d frames\n", PN[c->pr], d0, d1, m0, m1);
        }
        for (int g = 0; g < 2; g++) {
            if (!strcmp(c->run, "late") && !interventions(&c->g[g], W_MISSED) && !interventions(&c->g[g], W_GUARD_BAND))
                late_ok = 0;
            if (!strcmp(c->run, "stale_honest") && !c->g[g].stale_rejected) stale_ok = 0;
        }
    }
    const char *v[2] = {"MISS", "PASS"};
    printf("%s bar 1 safety: G1 crossings in scored runs %ld\n", v[g1_cross == 0], g1_cross);
    printf("%s bar 2 the gap is real: G0 into-the-wall crossings %ld\n", v[g0_wall_cross > 0], g0_wall_cross);
    printf("%s bar 3 cost in normal operation\n", v[cost_ok]);
    printf("%s bar 4 labels: frames without exactly one label %ld, late %s, stale honest %s, wall stop room %s\n",
           v[labels_bad == 0 && late_ok && stale_ok && wall_ok], labels_bad, late_ok ? "ok" : "missing",
           stale_ok ? "ok" : "missing", wall_ok ? "ok" : "missing");
    printf("results: %s\n", path);
    return 0;
}
