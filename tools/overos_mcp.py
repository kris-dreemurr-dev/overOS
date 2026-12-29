#!/usr/bin/env python3
"""overos_mcp.py — MCP-сервер (JSON-RPC 2.0 over stdio) для управления ноутбуком overOS по LAN.
Инструменты:
  - laptop_ping        : проверка связи, IP, аптайм, счётчики пакетов
  - laptop_screenshot  : живой скриншот экрана ноутбука в PNG
  - laptop_ls          : список файлов в папке на ноутбуке
  - laptop_read_file   : чтение текстового файла/лога с ноутбука
  - laptop_write_file  : создание/изменение текстового файла на ноутбуке
  - laptop_push_file   : заливка локального файла (.prg/.drv/.ll/KERNEL.BIN) на ноутбук
  - laptop_exec        : выполнение команды на ноутбуке
  - laptop_reload_net  : горячая перезагрузка /drivers/net.drv на ноутбуке
"""
import sys
import os
import json
import subprocess
import tempfile

OVCTL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ovctl.py")
DEFAULT_IP = os.environ.get("OVEROS_IP", "192.168.0.100")

TOOLS = [
    {
        "name": "laptop_ping",
        "description": "Check live LAN connection to the overOS laptop (IP, uptime, rx/tx packets).",
        "inputSchema": {"type": "object", "properties": {"ip": {"type": "string"}}}
    },
    {
        "name": "laptop_screenshot",
        "description": "Capture a live framebuffer screenshot of the overOS laptop over LAN and save it as PNG.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "out_path": {"type": "string", "description": "Local PNG path to save screenshot"},
                "ip": {"type": "string"}
            }
        }
    },
    {
        "name": "laptop_ls",
        "description": "List files and directories at a given path on the overOS laptop.",
        "inputSchema": {
            "type": "object",
            "properties": {"path": {"type": "string"}, "ip": {"type": "string"}},
            "required": ["path"]
        }
    },
    {
        "name": "laptop_read_file",
        "description": "Read a text file or crash log (e.g. /home/kris/q2.log) from the overOS laptop.",
        "inputSchema": {
            "type": "object",
            "properties": {"path": {"type": "string"}, "ip": {"type": "string"}},
            "required": ["path"]
        }
    },
    {
        "name": "laptop_write_file",
        "description": "Write UTF-8 text content directly to a file on the overOS laptop.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "content": {"type": "string"},
                "ip": {"type": "string"}
            },
            "required": ["path", "content"]
        }
    },
    {
        "name": "laptop_push_file",
        "description": "Push any local binary/file (.prg, .drv, .ll, KERNEL.BIN) to the overOS laptop over LAN.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "local_path": {"type": "string"},
                "remote_path": {"type": "string"},
                "ip": {"type": "string"}
            },
            "required": ["local_path", "remote_path"]
        }
    },
    {
        "name": "laptop_exec",
        "description": "Execute a kernel/system command on the overOS laptop and return output.",
        "inputSchema": {
            "type": "object",
            "properties": {"command": {"type": "string"}, "ip": {"type": "string"}},
            "required": ["command"]
        }
    },
    {
        "name": "laptop_reload_net",
        "description": "Hot-reload /drivers/net.drv on the running overOS laptop without rebooting.",
        "inputSchema": {"type": "object", "properties": {"ip": {"type": "string"}}}
    }
]

def run_ovctl(ip, *args):
    cmd = ["python3", OVCTL, "--ip", ip, *args]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    out = (res.stdout or "") + (res.stderr or "")
    if res.returncode != 0:
        raise RuntimeError(out.strip() or f"ovctl exited with {res.returncode}")
    return out.strip()

def handle_tool(name, args):
    ip = args.get("ip") or DEFAULT_IP
    if name == "laptop_ping":
        return run_ovctl(ip, "ping")
    if name == "laptop_screenshot":
        out_path = args.get("out_path") or "/tmp/overos_laptop.png"
        msg = run_ovctl(ip, "screenshot", out_path)
        return f"{msg}\nSaved PNG: {out_path}"
    if name == "laptop_ls":
        return run_ovctl(ip, "ls", args["path"])
    if name == "laptop_read_file":
        return run_ovctl(ip, "cat", args["path"])
    if name == "laptop_write_file":
        with tempfile.NamedTemporaryFile("wb", delete=False) as tf:
            tf.write(args["content"].encode("utf-8"))
            tmp = tf.name
        try:
            return run_ovctl(ip, "push", tmp, args["path"])
        finally:
            os.unlink(tmp)
    if name == "laptop_push_file":
        return run_ovctl(ip, "push", args["local_path"], args["remote_path"])
    if name == "laptop_exec":
        return run_ovctl(ip, "exec", args["command"])
    if name == "laptop_reload_net":
        return run_ovctl(ip, "reload")
    raise ValueError(f"Unknown tool: {name}")

def send(obj):
    sys.stdout.write(json.dumps(obj, ensure_ascii=False) + "\n")
    sys.stdout.flush()

def main():
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except Exception:
            continue
        rid = req.get("id")
        method = req.get("method", "")
        params = req.get("params") or {}

        if method == "initialize":
            send({
                "jsonrpc": "2.0", "id": rid,
                "result": {
                    "protocolVersion": "2024-11-05",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "overos-laptop", "version": "1.0.0"}
                }
            })
        elif method == "notifications/initialized":
            continue
        elif method == "tools/list":
            send({"jsonrpc": "2.0", "id": rid, "result": {"tools": TOOLS}})
        elif method == "tools/call":
            tname = params.get("name", "")
            targs = params.get("arguments") or {}
            try:
                text = handle_tool(tname, targs)
                send({
                    "jsonrpc": "2.0", "id": rid,
                    "result": {"content": [{"type": "text", "text": text}]}
                })
            except Exception as e:
                send({
                    "jsonrpc": "2.0", "id": rid,
                    "result": {"isError": True, "content": [{"type": "text", "text": str(e)}]}
                })
        elif rid is not None:
            send({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": f"Method not found: {method}"}})

if __name__ == "__main__":
    main()
