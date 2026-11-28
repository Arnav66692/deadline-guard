/*
 * dg_status: read-only view of the guard for the operator console.
 * Maps the supervisor's and the actuator's shared logs and prints one JSON line
 * every interval, with counters and every actuator command since the last line.
 * It never writes to either log, so it can't change what it observes.
 */
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include "dg_os.h"
#include "dg_proto.h"

static int alive(uint64_t pid) {
    return pid && (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}

static long read_pid(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long pid = -1;
    if (fscanf(f, "%ld", &pid) != 1) pid = -1;
    fclose(f);
    return pid;
}

static const char *kind_name(const dg_cmd *c) {
    if (c->pad & DG_ACT_WATCHDOG) return "WATCHDOG";
    switch (c->kind) {
    case DG_CMD_AI: return "AI";
    case DG_CMD_HOLD: return "HOLD";
    case DG_CMD_TRUSTED: return "TRUSTED";
    default: return "STOP";
    }
}

int main(int argc, char **argv) {
    long interval_ms = 50;
    const char *pid_file = "/tmp/dg/policy.pid";
    int opt;
    while ((opt = getopt(argc, argv, "i:p:")) != -1) {
        switch (opt) {
        case 'i': interval_ms = strtol(optarg, NULL, 10); break;
        case 'p': pid_file = optarg; break;
        default:
            fprintf(stderr, "usage: dg_status [-i interval_ms] [-p policy_pid_file]\n");
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    const dg_sup_log *S = NULL;
    const dg_act_log *A = NULL;
    uint64_t act_seen = 0;
    int act_started = 0;

    for (;;) {
        /* The supervisor recreates its log when it restarts, so remap whenever its pid changes. */
        const dg_sup_log *fresh = dg_shm(DG_SHM_SUP, sizeof *fresh, 0);
        if (fresh && (!S || fresh->pid != S->pid)) {
            if (S) munmap((void *)S, sizeof *S);
            S = fresh;
        } else if (fresh) {
            munmap((void *)fresh, sizeof *fresh);
        }
        if (!A) A = dg_shm(DG_SHM_ACT, sizeof *A, 0);
        if (!S || !A) {
            printf("{\"ok\": false, \"why\": \"guard not running\"}\n");
            dg_sleep_ms(500);
            continue;
        }

        uint64_t head = atomic_load_explicit(&A->head, memory_order_acquire);
        if (!act_started || head < act_seen || head - act_seen > 200) {
            act_seen = head > 40 ? head - 40 : 0;
            act_started = 1;
        }
        long policy_pid = read_pid(pid_file);
        dg_exam_stats ex = {atomic_load(&S->exam_frames), atomic_load(&S->exam_missed),
                            atomic_load(&S->exam_out_of_env), atomic_load(&S->exam_div_sum),
                            atomic_load(&S->exam_scored), atomic_load(&S->exam_moving),
                            atomic_load(&S->exam_agree)};
        dg_exam_rules rules;
        dg_exam_rules_default(&rules);
        char why[160];
        dg_exam_result verdict = dg_exam_verdict(&ex, &rules, why, sizeof why);
        dg_pose cp = S->cand_pose;

        printf("{\"ok\": true, \"now_ns\": %llu, \"frame\": %llu, \"period_us\": %llu, "
               "\"ai\": %llu, \"fallbacks\": %llu, \"stale\": %llu, \"clamped\": %llu, \"guard_rejected\": %llu, "
               "\"hellos\": %llu, \"stop_latched\": %s, \"rejected_stopped\": %llu, \"watchdog_stops\": %llu, \"watchdog_us\": %llu, "
               "\"supervisor_pid\": %llu, \"supervisor_alive\": %s, \"actuator_alive\": %s, "
               "\"policy_pid\": %ld, \"policy_alive\": %s, "
               "\"speed_permille\": %llu, \"slack_avg_us\": %llu, \"speed_limited\": %llu, "
               "\"exam\": {\"active\": %s, \"count\": %llu, \"frames\": %llu, \"min_frames\": %llu, \"missed\": %llu, "
               "\"out_of_env\": %llu, \"mean_div\": %llu, \"progress_permille\": %llu, \"verdict\": \"%s\", \"why\": \"%s\", "
               "\"pose\": [%d, %d, %d, %d]}, ",
               (unsigned long long)dg_now_ns(), (unsigned long long)atomic_load(&S->current_frame),
               (unsigned long long)(S->period_ns / 1000), (unsigned long long)atomic_load(&S->ai_cmds),
               (unsigned long long)atomic_load(&S->fallbacks), (unsigned long long)atomic_load(&S->stale),
               (unsigned long long)atomic_load(&S->clamped), (unsigned long long)atomic_load(&S->guard_rejected),
               (unsigned long long)atomic_load(&S->hellos), atomic_load(&S->stop_latched) ? "true" : "false",
               (unsigned long long)atomic_load(&S->rejected_stopped), (unsigned long long)atomic_load(&A->watchdog_trips),
               (unsigned long long)(A->watchdog_ns / 1000), (unsigned long long)S->pid,
               alive(S->pid) ? "true" : "false", alive(A->pid) ? "true" : "false", policy_pid,
               policy_pid > 0 && alive((uint64_t)policy_pid) ? "true" : "false",
               (unsigned long long)atomic_load(&S->speed_permille), (unsigned long long)(atomic_load(&S->slack_avg_ns) / 1000),
               (unsigned long long)atomic_load(&S->speed_limited), atomic_load(&S->exam_active) ? "true" : "false",
               (unsigned long long)atomic_load(&S->exam_count), (unsigned long long)ex.frames,
               (unsigned long long)rules.min_frames, (unsigned long long)ex.missed, (unsigned long long)ex.out_of_env,
               (unsigned long long)(ex.scored ? ex.div_sum / ex.scored : 0),
               (unsigned long long)(ex.moving ? ex.agree * 1000 / ex.moving : 0),
               verdict == DG_EXAM_PASS ? "PASS" : verdict == DG_EXAM_FAIL ? "FAIL" : "RUNNING", why, cp.joint[0],
               cp.joint[1], cp.joint[2], cp.joint[3]);
        /* Why the guard stepped in, and what it did: {"missed": [pass, clamp, hold, stop], ...} */
        printf("\"stale_input\": %llu, \"outcome\": {", (unsigned long long)atomic_load(&S->rejected_stale_input));
        for (int w = 0; w < DG_WHY_COUNT; w++) {
            printf("%s\"%s\": [", w ? ", " : "", dg_why_name((dg_why)w));
            for (int d = 0; d < DG_DO_COUNT; d++)
                printf("%s%llu", d ? ", " : "", (unsigned long long)atomic_load(&S->outcome[w][d]));
            printf("]");
        }
        printf("}, \"cmds\": [");
        for (uint64_t i = act_seen; i < head; i++) {
            const dg_act_entry *e = &A->e[i % DG_RING];
            printf("%s{\"f\": %llu, \"k\": \"%s\", \"j\": [%d, %d, %d, %d]}", i == act_seen ? "" : ", ",
                   (unsigned long long)e->cmd.frame, kind_name(&e->cmd), e->cmd.pose.joint[0], e->cmd.pose.joint[1],
                   e->cmd.pose.joint[2], e->cmd.pose.joint[3]);
        }
        printf("]}\n");
        act_seen = head;
        dg_sleep_ms(interval_ms);
    }
}
