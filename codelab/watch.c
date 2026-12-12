/*
 * watch: a deadline watchdog built from one QNX channel and one timer pulse.
 *
 * Every period a timer pulse closes the current frame. If the worker answered
 * that frame in time, all is well. If not, the watchdog falls back: HOLD for
 * the first misses, then STOP. The worker stays reply-blocked between frames
 * and is released at the next tick, so it can never run ahead of the clock.
 *
 *   watch [period_ms] [priority]
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include "msg.h"

#define TICK_CODE (_PULSE_CODE_MINAVAIL + 1)
#define STOP_AFTER 3

typedef union {
    struct _pulse pulse;
    uint16_t type;
    work_msg msg;
} rx_buf;

static uint64_t g_frame;
static int g_served;
static int g_misses_in_row;
static rcvid_t g_waiting = -1; /* the worker, blocked until the next frame */
static int g_worker_scoid = -1; /* the worker's connection, -1 when there is none */
static int g_prio;

static void release_worker(uint32_t stale) {
    if (g_waiting == -1) return;
    work_reply r = {.frame = g_frame, .stale = stale};
    MsgReply(g_waiting, EOK, &r, sizeof r);
    g_waiting = -1;
}

static void on_tick(void) {
    if (g_worker_scoid == -1) {
        /* Nobody to judge yet. */
    } else if (g_served) {
        if (g_misses_in_row >= STOP_AFTER)
            printf("frame %llu ok again after %d missed frames\n", (unsigned long long)g_frame, g_misses_in_row);
        else if (g_frame % 10 == 0)
            printf("frame %llu ok\n", (unsigned long long)g_frame);
        g_misses_in_row = 0;
    } else {
        g_misses_in_row++;
        if (g_misses_in_row < STOP_AFTER)
            printf("frame %llu MISSED -> HOLD\n", (unsigned long long)g_frame);
        else if (g_misses_in_row == STOP_AFTER)
            printf("frame %llu MISSED -> STOP\n", (unsigned long long)g_frame);
    }
    fflush(stdout);
    g_frame++;
    g_served = 0;
    release_worker(0);
}

static void on_work(rcvid_t rcvid, int scoid, const work_msg *m) {
    if (scoid != g_worker_scoid) {
        if (g_worker_scoid != -1) { /* one worker at a time */
            MsgError(rcvid, EBUSY);
            return;
        }
        g_worker_scoid = scoid;
        g_misses_in_row = 0;
        g_served = 1; /* It joined partway through this frame, so don't judge this one. */
        printf("worker connected\n");
    }
    int stale = m->frame != FRAME_READY && (m->frame != g_frame || g_served);
    if (m->frame == g_frame && !g_served) g_served = 1;
    if (stale) printf("frame %llu answer was late, dropped\n", (unsigned long long)m->frame);
    /* Hold the reply. The worker stays blocked until the next tick releases it. */
    g_waiting = rcvid;
    if (stale) {
        /* Tell it now, and keep it waiting for a fresh frame. */
        work_reply r = {.frame = g_frame, .stale = 1};
        MsgReply(rcvid, EOK, &r, sizeof r);
        g_waiting = -1;
    }
}

int main(int argc, char **argv) {
    long period_ms = argc > 1 ? strtol(argv[1], NULL, 10) : 100;
    g_prio = argc > 2 ? (int)strtol(argv[2], NULL, 10) : 50;
    if (period_ms <= 0 || g_prio <= 0) {
        fprintf(stderr, "usage: watch [period_ms] [priority]\n");
        return 2;
    }

    struct sched_param sp = {.sched_priority = g_prio};
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) {
        fprintf(stderr, "could not set priority %d, run as root\n", g_prio);
        return 1;
    }

    int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
    if (chid == -1) { perror("ChannelCreate"); return 1; }
    dispatch_t *dpp = dispatch_create_channel(chid, 0);
    if (!dpp) { perror("dispatch_create_channel"); return 1; }
    name_attach_t *att = name_attach(dpp, WATCH_NAME, 0);
    if (!att) { perror("name_attach"); return 1; }

    /* The timer delivers a pulse to our own channel, so ticks and work arrive in one queue. */
    int coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { perror("ConnectAttach"); return 1; }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, g_prio, TICK_CODE, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) { perror("timer_create"); return 1; }
    struct itimerspec its = {
        .it_value = {period_ms / 1000, (period_ms % 1000) * 1000000L},
        .it_interval = {period_ms / 1000, (period_ms % 1000) * 1000000L},
    };
    if (timer_settime(timer, 0, &its, NULL) == -1) { perror("timer_settime"); return 1; }
    printf("watching, period %ld ms, priority %d\n", period_ms, g_prio);
    fflush(stdout);

    for (;;) {
        rx_buf rx;
        struct _msg_info info;
        rcvid_t rcvid = MsgReceive(att->chid, &rx, sizeof rx, &info);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            perror("MsgReceive");
            return 1;
        }
        if (rcvid == 0) { /* a pulse */
            switch (rx.pulse.code) {
            case TICK_CODE:
                on_tick();
                break;
            case _PULSE_CODE_UNBLOCK: /* the worker was killed while blocked on us */
                if ((rcvid_t)rx.pulse.value.sival_long == g_waiting) g_waiting = -1;
                MsgError((rcvid_t)rx.pulse.value.sival_long, EINTR);
                break;
            case _PULSE_CODE_DISCONNECT: /* the worker's connection is gone */
                if (rx.pulse.scoid == g_worker_scoid) {
                    g_worker_scoid = -1;
                    g_waiting = -1;
                    printf("worker gone, no one to judge until a new worker connects\n");
                    fflush(stdout);
                }
                ConnectDetach(rx.pulse.scoid);
                break;
            default:
                break;
            }
            continue;
        }
        if (rx.type == _IO_CONNECT) { /* the handshake name_open() sends */
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (rx.type == MSG_WORK) {
            on_work(rcvid, info.scoid, &rx.msg);
            continue;
        }
        MsgError(rcvid, ENOSYS);
    }
}
