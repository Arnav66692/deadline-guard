/* One simulated joint with inertia, and the stopping-room check. Plain C, no OS calls. */
#ifndef DG_JOINT_H
#define DG_JOINT_H

typedef struct {
    double x, v; /* position in joint units, velocity in units per frame */
} jt_state;

/* The servo: wants velocity (cmd - x) capped at vmax, changes velocity by at most up when
   speeding up and at most down when slowing down, then moves. */
jt_state jt_step(jt_state s, double cmd, double vmax, double up, double down);

/* Where a joint moving at v stops if it brakes at `brake` from the next frame on. */
double jt_stop_point(double x, double v, double brake);

/* What the stopping-room guard assumes. */
typedef struct {
    double limit;  /* end stop at -limit and +limit */
    double margin; /* stop at least this far before it */
    double vmax;   /* plant's top speed */
    double up;     /* how fast it may speed up, worst case */
    double brake;  /* how hard it can at least brake */
} jt_room;

/* True if, after the pending command (already sent) and then cmd, the joint can still brake
   to a stop at least margin before either end stop. */
int jt_room_ok(const jt_room *g, jt_state s, double pending, double cmd);

/* cmd if it passes. Otherwise the passing command closest to cmd between brake_cmd and cmd,
   or brake_cmd if nothing passes. Sets *changed when the result differs from cmd. */
int jt_room_clamp(const jt_room *g, jt_state s, double pending, int brake_cmd, int cmd, int *changed);

/* The same rule for an arm that is exactly where it was last commanded (the QNX actuator).
   Moving from last to cmd gives speed cmd - last. Passes if cmd and the point where braking from
   that speed ends are both at least margin before the end stops. */
int jt_room_ok_kin(const jt_room *g, int last, int cmd);

/* cmd if it passes, otherwise the passing command closest to cmd between last and cmd
   (last itself when nothing passes). Sets *changed when the result differs from cmd. */
int jt_room_clamp_kin(const jt_room *g, int last, int cmd, int *changed);

#endif
