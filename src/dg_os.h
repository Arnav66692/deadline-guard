/* Small QNX helpers shared by the Deadline Guard programs. */
#ifndef DG_OS_H
#define DG_OS_H

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

static inline uint64_t dg_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline void dg_sleep_ms(long ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static inline void dg_set_rt(int policy, int prio) {
    struct sched_param sp = {0};
    sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), policy, &sp);
    if (rc != 0) {
        fprintf(stderr, "pthread_setschedparam(%d): error %d\n", prio, rc);
        exit(1);
    }
}

/* Pins the calling thread to one CPU. cpu < 0 leaves it free. */
static inline void dg_pin_cpu(int cpu) {
    if (cpu < 0) return;
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << cpu)) == -1) {
        perror("ThreadCtl(RUNMASK)");
        exit(1);
    }
}

static inline void *dg_shm(const char *name, size_t size, int create) {
    int fd = shm_open(name, create ? (O_CREAT | O_RDWR) : O_RDONLY, 0644);
    if (fd == -1) return NULL;
    if (create && ftruncate(fd, (off_t)size) == -1) {
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, size, create ? (PROT_READ | PROT_WRITE) : PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}

#endif
