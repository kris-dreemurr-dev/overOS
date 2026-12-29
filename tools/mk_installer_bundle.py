#!/usr/bin/env python3
"""
mk_installer_bundle.py — упаковывает дерево файлов overOS в единый потоковый
архив OVR1 (/install/sysroot.ovr) для Live RAM Installer.

Каждый файл помечается битовой маской пакета:
  1 = PKG_CORE     (ядро, /etc, /drivers, /cmd/bin, /sys, /lib64, /usr/lib)
  2 = PKG_DESKTOP  (/desprogs/* кроме overGram и игр, /assets, /fonts)
  4 = PKG_OVERGRAM (/desprogs/overgram.elf, /cmd/bin/overgram.elf)
  8 = PKG_GAMES    (DOOM, Quake2, Quake3, overCraft)
"""
import os
import struct
import sys

PKG_CORE     = 1
PKG_DESKTOP  = 2
PKG_OVERGRAM = 4
PKG_GAMES    = 8
PKG_TELEGRAM = 16


def classify(rel_path: str) -> int:
    low = rel_path.lower()
    if "telegram.elf" in low or low.startswith("/usr/share/") or low.startswith("/etc/fonts/") or low == "/etc/resolv.conf":
        return PKG_TELEGRAM
    if low.startswith("/usr/lib/") and not low.endswith("/libc.so.6"):
        return PKG_TELEGRAM
    if "overgram" in low:
        return PKG_OVERGRAM
    if any(g in low for g in ("doom", "quake", "overcraft", "ovcraft")):
        return PKG_GAMES
    if low.startswith("/desprogs/") or low.startswith("/fonts/") or low.startswith("/images/"):
        return PKG_DESKTOP
    return PKG_CORE


def pack_dir(src_root: str, out_file: str):
    entries = []
    for root, dirs, files in os.walk(src_root):
        dirs.sort()
        files.sort()
        rel_dir = os.path.relpath(root, src_root)
        if rel_dir != ".":
            vdir = "/" + rel_dir.replace("\\", "/")
            entries.append((classify(vdir + "/"), 1, vdir, b""))
        for fn in files:
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, src_root).replace("\\", "/")
            vpath = "/" + rel
            with open(full, "rb") as f:
                data = f.read()
            entries.append((classify(vpath), 0, vpath, data))

    os.makedirs(os.path.dirname(out_file) or ".", exist_ok=True)
    with open(out_file, "wb") as out:
        out.write(struct.pack("<4sIII", b"OVR1", 1, len(entries), 0))
        for pkg, is_dir, vpath, data in entries:
            pb = vpath.encode("utf-8")
            out.write(struct.pack("<IIII", pkg, is_dir, len(pb), len(data)))
            out.write(pb)
            out.write(data)
    print(f"[mk_installer_bundle] Packed {len(entries)} entries -> {out_file} ({os.path.getsize(out_file) // 1024} KB)")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <sysroot_dir> <out_bundle.ovr>")
        sys.exit(1)
    pack_dir(sys.argv[1], sys.argv[2])
