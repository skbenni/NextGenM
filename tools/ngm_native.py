#!/usr/bin/env python3
"""Calls GTA VI script natives from the PC, for research (PS5, game 01.002.001).

Uses the call mailbox that the NextGenM payload installs in the game (hook in
PLAYER_PED_ID, see docs/research/PPSA38500.md) through ngm-probe's read/write.
Stop the NextGenM payload first: both would use the same mailbox.

  from ngm_native import Game
  g = Game("192.168.178.32", pid)
  ref = g.ref(g.player_ped())
  g.native(0x0711A130, ref, argc=3)               # TASK_JUMP(player)
  g.native(0x070373F0, ref, argc=2, ret=8)        # IS_PED_JUMPING -> bytes
"""
import struct
import time

import ngm_probe as p

MAILBOX = 0x0EBC7E00
THUNK = 0x0936BD60
REF_OF = 0x00C962F0
PLAYER_PED = 0x0E0DBCB0
IDLE, DONE, SCRIPT = 0, 2, 5


class Game:
    def __init__(self, ip, pid):
        self.s, self.f = p.connect(ip)
        self.pid = pid

    def read(self, addr, n):
        return p.read_mem(self.s, self.f, self.pid, addr, n)

    def write(self, addr, data):
        r = p.command(self.s, self.f, f"write {self.pid} {addr:x} {data.hex()}")
        if not str(r).startswith("OK"):
            raise RuntimeError(f"write {addr:#x}: {r}")

    def u64(self, addr):
        return struct.unpack("<Q", self.read(addr, 8))[0]

    def call(self, fn, *args):
        """fn(args...) on the script thread (SysV, up to 8 integer args); returns rax."""
        mb = MAILBOX
        flag = struct.unpack("<I", self.read(mb, 4))[0]
        if flag not in (IDLE, DONE):
            raise RuntimeError(f"mailbox busy ({flag})")
        a = [fn] + list(args) + [0] * (8 - len(args))
        self.write(mb + 0x40, struct.pack("<9Q", *a)[:0x50].ljust(0x50, b"\0"))
        self.write(mb + 0xC0, bytes(0x40))
        self.write(mb + 8, struct.pack("<QQQII", THUNK, mb + 0x40, mb + 0xC0, 9, 1))
        self.write(mb, struct.pack("<I", SCRIPT))
        t0 = time.time()
        while time.time() - t0 < 3:
            if struct.unpack("<I", self.read(mb, 4))[0] == DONE:
                return self.u64(mb + 0xC0)
            time.sleep(0.01)
        self.write(mb, struct.pack("<I", IDLE))
        raise RuntimeError("game did not take the call (paused?)")

    def native(self, handler, *cells, argc, ret=0, raw=None):
        """handler(ctx). cells: bytes (a 16-byte ref) or ints/floats, each 8-byte aligned;
        raw: the whole argument block instead. Returns `ret` bytes of the result."""
        mb = MAILBOX
        if raw is None:
            raw = b""
            for c in cells:
                if isinstance(c, bytes):
                    raw += c.ljust((len(c) + 7) // 8 * 8, b"\0")
                elif isinstance(c, float):
                    raw += struct.pack("<fI", c, 0)
                else:
                    raw += struct.pack("<q", c)
        self.write(mb + 0x150, raw.ljust(0x60, b"\0"))
        self.write(mb + 0x1B0, bytes(0x30))
        self.write(mb + 0x100, struct.pack("<QQiI", mb + 0x150, mb + 0x1B0, argc, 0).ljust(0x48, b"\0"))
        self.call(handler, mb + 0x100)
        return self.read(mb + 0x1B0, ret) if ret else b""

    def ref(self, ent):
        dst = MAILBOX + 0x1E0
        self.write(dst, bytes(16))
        self.call(REF_OF, ent, dst, 2)
        return self.read(dst, 16)

    def player_ped(self):
        return self.u64(PLAYER_PED)
