#!/usr/bin/env python3
"""Operator console for Deadline Guard.

Streams dg_status from the QNX guest to a browser page, and turns the page's fault
buttons into commands on the guest. Standard library only.

    python3 console/server.py [--port 8765] [--secure]

--secure launches anything new under the enforced security policy's types.
"""
import argparse
import json
import os
import pathlib
import queue
import shlex
import subprocess
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = pathlib.Path(__file__).resolve().parent.parent
# QEMU by default. For a real board set TARGET_HOST, TARGET_PORT, TARGET_USER, TARGET_KEY (same as scripts/qnx.sh).
KEY = os.environ.get("TARGET_KEY", str(ROOT / "build/keys/id_ed25519"))
TARGET = f'{os.environ.get("TARGET_USER", "root")}@{os.environ.get("TARGET_HOST", "127.0.0.1")}'
SSH = ["ssh", "-i", KEY, "-p", os.environ.get("TARGET_PORT", "2222"), "-o", "StrictHostKeyChecking=no",
       "-o", "UserKnownHostsFile=/dev/null", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
       "-o", "ServerAliveInterval=5", TARGET]
PID = "$(cat /tmp/dg/policy.pid)"
SUP_ARGS = shlex.join(os.environ.get("DG_SUP_ARGS", "").split())


def actions(secure):
    as_ai = "on -T dg_torture_t /proc/boot/on -T dg_policy_t " if secure else ""
    as_sup = "on -T dg_supervisor_t " if secure else ""
    return {
        "kill_ai": f"kill -9 {PID}",
        "hang_ai": f"kill -STOP {PID}",
        # Unfreezing alone isn't enough: a latched STOP needs the operator's re-arm too.
        "resume_ai": f"kill -CONT {PID}; slay -s SIGUSR1 -f dg_supervisor; echo resumed and re-armed",
        "late_ai": f"kill -USR1 {PID}",
        "wild_ai": f"kill -USR2 {PID}",
        "hog": ("cd /tmp/dg; nohup sh -c '"
                f"{as_ai}/tmp/dg/dg_policy --hog --cpu 0 & a=$!; {as_ai}/tmp/dg/dg_policy --hog --cpu 1 & b=$!; "
                "sleep 5; kill -9 $a $b' >/dev/null 2>&1 </dev/null & echo hog started for 5 s"),
        "bypass": f"{as_ai}/tmp/dg/dg_policy --try-actuator 100",
        "slow_ai": f"kill -HUP {PID}; echo toggled",
        "exam_good": ("[ -f /tmp/dg/candidate.pid ] && kill -9 $(cat /tmp/dg/candidate.pid) 2>/dev/null; "
                      f"cd /tmp/dg; nohup {as_ai}/tmp/dg/dg_policy --role candidate --nn 1 --pid-file /tmp/dg/candidate.pid "
                      ">candidate.log 2>&1 </dev/null & echo exam started, good candidate"),
        "exam_bad": ("[ -f /tmp/dg/candidate.pid ] && kill -9 $(cat /tmp/dg/candidate.pid) 2>/dev/null; "
                     f"cd /tmp/dg; nohup {as_ai}/tmp/dg/dg_policy --role candidate --nn 1 --late-every 20 --late-ms 50 --drift 5 "
                     "--pid-file /tmp/dg/candidate.pid >candidate.log 2>&1 </dev/null & echo exam started, bad candidate"),
        "exam_frozen": ("[ -f /tmp/dg/candidate.pid ] && kill -9 $(cat /tmp/dg/candidate.pid) 2>/dev/null; "
                        f"cd /tmp/dg; nohup {as_ai}/tmp/dg/dg_policy --role candidate --step 0 "
                        "--pid-file /tmp/dg/candidate.pid >candidate.log 2>&1 </dev/null & echo exam started, frozen candidate"),
        "exam_end": "[ -f /tmp/dg/candidate.pid ] && kill -9 $(cat /tmp/dg/candidate.pid) 2>/dev/null; echo exam ended",
        "kill_supervisor": "slay -s SIGKILL -f dg_supervisor; echo killed",
        "restart_supervisor": (f"cd /tmp/dg; nohup {as_sup}/tmp/dg/dg_supervisor {SUP_ARGS} >supervisor.log 2>&1 </dev/null & "
                               "sleep 1; echo started"),
    }


class Hub:
    """One ssh stream from dg_status, fanned out to every open page."""

    def __init__(self):
        self.clients = []
        self.lock = threading.Lock()

    def add(self):
        q = queue.Queue(maxsize=200)
        with self.lock:
            self.clients.append(q)
        return q

    def drop(self, q):
        with self.lock:
            if q in self.clients:
                self.clients.remove(q)

    def publish(self, line):
        with self.lock:
            for q in self.clients:
                if q.full():
                    q.get_nowait()
                q.put_nowait(line)

    def run(self):
        while True:
            proc = subprocess.Popen(SSH + ["/tmp/dg/dg_status -i 50"], stdout=subprocess.PIPE, text=True)
            for line in proc.stdout:
                self.publish(line.strip())
            proc.wait()
            self.publish(json.dumps({"ok": False, "why": "lost connection to the QNX guest, retrying"}))
            threading.Event().wait(1)


def make_handler(hub, acts):
    page = (pathlib.Path(__file__).parent / "index.html").read_bytes()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            if self.path.split("?", 1)[0] == "/":
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.end_headers()
                self.wfile.write(page)
            elif self.path == "/events":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                q = hub.add()
                try:
                    while True:
                        self.wfile.write(f"data: {q.get()}\n\n".encode())
                        self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError):
                    pass
                finally:
                    hub.drop(q)
            else:
                self.send_error(404)

        def do_POST(self):
            if self.path != "/action":
                self.send_error(404)
                return
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
            cmd = acts.get(body.get("name"))
            if not cmd:
                self.send_error(400, "unknown action")
                return
            try:
                out = subprocess.run(SSH + [cmd], capture_output=True, text=True, timeout=30)
                result = {"ok": out.returncode == 0, "output": (out.stdout + out.stderr).strip()}
            except subprocess.TimeoutExpired:
                result = {"ok": False, "output": "timed out"}
            data = json.dumps(result).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(data)

    return Handler


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--secure", action="store_true")
    args = ap.parse_args()
    hub = Hub()
    threading.Thread(target=hub.run, daemon=True).start()
    server = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(hub, actions(args.secure)))
    print(f"console on http://127.0.0.1:{args.port}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
