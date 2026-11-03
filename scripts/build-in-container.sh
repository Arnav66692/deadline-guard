#!/usr/bin/env bash
# Runs inside the qnx-host container with the SDP on /root and this repo on /work.
#   build-in-container.sh bins    compile the programs with qcc
#   build-in-container.sh image   also build a QNX 8.0 x86_64 QEMU image with ssh and the QNX tools we use
set -euo pipefail
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null
what=${1:-bins}
OUT=/work/build/x86_64
mkdir -p "$OUT"
CFLAGS="-Vgcc_ntox86_64 -std=gnu11 -O2 -g -Wall -Wextra -Werror -D_QNX_SOURCE -I/work/src"
for prog in dg_supervisor dg_actuator dg_policy dg_torture; do
  qcc $CFLAGS -o "$OUT/$prog" "/work/src/$prog.c" /work/src/dg_core.c
done
file "$OUT/dg_supervisor"
[ "$what" = image ] || { echo "BINS OK"; exit 0; }

KEYS=/work/build/keys
VM=/work/build/vm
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
mkqnximage --type=qemu --arch=x86_64 --noprompt --hostname=dg --ssh-ident="$KEYS/id_ed25519.pub" --sshd-pregen=yes --build
echo "IMAGE OK"
