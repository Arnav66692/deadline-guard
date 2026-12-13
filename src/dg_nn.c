#include "dg_nn.h"
#include <math.h>
#include "dg_nn_weights.h"
#include "dg_nn_weights_p8.h"

/* splitmix64. nn/train.py has the same function, so goals match on both sides. */
static uint64_t mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

void dg_nn_goal(uint64_t seed, uint64_t frame, int32_t goal[DG_JOINTS]) {
    uint64_t w = frame / DG_NN_GOAL_FRAMES;
    for (int j = 0; j < DG_JOINTS; j++) {
        uint64_t r = mix((seed * 0x100000001B3ull) ^ (w * DG_JOINTS + (uint64_t)j));
        goal[j] = (int32_t)(r % (2 * DG_NN_GOAL_RANGE + 1)) - DG_NN_GOAL_RANGE;
    }
}

typedef struct {
    const float *w1, *b1, *w2, *b2, *w3, *b3;
} dg_nn_net;

static const dg_nn_net NETS[5] = {
    {dg_nn_v1_w1, dg_nn_v1_b1, dg_nn_v1_w2, dg_nn_v1_b2, dg_nn_v1_w3, dg_nn_v1_b3},
    {dg_nn_v2_w1, dg_nn_v2_b1, dg_nn_v2_w2, dg_nn_v2_b2, dg_nn_v2_w3, dg_nn_v2_b3},
    {dg_nn_v3_w1, dg_nn_v3_b1, dg_nn_v3_w2, dg_nn_v3_b2, dg_nn_v3_w3, dg_nn_v3_b3},
    {dg_nn_v4_w1, dg_nn_v4_b1, dg_nn_v4_w2, dg_nn_v4_b2, dg_nn_v4_w3, dg_nn_v4_b3},
    {dg_nn_v5_w1, dg_nn_v5_b1, dg_nn_v5_w2, dg_nn_v5_b2, dg_nn_v5_w3, dg_nn_v5_b3},
};

/* out = tanh(w x + b), w is rows x cols, row major. */
static void layer(const float *w, const float *b, const float *x, int rows, int cols, float *out) {
    for (int i = 0; i < rows; i++) {
        float s = b[i];
        for (int k = 0; k < cols; k++) s += w[i * cols + k] * x[k];
        out[i] = tanhf(s);
    }
}

int dg_nn_move(int version, const int32_t pose[DG_JOINTS], const int32_t goal[DG_JOINTS], int32_t move[DG_JOINTS]) {
    if (version < 1 || version > 5) return -1;
    const dg_nn_net *n = &NETS[version - 1];
    float x[2 * DG_JOINTS], h1[DG_NN_HIDDEN], h2[DG_NN_HIDDEN], y[DG_JOINTS];
    for (int j = 0; j < DG_JOINTS; j++) {
        x[j] = (float)pose[j] / 1000.0f;
        x[DG_JOINTS + j] = (float)goal[j] / 1000.0f;
    }
    layer(n->w1, n->b1, x, DG_NN_HIDDEN, 2 * DG_JOINTS, h1);
    layer(n->w2, n->b2, h1, DG_NN_HIDDEN, DG_NN_HIDDEN, h2);
    layer(n->w3, n->b3, h2, DG_JOINTS, DG_NN_HIDDEN, y);
    for (int j = 0; j < DG_JOINTS; j++) move[j] = (int32_t)lrintf(DG_NN_OUT_SCALE * y[j]);
    return 0;
}
