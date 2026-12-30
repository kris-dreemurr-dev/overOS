#!/usr/bin/env python3
"""ovctl.py — клиент удалённого управления ноутбуком overOS по LAN (UDP:9090, ovlink)"""
import socket
import struct
import sys
import os
import time
import zlib

PORT = 9090
DEFAULT_IP = os.environ.get("OVEROS_IP", "192.168.0.100")

OP_PING   = 1
OP_LS     = 2
OP_READ   = 3
OP_WBEGIN = 4
OP_WDATA  = 5
OP_WEND   = 6
OP_RM     = 7
OP_MKDIR  = 8
OP_EXEC   = 9
OP_RELOAD = 10
OP_FBINFO = 11
OP_FB2X   = 12
OP_FB1X   = 14
OP_DIAG   = 13

def save_png_rgb(path, w, h, rgb_bytes):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = bytearray()
    stride = w * 3
    for y in range(h):
        raw.append(0)
        raw.extend(rgb_bytes[y * stride:(y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)

_seq = 1

def rpc(sock, ip, op, arg1=0, data=b"", retries=6, timeout=0.6):
    global _seq
    seq = _seq
    _seq = (_seq + 1) & 0xFFFF
    pkt = struct.pack("<4sBBHII", b"OVLK", op, 0, seq, arg1, len(data)) + data
    sock.settimeout(timeout)
    for attempt in range(retries):
        sock.sendto(pkt, (ip, PORT))
        try:
            while True:
                raw, _ = sock.recvfrom(2048)
                if len(raw) < 16 or raw[:4] != b"OVLK":
                    continue
                _, rop, st, rseq, rarg1, rlen = struct.unpack("<4sBBHII", raw[:16])
                if rseq == seq and rop == op:
                    return st, rarg1, raw[16:16 + rlen]
        except socket.timeout:
            if attempt + 1 == retries:
                raise TimeoutError(f"Нет ответа от overOS ({ip}:{PORT}) на op={op}")

def main():
    args = sys.argv[1:]
    ip = DEFAULT_IP
    if len(args) >= 2 and args[0] == "--ip":
        ip = args[1]
        args = args[2:]

    if not args:
        print("Usage: ovctl.py [--ip 192.168.0.100] <ping|diag|ls|pull|cat|push|rm|mkdir|exec|reload> ...")
        sys.exit(1)

    cmd = args[0]
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    if cmd == "ping":
        t0 = time.time()
        st, _, data = rpc(sock, ip, OP_PING)
        dt = (time.time() - t0) * 1000.0
        print(f"[OK {dt:.1f} ms] {data.decode('utf-8', 'replace')}")

    elif cmd == "diag":
        status, _, data = rpc(sock, ip, OP_DIAG, retries=2, timeout=0.5)
        if status:
            sys.exit(f"diag unavailable (status={status}, requires matching kernel + net.drv v5)")
        print(data.decode("ascii", "replace"))

    elif cmd == "ls":
        path = args[1] if len(args) > 1 else "/"
        st, _, data = rpc(sock, ip, OP_LS, 0, path.encode())
        if st != 0:
            print(f"[ERR] ls {path} failed (status={st})")
            sys.exit(1)
        print(data.decode("utf-8", "replace"), end="")

    elif cmd in ("pull", "cat"):
        remote = args[1]
        local = args[2] if len(args) > 2 else None
        out = bytearray()
        off = 0
        total = None
        while True:
            st, tot, chunk = rpc(sock, ip, OP_READ, off, remote.encode())
            if st != 0:
                print(f"[ERR] read {remote} failed (status={st})")
                sys.exit(1)
            total = tot
            if not chunk:
                break
            out.extend(chunk)
            off += len(chunk)
            if off >= total:
                break
        if cmd == "cat" or local is None:
            sys.stdout.buffer.write(out)
        else:
            with open(local, "wb") as f:
                f.write(out)
            print(f"[OK] Скачано {len(out)} байт: {remote} -> {local}")

    elif cmd == "push":
        local, remote = args[1], args[2]
        with open(local, "rb") as f:
            blob = f.read()
        t0 = time.time()
        st, _, _ = rpc(sock, ip, OP_WBEGIN, len(blob), remote.encode())
        if st != 0:
            print(f"[ERR] WBEGIN failed (status={st})")
            sys.exit(1)
        off = 0
        while off < len(blob):
            chunk = blob[off:off + 1024]
            st, _, _ = rpc(sock, ip, OP_WDATA, off, chunk)
            if st != 0:
                print(f"[ERR] WDATA failed at {off} (status={st})")
                sys.exit(1)
            off += len(chunk)
        st, _, err_data = rpc(sock, ip, OP_WEND, 0, b"", timeout=15.0)
        if st != 0:
            msg = err_data.decode("utf-8", "replace") if err_data else ""
            print(f"[ERR] WEND (FAT32 write) failed (status={st}) {msg}")
            sys.exit(1)
        dt = time.time() - t0
        kb = len(blob) / 1024.0
        print(f"[OK] Залито {kb:.1f} КБ за {dt:.2f} с ({kb / max(dt, 0.01):.0f} КБ/с): {local} -> {remote}")

    elif cmd == "rm":
        st, _, _ = rpc(sock, ip, OP_RM, 0, args[1].encode())
        print("[OK] Удалено" if st == 0 else f"[ERR] status={st}")

    elif cmd == "mkdir":
        st, _, _ = rpc(sock, ip, OP_MKDIR, 0, args[1].encode())
        print("[OK] Папка создана" if st == 0 else f"[ERR] status={st}")

    elif cmd == "exec":
        line = " ".join(args[1:])
        st, _, data = rpc(sock, ip, OP_EXEC, 0, line.encode(), timeout=3.0)
        print(data.decode("utf-8", "replace"), end="")

    elif cmd == "reload":
        st, _, data = rpc(sock, ip, OP_RELOAD)
        print(f"[OK] {data.decode('utf-8', 'replace')}")

    elif cmd == "screenshot":
        full_res = "--full" in args[1:]
        pos_args = [a for a in args[1:] if a != "--full"]
        out_path = pos_args[0] if pos_args else "/tmp/overos_screen.png"
        t0 = time.time()
        st, _, info = rpc(sock, ip, OP_FBINFO)
        if st != 0 or len(info) < 16:
            print(f"[ERR] FBINFO failed (status={st})")
            sys.exit(1)
        w, h, w2, h2 = struct.unpack("<IIII", info[:16])
        if full_res:
            rw, rh, op_fb = w, h, OP_FB1X
        else:
            rw, rh, op_fb = w2, h2, OP_FB2X
        total_px = rw * rh
        rgb = bytearray(total_px * 3)
        px = 0
        while px < total_px:
            st, cnt, chunk_rgb = rpc(sock, ip, op_fb, px, b"", timeout=1.0)
            if st != 0 or cnt == 0:
                print(f"[ERR] FB failed at px={px} (status={st}, op={op_fb})")
                sys.exit(1)
            rgb[px * 3:(px + cnt) * 3] = chunk_rgb[:cnt * 3]
            px += cnt
        save_png_rgb(out_path, rw, rh, rgb)
        dt = time.time() - t0
        print(f"[OK] Скриншот {rw}x{rh} (экран {w}x{h}) снят за {dt:.2f} с -> {out_path}")

    else:
        print(f"Неизвестная команда: {cmd}")
        sys.exit(1)

if __name__ == "__main__":
    main()
