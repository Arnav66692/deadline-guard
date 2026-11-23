#!/usr/bin/env bash
# One-command demo: boots QNX in QEMU, starts the guard with SLM owning the AI, and opens the console.
#   scripts/demo.sh            plain image
#   scripts/demo.sh --secure   enforced security policy (build it first with scripts/qnx.sh secure)
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
Q="$ROOT/scripts/qnx.sh"
SECURE=${1:-}
# QEMU's emulated CPU sometimes stalls past 70 ms when the Mac is busy, which trips the actuator
# watchdog with nothing actually wrong. The demo uses 150 ms. Tests keep 70 ms. See README.
export DG_WD_MS=${DG_WD_MS:-150}
# The same stalls can miss 3 frames in a row with a healthy AI. A latched STOP would then park the
# arm until someone re-arms it, so the QEMU demo turns latching off. Tests keep it on. See README.
# -R 1 checks stopping room and -F 1 hands missed frames to the trusted controller, so a frozen AI
# shows the arm carrying on under BACKUP instead of stopping.
export DG_SUP_ARGS=${DG_SUP_ARGS:--L 0 -R 1 -F 1}

if [ "$SECURE" = --secure ]; then
  export IMG=vm-sec
  GUARD=guard-secure
  SLM='on -T dg_slm_t /system/bin/slm -n /dev/slm-dg -R 600/min -s all -x all /tmp/dg/slm-policy-typed.xml'
else
  export IMG=vm
  GUARD=guard
  SLM='/system/bin/slm -n /dev/slm-dg -R 600/min -s all -x all /tmp/dg/slm-policy.xml'
fi

"$Q" start || exit 1
"$Q" push
"$Q" "$GUARD"
"$Q" ssh "cd /tmp/dg; rm -f policy.pid; nohup $SLM >slm.log 2>&1 </dev/null & sleep 2; cat /tmp/dg/policy.pid >/dev/null && echo 'AI running under SLM'"

python3 "$ROOT/console/server.py" ${SECURE:+--secure} &
SERVER=$!
trap 'kill $SERVER 2>/dev/null; "$Q" stop' EXIT
sleep 1
open "http://127.0.0.1:8765" 2>/dev/null || echo "open http://127.0.0.1:8765"
echo "Console running. Press Ctrl-C to stop the console and QEMU."
wait $SERVER
