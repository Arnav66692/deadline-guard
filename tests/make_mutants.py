#!/usr/bin/env python3
"""Writes deliberately broken supervisors to build/mutants/. The torture runner must fail each one."""
import pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = (ROOT / "src/dg_supervisor.c").read_text()

MUTANTS = {
    # Bad actions go straight through to the actuator. Expect: bad stage fails on envelope.
    "no_clamp": ("if (command(g_frame, DG_CMD_AI, &out) == 0) {",
                 "if (command(g_frame, DG_CMD_AI, &m->pose) == 0) {"),
    # A missed frame gets no command at all. Expect: kill stage fails on no_fallback and missing.
    "no_fallback": ("    dg_cmd_kind kind = g_latched ? DG_CMD_STOP : dg_fallback_kind(g_consecutive, g_stop_after);\n",
                    "    return;\n    dg_cmd_kind kind = g_latched ? DG_CMD_STOP : dg_fallback_kind(g_consecutive, g_stop_after);\n"),
    # STOP never latches, so a frozen AI that wakes up just keeps driving. Expect: latch stage fails.
    "no_latch": ("    if (kind == DG_CMD_STOP && !g_latched && g_latch_on) {\n",
                 "    if (0) {\n"),
    # Any new connection can take over the driver seat. Expect: latch stage fails on the takeover check.
    "takeover": ("            if (g_client_scoid != -1 && info.scoid != g_client_scoid && g_consecutive == 0) {\n",
                 "            if (0) {\n"),
    # A restarted supervisor forgets where the arm is. Expect: supervisor stage fails on a restart jump.
    "no_restore": ("        if (h) g_last = act->e[(h - 1) % DG_RING].cmd.pose;\n",
                   "        (void)h;\n"),
    # A move planned from an old observation goes through. Expect: why stage fails on stale input.
    "no_fresh_check": ("        if (!dg_input_fresh(m->obs_frame, g_frame)) {\n",
                       "        if (0) {\n"),
    # The stopping-room flag does nothing. Expect: room stage fails with -R 1.
    "no_stop_room": ("        if (g_room_on) {\n",
                     "        if (0) {\n"),
    # The trusted-controller flag does nothing, so AI faults fall back to HOLD. Expect: simplex stage fails.
    # Out-of-envelope moves still count after the exam window, so a given verdict can flip. Expect: exam-subtle fails.
    "exam_not_final": ("        if (atomic_load(&g_log->exam_frames) < g_rules.min_frames && !dg_envelope_ok(&g_env, &g_obs, &m->pose))\n",
                       "        if (!dg_envelope_ok(&g_env, &g_obs, &m->pose))\n"),
    "no_simplex": ("    if (g_simplex_on) {\n",
                   "    if (0) {\n"),
    # An ordinary channel, so the supervisor inherits the AI's low priority. Expect: prio stage fails.
    "no_fixed_priority": ("    int chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);\n",
                          "    int chid = ChannelCreate(_NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);\n"),
    # A late action is forwarded instead of discarded. Expect: late stage fails on duplicate or late.
    "forward_stale": ("    case DG_STALE:\n        atomic_fetch_add(&g_log->stale, 1);\n",
                      "    case DG_STALE:\n        command(m->frame, DG_CMD_AI, &g_last);\n"
                      "        atomic_fetch_add(&g_log->stale, 1);\n"),
}

for name, (old, new) in MUTANTS.items():
    assert SRC.count(old) == 1, name
    out = ROOT / "build/mutants" / name
    out.mkdir(parents=True, exist_ok=True)
    (out / "dg_supervisor.c").write_text(SRC.replace(old, new))
    print(name)
