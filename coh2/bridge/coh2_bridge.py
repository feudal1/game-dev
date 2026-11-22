"""GameBuddy CoH2 warnings.log -> HTTP bridge.

CoH2's SCAR sandbox has no file or socket I/O, so the AI Commander mod
reports battle state the only way it can: print() lines tagged "[AIC]"
that land in warnings.log (requires -dev / warnings.ini logging). This
bridge tails the log and forwards the state to the game-buddy aiped
dialogue server (same protocol as the sifu bridge):

    POST http://127.0.0.1:<port>/aiped/state  <-  {you, ped, context, events[]}

Commands returned by the brain are ignored: there is no channel back
into SCAR, so the companion is commentary-only in CoH2.

    python coh2_bridge.py [--log PATH] [--port 8809] [--cycles N]
"""
import argparse
import json
import os
import time
import urllib.request

DEFAULT_LOG = os.path.join(
    os.path.expanduser("~"),
    "Documents", "My Games", "Company of Heroes 2", "warnings.log")

TAG = "[AIC] "
MAX_RECENT_EVENTS = 12


def post_state(port, payload, timeout=125.0):
    body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}/aiped/state", data=body,
        headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def parse_line(line):
    """Return the decoded {json} payload after an [AIC] tag, or None."""
    idx = line.find(TAG)
    if idx < 0:
        return None
    try:
        obj = json.loads(line[idx + len(TAG):].strip())
    except json.JSONDecodeError:
        return None
    return obj if isinstance(obj, dict) else None


def run(log_path=DEFAULT_LOG, port=8809, poll=1.0, post_every=3.0,
        cycles=0, log=print):
    offset = 0
    state = {"mode": "unknown"}     # last {"ev":"state"} snapshot
    pending = []                    # game events awaiting next POST
    recent = []                     # rolling event feed for context
    last_post = 0.0
    done = 0
    log(f"[coh2_bridge] watching {log_path}, brain on :{port}")
    while True:
        try:
            size = os.path.getsize(log_path)
        except OSError:
            size = 0
        if size < offset:           # game relaunched -> log restarted
            offset = 0
            state = {"mode": "unknown"}
            pending.append("new match started")
        if size > offset:
            try:
                with open(log_path, encoding="utf-8",
                          errors="replace") as f:
                    f.seek(offset)
                    chunk = f.read()
                offset += len(chunk.encode("utf-8", errors="replace"))
            except OSError as e:
                log(f"[coh2_bridge] log unreadable: {e}")
                chunk = ""
            for line in chunk.splitlines():
                obj = parse_line(line)
                if obj is None:
                    continue
                ev = obj.get("ev")
                if ev == "state":
                    state = obj
                    continue
                msg = str(obj.get("msg") or ev or "event")
                if ev == "hello":
                    msg = ("AI Commander online, mode=%s, humans=%s, "
                           "allied AI=%s" % (obj.get("mode"),
                                            obj.get("humans"),
                                            obj.get("allies")))
                elif ev == "match_end":
                    msg = "match ended"
                pending.append(msg)
                recent.append(msg)
                del recent[:-MAX_RECENT_EVENTS]

        now = time.monotonic()
        if now - last_post >= post_every and (pending or state != {"mode": "unknown"}):
            payload = {
                "you": {"role": "observer", "controls_units": False},
                "ped": {"role": "ai_commander", "controlling": "our army"},
                "context": {
                    "source": "coh2",
                    "mode": state.get("mode"),
                    "strike": state.get("strike"),
                    "auto": state.get("auto"),
                    "builders": state.get("builders"),
                    "us_pts": state.get("us_pts"),
                    "them_pts": state.get("them_pts"),
                    "last_events": list(recent),
                },
                "events": [{"type": "game_event", "text": m}
                           for m in pending],
            }
            pending.clear()
            last_post = now
            try:
                reply = post_state(port, payload)
            except Exception as e:
                log(f"[coh2_bridge] brain unavailable: {e}")
            else:
                done += 1
                if cycles and done >= cycles:
                    return reply
        time.sleep(poll)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--log", default=DEFAULT_LOG)
    ap.add_argument("--port", type=int, default=8809)
    ap.add_argument("--poll", type=float, default=1.0)
    ap.add_argument("--post-every", type=float, default=3.0)
    ap.add_argument("--cycles", type=int, default=0,
                    help="stop after N posts (testing)")
    args = ap.parse_args()
    run(args.log, args.port, args.poll, args.post_every, args.cycles)


if __name__ == "__main__":
    main()
