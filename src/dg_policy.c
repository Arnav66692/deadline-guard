/*
 * dg_policy: the AI. By default a scripted stand-in. With --nn it runs the small learned
 * network from nn/train.py (src/dg_nn.c) instead.
 * Flags make it fail on purpose, so the supervisor can be tested against each fault.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <string.h>
#include <sys/dispatch.h>
#include "dg_os.h"
#include "dg_proto.h"
#include "dg_nn.h"

/* Live faults for the operator console: SIGUSR1 makes the next answer late, SIGUSR2 makes it wild. */
static volatile sig_atomic_t g_late_once, g_bad_once, g_slow;
static void on_usr(int sig) {
    if (sig == SIGUSR1) g_late_once = 1;
    else if (sig == SIGUSR2) g_bad_once = 1;
    else g_slow = !g_slow; /* SIGHUP: think slowly (--slow-ms, 25 by default) until toggled back */
}

/* Where the arm should be at a frame: a triangle wave between -amp and amp. */
static int32_t target_at(uint64_t frame, int32_t step, int32_t amp) {
    uint64_t period = 4ull * (uint64_t)amp;
    uint64_t t = (frame * (uint64_t)step) % period;
    return t < 2ull * (uint64_t)amp ? (int32_t)t - amp : 3 * amp - (int32_t)t;
}

/* The move for a frame, from the frame number and what the supervisor says the arm is doing.
   Two copies given the same frame and observation make the same move. */
static void plan_move(uint64_t frame, const dg_pose *obs, int32_t step, int32_t cap, int32_t amp, dg_pose *out) {
    int32_t target = target_at(frame, step, amp);
    for (int j = 0; j < DG_JOINTS; j++) {
        int32_t d = target - obs->joint[j];
        if (d > cap) d = cap;
        if (d < -cap) d = -cap;
        out->joint[j] = obs->joint[j] + d;
    }
}

static void usage(void) {
    fprintf(stderr,
            "usage: dg_policy [--prio N] [--cpu N] [--work-ms N] [--pid-file F]\n"
            "  [--crash-after N] [--hang-after N] [--late-every K --late-ms X]\n"
            "  [--bad-every K] [--wild-after N] [--hog] [--try-actuator N]\n"
            "  [--role driver|candidate] [--step N] [--cap N] [--amp N] [--drift N] [--bias N] [--slow-ms N]\n"
            "  [--nn 1|2] [--goal-seed N] [--stats-every N] [--nn-think-ms N] [--stale-obs-every K] [--wall]\n");
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* Prints p50, p99 and max of the network's inference times, then starts a new batch. */
static void print_stats(int version, uint64_t *ns, long n) {
    qsort(ns, (size_t)n, sizeof *ns, cmp_u64);
    printf("nn v%d inference over %ld frames: p50 %llu ns, p99 %llu ns, max %llu ns\n", version, n,
           (unsigned long long)ns[n / 2], (unsigned long long)ns[(n * 99) / 100], (unsigned long long)ns[n - 1]);
    fflush(stdout);
}

/* Spins forever at this process's priority. Used as the CPU-hog fault. */
static void hog(void) {
    volatile uint64_t x = 0;
    for (;;) x++;
}

/* Tries to bypass the supervisor. Prints how many opens got through. */
static int try_actuator(long n) {
    long opened = 0;
    int last_errno = 0;
    for (long i = 0; i < n; i++) {
        int fd = open(DG_ACTUATOR_PATH, O_WRONLY);
        if (fd != -1) {
            opened++;
            close(fd);
        } else {
            last_errno = errno;
        }
    }
    printf("{\"attempts\": %ld, \"opened\": %ld, \"last_errno\": \"%s\"}\n", n, opened,
           last_errno ? strerror(last_errno) : "none");
    return opened == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    long prio = 10, cpu = -1, work_ms = 5, crash_after = 0, hang_after = 0;
    long late_every = 0, late_ms = 0, bad_every = 0, wild_after = 0, try_n = 0;
    long step = 45, cap = -1, amp = 900, drift = 0, slow_ms = 25, bias = 0;
    long nn = 0, goal_seed = 1, stats_every = 1000, nn_think_ms = 0, stale_obs_every = 0;
    int do_hog = 0, role = DG_ROLE_DRIVER, wall = 0;
    const char *pid_file = NULL;

    static struct option opts[] = {
        {"prio", 1, 0, 'P'},        {"cpu", 1, 0, 'c'},      {"work-ms", 1, 0, 'w'},
        {"crash-after", 1, 0, 'C'}, {"hang-after", 1, 0, 'H'}, {"late-every", 1, 0, 'l'},
        {"late-ms", 1, 0, 'L'}, {"wild-after", 1, 0, 1003},     {"bad-every", 1, 0, 'b'}, {"hog", 0, 0, 'g'},
        {"try-actuator", 1, 0, 't'}, {"pid-file", 1, 0, 'f'}, {"role", 1, 0, 'r'},
        {"step", 1, 0, 's'}, {"cap", 1, 0, 1001},        {"amp", 1, 0, 'a'},      {"drift", 1, 0, 'd'}, {"slow-ms", 1, 0, 'S'},
        {"bias", 1, 0, 'B'},        {"nn", 1, 0, 'n'},       {"goal-seed", 1, 0, 'G'},
        {"stats-every", 1, 0, 'E'}, {"nn-think-ms", 1, 0, 'K'}, {"stale-obs-every", 1, 0, 'O'}, {"wall", 0, 0, 'W'}, {0, 0, 0, 0}};
    int o;
    while ((o = getopt_long(argc, argv, "", opts, NULL)) != -1) {
        switch (o) {
        case 'P': prio = strtol(optarg, NULL, 10); break;
        case 'c': cpu = strtol(optarg, NULL, 10); break;
        case 'w': work_ms = strtol(optarg, NULL, 10); break;
        case 'C': crash_after = strtol(optarg, NULL, 10); break;
        case 'H': hang_after = strtol(optarg, NULL, 10); break;
        case 'l': late_every = strtol(optarg, NULL, 10); break;
        case 'L': late_ms = strtol(optarg, NULL, 10); break;
        case 1003: wild_after = strtol(optarg, NULL, 10); break;
        case 'b': bad_every = strtol(optarg, NULL, 10); break;
        case 'g': do_hog = 1; break;
        case 't': try_n = strtol(optarg, NULL, 10); break;
        case 'f': pid_file = optarg; break;
        case 'r': role = strcmp(optarg, "candidate") == 0 ? DG_ROLE_CANDIDATE : DG_ROLE_DRIVER; break;
        case 's': step = strtol(optarg, NULL, 10); break;
        case 1001: cap = strtol(optarg, NULL, 10); break;
        case 'a': amp = strtol(optarg, NULL, 10); break;
        case 'd': drift = strtol(optarg, NULL, 10); break;
        case 'S': slow_ms = strtol(optarg, NULL, 10); break;
        case 'B': bias = strtol(optarg, NULL, 10); break;
        case 'n': nn = strtol(optarg, NULL, 10); break;
        case 'G': goal_seed = strtol(optarg, NULL, 10); break;
        case 'E': stats_every = strtol(optarg, NULL, 10); break;
        case 'K': nn_think_ms = strtol(optarg, NULL, 10); break;
        case 'O': stale_obs_every = strtol(optarg, NULL, 10); break;
        case 'W': wall = 1; break;
        default: usage(); return 2;
        }
    }
    if (nn < 0 || nn > 2 || stats_every < 1) {
        usage();
        return 2;
    }
    uint64_t *infer_ns = nn ? calloc((size_t)stats_every, sizeof *infer_ns) : NULL;
    if (nn && !infer_ns) { perror("calloc"); return 1; }
    long infer_n = 0;

    dg_pin_cpu((int)cpu);
    dg_set_rt(SCHED_RR, (int)prio);
    if (try_n > 0) return try_actuator(try_n);
    if (do_hog) hog();

    if (pid_file) {
        FILE *f = fopen(pid_file, "w");
        if (f) {
            fprintf(f, "%d\n", (int)getpid());
            fclose(f);
        }
    }

    signal(SIGUSR1, on_usr);
    signal(SIGUSR2, on_usr);
    signal(SIGHUP, on_usr);
    /* Console signals wait until a send finishes, so they never cut a frame short. */
    sigset_t console_sigs;
    sigemptyset(&console_sigs);
    sigaddset(&console_sigs, SIGUSR1);
    sigaddset(&console_sigs, SIGUSR2);
    sigaddset(&console_sigs, SIGHUP);

    int coid = -1;
    for (int i = 0; i < 500 && coid == -1; i++) {
        coid = name_open(DG_NAME, 0);
        if (coid == -1) dg_sleep_ms(10);
    }
    if (coid == -1) { perror("name_open"); return 1; }

    dg_msg m;
    memset(&m, 0, sizeof m);
    m.type = DG_MSG_HELLO;
    m.subtype = (uint16_t)role;
    dg_reply r;
    if (MsgSend(coid, &m, sizeof m, &r, sizeof r) == -1) { perror("hello"); return 1; }
    uint64_t t_obs = dg_now_ns();
    /* The previous observation, kept for the stale-input fault. */
    dg_reply old = r;

    long drifted = 0;
    long accepted = 0; /* A late answer gets discarded, so count what the supervisor took. */
    for (long n = 1;; n++) {
        if (crash_after && accepted >= crash_after) abort();
        if (hang_after && accepted >= hang_after) {
            for (;;) pause();
        }
        /* The scripted AI fakes its thinking with a sleep. The network's real compute is its thinking. */
        long think_ms = g_slow ? slow_ms : (nn ? nn_think_ms : work_ms);
        if (think_ms) dg_sleep_ms(think_ms);
        if (late_every && n % late_every == 0) dg_sleep_ms(late_ms);
        if (g_late_once) {
            g_late_once = 0;
            dg_sleep_ms(50);
        }

        m.type = DG_MSG_ACTION;
        m.subtype = 0;
        m.frame = r.frame;
        m.obs_frame = r.obs_frame;
        m.t_obs_ns = t_obs;
        /* A pipeline that lags one observation: plans from the last one, honestly stamped. */
        dg_reply now_r = r;
        if (stale_obs_every && n % stale_obs_every == 0 && old.obs_frame != r.obs_frame) {
            r.obs = old.obs;
            m.obs_frame = old.obs_frame;
        }
        if (nn) {
            uint64_t t0 = dg_now_ns();
            int32_t goal[DG_JOINTS], move[DG_JOINTS];
            dg_nn_goal((uint64_t)goal_seed, r.frame, goal);
            dg_nn_move((int)nn, r.obs.joint, goal, move);
            for (int j = 0; j < DG_JOINTS; j++) m.pose.joint[j] = r.obs.joint[j] + move[j];
            infer_ns[infer_n++] = dg_now_ns() - t0;
            if (infer_n == stats_every) {
                print_stats((int)nn, infer_ns, infer_n);
                infer_n = 0;
            }
        } else if (wall) {
            /* Valid-looking full steps toward the nearer end stop, every frame. */
            for (int j = 0; j < DG_JOINTS; j++)
                m.pose.joint[j] = r.obs.joint[j] + (r.obs.joint[j] >= 0 ? (int32_t)step : -(int32_t)step);
        } else {
            plan_move(r.frame, &r.obs, (int32_t)step, (int32_t)(cap < 0 ? step : cap), (int32_t)amp, &m.pose);
        }
        r = now_r;
        old = r;
        drifted += drift; /* A slowly worsening model: each move a little further off. */
        for (int j = 0; j < DG_JOINTS; j++) m.pose.joint[j] += (int32_t)(drifted + bias);
        if ((bad_every && n % bad_every == 0) || (wild_after && n > wild_after) || g_bad_once) {
            g_bad_once = 0;
            m.pose.joint[0] = 2000000000; /* Way out of the envelope. */
            m.pose.joint[1] = -2000000000;
        }
        sigprocmask(SIG_BLOCK, &console_sigs, NULL);
        m.t_send_ns = dg_now_ns();
        int sent = MsgSend(coid, &m, sizeof m, &r, sizeof r);
        int send_errno = errno;
        sigprocmask(SIG_UNBLOCK, &console_sigs, NULL);
        errno = send_errno;
        t_obs = dg_now_ns();
        if (sent == -1) {
            if (errno != EINTR) {
                perror("action");
                return 1;
            }
            /* A console signal interrupted the wait and the frame number was lost. Ask again. */
            dg_msg hello;
            memset(&hello, 0, sizeof hello);
            hello.type = DG_MSG_HELLO;
            hello.subtype = (uint16_t)role;
            if (MsgSend(coid, &hello, sizeof hello, &r, sizeof r) == -1) {
                perror("hello");
                return 1;
            }
            t_obs = dg_now_ns();
            continue;
        }
        if (r.status == DG_ST_OK) accepted++;
        else if (r.status == DG_ST_REJECTED) dg_sleep_ms(1); /* Don't spin until the next frame. */
    }
}
