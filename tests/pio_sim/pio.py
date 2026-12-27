"""Cycle-level model of an RP2040 / RP2350 PIO state machine (the PIO v0 instruction subset used here;
RP2350's PIO v1 runs these programs unchanged).

Executes programs assembled by pioasm (``pioasm -o json``) so the real
machine code is tested, not a re-implementation of it.
"""
import json
import subprocess
from collections import deque

M32 = 0xFFFFFFFF


def assemble(pioasm, path):
    out = subprocess.run([pioasm, "-o", "json", path], check=True, capture_output=True, text=True).stdout
    prog = json.loads(out)["programs"][0]
    prog["code"] = [int(i["hex"], 16) for i in prog["instructions"]]
    return prog


def rotr(v, n):
    n &= 31
    return ((v >> n) | (v << (32 - n))) & M32 if n else v


def rev32(v):
    return int(f"{v:032b}"[::-1], 2)


class StateMachine:
    def __init__(self, prog, *, in_base=0, jmp_pin=0, set_base=0, set_count=0, out_base=0, out_count=0,
                 sideset_base=0, in_shift_right=False, out_shift_right=False, join_rx=False, pc=0):
        self.code = prog["code"]
        self.wrap_target = prog["wrapTarget"]
        self.wrap = prog["wrap"]
        ss = prog.get("sideset") or {"size": 0, "optional": False, "pindirs": False}
        self.ss_size, self.ss_opt, self.ss_pindirs = ss["size"], ss["optional"], ss["pindirs"]
        self.labels = prog.get("publicLabels", {})
        self.in_base, self.jmp_pin = in_base, jmp_pin
        self.set_base, self.set_count = set_base, set_count
        self.out_base, self.out_count = out_base, out_count
        self.sideset_base = sideset_base
        self.in_shift_right, self.out_shift_right = in_shift_right, out_shift_right
        self.rx_depth = 8 if join_rx else 4
        self.tx_depth = 0 if join_rx else 4
        self.rx = deque()  # entries: (time_ns, word)
        self.tx = deque()
        self.pindirs = 0   # bit per GPIO: 1 = output (drives low, output level is forced 0)
        self.rxstall = False
        self.txstall = False
        self.reset(pc)

    def reset(self, pc=0):
        self.pc = pc
        self.x = self.y = 0
        self.isr = 0
        self.isr_count = 0
        self.osr = 0
        self.osr_count = 32
        self.delay = 0
        self.stalled = False
        self.sideset_done = False

    # ------------------------------------------------------------- helpers --
    def _set_dirs(self, base, count, value):
        for i in range(count):
            bit = 1 << ((base + i) & 31)
            if (value >> i) & 1:
                self.pindirs |= bit
            else:
                self.pindirs &= ~bit

    def _shift_in(self, data, n):
        n = n or 32
        data &= (1 << n) - 1
        if self.in_shift_right:
            self.isr = ((self.isr >> n) | (data << (32 - n))) & M32 if n < 32 else data
        else:
            self.isr = ((self.isr << n) | data) & M32 if n < 32 else data
        self.isr_count = min(32, self.isr_count + n)

    def _shift_out(self, n):
        n = n or 32
        if self.out_shift_right:
            data = self.osr & ((1 << n) - 1)
            self.osr = (self.osr >> n) if n < 32 else 0
        else:
            data = (self.osr >> (32 - n)) & ((1 << n) - 1)
            self.osr = ((self.osr << n) & M32) if n < 32 else 0
        self.osr_count = min(32, self.osr_count + n)
        return data

    def _advance(self):
        if self.pc == self.wrap:
            self.pc = self.wrap_target
        else:
            self.pc = (self.pc + 1) & 31

    # ----------------------------------------------------------- execution --
    def exec(self, instr, gpio, now):
        """CPU-forced instruction (SMx_INSTR): runs immediately, cancels a stall."""
        self.stalled = False
        self.delay = 0
        self.sideset_done = False
        self._execute(instr, gpio, now, forced=True)
        self.sideset_done = False

    def step(self, gpio, now):
        """One SM clock. `gpio` = synchronised input levels (bit per GPIO)."""
        if self.delay:
            self.delay -= 1
            return
        self._execute(self.code[self.pc], gpio, now, forced=False)

    def _execute(self, ins, gpio, now, forced):
        op = ins >> 13
        field = (ins >> 8) & 0x1F
        delay_bits = 5 - self.ss_size
        delay = field & ((1 << delay_bits) - 1)
        if self.ss_size and not self.sideset_done:
            ss = field >> delay_bits
            nbits = self.ss_size
            enabled = True
            if self.ss_opt:
                enabled = bool(ss >> (nbits - 1))
                nbits -= 1
                ss &= (1 << nbits) - 1
            if enabled:
                if self.ss_pindirs:
                    self._set_dirs(self.sideset_base, nbits, ss)
            self.sideset_done = True

        arg = ins & 0xFF
        pins_in = rotr(gpio, self.in_base)
        jumped = False
        stall = False

        if op == 0:  # JMP
            cond, addr = (arg >> 5) & 7, arg & 0x1F
            take = False
            if cond == 0:
                take = True
            elif cond == 1:
                take = self.x == 0
            elif cond == 2:
                take = self.x != 0
                self.x = (self.x - 1) & M32
            elif cond == 3:
                take = self.y == 0
            elif cond == 4:
                take = self.y != 0
                self.y = (self.y - 1) & M32
            elif cond == 5:
                take = self.x != self.y
            elif cond == 6:
                take = bool((gpio >> self.jmp_pin) & 1)
            elif cond == 7:
                take = self.osr_count < 32
            if take:
                self.pc = addr
                jumped = True
        elif op == 1:  # WAIT
            pol, src, idx = (arg >> 7) & 1, (arg >> 5) & 3, arg & 0x1F
            if src == 0:
                level = (gpio >> idx) & 1
            elif src == 1:
                level = (pins_in >> idx) & 1
            else:
                raise NotImplementedError("wait irq")
            stall = level != pol
        elif op == 2:  # IN
            src, n = (arg >> 5) & 7, arg & 0x1F
            val = {0: pins_in, 1: self.x, 2: self.y, 3: 0, 6: self.isr, 7: self.osr}[src]
            self._shift_in(val, n)
        elif op == 3:  # OUT
            dst, n = (arg >> 5) & 7, arg & 0x1F
            data = self._shift_out(n)
            if dst == 1:
                self.x = data
            elif dst == 2:
                self.y = data
            elif dst == 3:
                pass
            elif dst == 4:
                self._set_dirs(self.out_base, self.out_count, data)
            elif dst == 5:
                self.pc = data & 31
                jumped = True
            else:
                raise NotImplementedError(f"out dest {dst}")
        elif op == 4:  # PUSH / PULL
            is_pull, if_flag, block = (arg >> 7) & 1, (arg >> 6) & 1, (arg >> 5) & 1
            if not is_pull:
                if if_flag and self.isr_count < 32:
                    pass
                elif len(self.rx) >= self.rx_depth:
                    if block:
                        stall = True
                        self.rxstall = True
                    else:
                        self.rxstall = True
                        self.isr, self.isr_count = 0, 0
                else:
                    self.rx.append((now, self.isr))
                    self.isr, self.isr_count = 0, 0
            else:
                if if_flag and self.osr_count < 32:
                    pass
                elif not self.tx:
                    if block:
                        stall = True
                        self.txstall = True
                    else:
                        self.osr, self.osr_count = self.x, 0
                else:
                    self.osr = self.tx.popleft()
                    self.osr_count = 0
        elif op == 5:  # MOV
            dst, mop, src = (arg >> 5) & 7, (arg >> 3) & 3, arg & 7
            val = {0: pins_in, 1: self.x, 2: self.y, 3: 0, 6: self.isr, 7: self.osr}.get(src)
            if val is None:
                raise NotImplementedError(f"mov src {src}")
            if mop == 1:
                val = ~val & M32
            elif mop == 2:
                val = rev32(val)
            if dst == 1:
                self.x = val
            elif dst == 2:
                self.y = val
            elif dst == 5:
                self.pc = val & 31
                jumped = True
            elif dst == 6:
                self.isr, self.isr_count = val, 0
            elif dst == 7:
                self.osr, self.osr_count = val, 0
            else:
                raise NotImplementedError(f"mov dest {dst}")
        elif op == 7:  # SET
            dst, data = (arg >> 5) & 7, arg & 0x1F
            if dst == 1:
                self.x = data
            elif dst == 2:
                self.y = data
            elif dst == 4:
                self._set_dirs(self.set_base, self.set_count, data)
            else:
                raise NotImplementedError(f"set dest {dst}")
        else:
            raise NotImplementedError(f"opcode {op}")

        if forced:
            return
        if stall:
            self.stalled = True
            return
        self.stalled = False
        self.sideset_done = False
        if not jumped:
            self._advance()
        self.delay = delay


def enc_jmp(addr):
    return addr & 0x1F


def enc_set_pindirs(v, sideset_opt_value=None, ss_size=2):
    ins = 0xE080 | (v & 0x1F)
    if sideset_opt_value is not None:
        # optional side-set: MSB of the 5-bit field = enable, then the value bits
        ins |= (1 << 12) | ((sideset_opt_value & 1) << (12 - (ss_size - 1)))
    return ins


def enc_mov_isr_null():
    return 0xA0C3
