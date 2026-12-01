# GG-MCP 文档索引

> 基线：`3de08a2`（2026-11-27）｜数字口径见 [engineering/PROJECT_MAP.md](engineering/PROJECT_MAP.md)｜本文性质：**索引**

四层：`engineering/`（活跃工程文档）、`reference/`（外部技术参考）、`research/`（逆向笔记）、
`archive/`（历史归档，**不再维护**）。

> **现状数字只在 `PROJECT_MAP.md` 一处维护**（62 个工具 / 57 个 `GGCMD_` 枚举项，含哨兵
> `GGCMD_MAX` 即 56 条命令值、其中 5 条已删占位、有效 51 / 19 个单测源 = 18 可执行 + 1 个
> `-fsyntax-only` / 9 道结构护栏 / 两端均可本机编译 / 真机 itest 2026-11-27 连跑 5 轮、
> 每轮 67 条断言全绿）。其他文档只写"见 PROJECT_MAP"，不重复计数。
> 归档区里的数字是当时的，不当现状用。

> ⚠️ `research/` 下的逆向研究笔记**仅限本仓内部使用，不外发**。

## 查什么读哪篇（先看这张）

| 我想知道 | 读这篇 |
|---|---|
| 现在有哪些模块、多少行、什么能跑 | [PROJECT_MAP.md](engineering/PROJECT_MAP.md) |
| 各组件怎么串起来、链路怎么走 | [ARCHITECTURE.md](engineering/ARCHITECTURE.md) |
| 为什么这么设计、有哪些不变量 | [DESIGN.md](engineering/DESIGN.md) |
| wire 帧 / 命令码 / 驱动 33B 头协议 | [PROTOCOL.md](engineering/PROTOCOL.md) |
| 驱动到底好不好、哪个 .ko 能用 | [DRIVER_MATRIX.md](engineering/DRIVER_MATRIX.md) |
| 改完算不算完成、怎么验 | [ACCEPTANCE.md](engineering/ACCEPTANCE.md) |
| 下一步做什么 | [BACKLOG.md](engineering/BACKLOG.md) |
| 换机器怎么把 agentd 编出来 | [TOOLCHAIN.md](engineering/TOOLCHAIN.md) |
| 怎么直接从设备扒内存数据（不走 MCP） | [DEVICE_PROBE.md](engineering/DEVICE_PROBE.md) |
| 触摸注入怎么接的 | [GG-GHOST.md](engineering/GG-GHOST.md) |
| PC 搜索界面怎么用/怎么改 | [GG_UI.md](engineering/GG_UI.md) |
| 指针链怎么搜、有什么限制 | [POINTER_PATH.md](engineering/POINTER_PATH.md) |
| UE4 对象/坐标怎么定位 | [UE4_REFLECTION.md](engineering/UE4_REFLECTION.md) + [reference/UE4_ESP_TECH.md](reference/UE4_ESP_TECH.md) |
| 某次改动当时怎么想的 | `archive/`（尤其 [DELIVERY_LOG_2026H2.md](archive/DELIVERY_LOG_2026H2.md)） |

## 活跃工程文档（`engineering/`，12 篇）

**现状类** —— 事实必须准，数字只写在 `PROJECT_MAP.md`：

| 文件 | 用途 |
|---|---|
| [PROJECT_MAP.md](engineering/PROJECT_MAP.md) | **现状唯一入口**：进程边界、通信链路、各模块行数、62 工具面、驱动命令项、构建/测试能力、当前债务。 |
| [ARCHITECTURE.md](engineering/ARCHITECTURE.md) | 组件划分与数据流；三层四组件、端到端链路、KO 加载解耦、已删链路清单、部署物。 |
| [DESIGN.md](engineering/DESIGN.md) | **跨组件约定与不变量**：信任边界、失败语义七态、并发与锁层级、会话身份 (pid,starttime)、单帧上限、安全分层、限额表、改动同步清单。 |
| [PROTOCOL.md](engineering/PROTOCOL.md) | wire 协议（20B 头 + JSON + AUTH + 分片）与 rwproc33 驱动协议（33B 头、两组命令码、命中条目 312B、命令码基准探测）。 |
| [ACCEPTANCE.md](engineering/ACCEPTANCE.md) | 验收清单：本机 9 项 + 真机 10 项，以及"不算完成"的四种情况。 |
| [DRIVER_MATRIX.md](engineering/DRIVER_MATRIX.md) | 驱动能力矩阵：状态值、工具×驱动依赖、hwbp 修复全过程、**§8 KO 版本谱系（哪个 .ko 能用）**。 |
| [TOOLCHAIN.md](engineering/TOOLCHAIN.md) | 工具链实况（NDK r30 / capstone 5.0.1 / MinGW）与 KO 构建链（**§7，以它为准**）。 |

**设计与专项类**：

| 文件 | 用途 |
|---|---|
| [BACKLOG.md](engineering/BACKLOG.md) | **未闭环待办**（P1 三条 / P2 两条）+ 明确不做 + 性能基线。已完成的历史在归档日志里。 |
| [GG-GHOST.md](engineering/GG-GHOST.md) | 内核虚拟触摸注入（`gg-ghost` input 设备 + proc 注入协议 + ACE 伪装措施）。§9 起是历史部署记录。 |
| [GG_UI.md](engineering/GG_UI.md) | PC 侧搜索界面（imgui + Win32 + D3D11）：异步队列、分页、批量写入、与 AI 联动的两条文件通道。 |
| [POINTER_PATH.md](engineering/POINTER_PATH.md) | `gg_pointer_path` 的编址约定、逐级回溯算法、锚点为什么取文件映射段、四条已知限制。 |
| [UE4_REFLECTION.md](engineering/UE4_REFLECTION.md) | UE4 反射定位实测：签名→命中→反汇编→全局地址的方法论，GWorld 链路的实战偏移。 |

## 参考资料（`reference/`）

| 文件 | 用途 |
|---|---|
| [UE4_ESP_TECH.md](reference/UE4_ESP_TECH.md) | UE4 ESP 技术参考（来自 Apr-YT/esp-android）：GWorld 链路、实体遍历与坐标读取。 |

## 逆向研究笔记（`research/`，4 篇合集）

> ⚠️ 仅限本仓内部，不外发。2026-11-27 由 10 篇按主题合并为 4 篇，**正文逐字保留**，
> 原标题降为二级、原文件名在每篇表头登记。

| 文件 | 覆盖（原文件） |
|---|---|
| [腾讯ACE检测机制合集.md](research/腾讯ACE检测机制合集.md) | CF 检测架构/采集面 + 云下发检测文件解包 + 三角洲 ACE 集成与坐标 shellcode 加密 |
| [CF逆向合集.md](research/CF逆向合集.md) | CF ESP 数据面框架 + Pandora SDK Lua `_G` 定位 |
| [ESP技术路线与矩阵绘制.md](research/ESP技术路线与矩阵绘制.md) | FPS ESP 完整路线 + 矩阵绘制 11 集教程 + Unity Camera ICall 定位 |
| [坐标加密与识别.md](research/坐标加密与识别.md) | 坐标 7 种加密形式与破解链 + 加密类型判别决策树 |

## 归档（`archive/`）

**不维护，只追溯用。** 里面的工具数 / 行数 / 测试结果是当时的结论。

| 组 | 文件 |
|---|---|
| 交付与流程记录 | [DELIVERY_LOG_2026H2.md](archive/DELIVERY_LOG_2026H2.md)（2026-10-23~11-12 各批改动的动机与实测）、[SOURCE_REVIEW_20261023.md](archive/SOURCE_REVIEW_20261023.md)（源码全量梳理 + 修复记录）、[DOC_AUDIT_20261023.md](archive/DOC_AUDIT_20261023.md)（文档分层规则与漂移清单）、[RING_REVIEW_20261103.md](archive/RING_REVIEW_20261103.md)（anon_ring 对抗性审查） |
| 移植与踩坑 | [RWPROC33_PORTING.md](archive/RWPROC33_PORTING.md)（rwProcMem33 适配过程、跨内核复用 prebuilt、崩溃定位、hwbp 修复原文） |
| 审计记录 | `audit/` 下 6 篇：2026-10-21 基线/缺陷清单/总结（`BASELINE`、`FINDINGS`、`FINAL_REPORT`、`EXTERNAL_AUDIT_TRIAGE`）、2026-10-22 联合审计（`UNIFIED_2026-10-22`）与 rwproc33 崩内核根因（`RWPROC33_2026-10-22`） |
| 已完成的方案与重构 | `MAIN_C_SPLIT`、`CODE_REFACTOR`、`MERGE_PLAN` |
| 审查与调研 | `CODE_REVIEW_2026-10-21`、`CHECKPOINT_REVIEW_REPORT`、`PEER_REVIEW_2026-10-23`、`COMMUNITY_TOOLS_SURVEY` |
| 实战与历史 | `PRACTICE_HILLCLIMB`、`DEVICE_STATUS_6.12.69`、`HWBP_CRASH_HELP`、`HANDOVER`、`AGENTD_HISTORY`、`CHANGELOG_CLOSED`、`OPTIMIZATION_SUMMARY`、`VERSION_MATCHING`（已作废）、`MEMORY`、`OLD_INDEX` |

## 维护约定

1. **数字只写一处**：`PROJECT_MAP.md`。代码改动导致事实变化时，改那一处 + 受影响文档的指针，
   不逐处替换数字（逐处替换正是 2026-10-23 那次大面积漂移的成因）。
2. **新增文档必须挂进本索引**，否则等于不存在。
3. **放哪一层**：能指导当前决策 → `engineering/`；记录"当时怎么想 / 怎么做" → `archive/`；
   与代码版本无关的逆向笔记 → `research/`。判据是"半年后还要不要照着它做事"。
4. **历史文档在文首标状态**（"快照"/"已作废"/"已完成"），不靠文件名让读者猜。
5. **移动或改名后跑一遍链接核对**（markdown 相对链接 + 纯文本 `docs/xxx.md` 两类）。
6. `AGENTS.md` 与 `AGENTS.{driver,agentd,server}.md` 只放**约束与债务索引**；结构说明指向本索引。
