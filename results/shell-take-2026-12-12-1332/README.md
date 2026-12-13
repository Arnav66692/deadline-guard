# Shell take shown in the demo video (Dec 12, 1:32 PM PT)

`shell.txt` is the exact output shown in the video at 0:54. It was captured on the enforcing QNX 8.0 image (`vm-sec`) in QEMU, build 786ddbb, with the guard and System Launch and Monitor running under their policy types.

Setup:

```
export IMG=vm-sec DG_WD_MS=150 DG_SUP_ARGS="-L 0 -R 1 -F 1"
scripts/qnx.sh start && scripts/qnx.sh push && scripts/qnx.sh guard-secure
scripts/qnx.sh ssh "cd /tmp/dg; nohup on -T dg_slm_t /system/bin/slm -n /dev/slm-dg -R 600/min -s all -x all /tmp/dg/slm-policy-typed.xml >slm.log 2>&1 </dev/null &"
```

Capture:

```
scripts/qnx.sh ssh 'run(){ echo "# $*"; sh -c "$*"; }; run uname -a; run "pidin -F \"%a %b %N %p %J\" | grep -E \"pid|dg_\""; run "slay -f dg_policy"; sleep 3; run "pidin -F \"%a %b %N %p %J\" | grep -E \"pid|dg_\""'
```

What it shows: the supervisor and the actuator at priority 100 with FIFO scheduling, the AI at priority 10. After `slay -f dg_policy`, System Launch and Monitor restarts the AI as PID 1060889 (was 962585). The guard and actuator PIDs do not change.

`results/capture-2026-12-12` is a separate recorded session from the same day with its own PIDs.
