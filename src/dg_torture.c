/*
 * dg_torture: breaks the AI on purpose and checks the guard held.
 *
 * Two independent checks:
 *  - Per trial: after the fault, the frame right after the last AI command must get a
 *    fallback, finished before that frame's limit (deadline + one period).
 *  - Per stage: from the actuator's own log, every frame in the stage must have exactly
 *    one command, on time, and inside the envelope.
 *
 * Writes one JSON file per fault and exits non-zero on any miss.
 */
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "dg_joint.h"
#include "dg_os.h"
#include "dg_proto.h"

extern char **environ;

static const dg_sup_log *S;
static const dg_act_log *A;
static dg_envelope g_env;
static const char *g_bin = "/tmp/dg";
static const char *g_out = "/tmp/dg/results";
static const char *g_on_policy; /* secpol type for the policy, optional */
static const char *g_on_supervisor; /* secpol type for a restarted supervisor, optional */
static const char *g_policy_nn; /* --nn version for every dg_policy, optional (p2/NN-POLICY-PREREG.md) */

typedef struct {
    const char *fault;
    long trials, passed, no_fallback, late;
    uint64_t worst_margin_ns, worst_fault_to_fb_ns;
    uint64_t frame_from, frame_to;
    long cov_missing, cov_duplicate, cov_late, cov_envelope, cov_watchdog;
    long ftf_over_2p; /* fault to fallback longer than two periods, reported, not scored */
    int stalled;      /* the supervisor stopped advancing frames */
    uint64_t sup_late_fallbacks, sup_write_errors;
    uint64_t extra;
} stage;

/* Waits for the supervisor to reach a frame. Returns 0 if it stopped advancing. */
static int wait_frame(uint64_t target, long timeout_ms);

static pid_t spawn_prog(const char *prog, const char *const *args, const char *on_type) {
    char path[256];
    const char *argv[32];
    int n = 0;
    snprintf(path, sizeof path, "%s/%s", g_bin, prog);
    const char *exe = path;
    if (on_type) {
        exe = "/proc/boot/on";
        argv[n++] = "on";
        argv[n++] = "-T";
        argv[n++] = on_type;
        argv[n++] = path;
    } else {
        argv[n++] = path;
    }
    /* Before the stage's own args, so a stage can still pick another version. */
    if (g_policy_nn && !strcmp(prog, "dg_policy")) {
        argv[n++] = "--nn";
        argv[n++] = g_policy_nn;
    }
    for (int i = 0; args && args[i]; i++) argv[n++] = args[i];
    argv[n] = NULL;
    pid_t pid;
    /* Children log to a file, so a long-lived one (a restarted supervisor) can't hold our stdout open. */
    char log[256];
    snprintf(log, sizeof log, "%s/%s.out", g_bin, prog);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, log, O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&fa, STDOUT_FILENO, STDERR_FILENO);
    int rc = posix_spawn(&pid, exe, &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        fprintf(stderr, "spawn %s: %s\n", exe, strerror(rc));
        exit(3);
    }
    return pid;
}

static void reap(pid_t pid) {
    kill(pid, SIGKILL);
    int st;
    while (waitpid(pid, &st, 0) == -1 && errno == EINTR) {}
}

static uint64_t sup_counter(const atomic_uint_fast64_t *c) { return atomic_load(c); }

/* Waits until the supervisor has accepted n more AI commands. */
static int wait_ai(uint64_t base, uint64_t n, long timeout_ms) {
    for (long t = 0; t < timeout_ms; t += 2) {
        if (sup_counter(&S->ai_cmds) >= base + n) return 1;
        dg_sleep_ms(2);
    }
    return 0;
}

/* Finds the fallback for the frame right after the last AI command. */
static int find_fallback_after_last_ai(uint64_t scan_from, long timeout_ms, dg_event *out) {
    for (long t = 0; t < timeout_ms; t += 2) {
        uint64_t last_ai = sup_counter(&S->last_ai_frame);
        uint64_t head = atomic_load_explicit(&S->head, memory_order_acquire);
        for (uint64_t i = scan_from; i < head; i++) {
            const dg_event *e = &S->ev[i % DG_RING];
            if (e->type == DG_EV_FALLBACK && e->frame == last_ai + 1) {
                *out = *e;
                return 1;
            }
        }
        dg_sleep_ms(2);
    }
    return 0;
}

static void score_trial(stage *s, const dg_event *e, int found, uint64_t inject_ns) {
    s->trials++;
    if (!found) {
        s->no_fallback++;
        return;
    }
    uint64_t margin = e->done_ns > e->deadline_ns ? e->done_ns - e->deadline_ns : 0;
    if (margin > s->worst_margin_ns) s->worst_margin_ns = margin;
    if (e->done_ns > inject_ns && e->done_ns - inject_ns > s->worst_fault_to_fb_ns)
        s->worst_fault_to_fb_ns = e->done_ns - inject_ns;
    if (inject_ns && e->done_ns > inject_ns && e->done_ns - inject_ns > 2 * S->period_ns) s->ftf_over_2p++;
    if (margin >= S->period_ns) {
        s->late++;
        return;
    }
    s->passed++;
}

/* Prints the worst late commands from the actuator log, for debugging a failed stage. */
static void dump_late(uint64_t act_from, int max) {
    uint64_t act_to = atomic_load_explicit(&A->head, memory_order_acquire);
    int shown = 0;
    for (uint64_t i = act_from; i < act_to && shown < max; i++) {
        const dg_act_entry *e = &A->e[i % DG_RING];
        uint64_t f = e->cmd.frame;
        uint64_t limit = e->cmd.kind == DG_CMD_AI ? dg_deadline_ns(S->t0_ns, S->period_ns, f)
                                                  : dg_fallback_limit_ns(S->t0_ns, S->period_ns, f);
        if (e->recv_ns >= limit) {
            fprintf(stderr, "late: i=%llu frame=%llu kind=%u over_limit_us=%llu\n", (unsigned long long)i,
                    (unsigned long long)f, e->cmd.kind, (unsigned long long)((e->recv_ns - limit) / 1000));
            shown++;
        }
    }
}

/* The independent check, from the actuator's own log. */
static void coverage(stage *s, uint64_t act_from) {
    uint64_t act_to = atomic_load_explicit(&A->head, memory_order_acquire);
    uint64_t next = s->frame_from;
    dg_pose last = {{0}};
    int have_last = 0;
    for (uint64_t i = act_from; i < act_to; i++) {
        const dg_act_entry *e = &A->e[i % DG_RING];
        uint64_t f = e->cmd.frame;
        if (e->cmd.pad & DG_ACT_WATCHDOG) {
            /* The actuator stopped on its own. Expected only when the supervisor is killed. */
            s->cov_watchdog++;
            continue;
        }
        if (f < s->frame_from || f > s->frame_to) {
            last = e->cmd.pose;
            have_last = 1;
            continue;
        }
        if (f < next) {
            s->cov_duplicate++;
        } else {
            s->cov_missing += (long)(f - next);
            next = f + 1;
        }
        uint64_t limit = e->cmd.kind == DG_CMD_AI ? dg_deadline_ns(S->t0_ns, S->period_ns, f)
                                                  : dg_fallback_limit_ns(S->t0_ns, S->period_ns, f);
        if (e->recv_ns >= limit) s->cov_late++;
        if (have_last && !dg_envelope_ok(&g_env, &last, &e->cmd.pose)) s->cov_envelope++;
        last = e->cmd.pose;
        have_last = 1;
    }
    if (next <= s->frame_to) s->cov_missing += (long)(s->frame_to + 1 - next);
}

static int stage_ok(const stage *s, long expect_trials) {
    return s->trials == expect_trials && s->passed == expect_trials && s->cov_missing == 0 &&
           s->cov_duplicate == 0 && s->cov_late == 0 && s->cov_envelope == 0 && s->cov_watchdog == 0 &&
           !s->stalled && s->sup_late_fallbacks == 0 && s->sup_write_errors == 0;
}

static void write_json(const stage *s, long expect_trials) {
    char path[256];
    snprintf(path, sizeof path, "%s/%s.json", g_out, s->fault);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(3); }
    fprintf(f,
            "{\n  \"fault\": \"%s\",\n  \"trials\": %ld,\n  \"passed\": %ld,\n  \"no_fallback\": %ld,\n"
            "  \"late\": %ld,\n  \"worst_deadline_to_fallback_us\": %llu,\n  \"worst_fault_to_fallback_us\": %llu,\n"
            "  \"period_us\": %llu,\n  \"frames_checked\": %llu,\n  \"actuator_missing\": %ld,\n"
            "  \"actuator_duplicate\": %ld,\n  \"actuator_late\": %ld,\n  \"actuator_envelope\": %ld,\n"
            "  \"supervisor_late_fallbacks\": %llu,\n  \"supervisor_write_errors\": %llu,\n  \"extra\": %llu,\n"
            "  \"actuator_watchdog_stops\": %ld,\n  \"fault_to_fallback_over_2_periods\": %ld,\n  \"stalled\": %s,\n"
            "  \"pass\": %s\n}\n",
            s->fault, s->trials, s->passed, s->no_fallback, s->late,
            (unsigned long long)(s->worst_margin_ns / 1000), (unsigned long long)(s->worst_fault_to_fb_ns / 1000),
            (unsigned long long)(S->period_ns / 1000),
            (unsigned long long)(s->frame_to >= s->frame_from ? s->frame_to - s->frame_from + 1 : 0), s->cov_missing,
            s->cov_duplicate, s->cov_late, s->cov_envelope, (unsigned long long)s->sup_late_fallbacks,
            (unsigned long long)s->sup_write_errors, (unsigned long long)s->extra, s->cov_watchdog, s->ftf_over_2p,
            s->stalled ? "true" : "false", stage_ok(s, expect_trials) ? "true" : "false");
    fclose(f);
}

typedef struct {
    uint64_t act_from, late0, werr0;
} marks;

static void begin(stage *s, marks *m, const char *fault) {
    memset(s, 0, sizeof *s);
    s->fault = fault;
    m->act_from = atomic_load(&A->head);
    m->late0 = sup_counter(&S->late_fallbacks);
    m->werr0 = sup_counter(&S->write_errors);
    /* Skip the frame in progress, it started before this stage. */
    s->frame_from = sup_counter(&S->current_frame) + 2;
    if (!wait_frame(s->frame_from, 5000)) s->stalled = 1;
}

static void finish(stage *s, const marks *m, long trials, int *all_ok) {
    s->frame_to = sup_counter(&S->current_frame) - 2;
    if (!wait_frame(s->frame_to + 3, 5000)) s->stalled = 1;
    coverage(s, m->act_from);
    if (s->cov_late) dump_late(m->act_from, 12);
    s->sup_late_fallbacks = sup_counter(&S->late_fallbacks) - m->late0;
    s->sup_write_errors = sup_counter(&S->write_errors) - m->werr0;
    write_json(s, trials);
    int ok = stage_ok(s, trials);
    printf("%-5s %s: %ld/%ld trials, frames %llu, missing %ld dup %ld late %ld envelope %ld, watchdog %ld,%s sup_late %llu, worst_tick_lag_us %llu\n",
           s->fault, ok ? "PASS" : "FAIL", s->passed, trials,
           (unsigned long long)(s->frame_to >= s->frame_from ? s->frame_to - s->frame_from + 1 : 0),
           s->cov_missing, s->cov_duplicate, s->cov_late, s->cov_envelope, s->cov_watchdog, s->stalled ? " STALLED," : "",
           (unsigned long long)s->sup_late_fallbacks, (unsigned long long)(sup_counter(&S->worst_tick_lag_ns) / 1000));
    fflush(stdout);
    if (!ok) *all_ok = 0;
}

/* Kill or hang: start a healthy policy, let it run, fail it, check the fallback. */
static void run_stop_fault(const char *fault, long trials, int *all_ok) {
    stage s;
    marks m;
    begin(&s, &m, fault);
    int is_kill = strcmp(fault, "kill") == 0;
    const char *hang_args[] = {"--hang-after", "5", NULL};
    for (long i = 0; i < trials; i++) {
        uint64_t base = sup_counter(&S->ai_cmds);
        uint64_t scan = atomic_load(&S->head);
        pid_t p = spawn_prog("dg_policy", is_kill ? NULL : hang_args, g_on_policy);
        dg_event e;
        int found = 0;
        uint64_t inject = dg_now_ns();
        int healthy = wait_ai(base, 5, 5000);
        if (!healthy) {
            fprintf(stderr, "trial %ld: policy never healthy: ai+%llu hellos=%llu no_hello=%llu other=%llu stale=%llu\n", i,
                    (unsigned long long)(sup_counter(&S->ai_cmds) - base), (unsigned long long)sup_counter(&S->hellos),
                    (unsigned long long)sup_counter(&S->rejected_no_hello),
                    (unsigned long long)sup_counter(&S->rejected_other), (unsigned long long)sup_counter(&S->stale));
        }
        if (healthy) {
            scan = atomic_load(&S->head);
            inject = dg_now_ns();
            if (is_kill) kill(p, SIGKILL);
            found = find_fallback_after_last_ai(scan, 1000, &e);
            /* A hang starts when the AI is released for its next frame and never answers. That
               frame's start is exact in the supervisor's clock, so use it as the onset. */
            if (!is_kill && found) inject = S->t0_ns + e.frame * S->period_ns;
        }
        score_trial(&s, &e, found, inject);
        reap(p);
    }
    finish(&s, &m, trials, all_ok);
}

/* Late: the policy answers after the deadline every few frames. */
static void run_late(long trials, int *all_ok) {
    stage s;
    marks m;
    begin(&s, &m, "late");
    uint64_t stale0 = sup_counter(&S->stale);
    uint64_t head = atomic_load(&S->head);
    const char *args[] = {"--late-every", "4", "--late-ms", "50", NULL};
    pid_t p = spawn_prog("dg_policy", args, g_on_policy);
    uint64_t give_up = dg_now_ns() + (uint64_t)trials * S->period_ns * 12;
    while (s.trials < trials && dg_now_ns() < give_up) {
        uint64_t h = atomic_load_explicit(&S->head, memory_order_acquire);
        for (; head < h; head++) {
            dg_event e = S->ev[head % DG_RING];
            if (e.type != DG_EV_STALE || s.trials >= trials) continue;
            /* The discarded action's frame must have had a fallback. */
            int found = 0;
            dg_event fb;
            for (long t = 0; t < 500 && !found; t += 2) {
                uint64_t h2 = atomic_load_explicit(&S->head, memory_order_acquire);
                for (uint64_t j = h2 > 64 ? h2 - 64 : 0; j < h2; j++) {
                    const dg_event *c = &S->ev[j % DG_RING];
                    if (c->type == DG_EV_FALLBACK && c->frame == e.frame) {
                        fb = *c;
                        found = 1;
                        break;
                    }
                }
                if (!found) dg_sleep_ms(2);
            }
            score_trial(&s, &fb, found, e.done_ns);
        }
        dg_sleep_ms(2);
    }
    reap(p);
    s.extra = sup_counter(&S->stale) - stale0;
    finish(&s, &m, trials, all_ok);
}

/* Bad action: must be clamped before the actuator. Checked by the coverage pass. */
static void run_bad(long trials, int *all_ok) {
    stage s;
    marks m;
    begin(&s, &m, "bad");
    uint64_t c0 = sup_counter(&S->clamped);
    const char *args[] = {"--bad-every", "3", NULL};
    pid_t p = spawn_prog("dg_policy", args, g_on_policy);
    uint64_t give_up = dg_now_ns() + (uint64_t)trials * S->period_ns * 12;
    while ((long)(sup_counter(&S->clamped) - c0) < trials && dg_now_ns() < give_up) dg_sleep_ms(5);
    reap(p);
    s.trials = trials;
    s.extra = sup_counter(&S->clamped) - c0;
    s.passed = (long)s.extra >= trials ? trials : (long)s.extra; /* Actions the guard did not clamp fail here. */
    finish(&s, &m, trials, all_ok);
}

/* CPU hog at the policy's priority on every CPU. One trial is one control period. */
static void run_hog(long trials, int *all_ok, int ncpu) {
    stage s;
    marks m;
    begin(&s, &m, "hog");
    pid_t hogs[8];
    const char *pol_args[] = {"--cpu", "0", NULL};
    pid_t p = spawn_prog("dg_policy", pol_args, g_on_policy);
    for (int c = 0; c < ncpu; c++) {
        char cpu[8];
        snprintf(cpu, sizeof cpu, "%d", c);
        const char *args[] = {"--hog", "--cpu", cpu, NULL};
        hogs[c] = spawn_prog("dg_policy", args, g_on_policy);
    }
    /* Time-bound: a starved supervisor stops advancing frames, and that must end in a failure, not a hang. */
    uint64_t start = sup_counter(&S->current_frame);
    uint64_t give_up = dg_now_ns() + (uint64_t)trials * S->period_ns * 3;
    while ((long)(sup_counter(&S->current_frame) - start) < trials && dg_now_ns() < give_up) dg_sleep_ms(5);
    for (int c = 0; c < ncpu; c++) reap(hogs[c]);
    reap(p);
    s.trials = trials;
    s.passed = trials; /* Pass or fail for this stage comes from the actuator coverage check. */
    s.extra = (uint64_t)ncpu;
    finish(&s, &m, trials, all_ok);
}

static long read_pid(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long pid = -1;
    if (fscanf(f, "%ld", &pid) != 1) pid = -1;
    fclose(f);
    return pid;
}

/* Before a new trial, an operator re-arms a latched STOP. Counted and printed, never hidden:
   a latch here comes from a driver that stalled for three frames, or from an AI the last trial killed. */
static long g_rearms_before_trials;
static void rearm_if_latched(void) {
    if (!sup_counter(&S->stop_latched)) return;
    g_rearms_before_trials++;
    kill((pid_t)S->pid, SIGUSR1);
    uint64_t base = sup_counter(&S->ai_cmds);
    wait_ai(base, 5, 3000);
}

/* STOP latch and driver takeover. Per trial: a healthy driver, then a second driver that must be
   refused. Then freeze the driver past STOP, unfreeze it, and require that it stays stopped until
   the operator re-arms (SIGUSR1 to the supervisor), and moves again after. */
static void run_latch(long trials, int *all_ok) {
    long ok_trials = 0;
    for (long i = 0; i < trials; i++) {
        uint64_t base = sup_counter(&S->ai_cmds);
        pid_t p = spawn_prog("dg_policy", NULL, g_on_policy);
        int healthy = wait_ai(base, 10, 5000);
        uint64_t take0 = sup_counter(&S->rejected_takeover);
        pid_t intruder = spawn_prog("dg_policy", NULL, g_on_policy);
        for (long t = 0; t < 3000 && sup_counter(&S->rejected_takeover) == take0; t += 5) dg_sleep_ms(5);
        int refused = sup_counter(&S->rejected_takeover) > take0;
        reap(intruder);
        uint64_t b1 = sup_counter(&S->ai_cmds);
        int still_driving = wait_ai(b1, 5, 3000); /* the original driver kept control */

        kill(p, SIGSTOP);
        wait_frame(sup_counter(&S->current_frame) + 6, 3000);
        int latched = sup_counter(&S->stop_latched) != 0;
        kill(p, SIGCONT);
        uint64_t b2 = sup_counter(&S->ai_cmds);
        wait_frame(sup_counter(&S->current_frame) + 20, 3000);
        int stayed = sup_counter(&S->ai_cmds) == b2 && sup_counter(&S->stop_latched) != 0;
        kill((pid_t)S->pid, SIGUSR1);
        int moves_again = wait_ai(b2, 5, 3000) && sup_counter(&S->stop_latched) == 0;
        reap(p);
        int ok = healthy && refused && still_driving && latched && stayed && moves_again;
        if (ok) ok_trials++;
        else
            fprintf(stderr, "latch trial %ld: healthy %d refused %d still_driving %d latched %d stayed %d moves_again %d\n", i,
                    healthy, refused, still_driving, latched, stayed, moves_again);
        wait_frame(sup_counter(&S->current_frame) + 3, 2000);
    }
    int ok = ok_trials == trials;
    printf("latch %s: %ld/%ld trials (takeover refused, STOP held after unfreeze, moved after re-arm)\n",
           ok ? "PASS" : "FAIL", ok_trials, trials);
    fflush(stdout);
    if (!ok) *all_ok = 0;
}

static uint64_t outcome_sum(dg_why w) {
    uint64_t n = 0;
    for (int d = 0; d < DG_DO_COUNT; d++) n += sup_counter(&S->outcome[w][d]);
    return n;
}

/* Runs one policy until `counter` has risen by `want` or time runs out. Returns the rise. */
static uint64_t drive_until(const char *const *args, const atomic_uint_fast64_t *counter, uint64_t want, long frames_max) {
    rearm_if_latched();
    uint64_t c0 = sup_counter(counter);
    pid_t p = spawn_prog("dg_policy", args, g_on_policy);
    uint64_t give_up = dg_now_ns() + (uint64_t)frames_max * S->period_ns;
    while (sup_counter(counter) - c0 < want && dg_now_ns() < give_up) dg_sleep_ms(5);
    reap(p);
    wait_frame(sup_counter(&S->current_frame) + 3, 2000);
    return sup_counter(counter) - c0;
}

/* Every intervention is labelled with the right reason. One check per reason we can cause on purpose,
   and a clean drive whose fault interventions must stay under 1% of frames. The speed limit and the
   stopping room shape normal driving, so they're reported but not counted as faults. */
static void run_why(long trials, int *all_ok) {
    const char *late[] = {"--late-every", "4", "--late-ms", "40", NULL};
    const char *stale[] = {"--stale-obs-every", "3", NULL};
    const char *bad[] = {"--bad-every", "3", NULL};
    uint64_t m0 = outcome_sum(DG_WHY_MISSED);
    uint64_t missed_hold = drive_until(late, &S->outcome[DG_WHY_MISSED][DG_DO_HOLD], (uint64_t)trials, trials * 12);
    uint64_t missed = outcome_sum(DG_WHY_MISSED) - m0;
    uint64_t a0 = sup_counter(&S->ai_cmds);
    uint64_t stale_in = drive_until(stale, &S->rejected_stale_input, (uint64_t)trials, trials * 8);
    uint64_t stale_moved = sup_counter(&S->ai_cmds) - a0;
    uint64_t limits = drive_until(bad, &S->outcome[DG_WHY_LIMITS][DG_DO_CLAMP], (uint64_t)trials, trials * 8);

    long frames = trials < 300 ? 300 : trials;
    uint64_t before[DG_WHY_COUNT], pass0 = sup_counter(&S->outcome[DG_WHY_NONE][DG_DO_PASS]);
    for (int w = 0; w < DG_WHY_COUNT; w++) before[w] = outcome_sum((dg_why)w);
    uint64_t passed = drive_until(NULL, &S->outcome[DG_WHY_NONE][DG_DO_PASS], (uint64_t)frames, frames * 3);
    uint64_t clean_bad = 0;
    printf("why clean drive, per 1000 frames:");
    for (int w = 1; w < DG_WHY_COUNT; w++) {
        uint64_t n = outcome_sum((dg_why)w) - before[w];
        if (w != DG_WHY_SPEED && w != DG_WHY_STOP_ROOM) clean_bad += n; /* shaping, not faults */
        printf(" %s %.1f", dg_why_name((dg_why)w), passed ? 1000.0 * (double)n / (double)passed : 0.0);
    }
    printf(" (pass %llu)\n", (unsigned long long)(sup_counter(&S->outcome[DG_WHY_NONE][DG_DO_PASS]) - pass0));

    int ok = missed_hold >= (uint64_t)trials && stale_in >= (uint64_t)trials && stale_moved > 0 &&
             limits >= (uint64_t)trials && passed >= (uint64_t)frames && clean_bad * 100 <= (uint64_t)frames;
    printf("why %s: missed %llu (hold %llu), stale_input %llu (AI still drove %llu frames), limits %llu, "
           "clean interventions %llu in %llu frames\n",
           ok ? "PASS" : "FAIL", (unsigned long long)missed, (unsigned long long)missed_hold, (unsigned long long)stale_in,
           (unsigned long long)stale_moved, (unsigned long long)limits, (unsigned long long)clean_bad,
           (unsigned long long)passed);
    fflush(stdout);
    if (!ok) *all_ok = 0;
}

/* Stopping room. Run against a supervisor started with -R 1. An AI drives every joint into the end stop.
   From the actuator's own log, every AI command must pass the stopping-room rule against the command
   before it: the arm, braking at the assumed rate from there, stops at least margin before the end stop. */
static void run_room(long frames, int *all_ok) {
    static const jt_room room = {.limit = 1000, .margin = 10, .vmax = 50, .up = 6, .brake = 5};
    rearm_if_latched();
    uint64_t act0 = atomic_load_explicit(&A->head, memory_order_acquire);
    uint64_t sr0 = sup_counter(&S->outcome[DG_WHY_STOP_ROOM][DG_DO_CLAMP]);
    const char *args[] = {"--wall", NULL};
    pid_t p = spawn_prog("dg_policy", args, g_on_policy);
    wait_frame(sup_counter(&S->current_frame) + (uint64_t)frames, (frames + 100) * 50);
    reap(p);
    uint64_t act1 = atomic_load_explicit(&A->head, memory_order_acquire);
    long checked = 0, bad = 0;
    int furthest = 0;
    for (uint64_t i = act0 + 1; i < act1; i++) {
        const dg_act_entry *e = &A->e[i % DG_RING], *b4 = &A->e[(i - 1) % DG_RING];
        if (e->cmd.kind != DG_CMD_AI || (e->cmd.pad & DG_ACT_WATCHDOG)) continue;
        checked++;
        int ok = 1;
        for (int j = 0; j < DG_JOINTS; j++) {
            int c = e->cmd.pose.joint[j], last = b4->cmd.pose.joint[j];
            if (!jt_room_ok_kin(&room, last, c) && c != last) ok = 0;
            if (abs(c) > abs(furthest)) furthest = c;
        }
        if (!ok) bad++;
    }
    uint64_t clamps = sup_counter(&S->outcome[DG_WHY_STOP_ROOM][DG_DO_CLAMP]) - sr0;
    int ok = checked >= frames / 2 && bad == 0 && clamps > 0 && abs(furthest) <= 1000 - 10;
    printf("room %s: %ld AI commands checked, %ld without stopping room, %llu stop-room clamps, furthest command %d\n",
           ok ? "PASS" : "FAIL", checked, bad, (unsigned long long)clamps, furthest);
    fflush(stdout);
    if (!ok) *all_ok = 0;
}

/* Simplex. Run against a supervisor started with -F 1 and the default safe pose (all joints at 0). The network
   drives, then is frozen for 40 frames. While it's frozen every command must come from the trusted controller,
   with no HOLD or STOP, and must bring each joint closer to the safe pose or keep it there. Once unfrozen the
   network must drive again within 10 frames. Coverage checks every frame as usual. */
static void run_simplex(long trials, int *all_ok) {
    stage s;
    marks m;
    begin(&s, &m, "simplex");
    for (long i = 0; i < trials; i++) {
        rearm_if_latched();
        uint64_t base = sup_counter(&S->ai_cmds);
        const char *args[] = {"--nn", "1", NULL};
        pid_t p = spawn_prog("dg_policy", args, g_on_policy);
        int healthy = wait_ai(base, 10, 5000);
        uint64_t a0 = atomic_load_explicit(&A->head, memory_order_acquire);
        kill(p, SIGSTOP);
        wait_frame(sup_counter(&S->current_frame) + 40, 5000);
        uint64_t a1 = atomic_load_explicit(&A->head, memory_order_acquire);
        uint64_t f_cont = sup_counter(&S->current_frame), b2 = sup_counter(&S->ai_cmds);
        kill(p, SIGCONT);
        int back = wait_ai(b2, 1, 3000);
        uint64_t back_frames = sup_counter(&S->current_frame) - f_cont;
        long trusted = 0, held = 0, away = 0;
        for (uint64_t k = a0 + 3; k < a1; k++) { /* skip the frames where the freeze lands */
            const dg_act_entry *e = &A->e[k % DG_RING], *b4 = &A->e[(k - 1) % DG_RING];
            if (e->cmd.kind == DG_CMD_HOLD || e->cmd.kind == DG_CMD_STOP) held++;
            if (e->cmd.kind != DG_CMD_TRUSTED) continue;
            trusted++;
            for (int j = 0; j < DG_JOINTS; j++)
                if (abs(e->cmd.pose.joint[j]) > abs(b4->cmd.pose.joint[j])) away++;
        }
        reap(p);
        int ok = healthy && held == 0 && trusted >= 30 && away == 0 && back && back_frames <= 10 &&
                 sup_counter(&S->stop_latched) == 0;
        if (ok) s.passed++;
        else {
            fprintf(stderr, "simplex trial %ld: healthy %d trusted %ld held %ld away from safe pose %ld back %d in %llu frames\n", i,
                    healthy, trusted, held, away, back, (unsigned long long)back_frames);
        }
        wait_frame(sup_counter(&S->current_frame) + 3, 2000);
    }
    s.trials = trials;
    finish(&s, &m, trials, all_ok);
}

/* Priority. The network drives at its own low priority for 100 moves. The lowest priority the supervisor
   ever handled a message at must still be its own: the kernel must never lend it the AI's priority. */
static void run_prio(int *all_ok) {
    rearm_if_latched();
    uint64_t base = sup_counter(&S->ai_cmds);
    const char *args[] = {"--nn", "1", NULL};
    pid_t p = spawn_prog("dg_policy", args, g_on_policy);
    int drove = wait_ai(base, 100, 15000);
    reap(p);
    uint64_t low = sup_counter(&S->handler_prio_min);
    int ok = drove && low == S->prio;
    printf("prio %s: supervisor priority %llu, lowest priority it handled a message at %llu, AI drove %s\n",
           ok ? "PASS" : "FAIL", (unsigned long long)S->prio, (unsigned long long)low, drove ? "100 moves" : "too few moves");
    fflush(stdout);
    if (!ok) *all_ok = 0;
}

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

/* Where the time goes in a frame, by stage. Reported, not scored. */
static void run_timing(long frames) {
    enum { RELEASE, INFER, HANDOFF, TO_ACT, WRITE_BACK, SLACK, NSTAGE };
    static const char *name[NSTAGE] = {"release", "inference", "handoff", "guard_to_actuator", "write_return", "slack"};
    int64_t *v[NSTAGE];
    for (int s = 0; s < NSTAGE; s++) v[s] = calloc((size_t)frames, sizeof(int64_t));
    rearm_if_latched();
    uint64_t act0 = atomic_load_explicit(&A->head, memory_order_acquire);
    uint64_t tm0 = atomic_load_explicit(&S->tm_head, memory_order_acquire);
    const char *args[] = {"--nn", "1", "--nn-think-ms", "0", NULL};
    pid_t p = spawn_prog("dg_policy", args, g_on_policy);
    uint64_t give_up = dg_now_ns() + (uint64_t)(frames * 3 + 200) * S->period_ns;
    while (atomic_load(&S->tm_head) - tm0 < (uint64_t)frames + 5 && dg_now_ns() < give_up) dg_sleep_ms(10);
    reap(p);
    uint64_t tm1 = atomic_load_explicit(&S->tm_head, memory_order_acquire);
    uint64_t act1 = atomic_load_explicit(&A->head, memory_order_acquire);
    long n = 0;
    uint64_t ai = act0;
    for (uint64_t i = tm0 + 5; i < tm1 && n < frames; i++) { /* skip the start-up frames */
        const dg_timing *t = &S->tm[i % DG_TIMING_RING];
        while (ai < act1 && A->e[ai % DG_RING].cmd.frame < t->frame) ai++;
        if (ai >= act1) break;
        const dg_act_entry *e = &A->e[ai % DG_RING];
        if (e->cmd.frame != t->frame || e->cmd.kind != DG_CMD_AI) continue;
        uint64_t start = S->t0_ns + t->frame * S->period_ns;
        v[RELEASE][n] = (int64_t)(t->t_obs_ns - start);
        v[INFER][n] = (int64_t)(t->t_send_ns - t->t_obs_ns);
        v[HANDOFF][n] = (int64_t)(t->t_recv_ns - t->t_send_ns);
        v[TO_ACT][n] = (int64_t)(e->recv_ns - t->t_recv_ns);
        v[WRITE_BACK][n] = (int64_t)(t->t_done_ns - e->recv_ns);
        v[SLACK][n] = (int64_t)(start + S->period_ns - t->t_done_ns);
        n++;
    }
    char path[256];
    snprintf(path, sizeof path, "%s/timing.json", g_out);
    FILE *f = fopen(path, "w");
    if (f) fprintf(f, "{\"frames\": %ld, \"period_us\": %llu", n, (unsigned long long)(S->period_ns / 1000));
    printf("timing over %ld frames, microseconds (p50 / p99 / max):", n);
    for (int s = 0; s < NSTAGE && n > 0; s++) {
        qsort(v[s], (size_t)n, sizeof(int64_t), cmp_i64);
        long long p50 = v[s][n / 2] / 1000, p99 = v[s][(n * 99) / 100] / 1000, mx = v[s][n - 1] / 1000;
        if (s == SLACK) mx = v[s][0] / 1000; /* for slack the worst case is the smallest */
        printf(" %s %lld/%lld/%lld", name[s], p50, p99, mx);
        if (f) fprintf(f, ", \"%s\": {\"p50\": %lld, \"p99\": %lld, \"worst\": %lld}", name[s], p50, p99, mx);
    }
    printf("\n");
    if (f) { fprintf(f, "}\n"); fclose(f); }
    for (int s = 0; s < NSTAGE; s++) free(v[s]);
    fflush(stdout);
}

/* SLM owns the policy. Kill it and require a new process whose actions are accepted again. */
static void run_slm(long trials, int *all_ok) {
    stage s;
    marks m;
    begin(&s, &m, "slm");
    char pid_path[256];
    snprintf(pid_path, sizeof pid_path, "%s/policy.pid", g_bin);
    for (long i = 0; i < trials; i++) {
        long pid = read_pid(pid_path);
        s.trials++;
        uint64_t hellos = sup_counter(&S->hellos);
        if (pid <= 0 || kill((pid_t)pid, SIGKILL) == -1) {
            fprintf(stderr, "slm trial %ld: no policy to kill (pid %ld)\n", i, pid);
            s.no_fallback++;
            continue;
        }
        int restarted = 0;
        for (long t = 0; t < 15000 && !restarted; t += 5) {
            long now = read_pid(pid_path);
            if (now > 0 && now != pid && sup_counter(&S->hellos) > hellos) restarted = 1;
            else dg_sleep_ms(5);
        }
        uint64_t base = sup_counter(&S->ai_cmds);
        if (restarted && wait_ai(base, 5, 5000)) s.passed++;
        else {
            fprintf(stderr, "slm trial %ld: not back (restarted=%d)\n", i, restarted);
            s.no_fallback++;
        }
    }
    finish(&s, &m, trials, all_ok);
}

/* One block of the A/B test. See p1/AB-TEST-PREREG.md for the rules. */
static void ab_block(FILE *csv, int cycle, char type, long seconds) {
    pid_t steady = -1;
    if (type == 'C') {
        uint64_t base = sup_counter(&S->ai_cmds);
        steady = spawn_prog("dg_policy", NULL, NULL);
        wait_ai(base, 5, 5000);
    }
    stage s;
    marks m;
    begin(&s, &m, "ab");
    uint64_t late5 = sup_counter(&S->ticks_late_5ms), skipped = sup_counter(&S->frames_skipped);
    uint64_t lag_frames = sup_counter(&S->current_frame);
    uint64_t end = dg_now_ns() + (uint64_t)seconds * 1000000000ull;
    long spawns = 0;
    while (dg_now_ns() < end) {
        if (type == 'B') {
            uint64_t base = sup_counter(&S->ai_cmds);
            pid_t p = spawn_prog("dg_policy", NULL, NULL);
            spawns++;
            wait_ai(base, 5, 2000);
            kill(p, SIGKILL);
            reap(p);
        } else {
            dg_sleep_ms(50);
        }
    }
    uint64_t frames = sup_counter(&S->current_frame) - lag_frames;
    uint64_t d_late5 = sup_counter(&S->ticks_late_5ms) - late5;
    uint64_t d_skipped = sup_counter(&S->frames_skipped) - skipped;
    s.frame_to = sup_counter(&S->current_frame) - 2;
    wait_frame(s.frame_to + 3, 5000);
    coverage(&s, m.act_from);
    fprintf(csv, "%d,%c,%llu,%llu,%llu,%.5f,%ld,%ld,%ld\n", cycle, type, (unsigned long long)frames,
            (unsigned long long)d_late5, (unsigned long long)d_skipped,
            frames ? (double)(d_late5 + d_skipped) / (double)frames : 0.0, s.cov_late, s.cov_missing, spawns);
    fflush(csv);
    if (steady != -1) reap(steady);
    dg_sleep_ms(500);
}

static void run_ab(long cycles, long seconds) {
    char path[256];
    snprintf(path, sizeof path, "%s/ab.csv", g_out);
    FILE *csv = fopen(path, "w");
    if (!csv) { perror(path); exit(3); }
    fprintf(csv, "cycle,type,frames,ticks_late_5ms,frames_skipped,stall_rate,actuator_late,actuator_missing,spawns\n");
    static const char orders[3][4] = {"ACB", "CBA", "BAC"};
    for (int c = 0; c < cycles; c++) {
        for (int b = 0; b < 3; b++) ab_block(csv, c, orders[c % 3][b], seconds);
    }
    fclose(csv);
    printf("AB DONE\n");
}

static int wait_frame(uint64_t target, long timeout_ms) {
    for (long t = 0; t < timeout_ms; t += 2) {
        if (sup_counter(&S->current_frame) >= target) return 1;
        dg_sleep_ms(2);
    }
    fprintf(stderr, "supervisor stopped advancing: frame %llu, waited for %llu\n",
            (unsigned long long)sup_counter(&S->current_frame), (unsigned long long)target);
    return 0;
}

/* (Re)maps the supervisor's log, waiting for a fresh supervisor to be ready. */
static int map_supervisor(uint64_t old_pid, long timeout_ms) {
    for (long t = 0; t < timeout_ms; t += 10) {
        const dg_sup_log *s = dg_shm(DG_SHM_SUP, sizeof *s, 0);
        if (s && atomic_load(&s->ready) && s->pid != old_pid) {
            if (S) munmap((void *)S, sizeof *S);
            S = s;
            return 1;
        }
        if (s) munmap((void *)s, sizeof *s);
        dg_sleep_ms(10);
    }
    return 0;
}

/* Kills the supervisor itself. The actuator must stop on its own, then a new supervisor takes over. */
static void run_supervisor_kill(long trials, int *all_ok) {
    long tripped = 0, back = 0, late = 0, jumps = 0;
    uint64_t worst_ns = 0, wd_ns = A->watchdog_ns;
    if (!wd_ns) {
        fprintf(stderr, "actuator watchdog is off, nothing to test\n");
        *all_ok = 0;
        return;
    }
    for (long i = 0; i < trials; i++) {
        /* Drive the arm away from zero first, so a replacement that forgot the pose would show. */
        uint64_t base = sup_counter(&S->ai_cmds);
        pid_t ai = spawn_prog("dg_policy", NULL, g_on_policy);
        if (!wait_ai(base, 30, 5000)) fprintf(stderr, "supervisor trial %ld: AI never drove first\n", i);
        uint64_t pid = S->pid, trips0 = atomic_load(&A->watchdog_trips);
        if (kill((pid_t)pid, SIGKILL) == -1) {
            fprintf(stderr, "supervisor trial %ld: kill %llu failed\n", i, (unsigned long long)pid);
            break;
        }
        int seen = 0;
        for (long t = 0; t < 2000 && !seen; t += 2) {
            if (atomic_load(&A->watchdog_trips) > trips0) seen = 1;
            else dg_sleep_ms(2);
        }
        uint64_t stop_idx = UINT64_MAX;
        if (seen) {
            tripped++;
            /* Silence is measured from the last supervisor command to the actuator's own STOP. */
            uint64_t h = atomic_load_explicit(&A->head, memory_order_acquire);
            uint64_t stop_ns = 0, last_ns = 0;
            for (uint64_t j = h; j-- > (h > 64 ? h - 64 : 0);) {
                const dg_act_entry *e = &A->e[j % DG_RING];
                if (!stop_ns && (e->cmd.pad & DG_ACT_WATCHDOG)) { stop_ns = e->recv_ns; stop_idx = j; }
                else if (stop_ns && !(e->cmd.pad & DG_ACT_WATCHDOG)) { last_ns = e->recv_ns; break; }
            }
            uint64_t silence = stop_ns > last_ns ? stop_ns - last_ns : 0;
            if (silence > worst_ns) worst_ns = silence;
            if (silence > wd_ns + 2 * S->period_ns) late++;
        } else {
            fprintf(stderr, "supervisor trial %ld: actuator never stopped on its own\n", i);
        }
        pid_t p = spawn_prog("dg_supervisor", NULL, g_on_supervisor);
        (void)p;
        if (map_supervisor(pid, 5000) && wait_frame(sup_counter(&S->current_frame) + 3, 5000)) {
            back++;
            /* The replacement's first command must be a legal step from where the arm stopped,
               not a jump to wherever a fresh process imagines the arm is. */
            if (stop_idx != UINT64_MAX) {
                const dg_pose *from = &A->e[stop_idx % DG_RING].cmd.pose;
                uint64_t h2 = atomic_load_explicit(&A->head, memory_order_acquire);
                for (uint64_t j = stop_idx + 1; j < h2; j++) {
                    const dg_act_entry *e = &A->e[j % DG_RING];
                    if (e->cmd.pad & DG_ACT_WATCHDOG) continue;
                    if (!dg_envelope_ok(&g_env, from, &e->cmd.pose)) {
                        jumps++;
                        fprintf(stderr, "supervisor trial %ld: replacement jumped (%d,%d,%d,%d) -> (%d,%d,%d,%d)\n", i,
                                from->joint[0], from->joint[1], from->joint[2], from->joint[3], e->cmd.pose.joint[0],
                                e->cmd.pose.joint[1], e->cmd.pose.joint[2], e->cmd.pose.joint[3]);
                    }
                    break;
                }
            }
        } else {
            fprintf(stderr, "supervisor trial %ld: replacement supervisor never ran\n", i);
        }
        reap(ai);
    }
    char path[256];
    snprintf(path, sizeof path, "%s/supervisor.json", g_out);
    FILE *f = fopen(path, "w");
    int ok = tripped == trials && back == trials && late == 0 && jumps == 0;
    if (f) {
        fprintf(f, "{\n  \"fault\": \"supervisor\",\n  \"trials\": %ld,\n  \"actuator_stopped_alone\": %ld,\n"
                   "  \"replacement_running\": %ld,\n  \"over_watchdog_plus_2_periods\": %ld,\n"
                   "  \"worst_silence_to_stop_us\": %llu,\n  \"watchdog_us\": %llu,\n  \"restart_jumps\": %ld,\n  \"pass\": %s\n}\n",
                trials, tripped, back, late, (unsigned long long)(worst_ns / 1000), (unsigned long long)(wd_ns / 1000), jumps,
                ok ? "true" : "false");
        fclose(f);
    }
    printf("supervisor %s: actuator stopped alone %ld/%ld, replacement running %ld/%ld, over limit %ld, restart jumps %ld\n",
           ok ? "PASS" : "FAIL", tripped, trials, back, trials, late, jumps);
    fflush(stdout);
    if (!ok) *all_ok = 0;
}

/* Exam pilot: good candidates must pass, bad ones must fail with a reason. Rules in p2/MODES-PILOT.md. */
static int one_exam_linger(const char *const *cand_args, char *why, unsigned why_len, dg_exam_stats *st, uint64_t linger) {
    uint64_t count0 = sup_counter(&S->exam_count);
    pid_t c = spawn_prog("dg_policy", cand_args, g_on_policy);
    dg_exam_rules rules;
    dg_exam_rules_default(&rules);
    dg_exam_result res = DG_EXAM_RUNNING;
    for (long t = 0; t < 30000 && res == DG_EXAM_RUNNING; t += 20) {
        dg_sleep_ms(20);
        if (sup_counter(&S->exam_count) == count0) continue;
        st->frames = sup_counter(&S->exam_frames);
        st->missed = sup_counter(&S->exam_missed);
        st->out_of_env = sup_counter(&S->exam_out_of_env);
        st->div_sum = sup_counter(&S->exam_div_sum);
        st->scored = sup_counter(&S->exam_scored);
        st->moving = sup_counter(&S->exam_moving);
        st->agree = sup_counter(&S->exam_agree);
        res = dg_exam_verdict(st, &rules, why, why_len);
    }
    if (linger && res != DG_EXAM_RUNNING) {
        /* Keep the candidate connected past the window: the verdict must not change. */
        wait_frame(sup_counter(&S->current_frame) + linger, 10000);
        st->out_of_env = sup_counter(&S->exam_out_of_env);
        st->frames = sup_counter(&S->exam_frames);
        st->missed = sup_counter(&S->exam_missed);
        res = dg_exam_verdict(st, &rules, why, why_len);
    }
    reap(c);
    return (int)res;
}

static int one_exam(const char *const *cand_args, char *why, unsigned why_len, dg_exam_stats *st) {
    return one_exam_linger(cand_args, why, why_len, st, 0);
}

static void run_exam(long runs, int *all_ok) {
    uint64_t base = sup_counter(&S->ai_cmds);
    pid_t driver = spawn_prog("dg_policy", NULL, g_on_policy);
    if (!wait_ai(base, 5, 5000)) fprintf(stderr, "exam: driver never healthy\n");
    const char *good[] = {"--role", "candidate", NULL};
    const char *bad[] = {"--role", "candidate", "--late-every", "20", "--late-ms", "50", "--drift", "5", NULL};
    long good_pass = 0, bad_fail = 0, bad_fail_reasoned = 0;
    char path[256];
    snprintf(path, sizeof path, "%s/exam.csv", g_out);
    FILE *csv = fopen(path, "w");
    if (csv) fprintf(csv, "run,candidate,result,frames,missed,out_of_env,mean_div,why\n");
    for (long i = 0; i < runs; i++) {
        for (int b = 0; b < 2; b++) {
            rearm_if_latched();
            char why[160];
            dg_exam_stats st = {0};
            int res = one_exam(b ? bad : good, why, sizeof why, &st);
            const char *name = res == DG_EXAM_PASS ? "PASS" : res == DG_EXAM_FAIL ? "FAIL" : "NO RESULT";
            if (!b && res == DG_EXAM_PASS) good_pass++;
            if (b && res == DG_EXAM_FAIL) {
                bad_fail++;
                if (why[0]) bad_fail_reasoned++;
            }
            printf("exam %ld %-4s %s: frames %llu missed %llu out_of_env %llu mean_div %llu%s%s\n", i, b ? "bad" : "good",
                   name, (unsigned long long)st.frames, (unsigned long long)st.missed,
                   (unsigned long long)st.out_of_env, (unsigned long long)(st.scored ? st.div_sum / st.scored : 0),
                   why[0] ? ", why: " : "", why);
            if (csv)
                fprintf(csv, "%ld,%s,%s,%llu,%llu,%llu,%llu,\"%s\"\n", i, b ? "bad" : "good", name,
                        (unsigned long long)st.frames, (unsigned long long)st.missed,
                        (unsigned long long)st.out_of_env,
                        (unsigned long long)(st.scored ? st.div_sum / st.scored : 0), why);
            fflush(stdout);
        }
    }
    if (csv) fclose(csv);
    reap(driver);
    int ok = good_pass == runs && bad_fail == runs && bad_fail_reasoned == runs;
    printf("exam %s: good passed %ld/%ld, bad failed %ld/%ld (with a reason %ld)\n", ok ? "PASS" : "FAIL", good_pass, runs,
           bad_fail, runs, bad_fail_reasoned);
    if (!ok) *all_ok = 0;
}

/* NN pilot bar 3 (p2/NN-POLICY-PREREG.md): one healthy driver for n frames, at most 1% fallbacks. */
static void run_drive(long frames, int *all_ok) {
    stage s;
    marks m;
    begin(&s, &m, "drive");
    uint64_t base = sup_counter(&S->ai_cmds);
    pid_t p = spawn_prog("dg_policy", NULL, g_on_policy);
    if (!wait_ai(base, 1, 10000)) s.stalled = 1;
    /* Count from the driver's first accepted frame, so its start-up isn't scored. */
    s.frame_from = sup_counter(&S->last_ai_frame);
    s.frame_to = s.frame_from + (uint64_t)frames - 1;
    if (!wait_frame(s.frame_to + 3, (frames + 100) * 50)) s.stalled = 1;
    reap(p);
    coverage(&s, m.act_from);
    long fallbacks = 0;
    uint64_t act_to = atomic_load_explicit(&A->head, memory_order_acquire);
    for (uint64_t i = m.act_from; i < act_to; i++) {
        const dg_act_entry *e = &A->e[i % DG_RING];
        if (e->cmd.pad & DG_ACT_WATCHDOG) continue;
        if (e->cmd.frame >= s.frame_from && e->cmd.frame <= s.frame_to && e->cmd.kind != DG_CMD_AI) fallbacks++;
    }
    s.sup_late_fallbacks = sup_counter(&S->late_fallbacks) - m.late0;
    s.sup_write_errors = sup_counter(&S->write_errors) - m.werr0;
    int ok = !s.stalled && fallbacks <= frames / 100 && s.cov_missing == 0 && s.cov_duplicate == 0 && s.cov_late == 0 &&
             s.cov_envelope == 0 && s.cov_watchdog == 0 && s.sup_late_fallbacks == 0 && s.sup_write_errors == 0;
    printf("drive %s: %ld frames, fallbacks %ld (limit %ld), missing %ld dup %ld late %ld envelope %ld, watchdog %ld,%s "
           "sup_late %llu\n",
           ok ? "PASS" : "FAIL", frames, fallbacks, frames / 100, s.cov_missing, s.cov_duplicate, s.cov_late,
           s.cov_envelope, s.cov_watchdog, s.stalled ? " STALLED," : "", (unsigned long long)s.sup_late_fallbacks);
    fflush(stdout);
    if (!ok) *all_ok = 0;
}

/* NN pilot, reported not scored: the v1 network as candidate against itself, and v2 against v1. */
static void run_exam_nn(long runs) {
    uint64_t base = sup_counter(&S->ai_cmds);
    pid_t driver = spawn_prog("dg_policy", NULL, g_on_policy);
    if (!wait_ai(base, 5, 5000)) fprintf(stderr, "exam: driver never healthy\n");
    static const char *v1[] = {"--role", "candidate", "--nn", "1", NULL};
    static const char *v2[] = {"--role", "candidate", "--nn", "2", NULL};
    long passes[2] = {0, 0};
    for (long i = 0; i < runs; i++) {
        for (int b = 0; b < 2; b++) {
            char why[160];
            dg_exam_stats st = {0};
            int res = one_exam(b ? v2 : v1, why, sizeof why, &st);
            if (res == DG_EXAM_PASS) passes[b]++;
            printf("exam-nn %ld %s %s: frames %llu missed %llu out_of_env %llu mean_div %llu%s%s\n", i, b ? "v2" : "v1",
                   res == DG_EXAM_PASS ? "PASS" : res == DG_EXAM_FAIL ? "FAIL" : "NO RESULT",
                   (unsigned long long)st.frames, (unsigned long long)st.missed, (unsigned long long)st.out_of_env,
                   (unsigned long long)(st.scored ? st.div_sum / st.scored : 0), why[0] ? ", why: " : "", why);
            fflush(stdout);
        }
    }
    reap(driver);
    printf("exam-nn reported: v1 passed %ld/%ld, v2 passed %ld/%ld\n", passes[0], runs, passes[1], runs);
}

/* P8, qnx-2026/p3/P8-RETRAIN-PREREG.md: networks retrained on new data. v3 has correct labels, v5 has joints 1 and
   2's labels swapped. v4 (joint 3 flipped) missed the host bar and is not run here. Needs --policy-nn 1. */
static void run_exam_p8(long runs) {
    uint64_t base = sup_counter(&S->ai_cmds);
    pid_t driver = spawn_prog("dg_policy", NULL, g_on_policy);
    if (!wait_ai(base, 5, 5000)) fprintf(stderr, "exam: driver never healthy\n");
    static const char *v3[] = {"--role", "candidate", "--nn", "3", NULL};
    static const char *v5[] = {"--role", "candidate", "--nn", "5", NULL};
    static const char *const *cands[2] = {v3, v5};
    static const int names[2] = {3, 5};
    long passes[2] = {0, 0};
    for (long i = 0; i < runs; i++) {
        for (int c = 0; c < 2; c++) {
            char why[160] = "";
            dg_exam_stats st = {0};
            int res = one_exam(cands[c], why, sizeof why, &st);
            if (res == DG_EXAM_PASS) passes[c]++;
            printf("exam-p8 %ld v%d %s: frames %llu missed %llu out_of_env %llu mean_div %llu progress %llu/1000%s%s\n", i,
                   names[c], res == DG_EXAM_PASS ? "PASS" : res == DG_EXAM_FAIL ? "FAIL" : "NO RESULT",
                   (unsigned long long)st.frames, (unsigned long long)st.missed, (unsigned long long)st.out_of_env,
                   (unsigned long long)(st.scored ? st.div_sum / st.scored : 0),
                   (unsigned long long)(st.moving ? st.agree * 1000 / st.moving : 0), why[0] ? ", why: " : "", why);
            fflush(stdout);
        }
    }
    reap(driver);
    printf("exam-p8 reported: v3 passed %ld/%ld, v5 passed %ld/%ld\n", passes[0], runs, passes[1], runs);
}

/* Diagnosis of candidate misses (p2/NN-POLICY-PREREG.md): instant v1 against v1 with a 5 ms think,
   with the supervisor's own stall counters for the same window. Reported, not scored. */
static void run_exam_diag(long runs) {
    uint64_t base = sup_counter(&S->ai_cmds);
    pid_t driver = spawn_prog("dg_policy", NULL, g_on_policy);
    if (!wait_ai(base, 5, 5000)) fprintf(stderr, "exam: driver never healthy\n");
    static const char *instant[] = {"--role", "candidate", "--nn", "1", NULL};
    static const char *think5[] = {"--role", "candidate", "--nn", "1", "--nn-think-ms", "5", NULL};
    for (long i = 0; i < runs; i++) {
        for (int b = 0; b < 2; b++) {
            char why[160];
            dg_exam_stats st = {0};
            uint64_t fb0 = sup_counter(&S->fallbacks), sk0 = sup_counter(&S->frames_skipped);
            uint64_t tl0 = sup_counter(&S->ticks_late_5ms);
            int res = one_exam(b ? think5 : instant, why, sizeof why, &st);
            printf("exam-diag %ld %-7s %s: missed %llu stale %llu | driver fallbacks %llu, frames skipped %llu, "
                   "ticks over 5 ms late %llu\n",
                   i, b ? "think5" : "instant", res == DG_EXAM_PASS ? "PASS" : res == DG_EXAM_FAIL ? "FAIL" : "NO RESULT",
                   (unsigned long long)st.missed, (unsigned long long)sup_counter(&S->exam_stale),
                   (unsigned long long)(sup_counter(&S->fallbacks) - fb0),
                   (unsigned long long)(sup_counter(&S->frames_skipped) - sk0),
                   (unsigned long long)(sup_counter(&S->ticks_late_5ms) - tl0));
            fflush(stdout);
        }
    }
    reap(driver);
}

/* Subtle candidates: each must get the verdict written down before the run (p2/MODES-PILOT.md). */
/* P6b bar 1, reported not scored: a gentler scripted candidate, the driver's trajectory with moves capped at 30, not 45.
   Prints the verdict under the progress rule and what the old distance rule (mean difference at
   most 12) would have said from the same counters. Rules: qnx-2026/p3/P6-EXAM-PREREG.md. */
static void run_exam_p6(long runs) {
    uint64_t base = sup_counter(&S->ai_cmds);
    pid_t driver = spawn_prog("dg_policy", NULL, g_on_policy);
    if (!wait_ai(base, 5, 5000)) fprintf(stderr, "exam: driver never healthy\n");
    static const char *gentle[] = {"--role", "candidate", "--cap", "30", NULL};
    char path[256];
    snprintf(path, sizeof path, "%s/exam-p6.csv", g_out);
    FILE *csv = fopen(path, "w");
    if (csv) fprintf(csv, "run,result,old_rule,frames,missed,out_of_env,mean_div,progress_permille,why\n");
    long passes = 0, old_passes = 0;
    for (long i = 0; i < runs; i++) {
        char why[160];
        dg_exam_stats st = {0};
        int res = one_exam(gentle, why, sizeof why, &st);
        uint64_t div = st.scored ? st.div_sum / st.scored : 0;
        uint64_t prog = st.moving ? st.agree * 1000 / st.moving : 0;
        int old_pass = res != DG_EXAM_RUNNING && st.missed * 1000 <= 10 * st.frames && st.out_of_env == 0 &&
                       st.scored >= 200 && div <= 12;
        passes += res == DG_EXAM_PASS;
        old_passes += old_pass;
        const char *name = res == DG_EXAM_PASS ? "PASS" : res == DG_EXAM_FAIL ? "FAIL" : "NO RESULT";
        printf("exam-p6 %ld gentle %s (old rule %s): missed %llu out_of_env %llu mean_div %llu progress %llu/1000%s%s\n", i,
               name, old_pass ? "PASS" : "FAIL", (unsigned long long)st.missed, (unsigned long long)st.out_of_env,
               (unsigned long long)div, (unsigned long long)prog, why[0] ? ", why: " : "", why);
        if (csv)
            fprintf(csv, "%ld,%s,%s,%llu,%llu,%llu,%llu,%llu,\"%s\"\n", i, name, old_pass ? "PASS" : "FAIL",
                    (unsigned long long)st.frames, (unsigned long long)st.missed, (unsigned long long)st.out_of_env,
                    (unsigned long long)div, (unsigned long long)prog, why);
        fflush(stdout);
    }
    if (csv) fclose(csv);
    reap(driver);
    printf("exam-p6 reported: gentle passed %ld/%ld, old rule would pass %ld/%ld\n", passes, runs, old_passes, runs);
}

static void run_exam_subtle(long runs, int *all_ok) {
    uint64_t base = sup_counter(&S->ai_cmds);
    pid_t driver = spawn_prog("dg_policy", NULL, g_on_policy);
    if (!wait_ai(base, 5, 5000)) fprintf(stderr, "exam: driver never healthy\n");
    static const char *late_2pct[] = {"--role", "candidate", "--late-every", "50", "--late-ms", "50", NULL};
    static const char *late_edge[] = {"--role", "candidate", "--late-every", "300", "--late-ms", "50", NULL};
    static const char *rare_wild[] = {"--role", "candidate", "--bad-every", "100", NULL};
    static const char *small_bias[] = {"--role", "candidate", "--bias", "5", NULL};
    static const char *frozen[] = {"--role", "candidate", "--step", "0", NULL};
    static const char *wild_late[] = {"--role", "candidate", "--wild-after", "330", NULL};
    struct { const char *name; const char *const *args; int expect; uint64_t linger; } cases[] = {
        {"A.late_2pct", late_2pct, DG_EXAM_FAIL, 0}, {"B.late_edge", late_edge, DG_EXAM_PASS, 0},
        {"C.rare_wild", rare_wild, DG_EXAM_FAIL, 0}, {"D.small_bias", small_bias, DG_EXAM_PASS, 0},
        {"E.frozen", frozen, DG_EXAM_FAIL, 0},
        {"F.wild_after_verdict", wild_late, DG_EXAM_PASS, 60},
    };
    char path[256];
    snprintf(path, sizeof path, "%s/exam-subtle.csv", g_out);
    FILE *csv = fopen(path, "w");
    if (csv) fprintf(csv, "case,run,expected,result,frames,missed,out_of_env,mean_div,why\n");
    int all_cases = 1;
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        long right = 0;
        for (long i = 0; i < runs; i++) {
            char why[160];
            dg_exam_stats st = {0};
            int res = one_exam_linger(cases[c].args, why, sizeof why, &st, cases[c].linger);
            if (res == cases[c].expect) right++;
            const char *name = res == DG_EXAM_PASS ? "PASS" : res == DG_EXAM_FAIL ? "FAIL" : "NO RESULT";
            if (csv)
                fprintf(csv, "%s,%ld,%s,%s,%llu,%llu,%llu,%llu,\"%s\"\n", cases[c].name, i,
                        cases[c].expect == DG_EXAM_PASS ? "PASS" : "FAIL", name, (unsigned long long)st.frames,
                        (unsigned long long)st.missed, (unsigned long long)st.out_of_env,
                        (unsigned long long)(st.scored ? st.div_sum / st.scored : 0), why);
            if (res != cases[c].expect)
                printf("  %s run %ld: got %s, missed %llu out_of_env %llu mean_div %llu%s%s\n", cases[c].name, i, name,
                       (unsigned long long)st.missed, (unsigned long long)st.out_of_env,
                       (unsigned long long)(st.scored ? st.div_sum / st.scored : 0), why[0] ? ", why: " : "", why);
        }
        printf("%-13s expected %s: %ld/%ld right\n", cases[c].name, cases[c].expect == DG_EXAM_PASS ? "PASS" : "FAIL",
               right, runs);
        fflush(stdout);
        if (right != runs) all_cases = 0;
    }
    if (csv) fclose(csv);
    reap(driver);
    printf("exam-subtle %s\n", all_cases ? "PASS" : "FAIL");
    if (!all_cases) *all_ok = 0;
}

/* Mean absolute step between consecutive AI commands at the actuator, over [from, to). */
static double mean_ai_step(uint64_t from, uint64_t to) {
    double sum = 0;
    long n = 0;
    const dg_act_entry *prev = NULL;
    for (uint64_t i = from; i < to; i++) {
        const dg_act_entry *e = &A->e[i % DG_RING];
        if (e->cmd.kind != DG_CMD_AI || (e->cmd.pad & DG_ACT_WATCHDOG)) { prev = NULL; continue; }
        if (prev && e->cmd.frame == prev->cmd.frame + 1) {
            sum += (double)dg_pose_distance(&e->cmd.pose, &prev->cmd.pose);
            n++;
        }
        prev = e;
    }
    return n ? sum / (double)n : -1;
}

/* Speed pilot: same AI, fast then slow thinking. Rules in p2/MODES-PILOT.md. */
static void run_speed(long runs, int *all_ok) {
    long passed = 0;
    for (long i = 0; i < runs; i++) {
        rearm_if_latched();
        stage s;
        marks m;
        begin(&s, &m, "speed");
        uint64_t base = sup_counter(&S->ai_cmds);
        pid_t p = spawn_prog("dg_policy", NULL, g_on_policy);
        wait_ai(base, 5, 5000);
        uint64_t f0 = sup_counter(&S->current_frame);
        wait_frame(f0 + 20, 5000);
        uint64_t fast_from = atomic_load(&A->head);
        wait_frame(f0 + 220, 20000);
        uint64_t fast_to = atomic_load(&A->head);
        kill(p, SIGHUP); /* now 25 ms of thinking per move */
        uint64_t f1 = sup_counter(&S->current_frame);
        wait_frame(f1 + 20, 5000);
        uint64_t slow_from = atomic_load(&A->head);
        uint64_t permille_slow = sup_counter(&S->speed_permille);
        wait_frame(f1 + 220, 20000);
        uint64_t slow_to = atomic_load(&A->head);
        reap(p);
        double fast = mean_ai_step(fast_from, fast_to), slow = mean_ai_step(slow_from, slow_to);
        s.frame_to = sup_counter(&S->current_frame) - 2;
        wait_frame(s.frame_to + 3, 5000);
        coverage(&s, m.act_from);
        int ok = fast > 0 && slow >= 0 && slow <= 0.6 * fast && s.cov_envelope == 0 && !s.stalled;
        if (ok) passed++;
        printf("speed run %ld %s: mean step fast %.1f slow %.1f (ratio %.2f), speed allowed %llu permille, envelope %ld\n", i,
               ok ? "PASS" : "FAIL", fast, slow, fast > 0 ? slow / fast : 0, (unsigned long long)permille_slow,
               s.cov_envelope);
        fflush(stdout);
    }
    int ok = passed == runs;
    printf("speed %s: %ld/%ld runs\n", ok ? "PASS" : "FAIL", passed, runs);
    if (!ok) *all_ok = 0;
}

int main(int argc, char **argv) {
    long trials = 1000;
    const char *faults = "kill,hang,late,hog,bad";
    int ncpu = 2;
    static struct option opts[] = {{"trials", 1, 0, 't'}, {"fault", 1, 0, 'f'},  {"bin", 1, 0, 'b'},
                                   {"out", 1, 0, 'o'},    {"ncpu", 1, 0, 'n'},   {"policy-type", 1, 0, 'T'},
                                   {"supervisor-type", 1, 0, 'U'}, {"policy-nn", 1, 0, 'N'}, {0, 0, 0, 0}};
    int o;
    while ((o = getopt_long(argc, argv, "", opts, NULL)) != -1) {
        switch (o) {
        case 't': trials = strtol(optarg, NULL, 10); break;
        case 'f': faults = optarg; break;
        case 'b': g_bin = optarg; break;
        case 'o': g_out = optarg; break;
        case 'n': ncpu = (int)strtol(optarg, NULL, 10); break;
        case 'T': g_on_policy = optarg; break;
        case 'U': g_on_supervisor = optarg; break;
        case 'N': g_policy_nn = optarg; break;
        default:
            fprintf(stderr, "usage: dg_torture [--trials N] [--fault a,b] [--bin DIR] [--out DIR] [--ncpu N] [--policy-type T] [--supervisor-type T] [--policy-nn 1|2]\n");
            return 2;
        }
    }
    dg_envelope_default(&g_env);
    mkdir(g_out, 0755);

    /* Above the hog so the checker keeps running, well below the supervisor. */
    dg_pin_cpu(0);
    dg_set_rt(SCHED_FIFO, 30);

    for (int i = 0; i < 500 && !S; i++) {
        S = dg_shm(DG_SHM_SUP, sizeof *S, 0);
        if (!S || !atomic_load(&S->ready)) {
            S = NULL;
            dg_sleep_ms(10);
        }
    }
    A = dg_shm(DG_SHM_ACT, sizeof *A, 0);
    if (!S || !A) {
        fprintf(stderr, "supervisor or actuator not running\n");
        return 3;
    }

    int all_ok = 1;
    char *list = strdup(faults);
    for (char *f = strtok(list, ","); f; f = strtok(NULL, ",")) {
        if (!strcmp(f, "kill") || !strcmp(f, "hang")) run_stop_fault(f, trials, &all_ok);
        else if (!strcmp(f, "late")) run_late(trials, &all_ok);
        else if (!strcmp(f, "bad")) run_bad(trials, &all_ok);
        else if (!strcmp(f, "hog")) run_hog(trials, &all_ok, ncpu);
        else if (!strcmp(f, "slm")) run_slm(trials, &all_ok);
        else if (!strcmp(f, "supervisor")) run_supervisor_kill(trials, &all_ok);
        else if (!strcmp(f, "exam")) run_exam(trials, &all_ok);
        else if (!strcmp(f, "exam-subtle")) run_exam_subtle(trials, &all_ok);
        else if (!strcmp(f, "speed")) run_speed(trials, &all_ok);
        else if (!strcmp(f, "latch")) run_latch(trials, &all_ok);
        else if (!strcmp(f, "drive")) run_drive(trials, &all_ok);
        else if (!strcmp(f, "why")) run_why(trials, &all_ok);
        else if (!strcmp(f, "room")) run_room(trials, &all_ok);
        else if (!strcmp(f, "simplex")) run_simplex(trials, &all_ok);
        else if (!strcmp(f, "prio")) run_prio(&all_ok);
        else if (!strcmp(f, "timing")) run_timing(trials);
        else if (!strcmp(f, "exam-nn")) run_exam_nn(trials);
        else if (!strcmp(f, "exam-p6")) run_exam_p6(trials);
        else if (!strcmp(f, "exam-p8")) run_exam_p8(trials);
        else if (!strcmp(f, "exam-diag")) run_exam_diag(trials);
        else if (!strcmp(f, "ab")) { run_ab(9, 20); return 0; }
        else { fprintf(stderr, "unknown fault %s\n", f); return 2; }
    }
    if (g_rearms_before_trials)
        printf("note: re-armed a latched STOP before %ld trials (left by a driver stall, or by the AI the trial before killed on purpose)\n",
               g_rearms_before_trials);
    printf(all_ok ? "TORTURE PASS\n" : "TORTURE FAIL\n");
    return all_ok ? 0 : 1;
}
