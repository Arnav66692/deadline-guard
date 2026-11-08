#!/usr/bin/env bash
# Runs inside the qnx-host container with the SDP on /root and this repo on /work.
#   build-in-container.sh bins    compile the programs with qcc
#   build-in-container.sh image   also build a QNX 8.0 x86_64 QEMU image with ssh and the QNX tools we use
#   build-in-container.sh mutants compile the deliberately broken supervisors from tests/make_mutants.py
#   build-in-container.sh gen     image in unrestricted learning mode, to record a security policy
#   build-in-container.sh secure  image that enforces config/secpol.pol
set -euo pipefail
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
what=${1:-bins}
# ARCH=x86_64 (QEMU, default) or ARCH=aarch64le (Raspberry Pi 4 or 5)
ARCH=${ARCH:-x86_64}
case "$ARCH" in
  x86_64) VARIANT=gcc_ntox86_64 ;;
  aarch64le) VARIANT=gcc_ntoaarch64le ;;
  *) echo "unknown ARCH $ARCH"; exit 2 ;;
esac
OUT=/work/build/$ARCH
mkdir -p "$OUT"
CFLAGS="-V$VARIANT -std=gnu11 -O2 -g -Wall -Wextra -Werror -D_QNX_SOURCE -I/work/src"
for prog in dg_supervisor dg_actuator dg_policy dg_torture dg_status; do
  qcc $CFLAGS -o "$OUT/$prog" "/work/src/$prog.c" /work/src/dg_core.c /work/src/dg_nn.c -lm
done
file "$OUT/dg_supervisor"
[ "$what" = bins ] && { echo "BINS OK ($ARCH)"; exit 0; }
[ "$ARCH" = x86_64 ] || { echo "images and mutants are x86_64 QEMU only"; exit 2; }
if [ "$what" = mutants ]; then
  for d in /work/build/mutants/*/; do
    qcc $CFLAGS -Wno-unused -Wno-unused-parameter -Wno-unused-but-set-variable -o "$d/dg_supervisor" "$d/dg_supervisor.c" /work/src/dg_core.c
  done
  ls /work/build/mutants/*/dg_supervisor
  echo "MUTANTS OK"
  exit 0
fi

KEYS=/work/build/keys
case "$what" in
  gen) VM=/work/build/vm-gen; SECPOL=(--secpol=open) ;;
  secure) VM=/work/build/vm-sec; SECPOL=(--secpol=secure --policy=/work/config/secpol.pol) ;;
  *) VM=/work/build/vm; SECPOL=() ;;
esac
mkdir -p "$KEYS" "$VM/local/snippets"
[ -f "$KEYS/id_ed25519" ] || ssh-keygen -q -t ed25519 -N "" -f "$KEYS/id_ed25519"
cd "$VM"
# SDP 8.0's mkqnximage template copies sshd-session but not sshd-auth, so sshd exits at boot.
# Add it, link it where sshd looks, and restart sshd once the system is up.
cat > local/snippets/system_files.custom <<'FILES'
[perms=555] bin/sshd-auth=usr/libexec/sshd-auth
[perms=555] bin/slm=usr/sbin/slm
[perms=555] bin/slmctl=bin/slmctl
[perms=555] bin/on=bin/on
[perms=555] bin/pidin=bin/pidin
[perms=555] bin/slay=bin/slay
FILES
cat > local/snippets/post_start.custom <<'SH'
ln -sfP /system/bin/sshd-auth /usr/libexec/sshd-auth
/system/bin/sshd -f /system/etc/ssh/sshd_config && echo "dg: sshd restarted"
SH
mkqnximage --type=qemu --arch=x86_64 --noprompt --hostname=dg --ssh-ident="$KEYS/id_ed25519.pub" --sshd-pregen=yes "${SECPOL[@]}" --build
echo "IMAGE OK"
