#!/usr/bin/env bash
# P8 stage 2b, qnx-2026/p3/P8-ENFORCING-ADDENDUM.md. Enforcing image, harness as dg_torture_t, candidates as dg_policy_t.
set -uo pipefail
cd "$(dirname "$0")/../.."
Q=scripts/qnx.sh
export IMG=vm-sec
LOG=results/p8-sec-1212.log
load() { sysctl -n vm.loadavg | awk '{print $2" "$3" "$4}'; }
quiet() { for i in $(seq 1 240); do awk "BEGIN{exit !($(sysctl -n vm.loadavg | awk '{print $2}') < 9)}" && return 0; sleep 30; done; return 1; }
echo "== run 2 (run 1 stopped by the runner wait bug, see addendum note)" >>$LOG; echo "== $(date '+%a %H:%M:%S') P8 enforcing start on $(git rev-parse --short HEAD), load $(load)" >>$LOG
quiet || { echo "POSTPONED: load stayed at 9 or above for 2 hours" >>$LOG; exit 3; }
$Q start >>$LOG 2>&1 || { echo "guest never came up" >>$LOG; exit 1; }
for i in 1 2 3 4 5 6; do $Q push >>$LOG 2>&1 && $Q ssh 'test -x /tmp/dg/dg_supervisor' && break; sleep 20; done
$Q guard-secure >>$LOG 2>&1
sleep 2
quiet || { echo "POSTPONED before exam-p8" >>$LOG; $Q stop; exit 3; }
echo "== $(date '+%H:%M:%S') exam-p8 enforcing, load before $(load)" >>$LOG
$Q ssh "cd /tmp/dg && on -T dg_torture_t /tmp/dg/dg_torture --trials 10 --fault exam-p8 --policy-nn 1 --policy-type dg_policy_t > /tmp/dg/p8sec.out 2>&1 & h=\$!; sleep 6; pidin -F '%a %b %_ %N' | grep -E 'dg_|slm'; wait \$h; echo harness_rc=\$?; grep -E '^exam|expected|driver|spawn' /tmp/dg/p8sec.out | tail -40" >>$LOG 2>&1
echo "   load after $(load)" >>$LOG
$Q ssh "slay -f dg_torture dg_policy dg_supervisor dg_actuator slm 2>/dev/null; true" >>$LOG 2>&1
$Q stop
echo "== $(date '+%H:%M:%S') P8 enforcing done" >>$LOG
