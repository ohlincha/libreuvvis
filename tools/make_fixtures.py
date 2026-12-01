#!/usr/bin/env python3
"""Writes the synthetic test fixtures in tests/data (no real recordings or vendor files: those are private).

  tools/make_fixtures.py BUILD_DIR

- synthetic.SPC: a UV-2101PC .SPC laid out like the vendor's files (header fields as documented in
  protocols/shimadzu-uv-2101pc.md), 21 points 800.0 -> 790.0 nm, made-up values, comment "synthetic".
- sim-uv2101pc/, sim-lambda750/: LibreTap-format sessions recorded from LibreUVVis talking to its own simulators
  (connect, a short scan); sim-lambda750-tap/ is the same traffic written as a serial tap (dir a/b).
"""
import json, os, shutil, struct, subprocess, sys

build = sys.argv[1]
cli = os.path.join(build, "LibreUVVisCLI")
data = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "data")

# --- synthetic.SPC
n = 21
h = bytearray(0x78)
struct.pack_into("<4H", h, 0, 1, 2, 1, 5)
struct.pack_into("<4f", h, 0x0A, 800.0, 790.0, 2.5, 0.0)
struct.pack_into("<H", h, 0x1A, 2)
h[0x25] = 5
h[0x27:0x27 + 9] = b"synthetic"
h[0x64:0x76] = b"09:15\x0007\x0001/02/26\x00"
struct.pack_into("<H", h, 0x76, n)
vals = [0.1 + 0.01 * i for i in range(n)]
with open(os.path.join(data, "synthetic.SPC"), "wb") as f:
    f.write(bytes(h) + struct.pack("<%df" % n, *vals))

# --- recorded simulator sessions
def record(kind, cmds, folder):
    d = os.path.join(data, folder)
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    batch = [{"cmd": "log_file", "path": os.path.join(d, "events.jsonl")},
             {"cmd": "connect", "instrument": kind, "port": "sim", "time_scale": 0.01}] + cmds
    r = subprocess.run([cli, "batch", "-"], input=json.dumps(batch), capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    with open(os.path.join(d, "session.json"), "w") as f:
        json.dump({"format": "libretap-session", "version": 1, "recorder": "LibreUVVis (simulator)",
                   "sources": [{"id": "port", "kind": "api-serial", "label": "simulator " + kind}],
                   "note": "synthetic: LibreUVVis and its simulator"}, f, indent=1)
    return d

record("uv2101pc", [{"cmd": "scan", "start": 800, "end": 790, "step": 0.5}], "sim-uv2101pc")
lam = record("lambda750", [{"cmd": "scan", "start": 800, "end": 790, "step": 1}], "sim-lambda750")
tap = os.path.join(data, "sim-lambda750-tap")
shutil.rmtree(tap, ignore_errors=True)
os.makedirs(tap)
with open(os.path.join(lam, "events.jsonl")) as f, open(os.path.join(tap, "events.jsonl"), "w") as g:
    for line in f:
        e = json.loads(line)
        if e.get("kind") == "data":
            e = {"t": e["t"], "kind": "data", "src": "tap", "dir": "b" if e["dir"] == "out" else "a", "hex": e["hex"]}
            g.write(json.dumps(e) + "\n")
with open(os.path.join(tap, "session.json"), "w") as f:   # the PC on line b, as a swapped tap would have it
    json.dump({"format": "libretap-session", "version": 1, "recorder": "LibreUVVis (simulator, as a tap)",
               "sources": [{"id": "tap", "kind": "serial-tap", "names": {"a": "Instrument", "b": "PC"},
                            "baud": 9600, "format": "8N1"}]}, f, indent=1)
print("fixtures written to", os.path.normpath(data))
