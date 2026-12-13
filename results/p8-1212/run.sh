#!/usr/bin/env bash
# P8, qnx-2026/p3/P8-RETRAIN-PREREG.md. Standard image, waits for 1-min load under 9, gives up after 2 hours.
set -uo pipefail
cd "$(dirname "$0")/../.."
Q=scripts/qnx.sh
export IMG=vm
LOG=results/p8-1212.log; echo "== retry on the standard image (see prereg deviation)" >>$LOG
load() { sysctl -n vm.loadavg | awk '{print $2" "$3" "$4}'; }
quiet() { for i in $(seq 1 240); do awk "BEGIN{exit !($(sysctl -n vm.loadavg | awk '{print $2}') < 9)}" && return 0; sleep 30; done; return 1; }
echo "== $(date '+%a %H:%M:%S') P8 start on $(git rev-parse --short HEAD)+worktree, load $(load)" >>$LOG
quiet || { echo "POSTPONED: load stayed at 9 or above for 2 hours" >>$LOG; exit 3; }
$Q start >>$LOG 2>&1 || { echo "guest never came up" >>$LOG; exit 1; }
for i in 1 2 3 4 5 6; do $Q push >>$LOG 2>&1 && $Q ssh 'test -x /tmp/dg/dg_supervisor' && break; sleep 20; done
$Q guard >>$LOG 2>&1
sleep 2
$Q ssh 'pidin -F "%a %b %_ %N" | grep -E "dg_|slm"' >>$LOG 2>&1
quiet || { echo "POSTPONED before exam-p8" >>$LOG; $Q stop; exit 3; }
echo "== $(date '+%H:%M:%S') exam-p8, load before $(load)" >>$LOG
$Q ssh "cd /tmp/dg && ./dg_torture --trials 10 --fault exam-p8 --policy-nn 1 --out /tmp/dg/results/p8-1212 2>&1 | grep -E '^exam|expected|driver' | tail -40; echo rc=\$?" >>$LOG 2>&1
echo "   load after $(load)" >>$LOG
$Q fetch p8-1212 >>$LOG 2>&1 || true
$Q ssh "slay -f dg_torture dg_policy dg_supervisor dg_actuator slm 2>/dev/null; true" >>$LOG 2>&1
$Q stop
echo "== $(date '+%H:%M:%S') P8 done" >>$LOG
