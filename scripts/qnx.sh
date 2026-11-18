#!/usr/bin/env bash
# Runs on the Mac. Drives the Docker build and the QEMU guest.
#   IMG=vm|vm-gen|vm-sec qnx.sh ...
#   qnx.sh bins | image | gen | secure | start | stop | ssh <cmd> | push | guard | guard-secure | fetch RUN_ID
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VM=$ROOT/build/${IMG:-vm}/output
KEY=${TARGET_KEY:-$ROOT/build/keys/id_ed25519}
ARCH=${ARCH:-x86_64}
# QEMU by default. For a real board: TARGET_HOST=<ip> TARGET_PORT=22 TARGET_USER=root ARCH=aarch64le
HOST=${TARGET_HOST:-127.0.0.1}
PORT=${TARGET_PORT:-2222}
TUSER=${TARGET_USER:-root}
SSH_OPTS=(-i "$KEY" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=5
          -o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o BatchMode=yes -o LogLevel=ERROR)
vm_ssh() { ssh "${SSH_OPTS[@]}" -p "$PORT" "$TUSER@$HOST" "$@"; }

case "${1:-}" in
  bins|image|gen|secure|mutants)
    docker run --rm --platform linux/amd64 -e ARCH="$ARCH" -v qnx-home:/root -v "$ROOT":/work qnx-host bash /work/scripts/build-in-container.sh "$1" ;;
  start)
    "$0" stop >/dev/null 2>&1
    chmod 600 "$KEY"
    qemu-system-x86_64 -snapshot -smp 2 -cpu max -m 1G -no-reboot -display none -monitor none \
      -accel tcg,thread=multi \
      -drive file="$VM/disk-qemu.vmdk",if=ide,id=drv0 -kernel "$VM/ifs.bin" \
      -netdev user,id=net0,hostfwd=tcp:127.0.0.1:${PORT}-:22 -device virtio-net-pci,netdev=net0 \
      -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
      -serial file:"$ROOT/build/qemu.log" -daemonize -pidfile "$ROOT/build/qemu.pid" </dev/null
    for _ in $(seq 1 100); do vm_ssh true 2>/dev/null && { echo "guest up"; exit 0; }; sleep 3; done
    echo "ssh never came up"; tail -20 "$ROOT/build/qemu.log"; exit 1 ;;
  stop)
    [ -f "$ROOT/build/qemu.pid" ] && kill "$(cat "$ROOT/build/qemu.pid")" 2>/dev/null
    rm -f "$ROOT/build/qemu.pid" ;;
  ssh) shift; vm_ssh "$@" ;;
  push)
    vm_ssh "mkdir -p /tmp/dg/results"
    scp "${SSH_OPTS[@]}" -P "$PORT" "$ROOT"/build/"$ARCH"/dg_* "$ROOT"/config/* "$TUSER@$HOST":/tmp/dg/ ;;
  guard)
    # Fresh actuator and supervisor, detached so ssh doesn't wait on them. Old guest results are kept.
    # DG_WD_MS sets the actuator watchdog (default 70 ms).
    vm_ssh "slay -f dg_torture dg_policy dg_supervisor dg_actuator slm 2>/dev/null; cd /tmp/dg; nohup ./dg_actuator -w ${DG_WD_MS:-70} >actuator.log 2>&1 </dev/null & sleep 1; cd /tmp/dg; nohup ./dg_supervisor ${DG_SUP_ARGS:-} >supervisor.log 2>&1 </dev/null & sleep 1" ;;
  guard-secure)
    # Same, under the enforced policy's types, plus SLM owning the policy. Needs IMG=vm-sec.
    vm_ssh "slay -f dg_torture dg_policy dg_supervisor dg_actuator slm 2>/dev/null; cd /tmp/dg; nohup on -T dg_actuator_t /tmp/dg/dg_actuator -w ${DG_WD_MS:-70} >actuator.log 2>&1 </dev/null & sleep 1; cd /tmp/dg; nohup on -T dg_supervisor_t /tmp/dg/dg_supervisor ${DG_SUP_ARGS:-} >supervisor.log 2>&1 </dev/null & sleep 1" ;;
  fetch)
    # fetch RUN_ID: copies the guest's /tmp/dg/results/RUN_ID into results/RUN_ID. Never overwrites.
    run=${2:?usage: qnx.sh fetch RUN_ID}
    [ -e "$ROOT/results/$run" ] && { echo "results/$run already exists, pick a new run id"; exit 1; }
    mkdir -p "$ROOT/results/$run"
    scp "${SSH_OPTS[@]}" -P "$PORT" "$TUSER@$HOST:/tmp/dg/results/$run/*" "$ROOT/results/$run/" ;;
  *) sed -n 2,3p "$0"; exit 2 ;;
esac
