#!/bin/sh
# Runs ON the QNX target, started by scripts/p2-tester.sh. Runs every P2 stage once, in a fixed order,
# and writes everything to /tmp/dg/results/<run>. Never edit the numbers here to get a pass.
#   sh /tmp/dg/p2-target.sh <run> [smoke]
RUN=${1:?usage: p2-target.sh RUN [smoke]}
MODE=${2:-full}
OUT=/tmp/dg/results/$RUN
cd /tmp/dg || exit 1
[ -e "$OUT" ] && { echo "$OUT already exists"; exit 1; }
mkdir -p "$OUT"
exec >"$OUT/run.log" 2>&1

if [ "$MODE" = smoke ]; then
  T_FAULT=3; T_SLM=3; T_SUP=3; T_EXAM=1; T_SPEED=1
else
  T_FAULT=1000; T_SLM=50; T_SUP=50; T_EXAM=10; T_SPEED=5
fi
NCPU=$(pidin info 2>/dev/null | grep -c '^Processor')
[ "$NCPU" -ge 1 ] 2>/dev/null || NCPU=2
[ "$NCPU" -gt 8 ] && NCPU=8

stamp() { echo "== $(date) $*"; }

stop_all() {
  slay -f dg_torture dg_policy dg_supervisor dg_actuator slm >/dev/null 2>&1
  sleep 1
}

start_guard() {
  stop_all
  nohup ./dg_actuator -w 70 >actuator.log 2>&1 </dev/null &
  sleep 1
  nohup ./dg_supervisor >supervisor.log 2>&1 </dev/null &
  sleep 2
}

stamp "start mode=$MODE ncpu=$NCPU"
echo "target: $(uname -a)"
pidin info 2>&1 | head -20

start_guard
echo "setup check (expect dg_supervisor at priority 100f):"
pidin -p dg_supervisor -F "%a %b %N %p %J" 2>&1
pidin -p dg_actuator -F "%a %b %N %p %J" 2>&1

# 1. Faults, with the neural network driving.
stamp "faults"
./dg_torture --policy-nn 1 --trials "$T_FAULT" --ncpu "$NCPU" --fault kill,hang,late,hog,bad --out "$OUT/faults"
echo "exit $?"

# 2. SLM restart, only if this image has SLM.
if [ -x /system/bin/slm ] || command -v slm >/dev/null 2>&1; then
  stamp "slm"
  start_guard
  SLM=$(command -v slm || echo /system/bin/slm)
  nohup "$SLM" -n /dev/slm-dg -R 600/min -s all -x all /tmp/dg/slm-policy.xml >slm.log 2>&1 </dev/null &
  sleep 3
  ./dg_torture --policy-nn 1 --trials "$T_SLM" --fault slm --out "$OUT/slm"
  echo "exit $?"
else
  stamp "slm NOT RUN, no slm binary on this image"
fi

# 3. Supervisor death. The actuator must stop on its own.
stamp "supervisor"
start_guard
./dg_torture --policy-nn 1 --trials "$T_SUP" --fault supervisor --out "$OUT/supervisor"
echo "exit $?"

# 4. Exam and 5. speed limit, with the scripted AI they were designed and piloted with.
stamp "exam"
start_guard
./dg_torture --trials "$T_EXAM" --fault exam --out "$OUT/exam"
echo "exit $?"
stamp "speed"
./dg_torture --trials "$T_SPEED" --fault speed --out "$OUT/speed"
echo "exit $?"

stop_all
stamp "done"
touch "$OUT/DONE"
