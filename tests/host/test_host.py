#!/usr/bin/env python3
"""End-to-end test of host/i2cmon.py against the real firmware command layer.

The firmware core (device, command parser, capture buffer) is built natively
into libi2ccore; a fake serial port routes host commands into it and its
output (JSON lines and binary frames) back to the host code.
"""
import argparse
import contextlib
import ctypes as C
import io
import json
import os
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "host"))
import i2cmon  # noqa: E402

START, STOP = 0xFFFFFFEE, 0xFFFFFFEF  # monitor event words (clean)


def byte(b, nack=False):
    return (b << 1) | int(nack)


class FakeSerial:
    def __init__(self, lib):
        self.lib = lib
        self.rx = bytearray()
        self.out = C.create_string_buffer(1 << 20)
        self.dtr = True

    @property
    def in_waiting(self):
        return len(self.rx)

    def read(self, n):
        d = bytes(self.rx[:n])
        del self.rx[:n]
        return d

    def write(self, data):
        for line in data.split(b"\n"):
            if line:
                n = self.lib.sim_command(line, self.out, len(self.out))
                self.rx += self.out.raw[:n]

    def reset_input_buffer(self):
        self.rx.clear()

    def close(self):
        pass


RealDevice = i2cmon.Device


def make_device(lib):
    d = RealDevice.__new__(RealDevice)
    d.ser = FakeSerial(lib)
    d.timeout = 0.5
    d.buf = bytearray()
    d.events = []
    d.frame_errors = 0
    d._id = 0
    return d


def run_cli(lib, argv):
    i2cmon.Device = lambda port, timeout=2.0: make_device(lib)  # noqa: E731
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        i2cmon.main(["-p", "fake"] + argv)
    return out.getvalue()


def bus(lib, words):
    for w in words:
        lib.sim_mon_word(w)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lib", required=True)
    args = ap.parse_args()
    lib = C.CDLL(args.lib)
    lib.sim_command.argtypes = [C.c_char_p, C.c_char_p, C.c_size_t]
    lib.sim_command.restype = C.c_size_t
    lib.sim_mon_word.argtypes = [C.c_uint32]
    lib.sim_reg_value.argtypes = [C.c_uint8]
    lib.sim_reg_value.restype = C.c_uint64
    lib.sim_init()
    checks = 0

    def check(cond, msg):
        nonlocal checks
        checks += 1
        if not cond:
            raise SystemExit("FAIL: " + msg)

    # --- configuration commands through the CLI
    out = run_cli(lib, ["mode", "monitor+target"])
    check(json.loads(out)["mode"] == "monitor+target", out)
    out = run_cli(lib, ["address", "0x3c", "--gc"])
    cfg = json.loads(out)
    check(cfg["address"] == 0x3C and cfg["general_call"], out)
    run_cli(lib, ["reg", "set", "0x10", "0x1234", "--size", "2", "--access", "ro"])
    check(lib.sim_reg_value(0x10) == 0x1234, "reg value")
    run_cli(lib, ["reg", "set", "0x11", "0xA1B2C3D4E5F6", "--size", "6"])
    check(lib.sim_reg_value(0x11) == 0xA1B2C3D4E5F6, "6-byte reg value")
    check("0x11  rw  6B  0xa1b2c3d4e5f6" in run_cli(lib, ["reg", "get"]), "6-byte reg listing")
    out = run_cli(lib, ["reg", "get"])
    check("0x10  ro  2B  0x1234" in out, out)
    run_cli(lib, ["cmd", "set", "0xA5", "1", "2", "3"])
    check("0xa5: 01 02 03" in run_cli(lib, ["cmd", "list"]), "cmd list")
    out = json.loads(run_cli(lib, ["trigger", "--event", "addr", "--addr", "0x50", "--rw", "w"]))
    check(out["event"] == ["addr"] and out["addr"] == 0x50 and out["rw"] == "w", str(out))
    run_cli(lib, ["trigger", "--off"])

    # --- profile load / dump round trip
    with tempfile.TemporaryDirectory() as tmp:
        prof = os.path.join(tmp, "p.json")
        regs = [{"reg": i, "value": i * 3, "access": "rw"} for i in range(40)]
        with open(prof, "w") as f:
            json.dump({"config": {"address": 0x48}, "registers": regs,
                       "commands": [{"code": 1, "response": [9, 8]}]}, f)
        out = run_cli(lib, ["reg", "load", prof])
        check("loaded 40 registers, 1 commands" in out, out)
        check(lib.sim_reg_value(39) == 117, "profile register")
        dump = json.loads(run_cli(lib, ["reg", "dump"]))
        check(dump["config"]["address"] == 0x48 and len(dump["registers"]) == 40, "dump")
        check(dump["commands"] == [{"code": 1, "response": [9, 8]}], str(dump["commands"]))
        dumped = os.path.join(tmp, "dump.json")
        run_cli(lib, ["reg", "dump", dumped])
        run_cli(lib, ["reg", "clear"])
        check("loaded 40 registers" in run_cli(lib, ["reg", "load", dumped]), "reload dump")
        check(lib.sim_reg_value(39) == 117, "reloaded register")
        ex = os.path.join(ROOT, "host", "profiles", "example_sensor.json")
        check("loaded 7 registers, 1 commands" in run_cli(lib, ["reg", "load", ex]), "example profile")
        check(lib.sim_reg_value(16) == 0x12345678, "example profile value")

    # --- capture: buffered traffic, binary frames, assembly, filtering, export
    run_cli(lib, ["mode", "monitor"])
    d = make_device(lib)
    d.command("START_CAPTURE", clear=True)
    bus(lib, [STOP,  # sync
              START, byte(0xA0), byte(0x02), byte(0xDE), byte(0xAD), STOP,
              START, byte(0xA0), byte(0x02), START, byte(0xA1), byte(0x5A), byte(0x5B, True), STOP,
              START, byte(0x90, True), STOP])
    events, rep = d.get_capture(10000)
    check(rep["count"] == len(events) and rep["remaining"] == 0, str(rep))
    asm = i2cmon.Assembler()
    txns = [t for e in events for t in asm.feed(e)] + asm.flush()
    lines = [i2cmon.format_transaction(t, 1_000_000) for t in txns]
    body = [ln.split(None, 1)[1] for ln in lines]
    check(body[-3:] == ["S 0x50 W [02 de ad] P",
                        "S 0x50 W [02] Sr 0x50 R [5a 5b-] P",
                        "S 0x48 W NACK P"], "\n".join(lines))
    keep = i2cmon.make_filter(argparse.Namespace(addr="0x48", data=None, errors_only=False))
    check([t.segments[0].addr for t in txns if keep(t)] == [0x48], "filter")

    with tempfile.TemporaryDirectory() as tmp:
        b, c, j = (os.path.join(tmp, n) for n in ("c.bin", "c.csv", "c.json"))
        i2cmon.write_bin(b, events, 1_000_000)
        back, hz = i2cmon.read_bin(b)
        check(hz == 1_000_000 and [e.pack() for e in back] == [e.pack() for e in events], "bin round trip")
        i2cmon.write_csv(c, events, hz)
        rows = open(c).read().splitlines()
        check(rows[0].startswith("time_s,ticks,type") and len(rows) == len(events) + 1, "csv")
        check(any(",DATA,0x50,R,0x5b,NACK," in r for r in rows), "\n".join(rows))
        i2cmon.write_json(j, events, hz)
        doc = json.load(open(j))
        check(doc["transactions"][-2]["segments"][1]["data"] == [0x5A, 0x5B], "json transactions")
        out = run_cli(lib, ["decode", b, "--addr", "0x50", "--no-color"])
        check(out.count("\n") == 2 and "Sr 0x50 R [5a 5b-] P" in out, out)

    # --- binary frame parser: resync after garbage / a corrupted frame
    d = make_device(lib)
    good = i2cmon.FRAME_SYNC + bytes([1, 12, 0]) + events[1].pack()
    chk = 0
    for x in events[1].pack():
        chk ^= x
    good += bytes([chk])
    bad = bytearray(good)
    bad[-1] ^= 0xFF
    d.ser.rx += b"junk" + bytes(bad) + good + b'{"ok":true,"id":99}\n'
    got = []
    for _ in range(20):
        item = d._next_item()
        if item is None:
            d._pump()
            continue
        got.append(item)
        if item[0] == "line":
            break
    check([k for k, _ in got] == ["frame", "line"], str(got))
    check(got[0][1][0].pack() == events[1].pack(), "frame content")
    check(d.frame_errors >= 1, "frame error counted")

    i2cmon.Device = RealDevice
    print(f"host tests: {checks} checks passed")


if __name__ == "__main__":
    main()
