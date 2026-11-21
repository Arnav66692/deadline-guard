/* cc -Wall -Wextra -Werror test_joint.c joint.c -lm */
#include <math.h>
#include <stdio.h>
#include "joint.h"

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

    printf(fails ? "joint tests FAILED (%d)\n" : "joint tests OK\n", fails);
    return fails != 0;
}
