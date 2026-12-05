#!/usr/bin/env python3
"""bench_mcp.py — 端到端延迟基准

测 PC server -> adb forward -> agentd -> KO 的**整条链**，也就是 AI 实际调一次
工具要等多久。设备侧单个函数的耗时不在本文范围（那是 tests/integration/lat_probe.py）。

第一版只测两组不需要 attach 的指标，理由：搜索/冻结/指针链都要先 attach 一个目标
进程，仓库里没有稳定的测试靶子，硬造一个会留下残留进程。缺口如实写在
docs/engineering/BENCH.md 的「已知缺口」一节，不假装测过。

用法:
  python tests/bench/bench_mcp.py [--iters N] [--out FILE]
  依赖：设备在线 + agentd 在跑 + adb forward 已建立（deploy.ps1 会建）

退出码: 0=跑完并有结果, 1=设备不可用, 2=参数错误
"""
import argparse
import json
import os
import queue
import statistics
import subprocess
import sys
import threading
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE = os.path.join(ROOT, "build", "pc", "gg-ghost-mcp.exe")
CFG_SRC = os.path.join(ROOT, "configs", "server.json")
CFG_TMP = os.path.join(ROOT, "build", "pc", "_bench.json")

# (工具名, 说明, 迭代次数默认值)
# 输出用英文：这个脚本会被 cmd（GBK）和 pwsh（UTF-8）两种终端调用，中文表头
# 在其中一边必然乱码。给人读的中文版在 docs/engineering/BENCH.md。
CASES = (
    ("memko_kernel_status", "driver round-trip (KO self-test each call)", 100),
    ("memko_list_processes", "process enum (reads /proc, no attach)", 20),
)


def write_cfg():
    with open(CFG_SRC, "r", encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["transport"] = "stdio"
    os.makedirs(os.path.dirname(CFG_TMP), exist_ok=True)
    with open(CFG_TMP, "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)


class Client:
    def __init__(self):
        self.proc = subprocess.Popen(
            [EXE, "--config", CFG_TMP, "--transport", "stdio"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1, encoding="utf-8", errors="replace")
        self.q = queue.Queue()
        self.err = []
        threading.Thread(target=self._reader, daemon=True).start()
        # stderr 必须持续消费：PIPE 缓冲区只有几十 KB，server 打满就阻塞在 fprintf 上，
        # 整个进程卡死，表现为"调用永不返回"。测试侧最容易犯的错就是这个。
        threading.Thread(target=self._drain_err, daemon=True).start()
        self.seq = 0

    def _drain_err(self):
        for line in self.proc.stderr:
            self.err.append(line.rstrip("\n"))
            if len(self.err) > 4000:
                del self.err[:2000]

    def _reader(self):
        for line in self.proc.stdout:
            self.q.put(line.rstrip("\n"))

    def call(self, method, params=None, timeout=120):
        self.seq += 1
        req = {"jsonrpc": "2.0", "id": self.seq, "method": method}
        if params is not None:
            req["params"] = params
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        deadline = time.time() + timeout
        while True:
            remain = deadline - time.time()
            if remain <= 0:
                raise TimeoutError("no response for %s" % method)
            try:
                line = self.q.get(timeout=remain)
            except queue.Empty:
                raise TimeoutError("no response for %s" % method)
            try:
                obj = json.loads(line)
            except ValueError:
                continue          # server 偶发日志混进 stdout，跳过
            if obj.get("id") == self.seq:
                return obj

    def close(self):
        try:
            self.proc.kill()
        except Exception:
            pass


def pct(vals, p):
    if not vals:
        return 0.0
    s = sorted(vals)
    k = min(len(s) - 1, max(0, int(round((p / 100.0) * (len(s) - 1)))))
    return s[k]


def run_case(c, tool, iters):
    lat = []
    last_err = ""
    ok = 0
    for _ in range(iters):
        t0 = time.time()
        try:
            r = c.call("tools/call", {"name": tool, "arguments": {}})
        except TimeoutError as e:
            last_err = str(e)
            break
        lat.append((time.time() - t0) * 1000.0)
        res = r.get("result") or {}
        if not res.get("isError"):
            ok += 1
        else:
            content = res.get("content") or [{}]
            last_err = str(content[0].get("text", ""))[:120]
    return {
        "n": len(lat),
        "ok": ok,
        "p50": pct(lat, 50),
        "p95": pct(lat, 95),
        "max": max(lat) if lat else 0.0,
        "mean": statistics.fmean(lat) if lat else 0.0,
        "err": last_err,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iters", type=int, default=0, help="覆盖默认迭代次数")
    ap.add_argument("--out", default="", help="把 Markdown 结果写到文件")
    args = ap.parse_args()

    if not os.path.isfile(EXE):
        print("[bench] FAIL: missing %s - run scripts\\build_pc.bat first" % EXE, file=sys.stderr)
        return 2
    if not os.path.isfile(CFG_SRC):
        print("[bench] FAIL: no configs/server.json - run deploy.ps1 first", file=sys.stderr)
        return 2

    write_cfg()
    c = Client()
    lines = []
    try:
        c.call("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                              "clientInfo": {"name": "bench", "version": "0"}}, timeout=20)
        c.proc.stdin.write(json.dumps({"jsonrpc": "2.0",
                                       "method": "notifications/initialized"}) + "\n")
        c.proc.stdin.flush()

        # 预热一次：第一次调用含建连 + adb forward，不该算进取样
        try:
            c.call("tools/call", {"name": "memko_kernel_status", "arguments": {}}, timeout=60)
        except TimeoutError:
            print("[bench] FAIL: 设备不可用（预热超时）——检查 adb devices / agentd",
                  file=sys.stderr)
            return 1

        hdr = "| tool | measures | n | ok | p50 | p95 | max | note |"
        sep = "|---|---|---:|---:|---:|---:|---:|---|"
        lines.append(hdr)
        lines.append(sep)
        for tool, desc, default_iters in CASES:
            iters = args.iters if args.iters > 0 else default_iters
            r = run_case(c, tool, iters)
            note = r["err"] if r["err"] else ""
            lines.append("| `%s` | %s | %d | %d | %.1f ms | %.1f ms | %.1f ms | %s |"
                         % (tool, desc, r["n"], r["ok"], r["p50"], r["p95"], r["max"], note))
    finally:
        c.close()

    out = "\n".join(lines)
    print(out)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(out + "\n")
        print("\n[bench] results written to %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
