# GG-Ghost — 内核虚拟触摸注入（设计稿，驱动侧未实现）

> 数字口径见 [PROJECT_MAP.md](PROJECT_MAP.md)。本文写的是**这件事该怎么做、为什么现在调不通**，
> 不是已完成功能的说明书。
>
> 契约现状：wire `GGCMD_GHOST_TAP=40` / `GGCMD_GHOST_SWIPE=41`（已定，别改数值），
> 工具 `gg_ghost_tap` / `gg_ghost_swipe`（已注册），驱动侧**无实现**。

## 1. 当前状态

| 层 | 状态 | 位置 |
|---|---|---|
| PC 工具注册 | 在 | `server/mcp/schema.cpp`、`server/session.cpp` `tool_ghost_tap/swipe` |
| wire 命令 | 在，40 / 41 | `shared/wire_protocol.h` |
| agentd 分发与 handler | 在，参数校验完整 | `agentd/main.c`、`agentd/cmd_touch.c` |
| agentd 驱动封装 | 在，但恒返回 -1 并写 `last_error` | `agentd/driver.c` `driver_touch_tap/swipe` |
| 驱动 `input_register_device` | **不存在** | `ko/` 全目录搜不到 `GGTOUCH` / `input_event` / `gg-ghost` |

调用结果：agentd 收到请求 → `driver_touch_*` 返回 -1 → 回 `GGERR_DEGRADED` +
`"GG-TOUCH unavailable: driver does not implement TAP; command slot retired"`。
**不会挂死、不会误发别的命令**，只是没有效果。

历史澄清：2026-08 曾在另一套 rwproc33 私有分支上做通（真机弹窗响应、坐标换算闭环），
但那批补丁从未进本仓库。设备上的 `rwNova33_6.12.69.ko` 与仓库 `build/ko/` 同名文件
SHA256 一致，两边都搜不到触摸符号 —— 即"文档记录过、代码没带过来"。

早期还有个命令号撞车：原用 `15` 当 TAP，而当时驱动第 15 项是 `CMD_UNHIDE_KERNEL_MODULE`，
调一次触摸等于把隐藏的模块恢复可见，副作用与意图相反。**已修**：命令号重排成质数序列后，
15 / 16 两个号位永久释放，agentd 不再定义对应常量，误发只会得到 `-EINVAL`。

## 2. 三条触摸路径的分工

| 路径 | 需要什么 | 暴露面 | 适用 |
|---|---|---|---|
| `adb shell input tap` | `INJECT_EVENTS` 权限 | 走 InputManager 注入 API，日志/调用栈可查 | 调试；被锁权限的场景直接用不了 |
| `sendevent` 写真实触屏 `/dev/input/eventN` | 设备号 + 正确的 raw 坐标 | 复用真实设备，InputManager 零感知 | 首选。坐标要对，设备号要试 |
| 内核虚拟 input 设备 | root + 驱动 | 多一个 `/dev/input/eventX`，`dumpsys input` 能看到 | 前两条都不可用时 |

内核路径的价值只有两条：**绕开 `INJECT_EVENTS` 权限**，以及**坐标可以用 display 逻辑坐标**
（驱动内换算），不必每次按设备反推 raw。

代价同样明确：多一个输入设备就多一个可枚举对象。所以只要能走 `sendevent`，就不要走这条。
真正把虚拟设备做出来时，第一件事是让它伪装成真实触屏的同名同参数设备（见 §7.1），
否则 `getevent -pl` 一列就露。

## 3. 驱动侧实现规格

### 3.1 注册虚拟设备

```c
gg_touch_dev = input_allocate_device();
gg_touch_dev->name = "gg-ghost";                  /* 伪装时改成真实触屏的 name */
gg_touch_dev->id.bustype = BUS_VIRTUAL;

set_bit(EV_KEY, evbit);  set_bit(BTN_TOUCH, keybit);
set_bit(EV_ABS, evbit);
input_set_abs_params(dev, ABS_MT_POSITION_X, 0, 119999, 0, 0);
input_set_abs_params(dev, ABS_MT_POSITION_Y, 0, 260799, 0, 0);
input_mt_init_slots(dev, 10, 0);                  /* 槽数与真实触屏一致 */
input_register_device(dev);
```

`ABS_MT_POSITION_*` 的上界是**raw 坐标范围**，必须与真实触屏一致，否则按比例缩放的上层
会算错位置。槽数少于真实设备会让多点手势（捏合、三指）降级。

### 3.2 注入序列

必须与真实触屏协议逐字节同构，少一步上层就判定为异常事件：

```c
input_mt_slot(dev, 0);
input_mt_report_slot_state(dev, MT_TOOL_FINGER, true);
input_report_key(dev, BTN_TOUCH, 1);
input_report_abs(dev, ABS_MT_POSITION_X, x_raw);
input_report_abs(dev, ABS_MT_POSITION_Y, y_raw);
input_sync(dev);
/* 保持 hold_ms —— 见 §4.2，不能在这里 msleep */
input_mt_report_slot_state(dev, MT_TOOL_FINGER, false);
input_report_key(dev, BTN_TOUCH, 0);
input_sync(dev);
```

swipe 是同一序列的重复：按下 → 20 步线性插值逐点 `POSITION_X/Y` + `sync` → 抬起。
步数太少会因输入采样率被判为瞬移，太多则总时长不可控。

### 3.3 坐标换算

display 逻辑坐标 → raw，换算公式**随设备、随旋转方向变**，不能写死通用偏移：

```
横屏 CCW（display 2608×1200 → raw 120000×260800，100 倍缩放）
raw_x = 120000 - dy * 100
raw_y = dx * 100
```

换设备必须重新测：截一张已知内容，点四个角，记录 `getevent` 输出的 raw 值，
再解这组线性关系。别照抄这里的系数。

### 3.4 命令号分配

驱动命令号是**非连续质数序列**（内存模块 3/5/7/11/…/47，断点模块 2/3/5/…/47），
新命令只能追加在末尾取一个新质数，规则见 `ko/rwProcMem33/.../rw_driver.h` 顶部注释：

- `hdr->cmd` 是 `char`，值必须落在 1..127；
- 15 / 16 是**已释放号位**，不复用、不留占位 case；
- 内核 `MC_*` 与 `agentd/driver.h` 的 `MC_*` 必须逐项同值。

### 3.5 缓冲区与并发

`rwproc_call` 的 data 缓冲是**单条驱动通道共享的**，防并发靠引擎锁。触摸请求要在锁内
把参数拷进驱动、发出去、拿回返回值，但 `hold_ms` 的等待**不能**在锁内 ——
一笔 300ms 的 swipe 会堵住整条通道上的所有内存读写。见 §4.2。

## 4. 三条内核硬约束

### 4.1 RCU 内不能睡眠

`for_each_thread` 要在 RCU 读锁内遍历，而 `vmalloc` / `register_user_hw_breakpoint` 会睡眠。
RCU 锁内睡眠 = `scheduling while atomic` = `PANIC_ON_OOPS` 整机重启。
2026-08 的真机重启就是这么来的。

正确写法两阶段：RCU 内只 `get_task_struct` 收集引用，RCU 外逐个注册，完事 `put_task_struct`。
触摸路径本身不遍历线程，但注册设备、批量操作都会碰到同一条规矩。

### 4.2 内核里不做长等待

`hold_ms` 让"按下"和"抬起"之间必须隔一段时间。可选做法，按优先级：

1. **用户态分段**：拆成 `DOWN` / `MOVE` / `UP` 三条命令，agentd 自己 `usleep` 定间隔。
   内核侧永远不做等待，最简单也最安全。
2. **内核 workqueue**：把抬起动作丢进 `schedule_work` / 定时器，返回前释放锁。
3. `msleep` 在持锁路径上 —— 不要。

推荐第 1 条。它把时序问题留在用户态，内核只负责"发一个完整事件"。

### 4.3 别把大数组放内核栈

`clean_hwbp` 曾用 128 槽静态数组，超出内核栈 2KB 触发 `-Wframe-larger-than`，
改 `vmalloc` 才好。任何按"线程数 / 触点数"扩展的数组都过一遍这个检查。

## 5. 上游契约（已就位，实现驱动时不用动）

wire 负载：

```json
GGCMD_GHOST_TAP   {"p":{"x":2035,"y":918,"hold_ms":150}}
GGCMD_GHOST_SWIPE {"p":{"x1":100,"y1":600,"x2":2400,"y2":600,"ms":400}}
```

坐标为 **display 逻辑坐标**，换算在驱动内做。工具参数：

| 参数 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `x` / `y` | int | — | display 坐标 |
| `hold_ms` | int | 120 | 按下保持毫秒 |
| `x1,y1,x2,y2` | int | — | 起点 / 终点 |
| `ms` | int | 300 | 滑动总时长 |

已知缺口：schema 层没钳制坐标范围（`cmd_touch.c` 顶部有注释）。要加上界的话，
PC 端 `schema.cpp` 与 `cmd_touch.c` 的兜底判断必须一起改，只改一边等于没改。

失败语义沿用全局规则：驱动不可用 → `GGERR_DEGRADED` + `last_error` 原文透出，
不进重放队列（重放只对 `ConnectFailed` 生效）。

## 6. 护栏

| 护栏 | 作用 |
|---|---|
| `scripts/check_ko_src_sync.py` `check_retired_ggtouch` | `agentd/driver.h` 一旦重新出现 `MC_GGTOUCH` / `RWPROC_CMD_GGTOUCH` 就 FAIL —— 号位已释放，重新定义等于准备撞号 |
| `tests/unit/check_kernel_cmd_sync.py` | 内核 `MC_*` 与 agentd `MC_*` 逐项比对，含已知分叉登记 |
| `tests/unit/run_tests.bat` | 上述检查进全量回归 |

新增驱动命令的同步清单（缺一项就是隐性错位）：内核 `rw_driver.h` 枚举 → 内核 switch case →
`agentd/driver.h` 同名同值 → `agentd/driver.c` 封装 → 内核与 agentd 两侧的 `cmd_name` 映射 →
`shared/wire_protocol.h`（仅当需要新 wire 命令）。

## 7. 伪装（2026-08 实机对抗结论，做触摸时一并复用）

### 7.1 驱动侧

- **模块名**：换高通音频 DSP 风格名（`apr_dlkm`），ACE 扫 `/proc/modules` 只见"厂商音频固件"。
- **大小**：`.bss` 加 256KB padding，`lsmod` 的 Size 落进真实厂商驱动区间，规避过小判定。
  `.bss` 不占 `.ko` 文件空间，不影响功能。
- **符号去特征**：`gg_*` → 厂商前缀，printk 字符串同步改；Makefile 加 `-ffile-prefix-map`
  掩掉编译路径（`__FILE__` 会泄露）。验收：`/proc/kallsyms` 里旧前缀出现次数为 0。
- **节点名**：`/proc` 节点由 `ver_control.h` 硬编码 32 位 hex key，是硬特征，改成厂商风格短名。
- **固件化加载**：驱动存成 `.fw` 扩展名（`insmod` 不看扩展名），设备上任何时刻没有 `.ko` 文件。
- **无痕读取**：`page_address` 直读 shmem 页缓存 + 手写 xarray 遍历，零缺页（不 fault-in）、
  不新增导出符号。读路径顺序：PTE 直读 → 页缓存 → 判空洞。

### 7.2 agentd 侧

`agentd/main.c` 的 `hide_process()` 已实现：`prctl` 改 comm，清空 `argv[1..]` 与 `environ`，
`/proc/PID/cmdline` 只剩程序名。**参数值必须在调用前拷进独立 buffer** —— 清空后 argv 内存
就没了，晚读会拿到空串（`main.c` 里已有这个顺序注释，别调换）。

其余：二进制改名（避开系统已有进程名）、部署目录换成厂商风格、strings 里的路径与命令特征
批量替换、不留 tmp 中转文件（直接 `insmod` 目标路径）。

### 7.3 剩余暴露面

已处理：`ksud` 改名、重启清 dmesg 的 `last unloaded:` 记录、清理 `/data/local/tmp` 残留。

未处理（治本要 susfs 或刷内核）：`u:r:ksu:s0` 域、`/system/bin/su`、`/data/adb/ksu/`、
`kernelsu` 内核模块名。这些不属于 GG 套件能改的范围。

### 7.4 铁律

- **腾讯系 / CF 类游戏绝不 attach**。注入 = 秒封，只走驱动直读。
- 进程重启后 ASLR 变，读内存前必须实时查 `/proc/PID/maps`。拿旧基址读新进程会读歪，
  容易被误判成"驱动坏了"。
- 封号归因优先级：TEE 伪造套件（TEESimulator / tricky_store）> KernelSU root 痕迹 >
  工具本身的 fault-in 与命名特征。先查前两个，别一上来改驱动。

## 8. 三角洲坐标解密（读取侧，与触摸无关但同一条线）

CF 的关键数据是 `.bss` 明文全局变量，读到即用。三角洲的玩家坐标被 ACE shellcode 实时加密，
驱动直读拿到的是密文，要先解一层。这是两者的全部差距。

逆向结论：`libUE4.so` 的 `USceneComponent::SetRelativeLocation` 被 `BR X16` 跳到运行时
mmap 注入的约 940KB RWX 匿名区（43 个 OLLVM 控制流平坦化函数，不在 so 文件里）。
坐标布局（相对 component）：`+0x168` 明文 `FEncVector`（解密读取点）、`+0x210` 加密坐标、
`+0x174` `FEncHandler` 标志；`AActor+0x180` = `RootComponent`。
解密方式：Unicorn 模拟 `shellcode+0x9E000`，栈 0x290，`X0`=component、`X1`=加密区、
`LR`=RET_STUB。

本套件相对公开方案的差别只有"怎么取数据"，解密本身一样要跑 Unicorn：

| 步骤 | 公开方案（会被检） | 本套件 |
|---|---|---|
| 读 shellcode / 内存 | `process_vm_readv` | 驱动零缺页直读，不改页状态 |
| 取 `TPIDR_EL0` | `ptrace` 挂 GameThread | 内核直读 `task_struct->tpidr_el0` |
| 定位 RWX 区 | `/proc/PID/maps` | 内核读目标 `mm` 结构 |
| 解密 | Unicorn 模拟 | 同，与读取解耦 |

风险：偏移随游戏大版本失效，需重定位（RWX 区基址从 maps 动态取，区内偏移要实测校准）；
Unicorn 模拟必须精确还原寄存器与内存环境，先用真实进程内存 dump 校准再批量跑。

## 9. 真要补这块，按这个顺序

1. 先确认有需求 —— `sendevent` 能不能满足？能满足就不做，省一整个暴露面。
2. 用户态分段方案先跑通：agentd 侧拆 `DOWN` / `MOVE` / `UP`，驱动只做"发一个完整事件"。
3. 驱动侧注册设备 + 注入序列，命令号取新质数，别碰 15 / 16。
4. 真机验收：`getevent -pl` 看到设备、`dumpsys input` 设备数与真实触屏对得上、
   点四个角坐标不偏、捏合手势不降级。
5. 补 `check_kernel_cmd_sync.py` 的枚举比对，跑 `run_tests.bat`。
6. 伪装（§7.1）留到最后做 —— 先能跑，再藏。
