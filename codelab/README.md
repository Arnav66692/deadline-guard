# Catch a missed deadline on QNX 8.0 with one channel and one timer pulse

> DRAFT for Arnav to put in his own words before it goes public.

A robot arm, an insulin pump or a drone motor has a control loop that runs every few milliseconds. Each loop, some piece of software has to decide the next move. If that software is late, crashes or freezes, the motor shouldn't keep doing whatever it did last.

In this codelab you'll build a small watchdog on QNX 8.0 that notices a late or missing answer the moment its frame ends, and falls back to HOLD, then STOP. It's about 220 lines of C across two programs, and it uses the parts of QNX that make this easy: native message passing and timer pulses.

**What you'll learn**

- How to create a channel with `name_attach()` and find it with `name_open()`
- How `MsgSend()`, `MsgReceive()` and `MsgReply()` work, and why a client that is *reply-blocked* is useful
- How to turn a POSIX timer into a pulse on your own channel
- Why a QNX server inherits its client's priority, and when you want to undo that
- How QNX tells a server that a client died, with unblock and disconnect pulses
- How to watch thread states with `pidin`

**What you need**

- A free QNX Everywhere license and QNX SDP 8.0 installed (from the QNX Everywhere program page)
- A QNX 8.0 target: a QEMU image built with `mkqnximage`, or a Raspberry Pi 4 or 5 running QNX
- About 45 minutes

All the code is in this folder: [`msg.h`](msg.h), [`watch.c`](watch.c) and [`worker.c`](worker.c).

## 1. The idea

There are two programs.

- **worker** stands in for the software that makes decisions, like an AI model. Each frame, it does some work and sends its answer.
- **watch** owns the clock. Every 100 ms a timer fires and closes the current frame. If the worker answered that frame in time, fine. If not, watch falls back.

```
            MsgSend(answer for frame N)
  worker  ─────────────────────────────▶  watch  ◀── timer pulse every 100 ms
          ◀─────────────────────────────
            MsgReply(frame N+1), sent at the next tick
```

The trick is in the reply. In QNX, `MsgSend()` blocks the sender until the server replies. watch doesn't reply right away. It holds the reply until the next tick. So the worker can never run ahead of the clock, and it always learns which frame to answer next from the reply itself. An answer that shows up after its frame closed carries an old frame number, so watch can spot it with one comparison.

## 2. Set up a target

If you already have a QNX 8.0 target you can ssh into, skip this step.

QNX SDP 8.0 runs on x86_64 Linux and Windows hosts. Set up the environment, then build a QEMU image:

```bash
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/vm && cd ~/vm
mkqnximage --type=qemu --arch=x86_64 --noprompt --hostname=lab \
  --ssh-ident=$HOME/.ssh/id_ed25519.pub --sshd-pregen=yes --build
```

*Using an Apple Silicon Mac?* SDP 8.0 doesn't support macOS hosts. What worked for me was running SDP inside an x86_64 Ubuntu container with Docker, and running QEMU on the Mac itself. The [`scripts/`](../scripts) folder in this repo does exactly that. Also, SDP 8.0's image template copies `sshd-session` but not `sshd-auth`, so sshd exits at boot. [`build-in-container.sh`](../scripts/build-in-container.sh) shows the fix.

Boot the image and check you can ssh in as root before you go on.

## 3. Agree on the messages

Both programs include [`msg.h`](msg.h). The worker sends a `work_msg` that says which frame it is answering. watch replies with a `work_reply` that says which frame to answer next, and whether the last answer was late.

```c
#define MSG_WORK 0x5101          /* above _IO_MAX */
#define FRAME_READY UINT64_MAX   /* "I have no frame yet" */

typedef struct { uint16_t type; uint16_t pad[3]; uint64_t frame; } work_msg;
typedef struct { uint64_t frame; uint32_t stale; uint32_t pad; } work_reply;
```

The message type is above `_IO_MAX` on purpose. `name_open()` sends a resource manager style connect message first, and keeping our type out of that range means the two can't be confused.

## 4. Give watch a channel and a clock

Open [`watch.c`](watch.c) and look at `main()`. First it makes itself a real-time thread, so ordinary programs can't push it aside:

```c
struct sched_param sp = {.sched_priority = g_prio};   /* 50 by default */
pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
```

Then it creates a named channel. Any process on the system can now find it by name. Step 6 explains the flags:

```c
int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
dispatch_t *dpp = dispatch_create_channel(chid, 0);
name_attach_t *att = name_attach(dpp, WATCH_NAME, 0);
```

Now the clock. A POSIX timer can deliver a *pulse* instead of a signal. A pulse is a tiny message that never blocks the sender. Point it at our own channel, and the timer ticks arrive in the same queue as the worker's messages, so one `MsgReceive()` loop handles both:

```c
int coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, g_prio, TICK_CODE, 0);
timer_create(CLOCK_MONOTONIC, &ev, &timer);
timer_settime(timer, 0, &its, NULL);   /* every period_ms */
```

The pulse carries a priority too (`g_prio` here). That matters. The tick is delivered at watch's priority, not at whatever priority the thing that's late happens to have.

## 5. Hold the reply

This is the heart of it. When a `MSG_WORK` message arrives, `on_work()` checks it and then *doesn't reply*:

```c
int stale = m->frame != FRAME_READY && (m->frame != g_frame || g_served);
if (m->frame == g_frame && !g_served) g_served = 1;
g_waiting = rcvid;   /* reply later, at the next tick */
```

The worker is now stuck in `MsgSend()`. When the timer pulse arrives, `on_tick()` judges the frame that just closed and only then releases the worker with the next frame number:

```c
if (!g_served) { g_misses_in_row++; /* HOLD, then STOP after 3 */ }
g_frame++;
g_served = 0;
release_worker(0);   /* MsgReply with the new frame */
```

Notice what isn't here. There's no polling loop and no "check if the worker is alive" timer. A missing answer is noticed because the frame's own tick fired, and the tick is the only thing that moves time forward.

If an answer is stale, watch replies to it straight away with `stale = 1` and the current frame, so the worker can catch up.

## 6. Don't run at the worker's priority

There's one QNX behaviour that matters here. When a client sends a message, the server thread that receives it runs at the *client's* priority until it replies. That's priority inheritance. It means a high-priority client isn't held up by a server that would otherwise run at a low priority, which is the classic priority inversion. It also means a low-priority client can't get its work done at the server's high priority.

For a watchdog that second part works against us. Our worker runs at the default priority, which `pidin` shows as `10r` in step 10. worker.c never sets a priority, it just gets the default. watch shouldn't judge the worker at the worker's own low priority, because then any busy program above that priority could delay the verdict.

So watch makes its channel itself, with the `_NTO_CHF_FIXED_PRIORITY` flag, and hands it to `name_attach()` through `dispatch_create_channel()`. The kernel then keeps watch's receiving thread at its own priority no matter who sends:

```c
int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
dispatch_t *dpp = dispatch_create_channel(chid, 0);
name_attach_t *att = name_attach(dpp, WATCH_NAME, 0);
```

An earlier version of this codelab took the priority back by hand with `pthread_setschedprio()` at the top of the handler. That leaves a short window where the handler runs at the worker's priority before the call. The fixed-priority channel closes it, and it's what Deadline Guard's supervisor uses.

## 7. Notice when the worker dies

If the worker is killed while it's blocked in `MsgSend()`, QNX doesn't leave watch holding a dead `rcvid`. The channel from step 6 was made with `_NTO_CHF_UNBLOCK` and `_NTO_CHF_DISCONNECT`, so the kernel sends watch a pulse:

```c
case _PULSE_CODE_UNBLOCK:      /* the worker was killed while blocked on us */
    MsgError((rcvid_t)rx.pulse.value.sival_long, EINTR);
    break;
case _PULSE_CODE_DISCONNECT:   /* its connection is gone */
    g_worker_scoid = -1;
    ConnectDetach(rx.pulse.scoid);
    break;
```

watch also keeps track of which connection is *the* worker (`g_worker_scoid`). A second worker gets `EBUSY`, so two programs can't both steer the same motor.

## 8. The worker

[`worker.c`](worker.c) is short. It opens the channel by name and loops: send the answer, get the next frame in the reply, do the work, repeat.

```c
int coid = name_open(WATCH_NAME, 0);
work_msg m = {.type = MSG_WORK, .frame = FRAME_READY};
for (;;) {
    MsgSend(coid, &m, sizeof m, &r, sizeof r);   /* blocks until the next tick */
    usleep(work_ms * 1000);                      /* the "work" */
    m.frame = r.frame;
}
```

It can also misbehave on purpose. `-l N` makes frame N take 250 ms, so that answer is late. `-h N` makes it stop answering at frame N and hang forever.

## 9. Build and run it

Build both programs with `qcc`. Use `gcc_ntoaarch64le` instead for a Raspberry Pi.

```bash
qcc -Vgcc_ntox86_64 -std=gnu11 -O2 -Wall -Wextra -Werror -o watch watch.c
qcc -Vgcc_ntox86_64 -std=gnu11 -O2 -Wall -Wextra -Werror -o worker worker.c
scp watch worker root@<target>:/tmp/
```

On the target, start watch with a 100 ms period, then a worker that runs late at frame 25 and hangs at frame 45:

```bash
cd /tmp
./watch 100 &
./worker -l 25 -h 45 &
```

You should see something like this. Your frame numbers will differ, since they depend on when you started the worker.

```
watching, period 100 ms, priority 50
worker connected
frame 20 ok
frame 25 MISSED -> HOLD
frame 26 MISSED -> HOLD
frame 25 answer was late, dropped
frame 30 ok
frame 40 ok
frame 45 MISSED -> HOLD
frame 46 MISSED -> HOLD
frame 47 MISSED -> STOP
```

Read it slowly, because the order tells the story.

- Frame 25's work took 250 ms, so frames 25 *and* 26 closed with no answer. watch held twice.
- The late answer for frame 25 arrived after that. It carried an old frame number, so it was dropped and never acted on.
- At frame 45 the worker hung. Two holds, then STOP on the third miss, and watch stays stopped.

Now kill the hung worker:

```bash
slay worker
```

```
worker gone, no one to judge until a new worker connects
```

## 10. Look inside with pidin

Start a fresh worker that does almost no work, so it spends nearly all its time waiting for the next frame:

```bash
./worker -w 1 &
pidin -p worker -F "%a %b %N %p %J"
pidin -p watch  -F "%a %b %N %p %J"
```

```
     pid tid name               prio STATE
 1032214   1 worker              10r REPLY
     pid tid name               prio STATE
  954389   1 watch               50f RECEIVE
```

The worker is in **REPLY** state. It sent its answer and is waiting for watch to reply, which only happens at the next tick. watch is in **RECEIVE**, waiting for the next message or pulse. The `r` and `f` after the priorities are the scheduling policies, round robin and FIFO.

## 11. Break it some more

- **Too slow every frame.** `./worker -w 150` with a 100 ms period. Every answer lands in the next frame, so every one is stale, and watch goes to STOP.
- **A second worker.** Start another `./worker` while one is running. It gets `MsgSend: Resource busy`.
- **A shorter period.** `./watch 20` and `./worker -w 5`. See how far you can push it on your target before frames start to miss.

## Where to go next

This is the core of a bigger project, [Deadline Guard](../README.md), which guards a robot arm driven by a small neural network. It adds the pieces a real system needs.

- **One-shot timers at absolute times, and frame numbers from the clock.** A periodic timer stays on its schedule, but if watch falls behind, it handles the pulses late, and counting pulses can then put it on the wrong frame. Deadline Guard re-arms a one-shot timer at each absolute frame boundary and works out the frame number from the clock, so a late tick still lands on the right frame.
- **A guard band.** An answer that arrives a hair before the deadline may not reach the motor in time. Deadline Guard rejects answers inside the last 2 ms.
- **A resource manager for the motor,** so the only way to move it is a `write()` to `/dev/dg_arm0` that the kernel routes to one process.
- **A security policy (secpol)** so the AI process can't even open the motor device, only the supervisor's channel.
- **SLM** to restart the AI when it crashes, while the guard keeps the arm stopped.
