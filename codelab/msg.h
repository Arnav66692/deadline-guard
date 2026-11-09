/* The two messages the worker and the watchdog trade. */
#ifndef CODELAB_MSG_H
#define CODELAB_MSG_H

#include <stdint.h>

#define WATCH_NAME "codelab_watch"

/* Above _IO_MAX, so it can't be mistaken for a resource manager message. */
#define MSG_WORK 0x5101

/* Sent as the frame number before the worker has a frame to answer. */
#define FRAME_READY UINT64_MAX

typedef struct {
    uint16_t type;  /* MSG_WORK */
    uint16_t pad[3];
    uint64_t frame; /* the frame this answer is for, or FRAME_READY */
} work_msg;

typedef struct {
    uint64_t frame; /* the frame the worker must answer next */
    uint32_t stale; /* 1 if the answer just sent came after its frame closed */
    uint32_t pad;
} work_reply;

#endif
