/*
 * worker: does some "work" each frame and reports it to the watchdog.
 * It can also misbehave on purpose, so you can watch the watchdog react.
 *
 *   worker [-w work_ms] [-l late_frame] [-h hang_frame]
 *     -w  how long each frame's work takes (default 20)
 *     -l  on this frame, take 250 ms instead, so the answer is late
 *     -h  on this frame, stop answering forever
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "msg.h"

#define LATE_MS 250

int main(int argc, char **argv) {
    long work_ms = 20, late_at = -1, hang_at = -1;
    int opt;
    while ((opt = getopt(argc, argv, "w:l:h:")) != -1) {
        switch (opt) {
        case 'w': work_ms = strtol(optarg, NULL, 10); break;
        case 'l': late_at = strtol(optarg, NULL, 10); break;
        case 'h': hang_at = strtol(optarg, NULL, 10); break;
        default:
            fprintf(stderr, "usage: worker [-w work_ms] [-l late_frame] [-h hang_frame]\n");
            return 2;
        }
    }

    int coid = name_open(WATCH_NAME, 0);
    if (coid == -1) { perror("name_open (is watch running?)"); return 1; }

    work_msg m = {.type = MSG_WORK, .frame = FRAME_READY};
    for (;;) {
        work_reply r;
        /* Blocks until the watchdog replies, which is at the start of the next frame. */
        if (MsgSend(coid, &m, sizeof m, &r, sizeof r) == -1) {
            perror("MsgSend");
            return 1;
        }
        if (r.stale) printf("worker: too late for frame %llu\n", (unsigned long long)m.frame);
        long ms = work_ms;
        if ((long)r.frame == late_at) ms = LATE_MS;
        if ((long)r.frame == hang_at) {
            printf("worker: hanging at frame %llu\n", (unsigned long long)r.frame);
            fflush(stdout);
            for (;;) pause();
        }
        usleep((useconds_t)ms * 1000);
        m.frame = r.frame;
    }
}
