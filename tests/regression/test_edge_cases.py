#!/usr/bin/env python3
"""test_edge_cases.py — 设备在/不在时，工具调用不能挂死

背景（2026-12-05）：没有设备时，任意工具调用会挂 30–45 秒才报错。原因是 server
把「adb 根本没有设备」和「device 在、agentd 正在重启」当成同一件事，一律退避重试。
修法是加 adb_device_present() 判定：无设备返回 -4 立刻失败，对外仍是 NO_DEVICE。
这里把三种状态固化成用例，防止退化。

用例：
  1. 无设备（serial 指向不存在的设备）  -> 立即失败，耗时 < 2s
  2. 设备在、agentd 停（需 --with-stop） -> 退避重试后失败，进程不崩
  3. 正常                                -> 成功，耗时 < 3s

用法:
  python tests/regression/test_edge_cases.py             # 1 和 3
  python tests/regression/test_edge_cases.py --with-stop # 加跑 2（会停/起 agentd）

退出码: 0=全部通过, 1=有失败, 2=前置不满足
"""
import argparse
import json
import os
import queue
import subprocess
import sys
import threading
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE = os.path.join(ROOT, "build", "pc", "gg-ghost-mcp.exe")
CFG_REAL = os.path.join(ROOT, "configs", "server.json")
TMP_DIR = os.path.join(ROOT, "build", "pc")

# 用例 1 的两条隔离：agent_port 指 discard，serial 指不存在的设备。
# 只改端口不够 —— server 连不上时会自己 `adb forward tcp:N`，把端口真的打通。
NO_SUCH_SERIAL = "nosuchdevice"

results = []


def check(name, ok, detail=""):
    results.append((name, ok, detail))
    print(("ok  : " if ok else "FAIL: ") + name + (("  -- " + detail) if detail else ""))


def adb(*args):
    return subprocess.run(["adb"] + list(args), capture_output=True,
                          text=True, encoding="utf-8", errors="replace")


def device_present():
    out = adb("devices").stdout or ""
    for line in out.splitlines():
        if line.rstrip().endswith("\tdevice"):
            return True
    return False


def agentd_running():
    r = adb("shell", "su -c 'ps -A 2>/dev/null | grep -c gdm'")
    txt = (r.stdout or "").strip().splitlines()
    try:
        return int(txt[-1]) > 0
    except (ValueError, IndexError):
        return False


def start_agentd():
    adb("shell", "su -c 'sh /data/adb/GG-Ghost/start_agentd.sh start'")
    time.sleep(3)


def stop_agentd():
    adb("shell", "su -c 'sh /data/adb/GG-Ghost/start_agentd.sh stop'")
    time.sleep(2)


def write_cfg(name, port, serial):
    with open(CFG_REAL, "r", encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["transport"] = "stdio"
    cfg["agent_port"] = port
    cfg["serial"] = serial
    path = os.path.join(TMP_DIR, name)
    os.makedirs(TMP_DIR, exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)
    return path


class C:
    def __init__(self, cfg):
        self.p = subprocess.Popen([EXE, "--config", cfg, "--transport", "stdio"],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, bufsize=1,
                                  encoding="utf-8", errors="replace")
        self.q = queue.Queue()
        self.err = []
        threading.Thread(target=lambda: [self.q.put(l.rstrip("\n")) for l in self.p.stdout],
                         daemon=True).start()
        # stderr 必须持续消费：PIPE 的缓冲区只有几十 KB，agentd 停的时候 server 会
        # 连续打印 reconnect 日志，写完缓冲区就阻塞在 fprintf 上 —— 整个进程卡死，
        # 表现为"工具调用 150 秒不返回"（2026-12-05 实测踩到，误诊了两轮）。
        threading.Thread(target=self._drain_err, daemon=True).start()
        self.seq = 0

    def _drain_err(self):
        for line in self.p.stderr:
            self.err.append(line.rstrip("\n"))
            if len(self.err) > 4000:
                del self.err[:2000]

    def send(self, obj):
        self.p.stdin.write(json.dumps(obj) + "\n")
        self.p.stdin.flush()

    def call(self, method, params=None, timeout=60):
        self.seq += 1
        req = {"jsonrpc": "2.0", "id": self.seq, "method": method}
        if params is not None:
            req["params"] = params
        self.send(req)
        end = time.time() + timeout
        while True:
            remain = end - time.time()
            if remain <= 0:
                raise TimeoutError("no response")
            try:
                line = self.q.get(timeout=remain)
            except queue.Empty:
                raise TimeoutError("no response")
            try:
                obj = json.loads(line)
            except ValueError:
                continue
            if obj.get("id") == self.seq:
                return obj

    def init(self):
        self.call("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                                 "clientInfo": {"name": "edge", "version": "0"}}, timeout=20)
        self.send({"jsonrpc": "2.0", "method": "notifications/initialized"})

    def kill(self):
        try:
            self.p.kill()
        except Exception:
            pass


def case_no_device():
    cfg = write_cfg("_edge_nodev.json", 9, NO_SUCH_SERIAL)
    c = C(cfg)
    try:
        c.init()
        t0 = time.time()
        try:
            r = c.call("tools/call", {"name": "memko_list_processes", "arguments": {}}, timeout=30)
            elapsed = time.time() - t0
            txt = json.dumps(r).upper()
            is_err = bool((r.get("result") or {}).get("isError")) or ("NO_DEVICE" in txt)
            check("no-device call returns an error", is_err, "%.2fs" % elapsed)
            check("no-device call fails fast (<2s)", elapsed < 2.0, "%.2fs" % elapsed)
        except TimeoutError:
            check("no-device call returns an error", False, "hung >30s")
            check("no-device call fails fast (<2s)", False, "hung")
        # 进程还活着
        check("server survived no-device call", c.p.poll() is None)
    finally:
        c.kill()


def case_normal():
    with open(CFG_REAL, "r", encoding="utf-8") as f:
        real = json.load(f)
    cfg = write_cfg("_edge_real.json", int(real.get("agent_port") or 34127),
                    real.get("serial") or "")
    c = C(cfg)
    try:
        c.init()
        t0 = time.time()
        r = c.call("tools/call", {"name": "memko_kernel_status", "arguments": {}}, timeout=60)
        elapsed = time.time() - t0
        ok = not (r.get("result") or {}).get("isError")
        check("normal call succeeds", ok, "%.2fs" % elapsed)
        check("normal call is fast (<3s)", elapsed < 3.0, "%.2fs" % elapsed)
    except TimeoutError:
        check("normal call succeeds", False, "timed out")
    finally:
        c.kill()


def case_agentd_down():
    with open(CFG_REAL, "r", encoding="utf-8") as f:
        real = json.load(f)
    cfg = write_cfg("_edge_nod.json", int(real.get("agent_port") or 34127),
                    real.get("serial") or "")
    stop_agentd()
    c = C(cfg)
    try:
        c.init()
        t0 = time.time()
        try:
            r = c.call("tools/call", {"name": "memko_kernel_status", "arguments": {}}, timeout=150)
            elapsed = time.time() - t0
            is_err = bool((r.get("result") or {}).get("isError"))
            # 关键：它必须"尝试过重试"（耗时明显长于正常），而不是像无设备那样秒失败
            check("agentd-down call returns an error", is_err, "%.1fs" % elapsed)
            check("agentd-down retries (takes >2s, P0-6 preserved)", elapsed > 2.0,
                  "%.1fs" % elapsed)
        except TimeoutError:
            check("agentd-down call returns an error", False, "hung >60s")
            check("agentd-down retries (takes >2s, P0-6 preserved)", False, "hung")
        check("server survived agentd-down call", c.p.poll() is None)
    finally:
        c.kill()
        start_agentd()
        check("agentd restarted after case", agentd_running())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--with-stop", action="store_true",
                    help="加跑 agentd 停/起用例（会中断设备上的 agentd）")
    args = ap.parse_args()

    if not os.path.isfile(EXE):
        print("[edge] FAIL: missing %s - run scripts\\build_pc.bat first" % EXE, file=sys.stderr)
        return 2
    if not os.path.isfile(CFG_REAL):
        print("[edge] FAIL: no configs/server.json - run deploy.ps1 first", file=sys.stderr)
        return 2

    print("=== edge cases: device present/absent ===")
    case_no_device()
    if args.with_stop:
        if not device_present():
            print("[edge] SKIP agentd-down case: no device attached")
        else:
            case_agentd_down()
    if device_present() and agentd_running():
        case_normal()
    else:
        print("[edge] SKIP normal case: device or agentd not available")

    bad = [r for r in results if not r[1]]
    print("")
    print("== %d passed, %d failed ==" % (len(results) - len(bad), len(bad)))
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
