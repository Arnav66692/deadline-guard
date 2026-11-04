/* Host unit tests for the pure logic: cc -Isrc tests/test_core.c src/dg_core.c */
#include <stdio.h>
#include "dg_core.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void) {
    dg_envelope env;
    dg_envelope_default(&env);
    dg_pose last = {{0, 0, 0, 0}}, out;

    dg_pose ok = {{10, -10, 50, -50}};
    CHECK(dg_envelope_apply(&env, &last, &ok, &out) == 0);
    CHECK(out.joint[2] == 50);
    CHECK(dg_envelope_ok(&env, &last, &out));

    dg_pose wild = {{2000000000, -2000000000, 51, 0}};
    CHECK(dg_envelope_apply(&env, &last, &wild, &out) == 3);
    CHECK(out.joint[0] == 50 && out.joint[1] == -50 && out.joint[2] == 50 && out.joint[3] == 0);
    CHECK(dg_envelope_ok(&env, &last, &out));
    CHECK(!dg_envelope_ok(&env, &last, &wild));

    dg_pose edge = {{990, -990, 0, 0}}, far = {{5000, -5000, 0, 0}};
    dg_envelope_apply(&env, &edge, &far, &out);
    CHECK(out.joint[0] == 1000 && out.joint[1] == -1000);

    CHECK(dg_period_index(1000, 33, 999) == 0);
    CHECK(dg_period_index(1000, 33, 1000) == 0);
    CHECK(dg_period_index(1000, 33, 1032) == 0);
    CHECK(dg_period_index(1000, 33, 1033) == 1);
    CHECK(dg_deadline_ns(1000, 33, 0) == 1033);
    CHECK(dg_fallback_limit_ns(1000, 33, 0) == 1066);

    CHECK(dg_action_in_time(1000, 33, 0, 2, 1030));
    CHECK(!dg_action_in_time(1000, 33, 0, 2, 1031));
    CHECK(!dg_action_in_time(1000, 33, 0, 2, 1033));
    CHECK(dg_action_in_time(1000, 33, 1, 2, 1033));

    CHECK(dg_fallback_kind(0, 3) == DG_CMD_HOLD);
    CHECK(dg_fallback_kind(2, 3) == DG_CMD_HOLD);
    CHECK(dg_fallback_kind(3, 3) == DG_CMD_STOP);

    CHECK(dg_classify(0, 5, 5, 0) == DG_NO_HELLO);
    CHECK(dg_classify(1, 5, 5, 0) == DG_ACCEPT);
    CHECK(dg_classify(1, 5, 5, 1) == DG_DUPLICATE);
    CHECK(dg_classify(1, 5, 4, 0) == DG_STALE);
    CHECK(dg_classify(1, 5, 6, 0) == DG_FUTURE);

    printf(fails ? "core tests FAILED (%d)\n" : "core tests OK\n", fails);
    return fails != 0;
}
