"""Build native-policy tests with a fake native dispatcher, then test real WinHTTP."""
import json
from pathlib import Path
import subprocess
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

root = Path(__file__).resolve().parents[1]
sdk = root / "vendor/scripthookv/inc"
fake = root / "build/test-sdk"
fake.mkdir(parents=True, exist_ok=True)
for name in ("main.h", "nativeCaller.h", "natives.h", "types.h"):
    text = (sdk / name).read_text()
    if name == "main.h":
        text = text.replace("#define IMPORT __declspec(dllimport)", "#define IMPORT")
    (fake / name).write_text(text)
envbat = r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
command = f'call "{envbat}" >nul && cl /nologo /std:c++17 /EHsc /MD /Od /utf-8 /Ibuild\\test-sdk /Ivendor\\json tests\\native_tests.cpp /Fobuild\\native_tests.obj /Febuild\\native_tests.exe /link winhttp.lib user32.lib'
(root / "build/test-build.cmd").write_text("@echo off\n" + command + "\n")
subprocess.run(["cmd", "/c", "build\\test-build.cmd"], cwd=root, check=True)
seen = []

class Handler(BaseHTTPRequestHandler):
    def do_POST(self):
        assert self.path == "/aiped/state"
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        seen.append(data)
        reply = json.dumps({"say": "收到", "commands": [{"action": "enter_vehicle"}]}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)

    def log_message(self, *_):
        pass

server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    subprocess.run([str(root / "build/native_tests.exe"), str(server.server_port)], cwd=root / "build", check=True)
    assert seen[0]["context"]["source"] == "gta5-story"
    assert seen[0]["context"]["waypoint"]["pos"] == {"x": 300, "y": 400, "z": 0}
    assert seen[0]["context"]["waypoint"]["distance_2d"] == 500
    assert seen[0]["events"][0]["amount"] == 5
finally:
    server.shutdown()
    server.server_close()
