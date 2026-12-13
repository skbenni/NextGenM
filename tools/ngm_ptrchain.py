#!/usr/bin/env python3
"""Find pointer chains from the game's static data to a heap object (via ngm-probe).

  ngm_ptrchain.py <ps5-ip> <pid> <target-hex> [depth]

At every level it looks for pointers to the current object, determines the
object that contains each pointer (nearest preceding vtable), and continues
from there until a pointer lies in the executable's data section.
"""
import socket
import struct
import sys

RODATA = (0x936C000, 0xA990000)
STATIC = (0xA7F0000, 0xEBC8000)
STACK_MIN = 0x7E0000000


class Probe:
    def __init__(self, ip):
        self.s = socket.create_connection((ip, 9050), timeout=900)
        self.f = self.s.makefile("rb")
        self.f.readline()

    def read(self, pid, a, n):
        self.s.sendall(f"read {pid} {a:x} {n}\n".encode())
        h = self.f.readline().split()
        return self.f.read(int(h[1])) if h[0] == b"OK" else None

    def ptrscan(self, pid, lo, hi):
        self.s.sendall(f"ptrscan {pid} {lo:x} {hi:x}\n".encode())
        res = []
        while True:
            line = self.f.readline().decode().strip()
            if line == "END" or line.startswith("ERR"):
                return res
            a, v = line.split()
            res.append((int(a, 16), int(v, 16)))


def object_start(p, pid, addr, back=0x2000):
    start = max(addr - back, 0) & ~7
    d = p.read(pid, start, addr - start + 8)
    if not d:
        return None
    for off in range(addr - start, -1, -8):
        q = struct.unpack_from("<Q", d, off)[0]
        if RODATA[0] <= q < RODATA[1]:
            return start + off
    return None


def main():
    ip, pid, target = sys.argv[1], int(sys.argv[2]), int(sys.argv[3], 16)
    depth = int(sys.argv[4]) if len(sys.argv) > 4 else 3
    p = Probe(ip)
    frontier = [(target, [])]  # (object address, chain of (holder_obj, offset))
    seen = {target}
    for level in range(1, depth + 1):
        nxt = []
        print(f"--- Ebene {level}: {len(frontier)} Ziel(e)", flush=True)
        for obj, chain in frontier:
            for holder, _ in p.ptrscan(pid, obj, obj + 1):
                if holder >= STACK_MIN and holder < 0x800000000:
                    continue  # thread stacks
                if STATIC[0] <= holder < STATIC[1]:
                    path = [f"[eboot+{holder - 0x400000:#x}]"] + [f"+{o:#x}" for _, o in reversed(chain)]
                    print("KETTE:", " -> ".join(path), f"(Ziel {target:#x})", flush=True)
                    continue
                o = object_start(p, pid, holder)
                if o is None or o in seen:
                    continue
                seen.add(o)
                nxt.append((o, chain + [(o, holder - o)]))
        frontier = nxt[:40]
        if not frontier:
            break


if __name__ == "__main__":
    main()
