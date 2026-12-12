#!/usr/bin/env bash
# Runs on the Mac with the plain image. Every broken guard below must make dg_torture FAIL.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
Q="$ROOT/scripts/qnx.sh"
KEY="$ROOT/build/keys/id_ed25519"
SCP=(scp -i "$KEY" -P 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
TRIALS=${TRIALS:-30}
TORTURE_EXTRA=""
ONLY=${ONLY:-}  # set to one case name to run just that one, for testing this script

for f in "$ROOT"/build/mutants/*/dg_supervisor.c; do
  if [ "$f" -ot "$ROOT/src/dg_supervisor.c" ]; then
    echo "STALE MUTANTS: $f is older than src/dg_supervisor.c, so it would test old code. Run: python3 tests/make_mutants.py && scripts/qnx.sh mutants" >&2
    exit 2
  fi
done
"$Q" start && "$Q" push
"$Q" ssh 'mkdir -p /tmp/dg/mut'
for m in no_clamp no_fallback forward_stale no_latch takeover no_restore no_fresh_check no_stop_room no_simplex no_fixed_priority exam_not_final; do
  "${SCP[@]}" "$ROOT/build/mutants/$m/dg_supervisor" "root@127.0.0.1:/tmp/dg/mut/$m"
done

caught=0; total=0
run_case() { # name supervisor_cmd actuator_args fault
  local name=$1 sup=$2 act=$3 fault=$4
  total=$((total + 1))
  if [ -n "$ONLY" ] && [ "$ONLY" != "$name" ]; then echo "  SKIPPED: $name"; return; fi
  "$Q" ssh "slay -f dg_torture dg_policy dg_supervisor dg_actuator no_clamp no_fallback forward_stale no_latch takeover no_restore no_fresh_check no_stop_room no_simplex no_fixed_priority exam_not_final 2>/dev/null; sleep 1; cd /tmp/dg; rm -f results/*; nohup ./dg_actuator $act >actuator.log 2>&1 </dev/null & sleep 1; cd /tmp/dg; nohup $sup >supervisor.log 2>&1 </dev/null & sleep 1"
  local out rc
  out=$("$Q" ssh "cd /tmp/dg; ./dg_torture $TORTURE_EXTRA --trials $TRIALS --fault $fault </dev/null 2>/dev/null; echo rc=\$?")
  rc=$(echo "$out" | sed -n 's/^rc=//p')
  echo "$out" | grep -E "^$fault " | cut -c1-120
  # rc 3 means the guard never started, which tests nothing.
  if [ "$rc" = 1 ]; then echo "  CAUGHT: $name"; caught=$((caught + 1)); else echo "  NOT CAUGHT: $name (rc=$rc)"; fi
}

run_case no_clamp "./mut/no_clamp" "" bad
run_case no_fallback "./mut/no_fallback" "" kill
run_case forward_stale "./mut/forward_stale" "" late
TORTURE_EXTRA="--policy-nn 1" run_case no_latch "./mut/no_latch" "" latch
TORTURE_EXTRA="--policy-nn 1" run_case takeover "./mut/takeover" "" latch
run_case no_fresh_check "./mut/no_fresh_check" "" why
run_case no_stop_room "./mut/no_stop_room -R 1" "" room
run_case no_simplex "./mut/no_simplex -R 1 -F 1" "" simplex
TRIALS=3 run_case exam_not_final "./mut/exam_not_final" "" exam-subtle
run_case no_fixed_priority "./mut/no_fixed_priority" "" prio
# The supervisor stage starts its replacement from --bin, so that folder must hold the broken one.
"$Q" ssh 'rm -rf /tmp/dg/mb; mkdir -p /tmp/dg/mb; cp /tmp/dg/dg_actuator /tmp/dg/dg_policy /tmp/dg/dg_status /tmp/dg/mb/; cp /tmp/dg/mut/no_restore /tmp/dg/mb/dg_supervisor'
TORTURE_EXTRA="--policy-nn 1 --bin /tmp/dg/mb" run_case no_restore "./mb/dg_supervisor" "" supervisor
# Not a code change: the real supervisor and actuator below the hog's priority, unpinned.
run_case low_priority "./dg_supervisor -P 5 -c -1" "-P 5 -c -1" hog
# The real guard, same stages, as the control. Must pass.
"$Q" ssh "slay -f dg_torture dg_policy dg_supervisor dg_actuator no_clamp no_fallback forward_stale 2>/dev/null; sleep 1; true"
DG_SUP_ARGS="-R 1" "$Q" guard
ctrl=$("$Q" ssh "cd /tmp/dg; ./dg_torture --trials $TRIALS --fault bad,kill,late,hog,why,room,prio </dev/null 2>/dev/null; echo rc=\$?")
echo "$ctrl" | grep -vE '^late:' | cut -c1-120
# The trusted controller changes how AI faults are handled, so it gets its own control guard.
"$Q" ssh "slay -f dg_torture dg_policy dg_supervisor dg_actuator 2>/dev/null; sleep 1; true"
DG_SUP_ARGS="-R 1 -F 1" "$Q" guard
ctrl2=$("$Q" ssh "cd /tmp/dg; ./dg_torture --trials 10 --fault simplex </dev/null 2>/dev/null; echo rc=\$?")
echo "$ctrl2" | cut -c1-120
echo "caught $caught of $total broken guards"
"$Q" stop
if [ "$caught" = "$total" ] && echo "$ctrl" | grep -q '^rc=0$' && echo "$ctrl2" | grep -q '^rc=0$'; then
  echo "MUTATION CHECK PASS"
else
  echo "MUTATION CHECK FAIL"
  exit 1
fi
