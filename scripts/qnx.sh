#!/usr/bin/env bash
# Runs on the Mac. Drives the Docker build and the QEMU guest.
#   IMG=vm|vm-gen|vm-sec qnx.sh ...
#   qnx.sh bins | image | gen | secure | start | stop | ssh <cmd> | push | guard | fetch
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VM=$ROOT/build/${IMG:-vm}/output
KEY=$ROOT/build/keys/id_ed25519
PORT=2222
SSH_OPTS=(-i "$KEY" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=5
          -o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o BatchMode=yes -o LogLevel=ERROR)
vm_ssh() { ssh "${SSH_OPTS[@]}" -p "$PORT" root@127.0.0.1 "$@"; }

case "${1:-}" in
  bins|image|gen|secure|mutants)
    docker run --rm --platform linux/amd64 -v qnx-home:/root -v "$ROOT":/work qnx-host bash /work/scripts/build-in-container.sh "$1" ;;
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
    scp "${SSH_OPTS[@]}" -P "$PORT" "$ROOT"/build/x86_64/dg_* "$ROOT"/config/* root@127.0.0.1:/tmp/dg/ ;;
  guard)
    # Fresh actuator and supervisor, detached so ssh doesn't wait on them.
    vm_ssh 'slay -f dg_torture dg_policy dg_supervisor dg_actuator 2>/dev/null; cd /tmp/dg; rm -f results/*; nohup ./dg_actuator >actuator.log 2>&1 </dev/null & sleep 1; cd /tmp/dg; nohup ./dg_supervisor >supervisor.log 2>&1 </dev/null & sleep 1' ;;
  fetch)
    mkdir -p "$ROOT/results"
    scp "${SSH_OPTS[@]}" -P "$PORT" 'root@127.0.0.1:/tmp/dg/results/*' "$ROOT/results/" ;;
  *) sed -n 2,3p "$0"; exit 2 ;;
esac
