# Live console recording, 2026-12-12 15:24 PST

One continuous take (take 1) of the operator console in secure mode, driving the enforcing QNX 8.0 guest in QEMU. No retakes were needed. Every frame is a Chrome DevTools screencast frame of the real page, fed by `dg_status` on the guest. Nothing was edited in the repo, nothing was committed.

## Files

| File | What it is |
|---|---|
| `deadline-guard-live-console-30s.mp4` | Delivery cut. 30.000 s, 1920x1080, 30 fps, H.264 High, no audio. Raw 1.500 s to 31.500 s, every second raw frame, no internal cuts. |
| `deadline-guard-live-console-raw-60fps.mp4` | Whole take, untrimmed. 32.050 s, 1920x1080, 60 fps, H.264 CRF 14, no audio. |
| `take1/raw-frames/` | The 1,923 original screencast JPEGs (quality 95, 1920x1080), about 411 MB. The truest raw. |
| `take1/frames.tsv` | Wall-clock capture time of every JPEG. Frames are 16.67 ms apart, max gap 17 ms. |
| `take1/status-stream.jsonl` | Every `dg_status` message the console server streamed during the take, with host receive time. |
| `take1/events.jsonl`, `take1/recorder.log` | Clicks, the server's replies to each action, and verdicts, with host time. |
| `take1/final-full-page.png` | Full-page screenshot right after the take (includes the "What happened" log below the fold). |
| `take1/record.py`, `take1/scan.py` | The recorder and the pixel scan used for the on-screen timestamps below. |
| `setup.log` | Guest boot, push, guard-secure, SLM start, first pidin, stop time. Includes SHA-256 of `ifs.bin` and the binaries used. |
| `pidin-types.txt` | `pidin -F "%a %e %_ %N"` before and after the take. `%_` is the QNX security type. |
| `slm.log` | `/tmp/dg/slm.log` from the guest after the take. |
| `supervisor.log` | `/tmp/dg/supervisor.log` from the guest. It is empty. `dg_supervisor` only writes there on a usage error, so an empty file is the normal case. The supervisor's state during the take is in `take1/status-stream.jsonl`. |
| `console-server.log` | stdout and stderr of `console/server.py`. It prints one line at start. The last line is ssh noticing QEMU stop. The server does not log actions, so each action's reply is in `take1/events.jsonl`. |

## Commands

All from `deadline-guard/build/recording-786ddbb` (tree matches 786ddbb, same setup as `results/capture-2026-12-12/README.md`).

```bash
IMG=vm-sec scripts/qnx.sh start
IMG=vm-sec scripts/qnx.sh push
DG_WD_MS=150 DG_SUP_ARGS="-L 0 -R 1 -F 1" IMG=vm-sec scripts/qnx.sh guard-secure
scripts/qnx.sh ssh 'cd /tmp/dg; rm -f policy.pid; nohup on -T dg_slm_t /system/bin/slm -n /dev/slm-dg -R 600/min -s all -x all /tmp/dg/slm-policy-typed.xml >slm.log 2>&1 </dev/null & sleep 2; cat /tmp/dg/policy.pid'
DG_SUP_ARGS="-L 0 -R 1 -F 1" python3 -u console/server.py --port 8765 --secure
# recorder: Playwright 1.66 headless Chromium (chromium-headless-shell 1259), page http://127.0.0.1:8765/?present
# CDP Page.startScreencast, jpeg q95, viewport 2133x1200 CSS px at device scale 0.9 = 1920x1080 pixels
python take1/record.py <out>/take1
# encode (ffmpeg-skill sequence.py)
sequence.py --dir take1/raw-frames --pattern "f%05d.jpg" --fps 60 --quality 14 --preset slow -o deadline-guard-live-console-raw-60fps.mp4
sequence.py --dir <frames 90,92,...,1888> --pattern "*.jpg" --fps 30 --quality 16 --preset slow -o deadline-guard-live-console-30s.mp4
scripts/qnx.sh stop
```

The device scale of 0.9 is the same as zooming the browser to 90%. It was needed so the arm, the Exam panel and the 300-frame strip all fit in one 1920x1080 frame with no scrolling. The page itself was not changed. Headless Chromium draws no mouse cursor, so clicks show only as the button's focus outline.

## Timestamps

On-screen times come from scanning the frames for the colour of the state text, the verdict box and the AI pill (`scan.py`). Click and reply times come from `events.jsonl`. Trimmed time is raw time minus 1.500 s.

| Event | Raw take (s) | 30 s cut (s) |
|---|---|---|
| AI driving the arm (green, "AI driving") | 0.00 | 0.00 |
| Click "Exam a good candidate" | 2.97 | 1.47 |
| Server reply "exam started, good candidate" (3.23), exam 1 active in the stream (3.28) | 3.23 | 1.73 |
| PASS on screen | 13.22 | 11.72 |
| Click "Exam a frozen AI" | 15.37 | 13.87 |
| Server reply "exam started, frozen candidate" (15.62), PASS box replaced by the new exam on screen (15.72) | 15.72 | 14.22 |
| FAIL on screen | 25.60 | 24.10 |
| Click "Kill the AI" (console's own control, `kill -9 $(cat /tmp/dg/policy.pid)`) | 27.72 | 26.22 |
| AI policy pill turns red | 28.03 | 26.53 |
| BACKUP on screen, arm turns blue, strip turns blue | 28.10 | 26.60 |
| AI back, "AI driving", pill green again (SLM restart) | 29.07 | 27.57 |
| End of take | 32.05 | 30.00 |

BACKUP drove frames 4043 to 4071 (29 frames at 33 ms) by the status stream. The strip keeps those blue bars on screen to the end of the clip.

## PIDs

| Process | PID | Type (`pidin %_`) | Parent |
|---|---|---|---|
| dg_actuator | 835605 | dg_actuator_t | 1 |
| dg_supervisor | 856086 | dg_supervisor_t | 1 |
| slm | 913431 | dg_slm_t | 1 |
| dg_policy before the kill | 929817 | dg_policy_t | 913431 (slm) |
| dg_policy after the SLM restart | 1486873 | dg_policy_t | 913431 (slm) |
| frozen Exam candidate, still running after the take | 1417245 | dg_policy_t | 1 |

slm.log: `slm: Component 'dg-policy' (pid 929817) terminated by uncaught signal 9`.

The restarted AI running under `dg_policy_t` is shown with no code change. QNX `pidin` has a `%_` format for the security type, and `pidin-types.txt` has the output from before and after the take. This is text evidence. It is not in the video, because the console page has no field for it.

## Verdict text, verbatim from the page

- Good candidate: `PASS` / `passed screening against the trusted AI`. Stream: frames 300, missed 0, out_of_env 0, mean_div 0, progress_permille 1000.
- Frozen candidate: `FAIL` / `doesn't move the arm the way the task needs`. Stream: frames 300, missed 0, out_of_env 0, mean_div 8, progress_permille 0.

The page shows frames observed 300, outside the envelope 0, and moves the same way as the driver 100.0% (good) and 0.0% (frozen). The on-time card is hidden in `?present` mode.

## Against the Dec 10 release log

- Good candidate: same as `PASS secure good candidate` (300 frames, 0 missed, 0 out of envelope, mean_div 0, progress 1000).
- Frozen candidate: same verdict and reason as `PASS secure frozen candidate`. mean_div is 8 here and 10 in the release log. Progress is 0 in both. The pose differs, as expected for a different moment in the run.
- Console kill: the release log saw BACKUP at frame 167 and AI at frame 169 (2 frames). Here BACKUP lasted 29 frames (4043 to 4071), about 1 s, before the SLM-restarted AI drove. So the backup window here is longer than in the release run. Both are real. The restart time depends on QEMU and Mac load. Mac load average was about 4.7 when the take started.
- The PIDs before the kill (835605, 856086, 913431, 929817) match the earlier Dec 12 shell capture exactly. The restarted PID differs (1486873 here, 1236994 there), as expected.
- Before the take the counters already showed 34 fallbacks, all "no move by the deadline" handled by the backup driver while the AI was starting up under SLM, and 4 moves slowed. These were there before any button was pressed.
- The SHA-256 of `ifs.bin` and the binaries are in `setup.log`. The release log records no binary hashes, so the match to the Dec 10 build rests on the earlier capture README, not on a check made here.

## The extra dg_policy after the take

`pidin-types.txt` after the take lists a second `dg_policy` (1417245, parent pid 1). It is the frozen Exam candidate. `console/server.py` starts each candidate with `nohup` and the AI's security type, so it runs as `dg_policy_t` too. It was still running when `pidin` was taken because the take ended without pressing End the exam.

## What is in the repo

The raw screencast frames (1,923 JPEGs, about 411 MB) and the 60 fps master are not committed. `supervisor.log` is committed and is empty, because the supervisor printed nothing during the take. `take1/frames.tsv` keeps the capture time of every frame by file name. The 30 s cut is `deadline-guard-live-console-30s.mp4`.
