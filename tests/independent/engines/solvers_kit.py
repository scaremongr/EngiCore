"""Calls run_engineering_calc of AiCoreCheck --mcp, many cases per process."""
import json
import os
import subprocess


class Core:
    def __init__(self, build, workspace=None):
        env = dict(os.environ, QT_QPA_PLATFORM="offscreen", LD_LIBRARY_PATH=os.path.join(build, "lib"))
        self.p = subprocess.Popen([os.path.join(build, "bin", "AiCoreCheck"), "--mcp"] + (["--workspace", workspace, "--mode", "autonomous"] if workspace else []), stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env, text=True, encoding="utf-8")
        self.i = 0
        self.request("initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "audit", "version": "1"}})

    def request(self, method, params):
        self.i += 1
        self.p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.i, "method": method, "params": params}) + "\n")
        self.p.stdin.flush()
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise RuntimeError("AiCoreCheck stopped, code %s" % self.p.wait())
            try:
                o = json.loads(line)
            except ValueError:
                continue
            if o.get("id") == self.i:
                return o

    def tool(self, name, arguments):
        o = self.request("tools/call", {"name": name, "arguments": arguments})
        text = o.get("result", {}).get("content", [{}])[0].get("text", "")
        try:
            return json.loads(text)
        except ValueError:
            return {"ok": False, "raw": text, "rpc": o}

    def calc(self, procedure, inputs, profile=""):
        r = self.tool("run_engineering_calc", {"procedure": procedure, "inputs": inputs, "calc_profile": profile})
        return r.get("result", r) if isinstance(r, dict) else r
