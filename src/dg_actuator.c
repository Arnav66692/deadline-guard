/*
 * dg_actuator: stands in for the motor driver, as a QNX resource manager at /dev/dg_arm0.
 * It timestamps every command in its own shared log, so the torture check can verify
 * the supervisor's claims from the receiving side. Opening it is mode 0666 on purpose:
 * the security policy, not file permissions, is what keeps the AI out.
 *
 * It also guards against the guard: every command re-arms a one-shot timer, and if the
 * supervisor goes silent past it, the actuator moves to STOP by itself.
 */
#include <errno.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#include "dg_os.h"
#include "dg_proto.h"

static dg_act_log *g_log;
static timer_t g_wd;
static int g_wd_on, g_stopped;
static dg_cmd g_last;

static void record(const dg_cmd *c) {
    uint64_t h = atomic_load_explicit(&g_log->head, memory_order_relaxed);
    dg_act_entry *e = &g_log->e[h % DG_RING];
    e->recv_ns = dg_now_ns();
    e->cmd = *c;
    atomic_store_explicit(&g_log->head, h + 1, memory_order_release);
}

static void arm_watchdog(void) {
    if (!g_wd_on) return;
    struct itimerspec its = {.it_value = {(time_t)(g_log->watchdog_ns / 1000000000ull),
                                          (long)(g_log->watchdog_ns % 1000000000ull)}};
    if (timer_settime(g_wd, 0, &its, NULL) == -1) {
        perror("watchdog timer_settime");
        exit(1);
    }
}

static int on_watchdog(message_context_t *ctp, int code, unsigned flags, void *handle) {
    (void)ctp; (void)code; (void)flags; (void)handle;
    if (g_stopped) return 0;
    /* The supervisor has gone quiet. Hold the last pose and mark it a STOP. */
    dg_cmd c = g_last;
    c.kind = DG_CMD_STOP;
    c.pad = DG_ACT_WATCHDOG;
    record(&c);
    atomic_fetch_add(&g_log->watchdog_trips, 1);
    g_stopped = 1;
    return 0;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    if (nbytes != sizeof(dg_cmd)) return EINVAL;

    dg_cmd c;
    if (resmgr_msgread(ctp, &c, sizeof c, sizeof msg->i) != (ssize_t)sizeof c) return EFAULT;

    c.pad = 0;
    record(&c);
    g_last = c;
    g_stopped = 0;
    arm_watchdog();

    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

int main(int argc, char **argv) {
    int prio = 90, cpu = 1, opt;
    long wd_ms = 70; /* Two 33 ms periods plus a few clock ticks. 0 turns it off. */
    while ((opt = getopt(argc, argv, "P:c:w:")) != -1) {
        switch (opt) {
        case 'P': prio = (int)strtol(optarg, NULL, 10); break;
        case 'c': cpu = (int)strtol(optarg, NULL, 10); break;
        case 'w': wd_ms = strtol(optarg, NULL, 10); break;
        default:
            fprintf(stderr, "usage: dg_actuator [-P prio] [-c cpu] [-w watchdog_ms]\n");
            return 2;
        }
    }

    shm_unlink(DG_SHM_ACT);
    g_log = dg_shm(DG_SHM_ACT, sizeof *g_log, 1);
    if (!g_log) { perror("shm"); return 1; }
    memset(g_log, 0, sizeof *g_log);
    g_log->watchdog_ns = wd_ms > 0 ? (uint64_t)wd_ms * 1000000ull : 0;
    g_log->pid = (uint64_t)getpid();

    dg_pin_cpu(cpu);
    dg_set_rt(SCHED_FIFO, prio);
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) perror("mlockall (continuing)");

    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }

    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    static iofunc_attr_t attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.write = io_write;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    if (resmgr_attach(dpp, &rattr, DG_ACTUATOR_PATH, _FTYPE_ANY, 0, &cf, &iof, &attr) == -1) {
        perror("resmgr_attach");
        return 1;
    }

    if (wd_ms > 0) {
        int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_watchdog, NULL);
        int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
        if (code == -1 || coid == -1) { perror("watchdog pulse"); return 1; }
        struct sigevent ev;
        SIGEV_PULSE_INIT(&ev, coid, prio, code, 0);
        if (timer_create(CLOCK_MONOTONIC, &ev, &g_wd) == -1) { perror("watchdog timer_create"); return 1; }
        g_wd_on = 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (!ctp) { perror("dispatch_context_alloc"); return 1; }
    for (;;) {
        if (dispatch_block(ctp) == NULL) {
            if (errno == EINTR) continue;
            perror("dispatch_block");
            return 1;
        }
        dispatch_handler(ctp);
    }
}
