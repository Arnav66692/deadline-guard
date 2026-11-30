/* Host unit tests for the pure logic: cc -Isrc tests/test_core.c src/dg_core.c */
#include <stdio.h>
#include <string.h>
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

    /* Deadline-aware speed limit. */
    CHECK(dg_speed_permille(25, 2, 20, 200) == 1000);
    CHECK(dg_speed_permille(20, 2, 20, 200) == 1000);
    CHECK(dg_speed_permille(2, 2, 20, 200) == 200);
    CHECK(dg_speed_permille(0, 2, 20, 200) == 200);
    CHECK(dg_speed_permille(11, 2, 20, 200) == 600);
    dg_pose fast = {{40, 40, 40, 40}}, slow;
    CHECK(dg_envelope_apply_scaled(&env, &last, &fast, &slow, 500) == 4);
    CHECK(slow.joint[0] == 25);
    CHECK(dg_envelope_apply_scaled(&env, &last, &fast, &slow, 1000) == 0);
    CHECK(dg_envelope_apply_scaled(&env, &last, &fast, &slow, 0) == 4 && slow.joint[0] == 1);

    /* Exam verdicts. */
    dg_pose p1 = {{0, 10, -10, 4}}, p2 = {{4, 10, -6, 0}};
    CHECK(dg_pose_distance(&p1, &p2) == 3);
    dg_exam_rules rules;
    dg_exam_rules_default(&rules);
    char why[128];
    dg_exam_stats st = {299, 0, 0, 0, 299, 299, 299};
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_RUNNING);
    st = (dg_exam_stats){300, 3, 0, 300 * 10, 300, 280, 260};
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_PASS);
    st = (dg_exam_stats){300, 0, 0, 300 * 45, 300, 280, 0}; /* a model that never moves */
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_FAIL);
    CHECK(strstr(why, "the way the task needs") != NULL);
    st = (dg_exam_stats){300, 0, 0, 300 * 40, 300, 280, 252}; /* far from the driver, same direction: passes */
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_PASS);
    st = (dg_exam_stats){300, 0, 0, 0, 300, 280, 251}; /* one frame under 90% */
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_FAIL);
    st = (dg_exam_stats){300, 0, 0, 0, 300, 0, 0}; /* driver never moved */
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_FAIL);
    CHECK(strstr(why, "never moved enough") != NULL);
    st = (dg_exam_stats){300, 4, 0, 0, 300, 280, 280};
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_FAIL);
    st = (dg_exam_stats){300, 0, 1, 300 * 51, 300, 280, 280};
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_FAIL);
    CHECK(why[0] && why[0] == 'm');
    printf("exam fail reasons: %s\n", why);
    st = (dg_exam_stats){300, 0, 0, 0, 0, 0, 0}; /* never compared with the driver, used to pass */
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_FAIL);
    CHECK(strstr(why, "too few frames") != NULL);
    st = (dg_exam_stats){300, 0, 0, 199 * 5, 199, 199, 199}; /* one short of the compared-frames minimum */
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_FAIL);
    st = (dg_exam_stats){300, 0, 0, 200 * 5, 200, 200, 200};
    CHECK(dg_exam_verdict(&st, &rules, why, sizeof why) == DG_EXAM_PASS);
    /* Progress per frame. */
    dg_pose o = {{0, 0, 0, 0}}, dmove = {{10, 0, -6, 0}}, same = {{3, 0, -1, 0}}, back = {{-3, 0, 1, 0}}, still = {{0, 0, 0, 0}};
    CHECK(dg_step_agrees(&o, &dmove, &same, 5) == 1);
    CHECK(dg_step_agrees(&o, &dmove, &back, 5) == 0);
    CHECK(dg_step_agrees(&o, &dmove, &still, 5) == 0);
    dg_pose tiny = {{4, -4, 0, 0}};
    CHECK(dg_step_agrees(&o, &tiny, &same, 5) == -1);

    /* Recovery from outside the envelope: one step back toward it, never further out. */
    dg_pose below = {{-1200, 1300, -1020, 0}}, pull = {{-5000, 5000, -5000, 0}};
    CHECK(dg_envelope_apply(&env, &below, &pull, &out) == 3);
    CHECK(out.joint[0] == -1150 && out.joint[1] == 1250 && out.joint[2] == -1000);
    /* From any pose inside, any request lands inside and within one step. */
    for (int32_t p = -1000; p <= 1000; p += 37)
        for (int32_t q = -3000; q <= 3000; q += 113) {
            dg_pose a = {{p, -p, p, 0}}, b = {{q, -q, 2 * q, q}};
            dg_envelope_apply(&env, &a, &b, &out);
            CHECK(dg_envelope_ok(&env, &a, &out));
        }
    CHECK(dg_period_index(1000, 0, 5000) == 0);
    dg_exam_rules zero = rules;
    zero.min_scored = 0;
    dg_exam_stats none = {300, 0, 0, 0, 0, 0, 0};
    char why0[160];
    CHECK(dg_exam_verdict(&none, &zero, why0, sizeof why0) == DG_EXAM_FAIL);
    CHECK(dg_input_fresh(7, 7));
    CHECK(!dg_input_fresh(6, 7));
    CHECK(!dg_input_fresh(8, 7));
    CHECK(dg_do_of_fallback(DG_CMD_HOLD) == DG_DO_HOLD);
    CHECK(dg_do_of_fallback(DG_CMD_STOP) == DG_DO_STOP);
    CHECK(!strcmp(dg_why_name(DG_WHY_STALE_INPUT), "stale_input"));
    CHECK(!strcmp(dg_why_name(DG_WHY_HANDOFF), "handoff"));
    CHECK(!strcmp(dg_why_name(DG_WHY_STOP_ROOM), "stop_room"));
    CHECK(!strcmp(dg_why_name(DG_WHY_COUNT), "unknown"));
    CHECK(!strcmp(dg_do_name(DG_DO_CLAMP), "clamp"));
    CHECK(!strcmp(dg_do_name(DG_DO_SWITCH), "switch"));
    CHECK(!strcmp(dg_do_name(DG_DO_COUNT), "unknown"));

    printf(fails ? "core tests FAILED (%d)\n" : "core tests OK\n", fails);
    return fails != 0;
}
