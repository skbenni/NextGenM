#!/usr/bin/env python3
"""Answers the launcher like the NextGenM payload does (ngm_ipc.h), with a
made-up server list, so preview_main.cpp can render every screen."""
import socket

servers = ["Leonida Roleplay   12/64   modded", "Vice City Freeroam   3/32", "LAN: Benni's server   1/8"]
sel, prompt, joined, polls = 0, False, False, 0

def view():
    out = ["title SERVERS", f"selected {sel}", "status " + ("Joining..." if joined else ""),
           "detail Lua scripts and 14 MB of files. Character names on.  Ping 23 ms"]
    if prompt:
        out.append("prompt 1 Password for your NextGenM account")
    out += ["line " + s for s in servers] + ["line Add server", "end"]
    return "\n".join(out) + "\n"

def status():
    global polls
    if not joined:
        return "status 0 0 0 0 0 0 0 \n"
    polls += 1
    done = min(polls, 9)
    return f"status 2 0 {done} 14 {done * 1000000} 14000000 0 Leonida Roleplay\n"

def answer(line):
    global sel, prompt, joined
    if line == "status":
        return status()
    if line == "view":
        return view()
    if line.startswith("key "):
        k = int(line[4:])
        if k == 0: sel = max(0, sel - 1)
        if k == 1: sel = min(len(servers), sel + 1)
        if k == 4: prompt = True
        if k == 2: joined = True
    if line.startswith("text ") or line == "cancel":
        prompt = False
    return "ok\n"

srv = socket.socket()
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", 27461))
srv.listen(1)
conn, _ = srv.accept()
buf = b""
while True:
    data = conn.recv(4096)
    if not data:
        break
    buf += data
    while b"\n" in buf:
        line, buf = buf.split(b"\n", 1)
        conn.sendall(answer(line.decode()).encode())
