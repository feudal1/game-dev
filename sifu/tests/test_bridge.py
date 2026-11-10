"""End-to-end bridge test: stub 8809 brain + temp runtime dir, no game needed."""
import json
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bridge"))
import sifu_bridge

seen = []


class Handler(BaseHTTPRequestHandler):
    def do_POST(self):
        assert self.path == "/aiped/state"
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        seen.append(data)
        reply = json.dumps({"say": "收到", "commands": [
            {"action": "goto", "x": 300, "y": 400, "z": 0},
            {"action": "follow"},
        ]}, ensure_ascii=False).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)

    def log_message(self, *_):
        pass


class BridgeTest(unittest.TestCase):
    def test_state_to_commands_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            state = {
                "you": {"health": 100, "pos": {"x": 1, "y": 2, "z": 3}},
                "ped": {"health": 80, "mode": "follow"},
                "context": {"source": "sifu", "sifu_help": "follow/goto/stop"},
                "events": [{"type": "damage", "who": "you", "amount": 5}],
            }
            Path(tmp, "state.json").write_text(json.dumps(state), encoding="utf-8")

            server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                reply = sifu_bridge.run(runtime_dir=tmp, port=server.server_port,
                                        interval=0.05, cycles=1, log=lambda *_: None)
            finally:
                server.shutdown()
                server.server_close()

            self.assertEqual(reply["say"], "收到")
            self.assertEqual(seen[0]["context"]["source"], "sifu")
            self.assertEqual(seen[0]["events"][0]["amount"], 5)

            cmd_file = Path(tmp, "commands.lua")
            self.assertTrue(cmd_file.exists())
            body = cmd_file.read_text(encoding="utf-8")
            self.assertTrue(body.startswith("return "))
            self.assertIn('action="goto"', body)
            self.assertIn("x=300", body)

    def test_lua_literal_shapes(self):
        self.assertEqual(sifu_bridge.lua_literal({"action": "anim", "name": "a b"}),
                         '{action="anim",name="a b"}')
        self.assertEqual(sifu_bridge.lua_literal([{"a": 1}, True, None]),
                         '{{a=1},true,nil}')
        self.assertEqual(sifu_bridge.lua_literal({"x-y": 2}), '{["x-y"]=2}')


if __name__ == "__main__":
    unittest.main(verbosity=2)
