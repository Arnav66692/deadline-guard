/*
 * dg_actuator: stands in for the motor driver, as a QNX resource manager at /dev/dg_arm0.
 * It timestamps every command in its own shared log, so the torture check can verify
 * the supervisor's claims from the receiving side. Opening it is mode 0666 on purpose:
 * the security policy, not file permissions, is what keeps the AI out.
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

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    if (nbytes != sizeof(dg_cmd)) return EINVAL;

    dg_cmd c;
    if (resmgr_msgread(ctp, &c, sizeof c, sizeof msg->i) != (ssize_t)sizeof c) return EFAULT;

    uint64_t h = atomic_load_explicit(&g_log->head, memory_order_relaxed);
    dg_act_entry *e = &g_log->e[h % DG_RING];
    e->recv_ns = dg_now_ns();
    e->cmd = c;
    atomic_store_explicit(&g_log->head, h + 1, memory_order_release);

    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

int main(int argc, char **argv) {
    int prio = 90, cpu = 1, opt;
    while ((opt = getopt(argc, argv, "P:c:")) != -1) {
        switch (opt) {
        case 'P': prio = (int)strtol(optarg, NULL, 10); break;
        case 'c': cpu = (int)strtol(optarg, NULL, 10); break;
        default:
            fprintf(stderr, "usage: dg_actuator [-P prio] [-c cpu]\n");
            return 2;
        }
    }

    shm_unlink(DG_SHM_ACT);
    g_log = dg_shm(DG_SHM_ACT, sizeof *g_log, 1);
    if (!g_log) { perror("shm"); return 1; }
    memset(g_log, 0, sizeof *g_log);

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

    resmgr_context_t *ctp = resmgr_context_alloc(dpp);
    if (!ctp) { perror("resmgr_context_alloc"); return 1; }
    for (;;) {
        if (resmgr_block(ctp) == NULL) {
            if (errno == EINTR) continue;
            perror("resmgr_block");
            return 1;
        }
        resmgr_handler(ctp);
    }
}
