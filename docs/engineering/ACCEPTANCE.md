# ACCEPTANCE.md — 验收清单（当前）

> 基线：`3de08a2`（2026-11-27）｜数字口径见 [PROJECT_MAP.md](PROJECT_MAP.md)｜本文性质：**验收（现状判据）**
>
> 用途：做完一批改动后，按这张表确认"能不能算完成"。✅ = 本机可验证；📱 = 必须真机。
> 历史验收记录（含已删除能力的验收项）留在 `archive/`，不要拿那些勾当现状。

## 1. 本机可验证（每次改代码都要过）

| # | 项 | 判据 | 命令 |
|---|---|---|---|
| 1 | PC 编译 | 退出码 0，无 warning | `scripts\build_pc.bat` |
| 2 | agentd 编译 | 退出码 0，`-Wall` 零告警 | `scripts\build_ndk.bat` |
| 3 | 单测 | 18 个可执行全绿 + 1 个 `-fsyntax-only` 通过 | `tests\unit\run_tests.bat` |
| 4 | 结构护栏 9 道 | 全部退出码 0（清单见 `PROJECT_MAP.md` §8） | 同上自动执行 |
| 5 | 工具面一致 | `schema N / session N` 且 N 相等 | `python tests\unit\check_dispatch_consistency.py` |
| 6 | 工具参数 | `ERR 0`（WARN 需逐条解释） | `python tests\unit\check_tool_params.py` |
| 7 | 驱动命令码三方同步 | `ko/` 头 = `ko/` 实现 = `agentd/driver.h`，已知分叉外无 ERR | `python tests\unit\check_kernel_cmd_sync.py` |
| 8 | KO 快照同步 | `185 source files identical` | `python scripts\check_ko_src_sync.py` |
| 9 | MCP 冒烟 | stdio 起真进程，`tools/list` 项数与 schema 一致 | `tests\regression\test_stdio_smoke.py` |

## 2. 必须真机（设备端改动才算闭环）

| # | 项 | 判据 |
|---|---|---|
| 1 | 驱动自检 | `gg_kernel_status` → `state=1 kernel-driver (rwproc33)`，`error` 空 |
| 2 | 全链路 itest | `deploy.ps1` → `run_itest.ps1` **ALL PASS** |
| 3 | 搜索 | 精确 / 区间 / AoB / 模糊 init+refine 各一条命中，数量与预期一致 |
| 4 | 读写 | `read_bytes` 读 ELF 头 `7f454c46`；`write` 后 `read` 回读一致 |
| 5 | 冻结 | 冻结后目标自增值被压住；解冻后恢复 |
| 6 | 区域快照 | dump → 值漂移 → restore → 读回相等 → 再漂移（证明真写回）→ 篡改文件被 FNV 拒 |
| 7 | 硬件断点 | `watch_set` → 触发 → `watch_poll` 有命中（含 pc/模块归属）→ `watch_clear` |
| 8 | 触摸 | `ghost_tap` 坐标落在目标按钮上，UI 有响应 |
| 9 | 会话守卫 | 目标被 kill 后 `read` 返回 `NO_SESSION`，不落到新进程上 |
| 10 | 未认证拒绝 | 不带 key 的 wire 连接调非 PING 命令 → `PERM` |

⚠️ **itest 用的是自带二进制（链 `driver.c`），它绿了不等于设备上的 agentd 是新版。**
判设备端行为前必须先 `deploy.ps1`。

## 3. 验收步骤（真机）

```powershell
# 1) 构建
scripts\build_pc.bat
scripts\build_ndk.bat

# 2) 部署（push / insmod / adb forward / 启动 agentd，自动拉 wire key 回写配置）
scripts\deploy.ps1

# 3) 驱动自检（任选其一）
build\pc\gg-ghost-mcp.exe --config configs\gg-ghost.json   # 再用 MCP 客户端调 gg_kernel_status
#   期望 state=1 kernel-driver (rwproc33)

# 4) 设备端引擎集成测试
powershell -ExecutionPolicy Bypass -File tests\integration\run_itest.ps1

# 5) 稳态复跑（冻结/回滚这类时序相关用例，连跑 5 轮）
1..5 | ForEach-Object { powershell -ExecutionPolicy Bypass -File tests\integration\run_itest.ps1 }
```

## 4. 不算完成的情况

- 只过了编译、没跑护栏 —— 结构错误（工具数不齐、schema 与 handler 不对应）在编译期查不出。
- 只过 itest、没重新部署 —— 验的是旧二进制。
- 只跑单轮 itest —— 冻结与回滚用例依赖时序，单轮绿不能代表稳定（判据已改确定性，仍建议 5 轮）。
- `benchmark.bat` 跑出"通过" —— 仓内无基准源码，它只会报错退出，别把报错当跳过。
