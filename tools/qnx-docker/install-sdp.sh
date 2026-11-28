#!/usr/bin/env bash
# Runs INSIDE the container (ubuntu:24.04, linux/amd64) as root, with HOME on the qnx-home volume.
# Headless QNX SDP 8.0 install. Adapted from DesignMaster-Solutions/coldchain-guard-qnx tools/host/install-sdp.sh.
# Credentials are read from hidden prompts and never echoed or logged.
set -euo pipefail
QSC_RUN=${QSC_RUN:?path to qnx-setup-*-linux.run}
DEST=$HOME/qnx800

if [ -f "$DEST/qnxsdp-env.sh" ]; then
  echo "SDP already installed at $DEST, not touching it."
  exit 0
fi

export DEBIAN_FRONTEND=noninteractive
echo "Installing base packages..."
apt-get update -qq
apt-get install -y -qq --no-install-recommends ca-certificates tar gzip unzip file python3 make \
  xxd cpio bc openssh-client >/dev/null

mkdir -p "$HOME/qnx"
echo "Unpacking QNX Software Center..."
sh "$QSC_RUN" --tar xf -C "$HOME/qnx"
CLT=$(find "$HOME/qnx" -maxdepth 3 -name qnxsoftwarecenter_clt -type f | head -1)
[ -n "$CLT" ] || { echo "qnxsoftwarecenter_clt not found"; exit 1; }

read -r -p "myQNX email: " QNX_USER
read -r -s -p "myQNX password (hidden): " QNX_PASS; echo
echo "(password received: ${#QNX_PASS} characters, check that matches)"
read -r -s -p "QNX 8.0 license key, paste it from myQNX License Manager (hidden): " QNX_KEY; echo
QNX_KEY=$(printf '%s' "$QNX_KEY" | tr -d '[:space:]')
echo "(license key received: ${#QNX_KEY} characters, a QNX key is 24 with dashes)"
auth=(-myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASS")
mask() { sed -E 's/[A-Z0-9]{4}(-[A-Z0-9]{4}){4}/<license key>/g'; }

echo "Activating license..."
if [ -n "$QNX_KEY" ]; then
  "$CLT" "${auth[@]}" -addLicenseKey "$QNX_KEY" 2>&1 | mask || true
  "$CLT" "${auth[@]}" -activateLicenseKey "$QNX_KEY" 2>&1 | mask || true
else
  "$CLT" "${auth[@]}" -syncLicenseKeys 2>&1 | mask
  "$CLT" "${auth[@]}" -activateAll 2>&1 | mask
fi
"$CLT" "${auth[@]}" -listLicenseKeys 2>&1 | mask | tail -5
echo "Installing SDP 8.0 (this takes a while)..."
"$CLT" "${auth[@]}" -cleanInstall -mirrorBaseline qnx800 -installBaseline com.qnx.qnx800 -destination "$DEST" 2>&1 | mask | tail -20
unset QNX_PASS QNX_KEY

# shellcheck disable=SC1091
source "$DEST/qnxsdp-env.sh"
qcc -V 2>&1 | head -3 || true
command -v mkqnximage
echo "SDP INSTALL OK"
