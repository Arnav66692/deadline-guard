#!/usr/bin/env bash
# Run this yourself in a terminal on the Mac. It asks for your myQNX login and license key in hidden prompts.
# The SDP and the activated license live on the Docker volume qnx-home, not on the Mac filesystem.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
RUN=$(ls -t "$HOME"/Downloads/qnx-setup-*-linux.run | head -1)
echo "Using installer: $RUN"
docker run -it --rm --name qnx-sdp-install --platform linux/amd64 \
  -v qnx-home:/root \
  -v "$HERE":/scripts:ro \
  -v "$(dirname "$RUN")":/inst:ro \
  -e QSC_RUN="/inst/$(basename "$RUN")" \
  ubuntu:24.04 bash /scripts/install-sdp.sh
