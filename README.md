# GG-MCP · GameGuardian MCP Server

内核驱动式内存修改服务：PC 上的 AI agent 通过 MCP 工具直接读写安卓游戏进程内存。
链路是 `MCP client → gg-ghost-mcp → adb forward → gg-agentd → 内核模块`，
不 attach 目标进程、不 hook syscall、没有用户态降级。

## 构建

```bat
cd scripts
build_all.bat            :: PC + Android + 两个 KO
build_all.bat pc         :: 只建 PC 端（没装 NDK 时用这个）
build_ko.bat [all|rw|brk|release]
```

产物：`build\pc\gg-ghost-mcp.exe`、`build\agentd\gg-agentd`、
`build\ko_built\rw-driver_*.ko` / `brk-driver_*.ko`、`build\GG-release.sh`（release 目标）。

KO 必须在 WSL 里用设备 config 编，`build_ko.bat` 会自动进 WSL 并跑布局校验；
配置漂移会直接 `GG_LAYOUT mismatch` 退出，编不出能读错字段的模块。

## 部署与运行

```powershell
cd scripts
powershell -ExecutionPolicy Bypass -File deploy.ps1   # 推 agentd + 两个 KO，拉回 wire key
build\pc\gg-ghost-mcp.exe --config configs\server.json
```

`configs\server.json` 由 `deploy.ps1` 生成（含设备 wire key），**不入库**；
模板是 `configs\server.example.json`。

## 测试

```bat
tests\unit\run_tests.bat              :: 单测 + 结构护栏（道数见 PROJECT_MAP），PC 上可全跑
tests\integration\run_itest.ps1       :: 真机（需已 root 设备 + adb + 已部署）
scripts\test_all.bat                  :: 全部；缺 NDK/设备/基准源码时明确 SKIP
```

`run_tests.bat` 找不到 python 会直接失败——护栏不允许静默跳过。
确需跳过请显式 `set GG_SKIP_GUARDRAILS=1`。
`scripts\benchmark.bat` 目前会报错退出：仓内没有基准源码。

## 目录

```
agentd/   设备端（C, NDK arm64, root）：搜索/读写/冻结/监视/驱动对接
server/   PC 端（C++17）：MCP 协议、会话、wire 客户端
ko/       内核模块源码快照（rw_driver 内存 / brk_driver 断点）
shared/   wire 协议唯一事实源（wire_protocol.h）
tests/    unit / integration / regression
scripts/  构建、部署、测试、KO 同步与校验
docs/     engineering/ 活跃文档；archive/ 历史归档
```

内核模块的工作副本在 `build/rwProcMem33/`（上游克隆，不入库），入库的是
`ko/rw-driver/` 与 `ko/brk-driver/` 快照。改完工作副本要 `python scripts/sync_ko_src.py .` 回写，
否则 `run_tests.bat` 的快照护栏会失败。

文档入口：`docs/README.md`。改代码前按主题读 `AGENTS.md` 与三个分册。
