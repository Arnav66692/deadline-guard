"""Record the live Deadline Guard console with CDP screencast frames. Clicks the page's own buttons."""
import base64, json, os, sys, threading, time, urllib.request
from playwright.sync_api import sync_playwright

OUT = sys.argv[1]
URL = "http://127.0.0.1:8765/?present"
FR = os.path.join(OUT, "raw-frames"); os.makedirs(FR, exist_ok=True)
ev = open(os.path.join(OUT, "events.jsonl"), "w")
st = open(os.path.join(OUT, "status-stream.jsonl"), "w")
lock = threading.Lock()
latest = {}
stop = threading.Event()

def mark(kind, **kw):
    rec = {"t": time.time(), "event": kind, **kw}
    with lock:
        ev.write(json.dumps(rec) + "\n"); ev.flush()
    print(f"{time.strftime('%H:%M:%S')} {kind} {kw}", flush=True)

def sse():
    r = urllib.request.urlopen("http://127.0.0.1:8765/events")
    for raw in r:
        if stop.is_set(): break
        line = raw.decode().strip()
        if not line.startswith("data: "): continue
        t = time.time()
        st.write(json.dumps({"t": t, "s": json.loads(line[6:])}) + "\n")
        try: latest.update(json.loads(line[6:]))
        except Exception: pass

threading.Thread(target=sse, daemon=True).start()

frames = []
with sync_playwright() as p:
    b = p.chromium.launch()
    ctx = b.new_context(viewport={"width": 2133, "height": 1200}, device_scale_factor=0.9)
    pg = ctx.new_page()
    def on_resp(r):
        if r.url.endswith("/action"):
            try: mark("action_response", body=r.json(), request=r.request.post_data)
            except Exception as e: mark("action_response_err", err=str(e))
    pg.on("response", on_resp)
    pg.goto(URL)
    pg.wait_for_timeout(2500)
    cdp = ctx.new_cdp_session(pg)
    def on_frame(f):
        ts = f["metadata"]["timestamp"]
        n = len(frames)
        path = os.path.join(FR, f"f{n:05d}.jpg")
        with open(path, "wb") as fh: fh.write(base64.b64decode(f["data"]))
        frames.append((ts, path))
        cdp.send("Page.screencastFrameAck", {"sessionId": f["sessionId"]})
    cdp.on("Page.screencastFrame", on_frame)
    cdp.send("Page.startScreencast", {"format": "jpeg", "quality": 95, "maxWidth": 1920, "maxHeight": 1080, "everyNthFrame": 1})
    mark("record_start")
    pg.wait_for_timeout(3000)

    def click(name):
        mark("click", button=name)
        pg.click(f"button[data-a={name}]")

    def wait_verdict(count, verdict, limit=40):
        t0 = time.time()
        while time.time() - t0 < limit:
            e = latest.get("exam", {})
            if e.get("count") == count and e.get("verdict") == verdict:
                mark("verdict_in_stream", exam=e); break
            if e.get("count") == count and e.get("verdict") not in ("RUNNING", verdict):
                mark("unexpected_verdict", exam=e); break
            pg.wait_for_timeout(50)
        pg.wait_for_timeout(150)
        mark("verdict_on_page", text=pg.inner_text("#e-verdict"))

    base = latest.get("exam", {}).get("count", 0)
    click("exam_good"); wait_verdict(base + 1, "PASS")
    pg.wait_for_timeout(2000)
    click("exam_frozen"); wait_verdict(base + 2, "FAIL")
    pg.wait_for_timeout(2000)

    pid0 = latest.get("policy_pid")
    mark("before_kill", policy_pid=pid0, frame=latest.get("frame"))
    click("kill_ai")
    t0 = time.time(); seen_backup = False; seen_dead = False
    while time.time() - t0 < 20:
        if not latest.get("policy_alive", True) and not seen_dead:
            seen_dead = True; mark("policy_dead_in_stream", frame=latest.get("frame"))
        if latest.get("policy_pid") != pid0 and latest.get("policy_alive"):
            mark("policy_back_in_stream", policy_pid=latest.get("policy_pid"), frame=latest.get("frame")); break
        pg.wait_for_timeout(20)
    pg.wait_for_timeout(3000)
    mark("state_on_page", text=pg.inner_text("#state"))
    cdp.send("Page.stopScreencast")
    mark("record_stop", frames=len(frames))
    pg.screenshot(path=os.path.join(OUT, "final-full-page.png"), full_page=True)
    b.close()
stop.set()
with open(os.path.join(OUT, "frames.tsv"), "w") as fh:
    for ts, path in frames: fh.write(f"{ts:.6f}\t{path}\n")
print("frames", len(frames), "span", frames[-1][0] - frames[0][0] if frames else 0)
