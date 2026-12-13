/* A small learned driver: an 8-H-H-4 tanh network trained on the Mac by nn/train.py. */
#ifndef DG_NN_H
#define DG_NN_H
#include <stdint.h>
#include "dg_core.h"

#define DG_NN_GOAL_FRAMES 60 /* a new goal pose every 60 frames, about 2 s */
#define DG_NN_GOAL_RANGE 900 /* goals are uniform in +-900 per joint */
#define DG_NN_OUT_SCALE 50.0f /* the max step */

/* The goal for a frame. Anyone with the same seed and frame gets the same goal. */
void dg_nn_goal(uint64_t seed, uint64_t frame, int32_t goal[DG_JOINTS]);

/* One move from the network. version 1 to 5 (3 to 5 are the P8 retrains). Returns -1 for an unknown version. */
int dg_nn_move(int version, const int32_t pose[DG_JOINTS], const int32_t goal[DG_JOINTS], int32_t move[DG_JOINTS]);

#endif
