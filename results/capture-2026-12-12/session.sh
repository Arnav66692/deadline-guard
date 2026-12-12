#!/usr/bin/env bash
# Driver for the recorded session. Runs each command for real, one at a time.
set -u
cd "$1"
T=$2
stamp() { perl -MTime::HiRes=time -MPOSIX=strftime -e '$t=time; print strftime("%Y-%m-%d %H:%M:%S", localtime $t), sprintf(".%03d %s", ($t-int $t)*1000, strftime("%Z", localtime $t))'; }
run() {
  local cmd=$1 ts
  printf '\033[1;32m[%s]\033[0m $ ' "$(date +%T)"
  for ((i = 0; i < ${#cmd}; i++)); do printf '%s' "${cmd:i:1}"; sleep 0.02; done
  sleep 0.4; printf '\n'
  ts=$(stamp)
  printf '\n[%s] $ %s\n' "$ts" "$cmd" >>"$T"
  bash -c "$cmd" 2>&1 | tee -a "$T"
  printf '[exit %s]\n' "${PIPESTATUS[0]}" >>"$T"
  sleep 1.5
}
clear
run "scripts/qnx.sh ssh 'uname -a'"
run "scripts/qnx.sh ssh 'pidin | grep -E \" pid |dg_super|dg_policy\"'"
run "scripts/qnx.sh ssh 'slay -s SIGKILL dg_policy'"
run "sleep 2"
run "scripts/qnx.sh ssh 'pidin | grep -E \" pid |dg_super|dg_policy\"'"
run "scripts/qnx.sh ssh 'on -T dg_torture_t /proc/boot/on -T dg_policy_t /tmp/dg/dg_policy --try-actuator 10'"
run "scripts/qnx.sh ssh 'on -T dg_supervisor_t /tmp/dg/dg_policy --try-actuator 10'"
