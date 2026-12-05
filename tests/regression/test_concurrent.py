#!/usr/bin/env python3
"""test_concurrent.py — HTTP 传输下的并发安全性

DESIGN.md §4.1 说 HTTP 下 httplib 线程池会并发进 call_tool，所以会话级锁必须有；
§12.4 说长阻塞工具在 HTTP 下排队（上限 10s）。这两条此前只有文字，没有测过。

本脚本验证三件事：
  1. 并发调用不会让 server 崩（全部拿到响应）
  2. 响应不串号 —— 每个响应的 id 必须是它自己那个请求的 id
     （串号意味着某个线程读到了别的线程的响应，是锁失效的典型症状）
  3. 没有 5xx

用法:
  python tests/regression/test_concurrent.py [--n 16] [--rounds 3]
  前置：build\\pc\\gg-ghost-mcp.exe 存在；设备在线（否则工具调用返回错误，但
        那不是本脚本要判的事，只要求"有响应且 id 对得上"）

退出码: 0=通过, 1=失败, 2=前置不满足
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE = os.path.join(ROOT, "build", "pc", "gg-ghost-mcp.exe")
CFG_REAL = os.path.join(ROOT, "configs", "server.json")
PORT = 18788

errs = []


def free_port(p):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.settimeout(0.3)
        return s.connect_ex(("127.0.0.1", p)) != 0


def post(payload, timeout=60):
    req = urllib.request.Request(
        "http://127.0.0.1:%d/mcp" % PORT,
        data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read().decode("utf-8", "replace"))
    except Exception as e:
        return -1, {"_error": str(e)}


def one_call(i):
    """发一个带唯一 id 的调用，返回 (id, status, ok_id_matches, is_error)."""
    rid = 1000 + i
    st, body = post({"jsonrpc": "2.0", "id": rid, "method": "tools/call",
                     "params": {"name": "memko_kernel_status", "arguments": {}}})
    got = body.get("id")
    is_err = bool((body.get("result") or {}).get("isError")) if isinstance(body.get("result"), dict) else True
    return rid, st, (got == rid), is_err


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=16, help="并发数")
    ap.add_argument("--rounds", type=int, default=3, help="轮数")
    args = ap.parse_args()

    if not os.path.isfile(EXE):
        print("[conc] FAIL: missing %s - run scripts\\build_pc.bat first" % EXE, file=sys.stderr)
        return 2
    if not os.path.isfile(CFG_REAL):
        print("[conc] FAIL: no configs/server.json - run deploy.ps1 first", file=sys.stderr)
        return 2
    if not free_port(PORT):
        print("[conc] FAIL: port %d already in use" % PORT, file=sys.stderr)
        return 2

    with open(CFG_REAL, "r", encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["transport"] = "http"
    cfg["http_port"] = PORT
    tmp_cfg = os.path.join(ROOT, "build", "pc", "_conc.json")
    os.makedirs(os.path.dirname(tmp_cfg), exist_ok=True)
    with open(tmp_cfg, "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    proc = subprocess.Popen([EXE, "--config", tmp_cfg, "--transport", "http",
                             "--port", str(PORT)],
                            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                            text=True, encoding="utf-8", errors="replace")
    # stderr 必须消费，否则日志塞满管道会把 server 阻塞死在 fprintf 上
    log = []
    threading.Thread(target=lambda: [log.append(l) for l in proc.stderr], daemon=True).start()

    try:
        # 等就绪
        ready = False
        for _ in range(40):
            try:
                with urllib.request.urlopen("http://127.0.0.1:%d/healthz" % PORT, timeout=1) as r:
                    if r.status == 200:
                        ready = True
                        break
            except Exception:
                time.sleep(0.25)
        if not ready:
            print("[conc] FAIL: server did not become ready", file=sys.stderr)
            return 1

        # initialize 一次（HTTP 无状态，但走一遍保证协议层正常）
        post({"jsonrpc": "2.0", "id": 1, "method": "initialize",
              "params": {"protocolVersion": "2024-11-05", "capabilities": {},
                         "clientInfo": {"name": "conc", "version": "0"}}})

        bad_status = bad_id = bad_err = 0
        total = 0
        for r in range(args.rounds):
            t0 = time.time()
            with ThreadPoolExecutor(max_workers=args.n) as ex:
                futures = [ex.submit(one_call, r * args.n + i) for i in range(args.n)]
            results = [f.result() for f in futures]
            dt = time.time() - t0
            ok = sum(1 for (_, st, idok, _) in results if st == 200 and idok)
            bad_status += sum(1 for (_, st, _, _) in results if st != 200)
            bad_id += sum(1 for (_, _, idok, _) in results if not idok)
            print("round %d: %d/%d ok in %.2fs" % (r + 1, ok, args.n, dt))
            total += args.n

        alive = proc.poll() is None
        print("")
        print("total=%d  bad_status=%d  bad_id=%d  server_alive=%s"
              % (total, bad_status, bad_id, alive))
        fail = (bad_status > 0) or (bad_id > 0) or (not alive)
        if fail:
            print("[conc] FAIL - see counts above")
            return 1
        print("[conc] OK - concurrent calls all answered with matching ids")
        return 0
    finally:
        try:
            proc.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
