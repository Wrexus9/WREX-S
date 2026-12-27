"""Synthetic process for the native pipe smoke test. No WREX-C credentials."""
import json
from pathlib import Path
import sys
import time

scenario = (Path(__file__).parent / "scenario.txt").read_text()
for line in sys.stdin:
    request = json.loads(line)
    rid, op = request["id"], request["op"]
    reply = {"version": 1, "id": rid, "ok": True, "result": {}}
    if scenario == "exit":
        break
    if scenario in ("timeout", "cancel"):
        time.sleep(30)
        break
    if scenario == "wrong_id":
        reply["id"] += 1
    if scenario == "duplicate_key":
        print('{"version":1,"id":1,"id":1,"ok":true,"result":{}}', flush=True)
        break
    if scenario == "malformed":
        print("bad json", flush=True)
        break
    if scenario == "oversized":
        print("x" * 70000, flush=True)
        break
    if op == "hello":
        reply["result"] = {"protocol": 1, "mode": "read_only",
            "providers": ["moonraker", "flashforge"],
            "operations": ["hello", "open", "poll", "close", "shutdown"],
            "requiresOperatorHandoff": True}
    if op == "shutdown":
        reply["result"] = {"stopped": True}
    print(json.dumps(reply), flush=True)
    if op == "shutdown":
        break
