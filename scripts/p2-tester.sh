#!/usr/bin/env bash
# Runs on the tester's computer. Builds Deadline Guard for the board, runs every P2 stage on it once,
# fetches the results, scores them and packs one file to send back.
#
#   scripts/p2-tester.sh --name NICKNAME BOARD_ADDRESS          the real run, about 2 to 3 hours
#   scripts/p2-tester.sh --name NICKNAME --smoke BOARD_ADDRESS  a 5 minute check that everything works
#
# Optional settings: TARGET_PORT (default 22), TARGET_USER (default root), TARGET_KEY (default ~/.ssh/id_ed25519),
# ARCH (default aarch64le for a Raspberry Pi).
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

NAME="" MODE=full HOST=""
while [ $# -gt 0 ]; do
  case "$1" in
    --name) NAME=${2:-}; shift 2 ;;
    --smoke) MODE=smoke; shift ;;
    -*) echo "unknown option $1"; exit 2 ;;
    *) HOST=$1; shift ;;
  esac
done
[ -n "$NAME" ] && [ -n "$HOST" ] || { sed -n 5,9p "$0"; exit 2; }
case "$NAME" in *[!a-zA-Z0-9_-]*) echo "--name may only use letters, digits, - and _"; exit 2 ;; esac

export ARCH=${ARCH:-aarch64le}
export TARGET_HOST=$HOST TARGET_PORT=${TARGET_PORT:-22} TARGET_USER=${TARGET_USER:-root}
export TARGET_KEY=${TARGET_KEY:-$HOME/.ssh/id_ed25519}
RUN="p2-$NAME-$(date +%Y%m%d-%H%M)"
[ "$MODE" = smoke ] && RUN="smoke-$NAME-$(date +%Y%m%d-%H%M)"
LOCAL="$ROOT/results/$RUN"
QNX="$ROOT/scripts/qnx.sh"
step() { printf '\n== %s\n' "$*"; }
die() { printf '\nSTOPPED: %s\n' "$*"; exit 1; }

step "1/7 Checking this computer"
command -v python3 >/dev/null || die "python3 is needed for scoring"
command -v ssh >/dev/null && command -v scp >/dev/null || die "ssh and scp are needed"
[ -f "$TARGET_KEY" ] || die "no ssh key at $TARGET_KEY, set TARGET_KEY"
COMMIT=$(git rev-parse HEAD 2>/dev/null) || die "run this from a git clone of the repo"
DIRTY=$(git status --porcelain --untracked-files=no)
[ -z "$DIRTY" ] || die "the code has local changes, the test must run on the commit as published. git stash them first"
echo "commit $COMMIT, mode $MODE, run $RUN"

step "2/7 Building for $ARCH"
if [ -f "${QNX_SDP_ENV:-$HOME/qnx800/qnxsdp-env.sh}" ]; then
  bash scripts/build-in-container.sh bins || die "build failed"
elif command -v docker >/dev/null && docker image inspect qnx-host >/dev/null 2>&1; then
  "$QNX" bins || die "build failed"
else
  die "no QNX SDP found. Install SDP 8.0 to ~/qnx800 (or set QNX_SDP_ENV), or build the qnx-host Docker image"
fi
BIN="$ROOT/build/$ARCH"
for p in dg_supervisor dg_actuator dg_policy dg_torture dg_status; do [ -x "$BIN/$p" ] || die "missing $BIN/$p"; done

step "3/7 Checking the board at $HOST"
"$QNX" ssh true || die "can't ssh to $TARGET_USER@$HOST:$TARGET_PORT with $TARGET_KEY"
INFO=$("$QNX" ssh 'uname -a; id' 2>&1)
echo "$INFO"
case "$INFO" in *QNX*) ;; *) die "the board isn't running QNX" ;; esac
case "$INFO" in *uid=0*) ;; *) die "log in as root, the guard needs root for its priority and its /dev entry" ;; esac
for tool in pidin slay; do
  "$QNX" ssh "command -v $tool >/dev/null" || die "the board image has no $tool"
done
"$QNX" ssh 'test -x /system/bin/slm || command -v slm >/dev/null' && echo "slm found" || echo "no slm on this image, the SLM stage will be skipped and reported as not run"
"$QNX" ssh 'test -e /tmp/dg/results' && "$QNX" ssh "test -e /tmp/dg/results/$RUN" && die "$RUN already exists on the board"

step "4/7 Copying the programs to the board"
"$QNX" push || die "copy failed"
scp -i "$TARGET_KEY" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -P "$TARGET_PORT" \
  scripts/p2-target.sh "$TARGET_USER@$HOST:/tmp/dg/" || die "copy failed"

step "5/7 Running the tests on the board"
echo "Leave the board alone until this finishes. No other programs, keep it cool, don't unplug it."
"$QNX" ssh "nohup sh /tmp/dg/p2-target.sh $RUN $MODE >/dev/null 2>&1 </dev/null &" || die "couldn't start the run"
START=$(date +%s)
LIMIT=$((6 * 3600))
while :; do
  sleep 30
  if "$QNX" ssh "test -e /tmp/dg/results/$RUN/DONE" 2>/dev/null; then break; fi
  NOW=$(date +%s)
  [ $((NOW - START)) -gt $LIMIT ] && die "no finish after 6 hours. Send Arnav the board's /tmp/dg/results/$RUN folder anyway"
  LAST=$("$QNX" ssh "grep '^== ' /tmp/dg/results/$RUN/run.log | tail -1" 2>/dev/null)
  printf '\r%4d min  %s' $(((NOW - START) / 60)) "${LAST:-waiting}"
done
echo

step "6/7 Fetching the results"
[ -e "$LOCAL" ] && die "$LOCAL already exists"
mkdir -p "$ROOT/results"
scp -r -i "$TARGET_KEY" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -P "$TARGET_PORT" \
  "$TARGET_USER@$HOST:/tmp/dg/results/$RUN" "$ROOT/results/" || die "fetch failed, the results are still on the board in /tmp/dg/results/$RUN"
{
  echo "# $RUN"
  echo
  echo "- mode: $MODE"
  echo "- commit: $COMMIT"
  echo "- finished: $(date)"
  echo "- arch: $ARCH"
  echo "- board: $(echo "$INFO" | head -1)"
  echo "- compiler: $(head -1 "$BIN/QCC_VERSION" 2>/dev/null)"
  echo
  echo "## sha256 of every binary"
  echo
  (cd "$BIN" && shasum -a 256 dg_supervisor dg_actuator dg_policy dg_torture dg_status 2>/dev/null || sha256sum dg_supervisor dg_actuator dg_policy dg_torture dg_status) | sed 's/^/    /'
} >"$LOCAL/MANIFEST.md"

step "7/7 Scoring"
python3 -I scripts/p2-score.py "$LOCAL" | tee "$LOCAL/SCORE.txt"
tar -czf "$ROOT/results/$RUN.tar.gz" -C "$ROOT/results" "$RUN"
echo
echo "Send this one file to Arnav in a DM, and please don't post the numbers anywhere public:"
echo "  $ROOT/results/$RUN.tar.gz"
