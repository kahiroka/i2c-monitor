#!/usr/bin/env python3
"""PIO co-simulation tests.

Runs the assembled i2c_monitor and i2c_target PIO programs on a cycle-level
PIO model, connected to a simulated open-drain I2C bus (pull-up rise time,
wired-AND) driven by a simulated I2C controller. The real firmware core
(device/monitor/target/register map/command processor, built as a shared
library) plays the role of core 0, with a configurable reaction latency.

Usage: test_cosim.py --lib path/to/libi2ccore.{so,dylib} [--pioasm path] [-k name]
"""
import argparse
import ctypes as C
import json
import os
import shutil
import sys
import time
from collections import deque

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pio import StateMachine, assemble, enc_jmp, enc_mov_isr_null, enc_set_pindirs  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SDA, SCL = 4, 5
TICK = 8  # ns, 125 MHz system clock

# event types / flags / errors (i2cmon_types.h)
EV_START, EV_RESTART, EV_STOP, EV_ADDR, EV_DATA, EV_ERROR = 1, 2, 3, 4, 5, 6
EVF_NACK, EVF_READ, EVF_EMU, EVF_TARGET = 0x01, 0x02, 0x04, 0x08
ERR_BUS_START_STOP, ERR_ADDR_NACK = 0x0001, 0x0004
ERR_PIO_UNDERFLOW, ERR_TARGET_TIMEOUT = 0x0040, 0x0200


class Event(C.Structure):
    _fields_ = [("ts_lo", C.c_uint32), ("ts_hi", C.c_uint16), ("type", C.c_uint8), ("flags", C.c_uint8),
                ("addr", C.c_uint8), ("data", C.c_uint8), ("err", C.c_uint16)]


# I2C timing (ns): tHIGH, tLOW, tHD;STA, tSU;STA, tSU;STO, tBUF, default data hold, rise time
TIMING = {
    100_000: dict(high=4000, low=6000, hd_sta=4000, su_sta=4700, su_sto=4000, buf=4700, hold=300, rise=300),
    400_000: dict(high=1000, low=1500, hd_sta=600, su_sta=600, su_sto=600, buf=1300, hold=150, rise=120),
    1_000_000: dict(high=400, low=600, hd_sta=260, su_sta=260, su_sto=260, buf=500, hold=60, rise=50),
}


class Bus:
    """Open-drain bus: low when anyone pulls low, rises `rise` ns after release."""

    def __init__(self, rise):
        self.rise = rise
        self.level = {SDA: 1, SCL: 1}
        self.released_at = {SDA: -10**9, SCL: -10**9}

    def update(self, now, low):
        for pin in (SDA, SCL):
            if low[pin]:
                self.level[pin] = 0
                self.released_at[pin] = None
            else:
                if self.released_at[pin] is None:
                    self.released_at[pin] = now
                self.level[pin] = 1 if now - self.released_at[pin] >= self.rise else 0


class Controller:
    """Bit-banged I2C controller written as a generator; supports clock stretching."""

    def __init__(self, freq, hold=None):
        t = TIMING[freq]
        self.t = dict(t)
        if hold is not None:
            self.t["hold"] = hold
        self.sda_low = self.scl_low = False
        self.gen = None
        self.cond = None
        self.now = 0
        self.sda = self.scl = 1
        self.glitch_until = -1

    def run(self, gen):
        self.gen = gen
        self.cond = None

    @property
    def busy(self):
        return self.gen is not None

    def step(self, now, sda, scl):
        self.now, self.sda, self.scl = now, sda, scl
        if self.gen is None:
            return
        c = self.cond
        if c is None or (c[0] == "t" and now >= c[1]) or (c[0] == "scl" and scl):
            try:
                next(self.gen)
            except StopIteration:
                self.gen = None

    @property
    def drive_sda_low(self):
        return self.sda_low or self.now < self.glitch_until

    # -- primitives --
    def wait(self, dt):
        self.cond = ("t", self.now + max(dt, 0))
        yield

    def wait_scl(self):
        self.cond = ("scl",)
        yield

    def clock_bit(self, bit):
        t = self.t
        yield from self.wait(t["hold"])
        self.sda_low = bit == 0
        yield from self.wait(t["low"] - t["hold"])
        self.scl_low = False
        yield from self.wait_scl()
        yield from self.wait(t["high"] // 2)
        sample = self.sda
        yield from self.wait(t["high"] - t["high"] // 2)
        self.scl_low = True
        return sample

    def start(self):
        self.sda_low = True
        yield from self.wait(self.t["hd_sta"])
        self.scl_low = True

    def restart(self):
        t = self.t
        yield from self.wait(t["hold"])
        self.sda_low = False
        yield from self.wait(t["low"] - t["hold"])
        self.scl_low = False
        yield from self.wait_scl()
        yield from self.wait(t["su_sta"])
        self.sda_low = True
        yield from self.wait(t["hd_sta"])
        self.scl_low = True

    def stop(self):
        t = self.t
        yield from self.wait(t["hold"])
        self.sda_low = True
        yield from self.wait(t["low"] - t["hold"])
        self.scl_low = False
        yield from self.wait_scl()
        yield from self.wait(t["su_sto"])
        self.sda_low = False
        yield from self.wait(t["buf"])

    def write_byte(self, b):
        for i in range(8):
            yield from self.clock_bit((b >> (7 - i)) & 1)
        ack = yield from self.clock_bit(1)
        return ack == 0

    def read_byte(self, ack):
        v = 0
        for _ in range(8):
            v = (v << 1) | (yield from self.clock_bit(1))
        yield from self.clock_bit(0 if ack else 1)
        return v

    # -- transactions --
    def write(self, addr, data, out):
        yield from self.start()
        acks = [(yield from self.write_byte(addr << 1))]
        if acks[0]:
            for b in data:
                a = yield from self.write_byte(b)
                acks.append(a)
                if not a:
                    break
        yield from self.stop()
        out.append(("write", acks))

    def read(self, addr, n, out, reg=None):
        yield from self.start()
        acks = []
        if reg is not None:
            acks.append((yield from self.write_byte(addr << 1)))
            acks.append((yield from self.write_byte(reg)))
            yield from self.restart()
        acks.append((yield from self.write_byte((addr << 1) | 1)))
        data = []
        if acks[-1]:
            for i in range(n):
                data.append((yield from self.read_byte(ack=i < n - 1)))
        yield from self.stop()
        out.append(("read", acks, data))


class Sim:
    def __init__(self, lib, progs, freq=400_000, cpu_latency=300, cpu_cost=500, hold=None, rise=None,
                 mon_cost=None):
        # CPU model: a FIFO word is noticed `cpu_latency` ns after the PIO
        # pushed it; handling it takes `cpu_cost` ns (target bytes, e.g. slow
        # hooks) or `mon_cost` ns (monitor words) and its effects (TX FIFO
        # pushes, SM restarts) appear at the end of that time.
        self.lib = lib
        self.now = 0
        self.tick_n = 0
        self.ctrl = Controller(freq, hold)
        self.bus = Bus(rise if rise is not None else TIMING[freq]["rise"])
        self.cpu_latency, self.cpu_cost = cpu_latency, cpu_cost
        self.mon_cost = min(cpu_cost, 500) if mon_cost is None else mon_cost
        self.cpu_job = None  # (due_time, fn, word)
        self.next_poll = 0
        self.hist = deque([0xFFFFFFFF] * 3, maxlen=3)
        self.mon_prog, self.tgt_prog = progs
        self.mon = StateMachine(self.mon_prog, in_base=SCL, jmp_pin=SDA, out_shift_right=True, join_rx=True)
        self.tgt = StateMachine(self.tgt_prog, in_base=SDA, jmp_pin=SDA, set_base=SDA, set_count=1,
                                out_base=SDA, out_count=1, sideset_base=SCL,
                                pc=self.tgt_prog["publicLabels"]["idle"])
        self.mode = None
        self.stretch = False
        self.tx_overflow = False
        lib.sim_init()
        self._install_callbacks()
        self._sync_mode()

    # ---------------------------------------------------------- HAL hooks --
    def _install_callbacks(self):
        PUSH = C.CFUNCTYPE(None, C.c_uint32)
        LEVEL = C.CFUNCTYPE(C.c_uint32)
        POP = C.CFUNCTYPE(C.c_int, C.POINTER(C.c_uint32))
        VOID = C.CFUNCTYPE(None)
        INT = C.CFUNCTYPE(C.c_int)
        U64 = C.CFUNCTYPE(C.c_uint64)
        U32 = C.CFUNCTYPE(C.c_uint32)
        labels = self.tgt_prog["publicLabels"]

        def push(w):
            if len(self.tgt.tx) >= 4:
                self.tx_overflow = True
            else:
                self.tgt.tx.append(w)

        def pop(p):
            if not self.tgt.rx:
                return 0
            p[0] = self.tgt.rx.popleft()[1]
            return 1

        def jump(label):
            g = self.hist[0]
            self.tgt.exec(enc_set_pindirs(0, sideset_opt_value=0), g, self.now)
            self.tgt.rx.clear()
            self.tgt.tx.clear()
            self.tgt.exec(enc_mov_isr_null(), g, self.now)
            self.tgt.exec(enc_jmp(labels[label]), g, self.now)

        def waiting():
            pc = self.tgt.pc
            if pc == labels["wait_push"]:
                return int(len(self.tgt.rx) >= 4)
            if pc in (labels["wait_dec"], labels["wait_tx"]):
                return int(not self.tgt.tx)
            return 0

        def where():
            pc = self.tgt.pc
            if pc == labels["dead"]:
                return 0
            if pc < labels["start"]:
                return 1
            return 2 if pc < labels["wait_tx"] else 3

        def drain_tx():
            self.tgt.tx.clear()

        self._cbs = [PUSH(push), LEVEL(lambda: len(self.tgt.tx)), POP(pop), VOID(lambda: jump("start")),
                     VOID(lambda: jump("idle")), VOID(lambda: jump("dead")), INT(where), VOID(drain_tx), INT(waiting),
                     INT(lambda: int(self.tgt.pc == labels["wait_dec"] and self.bus.level[SCL] == 1)),
                     U64(lambda: self.now // 1000),
                     U32(lambda: (self.now // 1000) & 0xFFFFFFFF)]
        self.lib.sim_set_callbacks(*self._cbs)

    def _sync_mode(self):
        mode, stretch = self.lib.sim_mode(), bool(self.lib.sim_stretch())
        if mode != self.mode:
            self.mon.reset(0)
            self.mon.rx.clear()
            self.tgt.reset(self.tgt_prog["publicLabels"]["idle"])
            self.tgt.rx.clear()
            self.tgt.tx.clear()
            self.tgt.pindirs = 0
        self.mode, self.stretch = mode, stretch

    def command(self, line):
        buf = C.create_string_buffer(65536)
        self.lib.sim_command(line.encode(), buf, len(buf))
        self._sync_mode()
        text = buf.value.decode()
        reply = json.loads(text.strip().splitlines()[-1])
        if not reply.get("ok"):
            raise AssertionError(f"command failed: {line}: {reply}")
        return reply

    # -------------------------------------------------------------- run ----
    def tick(self):
        tgt_on = self.mode in (2, 3)
        low = {
            SDA: self.ctrl.drive_sda_low or (tgt_on and bool(self.tgt.pindirs >> SDA & 1)),
            SCL: self.ctrl.scl_low or (tgt_on and self.stretch and bool(self.tgt.pindirs >> SCL & 1)),
        }
        self.bus.update(self.now, low)
        sda, scl = self.bus.level[SDA], self.bus.level[SCL]
        gpio = 0xFFFFFFFF & ~((1 - sda) << SDA) & ~((1 - scl) << SCL)
        synced = self.hist[0]  # two system clocks of input synchroniser delay
        self.hist.append(gpio)
        self.ctrl.step(self.now, sda, scl)
        if self.mode and self.tick_n % 2 == 0:
            self.mon.step(synced, self.now)
        if tgt_on and self.tick_n % 4 == 0:
            self.tgt.step(synced, self.now)
        self._cpu(sda, scl)
        self.now += TICK
        self.tick_n += 1

    def _cpu(self, sda, scl):
        if self.cpu_job:
            due, fn, w = self.cpu_job
            if self.now < due:
                return
            self.cpu_job = None
            fn(w)
            return
        lat = self.cpu_latency
        if self.tgt.rx and self.tgt.rx[0][0] + lat <= self.now:
            self.cpu_job = (self.now + self.cpu_cost, self.lib.sim_tgt_word, self.tgt.rx.popleft()[1])
        elif self.mon.rx and self.mon.rx[0][0] + lat <= self.now:
            # START/STOP handling (SM restart/idle) happens first in
            # device_on_mon_word; the rest of the processing follows.
            self.lib.sim_mon_word(self.mon.rx.popleft()[1])
            self.cpu_job = (self.now + self.mon_cost, lambda w: None, 0)
        elif self.now >= self.next_poll:
            self.lib.sim_poll(sda | (scl << 1))
            self.next_poll = self.now + 200

    def run(self, gen, limit_us=20_000):
        self.idle(3000)  # bus idle before the controller starts
        self.ctrl.run(gen)
        end = self.now + limit_us * 1000
        while self.ctrl.busy:
            self.tick()
            if self.now > end:
                raise AssertionError("controller timed out (bus hung?)")
        for _ in range(int(3000 / TICK)):  # let the CPU drain its FIFOs
            self.tick()

    def idle(self, ns):
        for _ in range(ns // TICK):
            self.tick()

    def events(self):
        buf = (Event * 4096)()
        n = self.lib.sim_pop_events(buf, 4096)
        return list(buf[:n])


# ------------------------------------------------------------------ tests --

def fmt(evs):
    names = {1: "S", 2: "Sr", 3: "P", 4: "A", 5: "D", 6: "E", 7: "OVF", 8: "T"}
    out = []
    for e in evs:
        s = names.get(e.type, "?")
        if e.type in (EV_ADDR, EV_DATA):
            s += f"{e.data:02x}{'-' if e.flags & EVF_NACK else '+'}"
        if e.err:
            s += f"!{e.err:x}"
        out.append(s)
    return " ".join(out)


def setup_target(sim, stretch=False):
    sim.command("SET_MODE mode=monitor+target")
    sim.command(f"SET_CONFIG address=0x50 stretch={'true' if stretch else 'false'} stretch_timeout_us=2000")
    sim.command(json.dumps({"cmd": "SET_REGISTER", "regs": [{"reg": r, "value": 0x10 + r} for r in range(8)]}))
    sim.command(json.dumps({"cmd": "SET_REGISTER", "reg": 0x20, "size": 2, "value": 0xBEEF, "access": "ro"}))
    sim.idle(2000)
    sim.command("START_CAPTURE")


def scenario_register_rw(sim, out):
    c = sim.ctrl
    yield from c.write(0x50, [0x02, 0xDE, 0xAD], out)
    yield from c.read(0x50, 2, out, reg=0x02)
    yield from c.read(0x50, 1, out)  # continue at the pointer (0x04)
    yield from c.read(0x50, 2, out, reg=0x20)  # 16-bit big-endian register
    yield from c.write(0x51, [0x00], out)  # someone else: NACK


EXPECTED_RW = ("S Aa0+ D02+ Dde+ Dad+ P "
               "S Aa0+ D02+ Sr Aa1+ Dde+ Dad- P "
               "S Aa1+ D14- P "
               "S Aa0+ D20+ Sr Aa1+ Dbe+ Def- P "
               "S Aa2-!4 P")


def check_register_rw(sim, out):
    assert out[0] == ("write", [True, True, True, True]), out[0]
    assert out[1] == ("read", [True, True, True], [0xDE, 0xAD]), out[1]
    assert out[2] == ("read", [True], [0x14]), out[2]
    assert out[3] == ("read", [True, True, True], [0xBE, 0xEF]), out[3]
    assert out[4] == ("write", [False]), out[4]
    assert sim.lib.sim_reg_value(2) == 0xDE and sim.lib.sim_reg_value(3) == 0xAD
    evs = sim.events()
    got = fmt(evs)
    assert got == EXPECTED_RW, f"\n got: {got}\n exp: {EXPECTED_RW}"
    own = [e for e in evs if e.type in (EV_ADDR, EV_DATA) and e.addr == 0x50]
    assert all(e.flags & EVF_TARGET for e in own), "emulator transactions must be flagged"
    assert sim.lib.sim_err_sticky() & ~ERR_ADDR_NACK == 0, hex(sim.lib.sim_err_sticky())
    assert not sim.tx_overflow


def make_rw_test(freq, latency, cost, stretch=False, hold=None):
    def test(lib, progs):
        sim = Sim(lib, progs, freq=freq, cpu_latency=latency, cpu_cost=cost, hold=hold)
        setup_target(sim, stretch)
        out = []
        sim.run(scenario_register_rw(sim, out))
        check_register_rw(sim, out)
    return test


def test_late_cpu_without_stretch_is_detected(lib, progs):
    """CPU slower than tLOW and stretching off: the failure must be reported, not silent."""
    sim = Sim(lib, progs, freq=400_000, cpu_latency=300, cpu_cost=3000, mon_cost=300)
    setup_target(sim, stretch=False)
    out = []
    sim.run(sim.ctrl.read(0x50, 2, out, reg=0x02))
    err = sim.lib.sim_err_sticky()
    assert err & (ERR_TARGET_TIMEOUT | ERR_PIO_UNDERFLOW), f"no timeout reported, err={err:#x} out={out}"


def test_late_cpu_1M_keeps_bus_clean(lib, progs):
    """1 MHz, no stretching, CPU too slow for tLOW: NACK + error, never a corrupted bus."""
    sim = Sim(lib, progs, freq=1_000_000, cpu_latency=300, cpu_cost=500)
    setup_target(sim, stretch=False)
    out = []

    def gen():
        for _ in range(3):
            yield from sim.ctrl.write(0x50, [0x01, 0x02], out)
    sim.run(gen())
    evs = sim.events()
    assert all(r == ("write", [False]) for r in out), out
    assert not any(e.err & ERR_BUS_START_STOP for e in evs), fmt(evs)
    assert sim.lib.sim_err_sticky() & ERR_TARGET_TIMEOUT
    assert [e.type for e in evs if e.type != EV_ERROR] == [EV_START, EV_ADDR, EV_STOP] * 3, fmt(evs)


def test_monitor_only_nack(lib, progs):
    sim = Sim(lib, progs, freq=100_000)
    sim.command("SET_MODE mode=monitor")
    sim.command("START_CAPTURE")
    out = []
    sim.run(sim.ctrl.write(0x3C, [0x00, 0x01], out))
    assert out == [("write", [False])]
    got = fmt(sim.events())
    assert got == "S A78-!4 P", got
    assert sim.tgt.pindirs == 0, "monitor must never drive"


def test_monitor_passive_with_external_target(lib, progs):
    """Monitor-only: the emulator SM is off and nothing is ever driven."""
    sim = Sim(lib, progs, freq=1_000_000)
    sim.command("SET_MODE mode=monitor")
    sim.command("START_CAPTURE")
    out = []

    def gen():
        c = sim.ctrl
        for b in (0xA0, 0x55, 0x00, 0xFF):
            yield from c.start()
            yield from c.write_byte(b)
            yield from c.stop()
    sim.run(gen())
    got = fmt(sim.events())
    assert got == "S Aa0-!4 P S A55-!4 P S A00-!4 P S Aff-!4 P", got


def test_zero_hold_time(lib, progs):
    """SDA changing in the same instant SCL falls must not look like START/STOP."""
    sim = Sim(lib, progs, freq=400_000, hold=0, cpu_latency=200, cpu_cost=300)
    setup_target(sim)
    out = []
    sim.run(scenario_register_rw(sim, out))
    check_register_rw(sim, out)


def test_bus_error_stop_mid_byte(lib, progs):
    sim = Sim(lib, progs, freq=100_000)
    sim.command("SET_MODE mode=monitor")
    sim.command("START_CAPTURE")

    def gen():
        c = sim.ctrl
        yield from c.start()
        for bit in (1, 0, 1, 0):
            yield from c.clock_bit(bit)
        yield from c.stop()
    sim.run(gen())
    evs = sim.events()
    assert [e.type for e in evs] == [EV_START, EV_STOP], fmt(evs)
    assert evs[1].err & ERR_BUS_START_STOP, fmt(evs)


def test_sda_glitch_filtered(lib, progs):
    """A 24 ns SDA spike while SCL is high is ignored."""
    sim = Sim(lib, progs, freq=100_000, rise=0)
    sim.command("SET_MODE mode=monitor")
    sim.command("START_CAPTURE")
    out = []

    def gen():
        c = sim.ctrl
        yield from c.write(0x50, [], out)
        yield from c.wait(5000)
        c.glitch_until = c.now + 24  # bus idle, SCL high
        yield from c.wait(5000)
    sim.run(gen())
    got = fmt(sim.events())
    assert got == "S Aa0-!4 P", got


def test_back_to_back_long_reads(lib, progs):
    sim = Sim(lib, progs, freq=400_000, cpu_latency=300, cpu_cost=500)
    setup_target(sim)
    sim.command("CLEAR_REGISTERS")
    sim.command(json.dumps({"cmd": "SET_REGISTER", "regs": [{"reg": r, "value": r ^ 0x5A} for r in range(64)]}))
    sim.idle(1000)
    out = []

    def gen():
        for i in range(3):
            yield from sim.ctrl.read(0x50, 32, out, reg=0x10 * i)
    sim.run(gen(), limit_us=100_000)
    for i, r in enumerate(out):
        assert r[2] == [(0x10 * i + k) ^ 0x5A for k in range(32)], r
    assert sim.lib.sim_err_sticky() == 0, hex(sim.lib.sim_err_sticky())
    assert len([e for e in sim.events() if e.type == EV_DATA]) == 3 * 33


def test_busy_nack_then_ack(lib, progs):
    sim = Sim(lib, progs, freq=400_000)
    setup_target(sim)
    sim.command("SET_CONFIG busy_nack=1")
    out = []

    def gen():
        yield from sim.ctrl.write(0x50, [0x01, 0x99], out)
        yield from sim.ctrl.write(0x50, [0x01, 0x99], out)
    sim.run(gen())
    assert out == [("write", [False]), ("write", [True, True, True])], out
    assert sim.lib.sim_reg_value(1) == 0x99


TESTS = {
    "rw_100k": make_rw_test(100_000, 1000, 1000),
    "rw_400k": make_rw_test(400_000, 300, 500),
    "rw_1M": make_rw_test(1_000_000, 100, 150),
    "rw_400k_stretch_slow_cpu": make_rw_test(400_000, 300, 20_000, stretch=True),
    "rw_1M_stretch_slow_cpu": make_rw_test(1_000_000, 200, 5000, stretch=True),
    "late_cpu_without_stretch_is_detected": test_late_cpu_without_stretch_is_detected,
    "late_cpu_1M_keeps_bus_clean": test_late_cpu_1M_keeps_bus_clean,
    "monitor_only_nack": test_monitor_only_nack,
    "monitor_passive_1M": test_monitor_passive_with_external_target,
    "zero_hold_time": test_zero_hold_time,
    "bus_error_stop_mid_byte": test_bus_error_stop_mid_byte,
    "sda_glitch_filtered": test_sda_glitch_filtered,
    "back_to_back_long_reads": test_back_to_back_long_reads,
    "busy_nack_then_ack": test_busy_nack_then_ack,
}


def load_lib(path):
    lib = C.CDLL(path)
    lib.sim_command.argtypes = [C.c_char_p, C.c_char_p, C.c_size_t]
    lib.sim_command.restype = C.c_size_t
    lib.sim_mon_word.argtypes = [C.c_uint32]
    lib.sim_tgt_word.argtypes = [C.c_uint32]
    lib.sim_poll.argtypes = [C.c_uint8]
    lib.sim_reg_value.argtypes = [C.c_uint8]
    lib.sim_reg_value.restype = C.c_uint64
    lib.sim_err_sticky.restype = C.c_uint16
    lib.sim_pop_events.argtypes = [C.c_void_p, C.c_int]
    return lib


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lib", required=True)
    ap.add_argument("--pioasm", default=shutil.which("pioasm") or os.path.expanduser(
        "~/.pico-sdk/tools/2.3.1/pioasm/pioasm"))
    ap.add_argument("-k", default="")
    args = ap.parse_args()
    lib = load_lib(args.lib)
    progs = (assemble(args.pioasm, os.path.join(ROOT, "firmware/pio/i2c_monitor.pio")),
             assemble(args.pioasm, os.path.join(ROOT, "firmware/pio/i2c_target.pio")))
    failed = 0
    for name, fn in TESTS.items():
        if args.k not in name:
            continue
        t0 = time.time()
        try:
            fn(lib, progs)
            print(f"PASS {name} ({time.time() - t0:.1f}s)")
        except AssertionError as e:
            failed += 1
            print(f"FAIL {name}: {e}")
    print(f"{failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
