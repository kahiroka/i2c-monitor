#!/usr/bin/env python3
"""Host tool for the RP2350 / RP2040 I2C monitor / target emulator.

Live transaction display, filtering, capture export (CSV / JSON / binary),
register map and target emulator configuration.  Requires `pyserial`.

Examples
  i2cmon.py ports
  i2cmon.py capture --addr 0x50 --csv out.csv
  i2cmon.py mode monitor+target
  i2cmon.py address 0x50
  i2cmon.py reg set 0x10 0x1234 --size 2 --access ro
  i2cmon.py reg load sensor.json
  i2cmon.py decode capture.bin --json capture.json
"""
import argparse
import csv
import json
import struct
import sys
import time
from dataclasses import dataclass, field

# ------------------------------------------------------------- protocol ----

EVENT_SIZE = 12
EVENT_STRUCT = struct.Struct("<IHBBBBH")
FRAME_SYNC = b"\xa5\x5a"
FRAME_EVENTS = 0x01
FILE_MAGIC = b"I2CMCAP1"

EV_NAMES = {1: "START", 2: "RESTART", 3: "STOP", 4: "ADDR", 5: "DATA", 6: "ERROR", 7: "OVERFLOW", 8: "TRIGGER"}
FLAG_NAMES = ["nack", "read", "emu", "target", "gcall", "stretch", "10bit"]
ERR_NAMES = ["bus_start_stop", "unexpected", "addr_nack", "data_nack", "buf_overflow", "pio_overflow",
             "pio_underflow", "stretch_timeout", "usb", "target_timeout", "scl_stuck_low", "sda_stuck_low"]
EVF_NACK, EVF_READ, EVF_EMU, EVF_TARGET, EVF_GCALL, EVF_STRETCH = 1, 2, 4, 8, 16, 32
ADDR_NONE = 0xFF


@dataclass
class Event:
    ts: int
    type: int
    flags: int
    addr: int
    data: int
    err: int

    @classmethod
    def unpack(cls, buf, off=0):
        lo, hi, typ, flags, addr, data, err = EVENT_STRUCT.unpack_from(buf, off)
        return cls((hi << 32) | lo, typ, flags, addr, data, err)

    def pack(self):
        return EVENT_STRUCT.pack(self.ts & 0xFFFFFFFF, self.ts >> 32, self.type, self.flags, self.addr,
                                 self.data, self.err)

    @property
    def name(self):
        return EV_NAMES.get(self.type, f"T{self.type}")

    @property
    def ack(self):
        return not self.flags & EVF_NACK

    @property
    def read(self):
        return bool(self.flags & EVF_READ)

    @property
    def lost(self):
        return (self.addr << 8) | self.data

    def flag_list(self):
        return [n for i, n in enumerate(FLAG_NAMES) if self.flags >> i & 1]

    def err_list(self):
        return [n for i, n in enumerate(ERR_NAMES) if self.err >> i & 1]

    def as_dict(self, ts_hz):
        d = {"t": self.ts, "time_s": self.ts / ts_hz, "type": self.name}
        if self.type == 7:
            d["lost"] = self.lost
        elif self.addr != ADDR_NONE:
            d["addr"] = self.addr
        if self.type in (4, 5):
            d.update(data=self.data, rw="R" if self.read else "W", ack=self.ack)
        if self.flags:
            d["flags"] = self.flag_list()
        if self.err:
            d["errors"] = self.err_list()
        return d


def parse_events(payload):
    return [Event.unpack(payload, i) for i in range(0, len(payload) - EVENT_SIZE + 1, EVENT_SIZE)]


class Device:
    """Serial connection: JSON-lines commands, binary event frames."""

    def __init__(self, port, timeout=2.0):
        import serial  # pyserial
        self.ser = serial.Serial(port, 115200, timeout=0.05)
        self.ser.dtr = True
        self.timeout = timeout
        self.buf = bytearray()
        self.events = []
        self.frame_errors = 0
        self._id = 0
        time.sleep(0.05)
        self.ser.reset_input_buffer()

    def close(self):
        self.ser.close()

    def _pump(self):
        data = self.ser.read(self.ser.in_waiting or 1)
        if data:
            self.buf += data

    def _next_item(self):
        """Return ('line', dict) / ('frame', events) / None (need more data)."""
        while self.buf:
            if self.buf[0] == FRAME_SYNC[0]:
                if len(self.buf) < 5:
                    return None
                if self.buf[1] != FRAME_SYNC[1] or self.buf[2] != FRAME_EVENTS:
                    del self.buf[0]
                    self.frame_errors += 1
                    continue
                n = self.buf[3] | (self.buf[4] << 8)
                if len(self.buf) < 5 + n + 1:
                    return None
                payload = bytes(self.buf[5:5 + n])
                chk = 0
                for b in payload:
                    chk ^= b
                if chk != self.buf[5 + n] or n % EVENT_SIZE:
                    del self.buf[0]
                    self.frame_errors += 1
                    continue
                del self.buf[:6 + n]
                return ("frame", parse_events(payload))
            nl = self.buf.find(b"\n")
            sync = self.buf.find(FRAME_SYNC[:1])
            if nl < 0 or (0 <= sync < nl):
                if sync > 0:  # garbage before a frame
                    del self.buf[:sync]
                    continue
                return None
            line = bytes(self.buf[:nl]).strip()
            del self.buf[:nl + 1]
            if not line:
                continue
            try:
                obj = json.loads(line)
            except ValueError:
                continue
            if "event" in obj:  # JSON streaming mode
                continue
            return ("line", obj)
        return None

    def command(self, cmd, timeout=None, **params):
        self._id += 1
        msg = {"cmd": cmd, "id": self._id, **params}
        self.ser.write((json.dumps(msg) + "\n").encode())
        end = time.time() + (timeout or self.timeout)
        while time.time() < end:
            item = self._next_item()
            if item is None:
                self._pump()
                continue
            kind, val = item
            if kind == "frame":
                self.events.extend(val)
            elif val.get("id") == self._id:
                if not val.get("ok"):
                    raise RuntimeError(f"{cmd}: {val.get('error')}")
                return val
        raise TimeoutError(f"no reply to {cmd}")

    def poll_events(self, timeout=0.1):
        end = time.time() + timeout
        while time.time() < end:
            item = self._next_item()
            if item is None:
                self._pump()
                continue
            if item[0] == "frame":
                self.events.extend(item[1])
        out, self.events = self.events, []
        return out

    def get_capture(self, max_events=4096):
        r = self.command("GET_CAPTURE", max=max_events, format="bin")
        out, self.events = self.events, []
        return out, r


# ---------------------------------------------------------- transactions ----

@dataclass
class Segment:
    addr: int
    read: bool
    addr_ack: bool
    data: list = field(default_factory=list)  # (byte, ack)


@dataclass
class Transaction:
    ts: int
    segments: list = field(default_factory=list)
    stop: bool = False
    errors: int = 0
    flags: int = 0
    notes: list = field(default_factory=list)

    def addresses(self):
        return {s.addr for s in self.segments}

    def all_data(self):
        return [b for s in self.segments for b, _ in s.data]


class Assembler:
    """Groups the event stream into transactions (START ... STOP)."""

    def __init__(self):
        self.cur = None
        self.out = []

    def _close(self, stop):
        if self.cur is not None:
            self.cur.stop = stop
            self.out.append(self.cur)
        self.cur = None

    def feed(self, ev):
        if ev.type in (1, 2):
            if ev.type == 1 or self.cur is None:
                self._close(False)
                self.cur = Transaction(ev.ts)
            self.cur.errors |= ev.err
        elif ev.type == 3:
            if self.cur is None:
                self.cur = Transaction(ev.ts)
            self.cur.errors |= ev.err
            self._close(True)
        elif ev.type == 4:
            if self.cur is None:
                self.cur = Transaction(ev.ts)
            self.cur.segments.append(Segment(ev.addr, ev.read, ev.ack))
            self.cur.errors |= ev.err
            self.cur.flags |= ev.flags
        elif ev.type == 5:
            if self.cur is None:
                self.cur = Transaction(ev.ts)
            if not self.cur.segments:
                self.cur.segments.append(Segment(ev.addr, ev.read, True))
            self.cur.segments[-1].data.append((ev.data, ev.ack))
            self.cur.errors |= ev.err
            self.cur.flags |= ev.flags
        elif ev.type == 7:
            self._close(False)
            self.out.append(Transaction(ev.ts, notes=[f"*** {ev.lost} events lost (buffer overflow) ***"]))
        elif ev.type == 8:
            self._close(False)
            self.out.append(Transaction(ev.ts, notes=["*** trigger ***"]))
        elif ev.type == 6:
            target = self.cur if self.cur is not None else Transaction(ev.ts)
            target.errors |= ev.err
            if self.cur is None:
                target.notes.append("error: " + ",".join(Event(0, 6, 0, 0, 0, ev.err).err_list()))
                self.out.append(target)
        done, self.out = self.out, []
        return done

    def flush(self):
        self._close(False)
        done, self.out = self.out, []
        return done


def format_transaction(t, ts_hz, color=False):
    def c(code, s):
        return f"\x1b[{code}m{s}\x1b[0m" if color else s
    ts = f"{t.ts / ts_hz:12.6f}"
    if t.notes and not t.segments:
        return f"{ts}  " + c("33", " ".join(t.notes))
    parts = []
    for i, s in enumerate(t.segments):
        parts.append("S" if i == 0 else "Sr")
        a = f"{s.addr:#04x} {'R' if s.read else 'W'}"
        parts.append(c("36", a) + ("" if s.addr_ack else c("31", " NACK")))
        if s.data:
            parts.append("[" + " ".join(f"{b:02x}{'' if ack else '-'}" for b, ack in s.data) + "]")
    parts.append("P" if t.stop else "...")
    line = f"{ts}  " + " ".join(parts)
    tags = []
    if t.flags & EVF_TARGET:
        tags.append("emu")
    if t.flags & EVF_STRETCH:
        tags.append("stretch")
    errs = Event(0, 6, 0, 0, 0, t.errors & ~(4 | 8)).err_list()
    if errs:
        tags.append(c("31", "ERR:" + ",".join(errs)))
    if tags:
        line += "  <" + " ".join(tags) + ">"
    return line


def make_filter(args):
    addrs = {int(a, 0) for a in args.addr.split(",")} if getattr(args, "addr", None) else None
    datas = {int(d, 0) for d in args.data.split(",")} if getattr(args, "data", None) else None
    errors_only = getattr(args, "errors_only", False)

    def keep(t):
        if not t.segments:
            return addrs is None and datas is None
        if addrs is not None and not (t.addresses() & addrs):
            return False
        if datas is not None and not (set(t.all_data()) & datas):
            return False
        if errors_only and not (t.errors & ~(4 | 8)):
            return False
        return True
    return keep


# ---------------------------------------------------------------- export ----

def write_csv(path, events, ts_hz):
    with open(path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["time_s", "ticks", "type", "addr", "rw", "data", "ack", "flags", "errors"])
        for e in events:
            is_byte = e.type in (4, 5)
            w.writerow([f"{e.ts / ts_hz:.9f}", e.ts, e.name,
                        f"0x{e.addr:02x}" if e.addr != ADDR_NONE and e.type != 7 else "",
                        ("R" if e.read else "W") if is_byte else "",
                        f"0x{e.data:02x}" if is_byte else (e.lost if e.type == 7 else ""),
                        ("ACK" if e.ack else "NACK") if is_byte else "",
                        "|".join(e.flag_list()), "|".join(e.err_list())])


def write_json(path, events, ts_hz):
    asm = Assembler()
    txns = []
    for e in events:
        txns += asm.feed(e)
    txns += asm.flush()
    doc = {
        "ts_hz": ts_hz,
        "events": [e.as_dict(ts_hz) for e in events],
        "transactions": [{
            "time_s": t.ts / ts_hz,
            "segments": [{"addr": s.addr, "rw": "R" if s.read else "W", "addr_ack": s.addr_ack,
                          "data": [b for b, _ in s.data], "ack": [a for _, a in s.data]} for s in t.segments],
            "stop": t.stop,
            "errors": Event(0, 6, 0, 0, 0, t.errors).err_list(),
            "notes": t.notes,
        } for t in txns],
    }
    with open(path, "w") as f:
        json.dump(doc, f, indent=1)


def write_bin(path, events, ts_hz):
    with open(path, "wb") as f:
        f.write(FILE_MAGIC + struct.pack("<II", ts_hz, len(events)))
        for e in events:
            f.write(e.pack())


def read_bin(path):
    with open(path, "rb") as f:
        hdr = f.read(16)
        if hdr[:8] != FILE_MAGIC:
            raise SystemExit(f"{path}: not an i2cmon capture file")
        ts_hz, _ = struct.unpack("<II", hdr[8:16])
        return parse_events(f.read()), ts_hz


# -------------------------------------------------------------- commands ----

def find_port():
    from serial.tools import list_ports
    for p in list_ports.comports():
        if (p.product and "I2C Monitor" in p.product) or (p.vid == 0x2E8A and p.pid == 0x000A):
            return p.device
    raise SystemExit("device not found; use --port")


def open_dev(args):
    return Device(args.port or find_port())


def print_json(obj):
    obj = {k: v for k, v in obj.items() if k not in ("id", "ok", "cmd")}
    print(json.dumps(obj, indent=2))


def cmd_ports(args):
    from serial.tools import list_ports
    for p in list_ports.comports():
        mark = " <- i2c monitor" if (p.product and "I2C Monitor" in p.product) else ""
        print(f"{p.device:20s} {p.vid or 0:04x}:{p.pid or 0:04x} {p.product or ''}{mark}")


def parse_kv(items):
    out = {}
    for it in items:
        k, _, v = it.partition("=")
        if v.lower() in ("true", "false"):
            out[k] = v.lower() == "true"
        else:
            try:
                out[k] = int(v, 0)
            except ValueError:
                out[k] = v
    return out


def cmd_simple(name):
    def run(args):
        d = open_dev(args)
        print_json(d.command(name))
    return run


def cmd_config(args):
    d = open_dev(args)
    r = d.command("SET_CONFIG", **parse_kv(args.items)) if args.items else d.command("GET_CONFIG")
    print_json(r["config"])


def cmd_mode(args):
    print_json(open_dev(args).command("SET_MODE", mode=args.mode)["config"])


def cmd_address(args):
    p = {"address": int(args.address, 0)}
    if args.gc is not None:
        p["general_call"] = args.gc
    if args.disable:
        p["enabled"] = False
    elif args.enable:
        p["enabled"] = True
    print_json(open_dev(args).command("SET_ADDRESS", **p)["config"])


def reg_params(args):
    p = {"reg": int(args.reg, 0)}
    if args.value is not None:
        p["value"] = int(args.value, 0)
    if args.size:
        p["size"] = args.size
    if args.access:
        p["access"] = args.access
    if args.flags is not None:
        p["flags"] = [f for f in args.flags.split(",") if f]
    if args.seq is not None:
        p["seq"] = [int(v, 0) for v in args.seq.split(",") if v]
    if args.reset is not None:
        p["reset"] = int(args.reset, 0)
    return p


def cmd_reg(args):
    d = open_dev(args)
    if args.action == "set":
        print_json(d.command("SET_REGISTER", **reg_params(args))["register"])
    elif args.action == "get":
        if args.reg is not None:
            r = d.command("GET_REGISTER", reg=int(args.reg, 0))
            print_json(r["register"] if r["defined"] else {"defined": False})
        else:
            regs = d.command("GET_REGISTER", timeout=10)["registers"]
            for r in regs:
                seq = f" seq={r['seq']}" if r.get("seq") else ""
                fl = f" flags={','.join(r['flags'])}" if r["flags"] else ""
                width = 2 * r["size"]
                print(f"0x{r['reg']:02x}  {r['access']}  {r['size']}B  0x{r['value']:0{width}x}{fl}{seq}")
    elif args.action == "del":
        d.command("DELETE_REGISTER", reg=int(args.reg, 0))
    elif args.action == "clear":
        d.command("CLEAR_REGISTERS")
    elif args.action == "reset":
        d.command("RESET_REGISTERS")
    elif args.action == "load":
        load_profile(d, args.reg)
    elif args.action == "dump":
        doc = {"config": d.command("GET_CONFIG")["config"],
               "registers": d.command("GET_REGISTER", timeout=10)["registers"],
               "commands": d.command("GET_COMMANDS")["commands"]}
        for r in doc["registers"]:
            r.pop("seq_pos", None)
        for k in ("ts_hz",):
            doc["config"].pop(k, None)
        text = json.dumps(doc, indent=1)
        if args.reg:
            with open(args.reg, "w") as f:
                f.write(text)
        else:
            print(text)


def load_profile(d, path):
    """Load a device profile: {"config": {...}, "registers": [...], "commands": [...]}."""
    with open(path) as f:
        doc = json.load(f)
    if "config" in doc:
        d.command("SET_CONFIG", **doc["config"])
    if doc.get("clear", True):
        d.command("CLEAR_REGISTERS")
        d.command("CLEAR_COMMANDS")
    regs = [{k: v for k, v in r.items() if k != "seq_pos"} for r in doc.get("registers", [])]
    chunk = []
    for r in regs:  # bulk-define, keeping each command line well under the 4 KiB limit
        if chunk and len(json.dumps(chunk + [r])) > 3000:
            d.command("SET_REGISTER", regs=chunk, timeout=5)
            chunk = []
        chunk.append(r)
    if chunk:
        d.command("SET_REGISTER", regs=chunk, timeout=5)
    for c in doc.get("commands", []):
        d.command("SET_COMMAND", code=c["code"], response=c["response"])
    print(f"loaded {len(regs)} registers, {len(doc.get('commands', []))} commands")


def cmd_cmd(args):
    d = open_dev(args)
    if args.action == "set":
        d.command("SET_COMMAND", code=int(args.code, 0), response=[int(b, 0) for b in args.bytes])
    elif args.action == "del":
        d.command("DELETE_COMMAND", code=int(args.code, 0))
    elif args.action == "clear":
        d.command("CLEAR_COMMANDS")
    else:
        for c in d.command("GET_COMMANDS")["commands"]:
            print(f"0x{c['code']:02x}: " + " ".join(f"{b:02x}" for b in c["response"]))


def cmd_trigger(args):
    d = open_dev(args)
    if args.off:
        print_json(d.command("SET_TRIGGER", enabled=False)["trigger"])
        return
    p = {}
    if args.event:
        p["event"] = args.event.split(",")
    if args.addr is not None:
        p["addr"] = int(args.addr, 0)
    if args.rw:
        p["rw"] = args.rw
    if args.data is not None:
        p["data"] = int(args.data, 0)
    if args.mask is not None:
        p["data_mask"] = int(args.mask, 0)
    print_json(d.command("SET_TRIGGER", **p)["trigger"] if p else d.command("GET_TRIGGER")["trigger"])


def export_all(args, events, ts_hz):
    if args.csv:
        write_csv(args.csv, events, ts_hz)
    if args.json:
        write_json(args.json, events, ts_hz)
    if args.bin:
        write_bin(args.bin, events, ts_hz)


def show(events, ts_hz, keep, raw, color, asm):
    for e in events:
        if raw:
            print(json.dumps(e.as_dict(ts_hz)))
            continue
        for t in asm.feed(e):
            if keep(t):
                print(format_transaction(t, ts_hz, color))


def cmd_capture(args):
    d = open_dev(args)
    info = d.command("GET_INFO")
    ts_hz = d.command("GET_CONFIG")["config"]["ts_hz"]
    keep = make_filter(args)
    color = sys.stdout.isatty() and not args.no_color
    asm = Assembler()
    events = []
    d.command("START_CAPTURE", clear=not args.no_clear, stream=True, format="bin")
    print(f"capturing on {info['name']} {info['version']} (Ctrl-C to stop)", file=sys.stderr)
    end = time.time() + args.duration if args.duration else None
    try:
        while (end is None or time.time() < end) and (not args.count or len(events) < args.count):
            new = d.poll_events(0.05)
            events += new
            show(new, ts_hz, keep, args.raw, color, asm)
    except KeyboardInterrupt:
        pass
    d.command("SET_STREAM", enabled=False)
    d.command("STOP_CAPTURE")
    rest, _ = d.get_capture(1_000_000)
    events += rest
    show(rest, ts_hz, keep, args.raw, color, asm)
    for t in asm.flush():
        if keep(t) and not args.raw:
            print(format_transaction(t, ts_hz, color))
    st = d.command("GET_STATUS")
    print(f"{len(events)} events, {st['dropped']} dropped, frame errors {d.frame_errors}", file=sys.stderr)
    export_all(args, events, ts_hz)


def cmd_decode(args):
    events, ts_hz = read_bin(args.file)
    show(events, ts_hz, make_filter(args), args.raw, sys.stdout.isatty() and not args.no_color, asm := Assembler())
    for t in asm.flush():
        if make_filter(args)(t) and not args.raw:
            print(format_transaction(t, ts_hz))
    export_all(args, events, ts_hz)


def cmd_raw(args):
    d = open_dev(args)
    line = " ".join(args.line)
    d.ser.write((line + "\n").encode())
    end = time.time() + 2
    while time.time() < end:
        item = d._next_item()
        if item is None:
            d._pump()
            continue
        if item[0] == "line":
            print(json.dumps(item[1], indent=2))
            return
        print(f"[{len(item[1])} events]")


def cmd_reset(args):
    d = open_dev(args)
    kind = "soft" if args.soft else "bootloader" if args.bootloader else "reboot"
    print_json(d.command("RESET", type=kind))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", help="serial port (auto-detected by default)")
    sub = ap.add_subparsers(dest="command", required=True)

    sub.add_parser("ports", help="list serial ports").set_defaults(fn=cmd_ports)
    for name, cmd in (("info", "GET_INFO"), ("status", "GET_STATUS"), ("ping", "PING"),
                      ("clear-errors", "CLEAR_ERRORS")):
        sub.add_parser(name, help=cmd).set_defaults(fn=cmd_simple(cmd))

    p = sub.add_parser("config", help="show or set configuration (key=value ...)")
    p.add_argument("items", nargs="*")
    p.set_defaults(fn=cmd_config)

    p = sub.add_parser("mode", help="set operating mode")
    p.add_argument("mode", choices=["disabled", "monitor", "target", "monitor+target"])
    p.set_defaults(fn=cmd_mode)

    p = sub.add_parser("address", help="set emulated target address")
    p.add_argument("address")
    p.add_argument("--gc", action=argparse.BooleanOptionalAction, default=None, help="general call")
    p.add_argument("--disable", action="store_true")
    p.add_argument("--enable", action="store_true")
    p.set_defaults(fn=cmd_address)

    p = sub.add_parser("reg", help="register map: set/get/del/clear/reset/load FILE/dump [FILE]")
    p.add_argument("action", choices=["set", "get", "del", "clear", "reset", "load", "dump"])
    p.add_argument("reg", nargs="?", help="register (or file for load/dump)")
    p.add_argument("value", nargs="?")
    p.add_argument("--size", type=int, choices=[1, 2, 3, 4, 5, 6])
    p.add_argument("--access", choices=["ro", "rw", "wo"])
    p.add_argument("--flags", help="counter,clear_on_read,w1c,seq_hold")
    p.add_argument("--seq", help="read sequence, e.g. 1,2,3")
    p.add_argument("--reset", help="reset value")
    p.set_defaults(fn=cmd_reg)

    p = sub.add_parser("cmd", help="command responses: set CODE BYTES.../del CODE/clear/list")
    p.add_argument("action", choices=["set", "del", "clear", "list"])
    p.add_argument("code", nargs="?")
    p.add_argument("bytes", nargs="*")
    p.set_defaults(fn=cmd_cmd)

    p = sub.add_parser("trigger", help="configure the capture trigger")
    p.add_argument("--event", help="start,stop,addr,data,nack,error (comma separated)")
    p.add_argument("--addr")
    p.add_argument("--rw", choices=["r", "w"])
    p.add_argument("--data")
    p.add_argument("--mask")
    p.add_argument("--off", action="store_true")
    p.set_defaults(fn=cmd_trigger)

    for name, fn, hlp in (("capture", cmd_capture, "live capture"), ("decode", cmd_decode, "decode a .bin file")):
        p = sub.add_parser(name, help=hlp)
        if name == "decode":
            p.add_argument("file")
        else:
            p.add_argument("--duration", type=float, help="seconds")
            p.add_argument("--count", type=int, help="stop after N events")
            p.add_argument("--no-clear", action="store_true", help="keep events already buffered")
        p.add_argument("--addr", help="show only these addresses, e.g. 0x50,0x51")
        p.add_argument("--data", help="show only transactions containing these bytes")
        p.add_argument("--errors-only", action="store_true")
        p.add_argument("--raw", action="store_true", help="print raw events as JSON lines")
        p.add_argument("--no-color", action="store_true")
        p.add_argument("--csv", help="export events to CSV")
        p.add_argument("--json", help="export events + transactions to JSON")
        p.add_argument("--bin", help="export binary capture file")
        p.set_defaults(fn=fn)

    p = sub.add_parser("raw", help="send a raw command line (JSON or text form)")
    p.add_argument("line", nargs="+")
    p.set_defaults(fn=cmd_raw)

    p = sub.add_parser("reset", help="reboot (default), --soft or --bootloader")
    p.add_argument("--soft", action="store_true")
    p.add_argument("--bootloader", action="store_true")
    p.set_defaults(fn=cmd_reset)

    args = ap.parse_args(argv)
    try:
        args.fn(args)
    except (RuntimeError, TimeoutError) as e:
        raise SystemExit(f"error: {e}")


if __name__ == "__main__":
    main()
