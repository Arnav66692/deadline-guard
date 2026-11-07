/*
 * dg_policy: stands in for the AI. A real model would sit where work() is.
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

/* Live faults for the operator console: SIGUSR1 makes the next answer late, SIGUSR2 makes it wild. */
static volatile sig_atomic_t g_late_once, g_bad_once;
static void on_usr(int sig) {
    if (sig == SIGUSR1) g_late_once = 1;
    else g_bad_once = 1;
}

static void usage(void) {
    fprintf(stderr,
            "usage: dg_policy [--prio N] [--cpu N] [--work-ms N] [--pid-file F]\n"
            "  [--crash-after N] [--hang-after N] [--late-every K --late-ms X]\n"
            "  [--bad-every K] [--hog] [--try-actuator N]\n");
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
    long late_every = 0, late_ms = 0, bad_every = 0, try_n = 0;
    int do_hog = 0;
    const char *pid_file = NULL;

    static struct option opts[] = {
        {"prio", 1, 0, 'P'},        {"cpu", 1, 0, 'c'},      {"work-ms", 1, 0, 'w'},
        {"crash-after", 1, 0, 'C'}, {"hang-after", 1, 0, 'H'}, {"late-every", 1, 0, 'l'},
        {"late-ms", 1, 0, 'L'},     {"bad-every", 1, 0, 'b'}, {"hog", 0, 0, 'g'},
        {"try-actuator", 1, 0, 't'}, {"pid-file", 1, 0, 'f'}, {0, 0, 0, 0}};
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
        case 'b': bad_every = strtol(optarg, NULL, 10); break;
        case 'g': do_hog = 1; break;
        case 't': try_n = strtol(optarg, NULL, 10); break;
        case 'f': pid_file = optarg; break;
        default: usage(); return 2;
        }
    }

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
    /* Console signals wait until a send finishes, so they never cut a frame short. */
    sigset_t console_sigs;
    sigemptyset(&console_sigs);
    sigaddset(&console_sigs, SIGUSR1);
    sigaddset(&console_sigs, SIGUSR2);

    int coid = -1;
    for (int i = 0; i < 500 && coid == -1; i++) {
        coid = name_open(DG_NAME, 0);
        if (coid == -1) dg_sleep_ms(10);
    }
    if (coid == -1) { perror("name_open"); return 1; }

    dg_msg m;
    memset(&m, 0, sizeof m);
    m.type = DG_MSG_HELLO;
    dg_reply r;
    if (MsgSend(coid, &m, sizeof m, &r, sizeof r) == -1) { perror("hello"); return 1; }

    int32_t pos = 0, dir = 10;
    long accepted = 0; /* A late answer gets discarded, so count what the supervisor took. */
    for (long n = 1;; n++) {
        if (crash_after && accepted >= crash_after) abort();
        if (hang_after && accepted >= hang_after) {
            for (;;) pause();
        }
        dg_sleep_ms(work_ms);
        if (late_every && n % late_every == 0) dg_sleep_ms(late_ms);
        if (g_late_once) {
            g_late_once = 0;
            dg_sleep_ms(50);
        }

        pos += dir;
        if (pos >= 500 || pos <= -500) dir = -dir;
        m.type = DG_MSG_ACTION;
        m.frame = r.frame;
        for (int j = 0; j < DG_JOINTS; j++) m.pose.joint[j] = pos;
        if ((bad_every && n % bad_every == 0) || g_bad_once) {
            g_bad_once = 0;
            m.pose.joint[0] = 2000000000; /* Way out of the envelope. */
            m.pose.joint[1] = -2000000000;
        }
        sigprocmask(SIG_BLOCK, &console_sigs, NULL);
        int sent = MsgSend(coid, &m, sizeof m, &r, sizeof r);
        int send_errno = errno;
        sigprocmask(SIG_UNBLOCK, &console_sigs, NULL);
        errno = send_errno;
        if (sent == -1) {
            if (errno != EINTR) {
                perror("action");
                return 1;
            }
            /* A console signal interrupted the wait and the frame number was lost. Ask again. */
            dg_msg hello;
            memset(&hello, 0, sizeof hello);
            hello.type = DG_MSG_HELLO;
            if (MsgSend(coid, &hello, sizeof hello, &r, sizeof r) == -1) {
                perror("hello");
                return 1;
            }
            continue;
        }
        if (r.status == DG_ST_OK) accepted++;
        else if (r.status == DG_ST_REJECTED) dg_sleep_ms(1); /* Don't spin until the next frame. */
    }
}
