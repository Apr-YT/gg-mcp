# ARCHITECTURE.md — 组件划分与数据流

> 基线：`3de08a2`（2026-11-27）｜数字口径见 [PROJECT_MAP.md](PROJECT_MAP.md)｜本文性质：**现状（架构视图）**
>
> 分工：本文讲**有哪些组件、怎么串起来**；跨组件的约定与不变量在
> [DESIGN.md](DESIGN.md)；字段与命令码在 [PROTOCOL.md](PROTOCOL.md)。
> 行数、工具数一律不在这里重复，避免三处漂移。

## 1. 三层四组件

| 组件 | 位置 | 语言 | 职责 |
|---|---|---|---|
| `gg-ghost-mcp` | PC（Windows） | C++17 | MCP 协议面（stdio / HTTP）、62 个工具、会话锁、adb forward 管理 |
| `gg-ui` | PC（Windows） | C++17 + imgui | 人工搜索前端；**直接链 `Session::call_tool`**，不走 MCP 传输 |
| `gg-agentd` | 设备（root） | C（NDK arm64） | rwproc33 通道对接、进程/maps、搜索/冻结/监视引擎 |
| KO 模块 | 设备内核 | C | `rwNova33`（内存读写 + GG-TOUCH）/ `rwNova`（硬件断点） |

`gg-ui` 与 `gg-ghost-mcp` 是**两个进程，同一条下游链路**：都通过 wire 协议连 agentd。
agentd 的引擎是全局单例，所以两者看到的是同一个 attach 目标与同一份结果集 —— 这正是
"UI ↔ AI 联动"能几乎零成本实现的原因（见 `GG_UI.md`）。

## 2. 端到端链路

```
AI client ──MCP(JSON-RPC)──▶ gg-ghost-mcp ─┐
                                           ├─ wire 20B 帧 + JSON ─▶ adb forward tcp:34127
人工操作 ──imgui──▶ gg-ui ──Session::call──┘                              │
                                                                          ▼
                                                                     gg-agentd
                                                                          │ 33B 头 + read()
                                                                          ▼
                                              /proc/<key>/<key>（或匿名 fd + mmap 环）
                                                                          │
                                                                          ▼
                                                    rwNova33 / rwNova（页表遍历直读物理内存）
```

- **MCP 层**：JSON-RPC 2.0（initialize / tools/list / tools/call / ping，支持批量数组）。
  stdio 用换行分隔 JSON；HTTP 用 `POST /mcp`。
- **wire 层**：20 字节头 `{magic,ver,cmd,seq,flags,payload_len}` + JSON 负载。
  请求 `{"p":{}}`、响应 `{"r":{}}`、错误 `{"e":{code,message}}`。定义见
  `shared/wire_protocol.h`（双端唯一事实源）。
- **驱动层**：33 字节请求头 + 数据区，`read()` 一次完成"提交请求 + 收回结果"。
  详见 [PROTOCOL.md](PROTOCOL.md) §2。

负载混淆是**自适应**的：PC 端收到首个带 `GGWF_ENC` 的响应后才开始给请求加 XOR 混淆，
所以新 server 对旧 agentd（不混淆）仍然可用。`enc_on_` 属连接级状态，重连即归零。

## 3. KO 加载与 agentd 解耦

加载由部署脚本负责，agentd **不做 insmod**（模块 `hide_by_default`，重复 insmod 会 EEXIST）：

```
install_ko.sh（部署时执行，su -c）
1. uname -r 截出 x.y.z
2. 只 insmod 文件名版本号与之完全相等的那份（<module>_<x.y.z>.ko）
3. SELinux 仅加载期间临时 permissive，结束立即恢复 enforcing
4. /proc/modules 里 grep 不到属正常；重复 insmod 的 EEXIST 视为已加载

agentd 启动
1. 按 --rwproc-key / --rwproc-bp-key open /proc/<key>/<key>
   （key 为空时扫描 /proc 找「目录名 == 内文件名」的节点；节点隐藏时扫不到，必须显式给 key）
2. CMD_INIT_DEVICE_INFO（必须首个命令）
3. driver_self_test：open 自身 + 回环读静态变量 → 通过则 state=ST_DRIVER
```

**判"驱动好不好"别看 `/proc/modules`**：模块开了隐藏后那里查不到名字，驱动也可能被改名成
`apr_dlkm` 之类。唯一判据是 agentd 的节点自检 + 一次真实 attach 读写。

## 4. 引擎职责划分（关键决策）

**搜索 / refine / 结果集 / 冻结 / 区域快照全在 agentd 内完成。** 理由：多 GB 内存扫描若跨
wire 流式传输会拖垮链路（USB 实测约 2.8MB/s）；设备端做位图 + 快照，PC 只发命令、收摘要。

- 精确/区间/AoB：256KB 分块 + 4 worker 按 region 分片，跨块留 carry。
- 模糊搜索：`unknown_init` 全置候选 + 256MB 快照；`refine` 逐元素比较收缩位图，候选足够
  少时物化。
- 冻结：独立线程每 100ms 写回，失败条目自动停写。
- 区域快照：落盘在设备端（`/data/adb/GG-Ghost/dumps/`），大区域不走 wire。
- 会话：单目标进程，引擎操作经 `g_eng.mtx` 串行化。

## 5. 已删除的链路（现状不再支持）

| 链路 | 删除时间 | 原因摘要 | 详情 |
|---|---|---|---|
| GG 核心注入（`lib5_stub` + `libKernelGg.so`，hook syscall 270） | 2026-10-21 | 实测从未成功；唯一会改写用户 `lib5.so` 的动作；主链路不需要 GG 本体 | `DRIVER_MATRIX.md` §4 |
| hook / dev / qx 三型驱动后端 | 2026-10-21 | 三型都没有可用 KO、从未在真机执行；hook 型自检是假阳性 | `DRIVER_MATRIX.md` §4 与 `PROTOCOL.md` §2.4 |
| 事件广播子系统（`events.c` / `last_resp.h` / 订阅者注册表） | 2026-10-23 | 唯一消费方（悬浮窗）已下线；广播持锁发送造成连接阻塞 | `archive/CHANGELOG_CLOSED.md` |

wire 命令码 28/29/37/38/39 作为**占位**保留（删掉会让后续命令码前移，与已部署的 agentd
错位），调用返回明确的 `BAD_REQUEST`。

## 6. 部署物与运行时文件

| 位置 | 内容 |
|---|---|
| 设备 `/data/adb/GG-Ghost/` | `gg-agentd`、`wire.key`（0600）、`dumps/`、`freezes/`、`results/` |
| 设备 `/data/local/tmp/ggmcp/` | 部署中转（`deploy.ps1` 生成 `install_ko.sh` / `start_agentd.sh`） |
| PC `configs/gg-ghost.json` | 运行配置（**部署生成物、不入库**；模板 `gg-ghost.example.json`） |
| PC `build/gg-shared/` | UI ↔ AI 共享文件（`context.json` / `cmd.json`），运行时产物 |

`safe_mode` 在配置里，默认开启只读；破坏性命令清单见 `DESIGN.md` §8。
