"""GameBuddy Sifu file<->HTTP bridge.

UE4SS Lua has no sockets, so the in-game mod talks over files in RUNTIME_DIR
(default %TEMP%\\GameBuddySifu, created by the mod):

    state.json   mod -> bridge -> POST http://127.0.0.1:<port>/aiped/state
    commands.lua bridge <- brain response {"commands":[...]} -> mod (Lua table)

Commands are written as `return {...}` Lua syntax so main.lua can load() them;
state stays plain JSON. Stdlib only.

    python sifu_bridge.py [--runtime-dir DIR] [--port 8809] [--cycles N]
"""
import argparse
import json
import os
import tempfile
import time
import urllib.request

DEFAULT_DIR = os.path.join(tempfile.gettempdir(), "GameBuddySifu")


def lua_literal(value):
    """Serialize a JSON-compatible value as a Lua table/string literal."""
    if value is None:
        return "nil"
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (int, float)):
        return repr(value)
    if isinstance(value, str):
        return json.dumps(value, ensure_ascii=False)
    if isinstance(value, list):
        return "{" + ",".join(lua_literal(v) for v in value) + "}"
    if isinstance(value, dict):
        parts = []
        for k, v in value.items():
            key = k if str(k).isidentifier() else "[" + json.dumps(str(k)) + "]"
            parts.append(f"{key}={lua_literal(v)}")
        return "{" + ",".join(parts) + "}"
    raise TypeError(f"cannot serialize {type(value)}")


def write_commands(runtime_dir, commands):
    path = os.path.join(runtime_dir, "commands.lua")
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write("return " + lua_literal(list(commands)) + "\n")
    os.replace(tmp, path)
    # Native (dsound.dll) companion reads plain JSON instead of Lua syntax.
    jpath = os.path.join(runtime_dir, "commands.json")
    jtmp = jpath + ".tmp"
    with open(jtmp, "w", encoding="utf-8") as f:
        json.dump(list(commands), f, ensure_ascii=False)
    os.replace(jtmp, jpath)


def post_state(port, payload, timeout=125.0):
    body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}/aiped/state", data=body,
        headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def run(runtime_dir=DEFAULT_DIR, port=8809, interval=1.0, cycles=0, log=print):
    os.makedirs(runtime_dir, exist_ok=True)
    state_path = os.path.join(runtime_dir, "state.json")
    last_mtime = 0.0
    done = 0
    log(f"[sifu_bridge] watching {state_path}, brain on :{port}")
    while True:
        try:
            mtime = os.path.getmtime(state_path)
        except OSError:
            mtime = 0.0
        if mtime > last_mtime:
            try:
                with open(state_path, encoding="utf-8") as f:
                    payload = json.load(f)
            except (OSError, json.JSONDecodeError) as e:
                log(f"[sifu_bridge] state unreadable: {e}")
                payload = None
            if payload is not None:
                last_mtime = mtime
                try:
                    reply = post_state(port, payload)
                except Exception as e:
                    log(f"[sifu_bridge] brain unavailable: {e}")
                else:
                    commands = reply.get("commands") or []
                    if commands:
                        write_commands(runtime_dir, commands)
                    done += 1
                    if cycles and done >= cycles:
                        return reply
        time.sleep(interval)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime-dir", default=DEFAULT_DIR)
    ap.add_argument("--port", type=int, default=8809)
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--cycles", type=int, default=0, help="stop after N posts (testing)")
    args = ap.parse_args()
    run(args.runtime_dir, args.port, args.interval, args.cycles)


if __name__ == "__main__":
    main()
