/* Host build of src/dg_nn.c for bar 2. Reads "version p0 p1 p2 p3 g0 g1 g2 g3" lines, prints the move.
   A line "goal seed frame" prints the goal instead. */
#include <stdio.h>
#include <string.h>
#include "dg_nn.h"

int main(void) {
    char kind[16];
    while (scanf("%15s", kind) == 1) {
        int32_t out[DG_JOINTS];
        if (!strcmp(kind, "goal")) {
            unsigned long long seed, frame;
            if (scanf("%llu %llu", &seed, &frame) != 2) return 2;
            dg_nn_goal(seed, frame, out);
        } else {
            int version = kind[0] - '0';
            int32_t pose[DG_JOINTS], goal[DG_JOINTS];
            for (int j = 0; j < DG_JOINTS; j++)
                if (scanf("%d", &pose[j]) != 1) return 2;
            for (int j = 0; j < DG_JOINTS; j++)
                if (scanf("%d", &goal[j]) != 1) return 2;
            if (dg_nn_move(version, pose, goal, out) != 0) return 3;
        }
        printf("%d %d %d %d\n", out[0], out[1], out[2], out[3]);
    }
    return 0;
}
