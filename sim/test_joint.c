/* cc -Wall -Wextra -Werror -I../src test_joint.c ../src/dg_joint.c -lm */
#include <math.h>
#include <stdio.h>
#include "dg_joint.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void) {
    jt_state s = {0, 0};
    s = jt_step(s, 100, 50, 6, 6);
    CHECK(s.v == 6 && s.x == 6);
    for (int i = 0; i < 20; i++) s = jt_step(s, 10000, 50, 6, 6);
    CHECK(s.v == 50);
    jt_state b = jt_step((jt_state){0, 50}, 0, 50, 6, 4);
    CHECK(b.v == 46); /* slowing down uses down */

    CHECK(jt_stop_point(0, 0, 5) == 0);
    CHECK(jt_stop_point(0, 10, 5) == 5);   /* 5 then 0 */
    CHECK(jt_stop_point(0, 12, 5) == 9);   /* 7 then 2 then 0 */
    CHECK(jt_stop_point(100, -12, 5) == 91);

    /* The plant braking at 6 from a command at its current position stops no further than predicted at 5. */
    for (int v0 = 1; v0 <= 50; v0++) {
        jt_state p = {0, v0};
        double cmd = p.x, far = 0;
        for (int k = 0; k < 40; k++) { p = jt_step(p, cmd, 50, 6, 6); if (p.x > far) far = p.x; }
        CHECK(far <= jt_stop_point(0, v0, 5));
    }

    jt_room g = {1000, 10, 50, 6, 5};
    CHECK(jt_room_ok(&g, (jt_state){0, 0}, 0, 50));
    CHECK(!jt_room_ok(&g, (jt_state){900, 50}, 950, 1000)); /* full speed at 900 can't stop by 990 */
    int changed;
    int c = jt_room_clamp(&g, (jt_state){800, 40}, 840, 800, 890, &changed);
    CHECK(changed && c < 890 && c >= 800);
    CHECK(jt_room_ok(&g, (jt_state){800, 40}, 840, c));
    CHECK(c == 890 - 1 || !jt_room_ok(&g, (jt_state){800, 40}, 840, c + 1));
    c = jt_room_clamp(&g, (jt_state){0, 0}, 0, 0, 50, &changed);
    CHECK(!changed && c == 50);
    /* Moving away from the wall always passes. */
    CHECK(jt_room_ok(&g, (jt_state){900, -20}, 880, 850));
    /* Mirror image at the negative end. */
    CHECK(!jt_room_ok(&g, (jt_state){-900, -50}, -950, -1000));

    /* Kinematic version, for the QNX actuator. */
    CHECK(jt_room_ok_kin(&g, 0, 50));
    CHECK(jt_room_ok_kin(&g, 700, 745));  /* braking from 45 adds 180: stops at 925 */
    CHECK(!jt_room_ok_kin(&g, 800, 845)); /* stops at 1025 */
    CHECK(!jt_room_ok_kin(&g, 940, 985)); /* 45 per frame at 985 can't stop by 990 */
    CHECK(jt_room_ok_kin(&g, 990, 990));
    CHECK(!jt_room_ok_kin(&g, 990, 995));
    CHECK(jt_room_ok_kin(&g, 1000, 960)); /* moving inward from past the margin passes */
    c = jt_room_clamp_kin(&g, 940, 985, &changed);
    CHECK(changed && c >= 940 && c < 985 && jt_room_ok_kin(&g, 940, c) && !jt_room_ok_kin(&g, 940, c + 1));
    c = jt_room_clamp_kin(&g, 995, 1000, &changed);
    CHECK(changed && c == 995); /* nothing passes, stay put */
    CHECK(!jt_room_ok_kin(&g, -940, -985));
    /* Driving at the wall with the clamp never leaves room. */
    int pos = 0, worst = 0;
    for (int k = 0; k < 200; k++) {
        int nxt = jt_room_clamp_kin(&g, pos, pos + 45, &changed);
        CHECK(jt_stop_point(nxt, nxt - pos, 5) <= 990);
        pos = nxt;
        if (pos > worst) worst = pos;
    }
    CHECK(worst <= 990);

    printf(fails ? "joint tests FAILED (%d)\n" : "joint tests OK\n", fails);
    return fails != 0;
}
