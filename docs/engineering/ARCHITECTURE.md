# ARCHITECTURE.md — 组件划分与数据流

> 本文讲**有哪些组件、怎么串**；跨组件的不变量在 [DESIGN.md](DESIGN.md)，
> 字段与命令码在 [PROTOCOL.md](PROTOCOL.md)，行数与工具数只在 [PROJECT_MAP.md](PROJECT_MAP.md)。

## 1. 三层四组件

| 组件 | 位置 | 语言 | 职责 |
|---|---|---|---|
| `memko-mcp` | PC（Windows） | C++17 | MCP 协议面（stdio / HTTP）、63 个工具、会话锁、adb forward |
| `memko-ui` | PC（Windows） | C++17 + imgui | 人工搜索前端；**直接链 `Session::call_tool`**，不走 MCP 传输 |
| `memko-agentd` | 设备（root） | C（NDK arm64） | 驱动通道对接、进程/maps、搜索/冻结/监视引擎 |
| KO 模块 | 设备内核 | C | `rw-driver`（内存读写 + GG-TOUCH）/ `brk-driver`（硬件断点） |

`memko-ui` 与 `memko-mcp` 是**两个进程、同一条下游链路**，都通过 wire 连 agentd。
agentd 的引擎是全局单例，所以两者看到同一个 attach 目标与同一份结果集——
这正是"UI ↔ AI 联动"几乎零成本的原因（见 `GG_UI.md`），也是"不能各看各的进程"的原因。

## 2. 端到端链路

```
AI client ──MCP(JSON-RPC)──▶ memko-mcp ─┐
                                           ├─ wire 20B 帧 + JSON ─▶ adb forward tcp:34127
人工操作 ──imgui──▶ memko-ui ──Session::call──┘                              │
                                                                          ▼
                                                                     memko-agentd
                                                                          │ ioctl / read
                                                                          ▼
                                                        rw-driver / brk-driver
                                                     （页表遍历直读物理内存，不 attach 目标）
```

- **MCP 层**：JSON-RPC 2.0（initialize / tools/list / tools/call / ping，支持批量）。
  stdio 按行分隔 JSON；HTTP 走 `POST /mcp`。
- **wire 层**：20B 头 `{magic,ver,cmd,seq,flags,payload_len}` + JSON 负载。
  请求 `{"p":{}}`、响应 `{"r":{}}`、错误 `{"e":{code,message}}`。
- **驱动层**：33B 请求头 + 数据区，一次 IO 完成"提交请求 + 收回结果"。
  内存模块 attach 后升级为匿名 inode fd，走 `ioctl(fd, 总长, buf)`；拿不到就退回 proc read。

负载混淆是**自适应**的：PC 端收到首个带 `GGWF_ENC` 的响应后才给请求加 XOR，
所以新 server 对旧 agentd 仍可用。`enc_on_` 是连接级状态，重连即归零。

## 3. KO 加载与 agentd 解耦

加载由部署脚本负责，agentd **不做 insmod**（模块隐藏，重复 insmod 会 EEXIST）：

```
install_ko.sh（部署时执行，su -c）
1. uname -r 截出 x.y.z，只 insmod 文件名版本与之相等的那份
2. SELinux 仅加载期间临时 permissive，结束立即恢复 enforcing
3. /proc/modules 里 grep 不到属正常；重复 insmod 的 EEXIST 视为已加载

agentd 启动
1. 按 NK_MEM / NK_BRK（agentd.conf，旧键名前缀兼容）open /proc/<key>/<key>
   ---- key 由 insmod proc_key=<hex> 传入，不是编译期常量
2. INIT_DEVICE_INFO（必须首个命令）
3. driver_self_test：open 自身 + 回环读写静态变量 → 通过则 state=ST_DRIVER
4. 尝试升级匿名通道（两个模块各一次），拿到则关掉 proc fd
```

**判"驱动好不好"别看 `/proc/modules`**：模块隐藏后那里查不到名字。
唯一判据是 `memko_kernel_status` 的自检状态加一次真实 attach 读写。

## 4. 引擎职责划分

**搜索 / refine / 结果集 / 冻结 / 区域快照全在 agentd 内完成。** 理由：多 GB 扫描若跨 wire
流式传输会拖垮链路（USB 实测约 2.8MB/s）；设备端做位图 + 快照，PC 只发命令、收摘要。

- 精确/区间/AoB：256KB 分块 + 4 worker 按 region 分片，跨块留 carry。
- 模糊搜索：`unknown_init` 全置候选 + 256MB 快照；`refine` 逐元素比较收缩位图，候选够少时物化。
- 冻结：独立线程每 100ms 回写，失败条目自动停写。
- 区域快照：落盘在设备端（`/data/adb/memko/dumps/`），大区域不走 wire。
- 会话：单目标进程，操作经 `g_eng.mtx` 串行化。

## 5. 已删除的链路

| 链路 | 时间 | 原因 |
|---|---|---|
| GG 核心注入（`lib5_stub` + `libKernelGg.so`，hook syscall 270） | 2026-10-21 | 实测从未成功；唯一会改写用户 `lib5.so` 的动作；主链路不需要 GG 本体 |
| hook / dev / qx 三型驱动后端 | 2026-10-21 | 三型都没有可用 KO、从未真机执行；hook 型自检是假阳性 |
| 事件广播（`events.c` / `last_resp.h` / 订阅者注册表） | 2026-10-23 | 唯一消费方（悬浮窗）已下线；广播持锁发送造成连接阻塞 |

wire 命令码 28/29/37/38/39 作为**占位**保留（删掉会让后续命令码前移，与已部署的 agentd
错位），调用返回明确的 `BAD_REQUEST`。

## 6. 部署物与运行时文件

| 位置 | 内容 |
|---|---|
| 设备 `/data/adb/memko/` | `memko-agentd`、`agentd.conf`（含两把驱动 key，0600）、`wire.key`、`dumps/`、`freezes/`、`results/` |
| 设备 `/data/local/tmp/ggmcp/` | 部署中转（`deploy.ps1` 生成 `install_ko.sh` / `start_agentd.sh`） |
| PC `configs/server.json` | 运行配置（**部署生成物、不入库**；模板 `server.example.json`） |
| PC `configs/agentd.local.conf` | 驱动 key 副本，只给 key 明文护栏读，**不入库** |
| PC `build/gg-shared/` | UI ↔ AI 共享文件（`context.json` / `cmd.json` / `cmd_result.json`） |
| 发布包 `build/GG-release.sh` | 两个 KO + `install_ko.sh` + `agentd.conf`，`build_ko.bat release` 生成 |

`safe_mode` 在配置里，默认开启只读；破坏性命令清单见 `DESIGN.md` §8。
