#!/usr/bin/env python3
"""e2e_watch.py — agentd 端到端回归（MCP 层全链路）

走用户实际链路：stdio MCP（initialize → tools/call）→ server → wire → 设备
agentd → KO 驱动。覆盖今天改动过的面：多断点并存/按址清除（watch 8 槽）、
module 搜索默认 REGION_ALL、节点打开（attach 即打开 /proc/<key>）。

前置：
  - 设备 root、两 KO 已加载（ko-boot.log rc=0）
  - agentd 在跑：su -c sh /data/adb/GG-Ghost/start_agentd.sh start
  - watchtest 已推 /data/local/tmp/watchtest（tests/watchtest.c 编译）

用法：
  python tests/regression/e2e_watch.py [--serial 134d2f8] [--keep-watchtest]
"""
import argparse
import json
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
EXE = os.path.join(ROOT, "build", "pc", "gg-ghost-mcp.exe")
CFG_JSON = os.path.join(ROOT, "configs", "server.json")

PASS = 0
FAIL = 0


def ok(cond, tag, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("[PASS] %s %s" % (tag, detail))
    else:
        FAIL += 1
        print("[FAIL] %s %s" % (tag, detail))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default="134d2f8")
    ap.add_argument("--keep-watchtest", action="store_true",
                    help="结束时不停 watchtest")
    a = ap.parse_args()

    # 1. 端口转发 + 启动 watchtest
    subprocess.run(["adb", "-s", a.serial, "forward", "tcp:34127", "tcp:34127"],
                   check=True, capture_output=True)
    wt = subprocess.Popen(
        ["adb", "-s", a.serial, "shell", "su -c /data/local/tmp/watchtest 90"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, encoding="utf-8", errors="replace")
    line1 = wt.stdout.readline().strip()
    line2 = wt.stdout.readline().strip()
    print("watchtest:", line1, "|", line2)
    # WATCHTEST pid=<pid> addr=0x... / WATCHTEST addr2=0x... addr3=0x...
    pid = int(line1.split("pid=")[1].split()[0])
    addr1 = line1.split("addr=0x")[1].split()[0]
    addr2 = line2.split("addr2=0x")[1].split()[0]
    addr3 = line2.split("addr3=0x")[1].split()[0]
    addrs = [addr1, addr2, addr3]

    # 2. MCP 层（wire_key 从 configs/server.json 读，与 deploy.ps1 写入路径一致）
    key = ""
    if os.path.exists(CFG_JSON):
        try:
            key = json.load(open(CFG_JSON, encoding="utf-8")).get("wire_key", "")
        except (json.JSONDecodeError, OSError):
            key = ""
    cfg = {
        "transport": "stdio", "adb": "adb", "serial": a.serial,
        "agent_port": 34127, "safe_mode": False, "shell_enabled": False,
        "result_cap": 100000, "export_dir": os.path.join(ROOT, "exports"),
        "max_save_bytes": 268435456, "wire_key": key,
    }
    import tempfile
    tmp = tempfile.mkdtemp(prefix="ggmcp-e2e-")
    cfg_path = os.path.join(tmp, "config.json")
    with open(cfg_path, "w", encoding="utf-8") as f:
        json.dump(cfg, f)

    p = subprocess.Popen([EXE, "--config", cfg_path, "--transport", "stdio"],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, text=True, encoding="utf-8",
                         errors="replace", bufsize=1)

    def send(obj):
        p.stdin.write(json.dumps(obj, ensure_ascii=False) + "\n")
        p.stdin.flush()

    def call(rid, name, args):
        send({"jsonrpc": "2.0", "id": rid, "method": "tools/call",
              "params": {"name": name, "arguments": args}})
        for _ in range(300):
            line = p.stdout.readline()
            if not line:
                time.sleep(0.05)
                continue
            try:
                resp = json.loads(line)
            except json.JSONDecodeError:
                continue
            if resp.get("id") != rid:
                continue
            if "error" in resp:
                return {"__error__": resp["error"]}
            content = resp.get("result", {}).get("content", [])
            if not content:
                return {}
            try:
                return json.loads(content[0]["text"])
            except (KeyError, json.JSONDecodeError):
                return {"__raw__": content[0].get("text", "")[:300]}

    send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
          "params": {"protocolVersion": "2024-11-05", "capabilities": {},
                     "clientInfo": {"name": "e2e", "version": "0"}}})
    p.stdout.readline()
    send({"jsonrpc": "2.0", "method": "notifications/initialized"})
    time.sleep(0.2)

    r = call(2, "memko_kernel_status", {})
    ok("__error__" not in r and not r.get("degraded", False),
       "kernel_status", json.dumps(r, ensure_ascii=False)[:160])

    r = call(3, "memko_attach", {"pid": pid})
    ok("__error__" not in r, "attach pid=%d" % pid,
       json.dumps(r, ensure_ascii=False)[:160])

    # 3. 三断点并存
    for i, ad in enumerate(addrs):
        r = call(10 + i, "memko_watch_set", {"addr": "0x" + ad})
        bps = r.get("breakpoints", [])
        ok(len(bps) == i + 1, "watch_set #%d" % (i + 1),
           "breakpoints=%d" % len(bps))

    time.sleep(3)
    r = call(20, "memko_watch_poll", {})
    hits = r.get("list", [])
    if hits:
        print("poll#1 首条原始:", json.dumps(hits[0], ensure_ascii=False)[:400])
    per = {}
    for h in hits:
        a_ = h.get("bp_addr") or h.get("addr") or ""
        per[a_] = per.get(a_, 0) + 1
    ok(len(per) == 3, "poll 三地址各自命中",
       json.dumps(per, ensure_ascii=False)[:200])

    # 4. 按址清除一个，其余两个继续命中
    r = call(21, "memko_watch_clear", {"addr": "0x" + addr2})
    print("clear 返回:", json.dumps(r, ensure_ascii=False)[:200])
    time.sleep(2)
    r = call(22, "memko_watch_poll", {})
    hits = r.get("list", [])
    if hits:
        print("poll#2 首条原始:", json.dumps(hits[0], ensure_ascii=False)[:400])
    per = {}
    for h in hits:
        a_ = h.get("bp_addr") or h.get("addr") or ""
        per[a_] = per.get(a_, 0) + 1
    ok(len(per) == 2 and addr2 not in per, "clear 后剩两地址命中",
       json.dumps(per, ensure_ascii=False)[:200])

    # 5. module 搜索（修复后默认 REGION_ALL）
    r = call(30, "memko_search",
             {"value": "WATCHTEST", "type": "bytes", "encoding": "utf-8",
              "substring": True, "module": "watchtest"})
    print("search 原始:", json.dumps(r, ensure_ascii=False)[:600])
    cnt = r.get("count", 0)
    ok(cnt > 0 and not r.get("degraded", False),
       "search module=watchtest", "count=%d" % cnt)

    call(40, "memko_detach", {})
    p.stdin.close()
    try:
        p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill()

    if not a.keep_watchtest:
        subprocess.run(["adb", "-s", a.serial, "shell",
                        "su -c pkill -f /data/local/tmp/watchtest"],
                       capture_output=True)

    print("\n=== E2E: PASS=%d FAIL=%d ===" % (PASS, FAIL))
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
