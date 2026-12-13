#!/usr/bin/env python3
"""PC side of the ngm-probe PS5 research payload.

  ngm_probe.py <ps5-ip> deploy <file.elf>            send a payload to the loader (port 9021)
  ngm_probe.py <ps5-ip> cmd "<command>"              raw probe command (ps, maps <pid>, scan …)
  ngm_probe.py <ps5-ip> hexdump <pid> <addr> <len>   show memory
  ngm_probe.py <ps5-ip> dump <pid> <addr> <len> <out-file>   save memory to a local file
  ngm_probe.py <ps5-ip> upload <pid> <addr> <in-file>        write a local file into memory
  ngm_probe.py <ps5-ip> help                                 all probe commands

Examples for cmd: "write <pid> <addr> 90 90", "call <pid> <addr> 1 0x20 f:1.5",
"alloc <pid> 0x4000 7", "dlsym <pid> libkernel.sprx getpid", "find <pid> 400000 936c000 48 8d ?? ??".

Dumps stay on this PC. Never commit or share them – they contain game code.
"""
import socket
import sys

PROBE_PORT = 9050
LOADER_PORT = 9021


def connect(ip):
    s = socket.create_connection((ip, PROBE_PORT), timeout=600)
    f = s.makefile("rb")
    banner = f.readline().decode().strip()
    if not banner.startswith("ngm-probe"):
        raise SystemExit(f"unerwartete Antwort: {banner!r}")
    return s, f


def command(s, f, line):
    s.sendall(line.encode() + b"\n")
    first = f.readline().decode(errors="replace")
    if first.startswith("OK ") and line.split()[0] == "read":
        n = int(first.split()[1])
        data = f.read(n)
        if len(data) != n:
            raise SystemExit("Verbindung abgebrochen")
        return data
    if first == "":
        raise SystemExit("Verbindung abgebrochen")
    if first.startswith(("OK", "ERR")):
        return first.strip()
    lines = [first.rstrip("\n")]
    while lines[-1] != "END":
        lines.append(f.readline().decode(errors="replace").rstrip("\n"))
    return "\n".join(lines[:-1])


def read_mem(s, f, pid, addr, length):
    out = bytearray()
    while length > 0:
        n = min(length, 1 << 20)
        data = command(s, f, f"read {pid} {addr:x} {n}")
        if isinstance(data, str):
            raise SystemExit(f"Lesefehler bei {addr:#x}: {data}")
        out += data
        addr += n
        length -= n
    return bytes(out)


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    ip, action = argv[1], argv[2]
    if action == "deploy":
        payload = open(argv[3], "rb").read()
        with socket.create_connection((ip, LOADER_PORT), timeout=10) as s:
            s.sendall(payload)
        print(f"{argv[3]} ({len(payload)} Byte) an {ip}:{LOADER_PORT} gesendet")
        return
    s, f = connect(ip)
    try:
        if action == "cmd":
            print(command(s, f, argv[3]))
        elif action == "help":
            print(command(s, f, "help"))
        elif action == "upload":
            pid, addr, data = int(argv[3]), int(argv[4], 16), open(argv[5], "rb").read()
            s.sendall(f"writebin {pid} {addr:x} {len(data)}\n".encode() + data)
            print(f.readline().decode(errors="replace").strip())
        elif action == "hexdump":
            pid, addr, n = int(argv[3]), int(argv[4], 16), int(argv[5], 0)
            data = read_mem(s, f, pid, addr, n)
            for i in range(0, len(data), 16):
                row = data[i:i + 16]
                print(f"{addr + i:012x}  {row.hex(' '):<48}  {''.join(chr(b) if 32 <= b < 127 else '.' for b in row)}")
        elif action == "dump":
            pid, addr, n, path = int(argv[3]), int(argv[4], 16), int(argv[5], 0), argv[6]
            data = read_mem(s, f, pid, addr, n)
            with open(path, "wb") as fh:
                fh.write(data)
            print(f"{len(data)} Byte nach {path}")
        else:
            raise SystemExit(__doc__)
    finally:
        s.close()


if __name__ == "__main__":
    main(sys.argv)
