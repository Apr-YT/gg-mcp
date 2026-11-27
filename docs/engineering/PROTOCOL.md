# PROTOCOL.md — wire 协议与驱动协议

> 基线：`3de08a2`（2026-11-27）｜数字口径见 [PROJECT_MAP.md](PROJECT_MAP.md)｜本文性质：**参考（协议契约）**
>
> 字段与命令码的唯一事实源是 `shared/wire_protocol.h`（wire）与 `agentd/driver.h`（驱动）。
> 本文写语义与约束；两者冲突时以头文件为准，并回来改本文。

## 1. wire 协议（PC ↔ gg-agentd）

帧 = 20 字节头 + JSON 负载（小端）。

```c
struct gg_wire_header {           // sizeof = 20
  u32 magic;      // 0x47474D43 "GGMC"
  u16 ver;        // 1
  u16 cmd;        // GGCMD_*
  u32 seq;
  u32 flags;      // GGWF_REQ / RESP / ERR / MORE / ENC
  u32 payload_len;
};
```

标志位全集：`REQ=0x1`、`RESP=0x2`、`ERR=0x4`、`EVENT=0x8`（保留，不再产生）、`MORE=0x10`… 
见头文件实际值；`ENC` 表示负载已 XOR 混淆（滚动 key，每字节异或 `GG_XOR_SEED + 位置`，
seed 见头文件；**仅防被动嗅探一眼看穿，非加密安全**）。

负载约定：请求 `{"p":{...}}`、响应 `{"r":{...}}`、错误 `{"e":{"code":N,"message":"..."}}`。

### 1.1 枚举规则

- 当前 57 项 `GGCMD_`（含哨兵 `GGCMD_MAX`，即 56 条命令值），有效 51 条；5 条已删占位
  （28 `LOAD_GG`、29 `CORE_VERSIONS`、37 `SUBSCRIBE_EVENTS`、38 `UNSUBSCRIBE_EVENTS`、
  39 `RELAY_EVENT`）调用返回 `BAD_REQUEST`。
- **不回收旧值、只在末尾追加**：删值会让后续命令码整体前移，与已部署的 agentd 错位；
  C 枚举允许重复值且不报错，插进中间会与后面的自动值撞车却查不出来。

### 1.2 握手鉴权（`GGCMD_AUTH`）

```
请求 {"p":{"key":"<hex>","frag":1}}
成功 {"r":{"authed":true}}
失败 {"e":{"code":4,"message":"wire auth failed"}}
```

- 未认证连接的请求只放行 `PING` / `AUTH`，其余一律 `GGERR_PERM`。目的是堵住"设备上任意本地
  App 连 127.0.0.1:34127 就能拿到 root 能力"这个口子。
- 密钥在设备端 `/data/adb/GG-Ghost/wire.key`（`0600`，首启自动生成 32 字节随机 hex），
  经 `--wire-key-file` 传给 agentd；PC 端 `configs/gg-ghost.json` 的 `wire_key` 必须一致，
  `deploy.ps1` 部署时自动拉取回写。
- 认证失败在 `dispatch` 里优先于 safe_mode / 驱动状态判定，失败响应不泄露引擎信息。
- 比较用常数时间（`wire_auth.c`），避免按首个不同字节提前返回泄露前缀。

### 1.3 分片

单帧负载上限 `GGWM_MAX_PAYLOAD = 1 MiB`，重组上限 `GGWM_MAX_REASSEMBLED = 8 MiB`。
分片需要两端协商（AUTH 带 `frag:1`）；旧客户端不协商时超限行为见 `DESIGN.md` §3.6。

**XOR 必须逐片做**（对端按片解），不能对重组后的整块做。

### 1.4 错误码

OK=0, BAD_REQUEST=1, NO_DEVICE=2, NO_SESSION=3, PERM=4, VERSION_MISMATCH=5,
DEGRADED=6, TIMEOUT=7, NOT_FOUND=8, ARCH_UNSUPPORTED=9, CAP=10, BUSY=11, INTERNAL=12,
SAFE_MODE=13, SHELL_DISABLED=14。

## 2. 驱动协议：rwproc33

两个独立 LKM，各自创建 `/proc/<AUTH_KEY>/<AUTH_KEY>` 节点，**用 `read()` 走 33 字节头协议**
（非 ioctl）。移植过程见 [../archive/RWPROC33_PORTING.md](../archive/RWPROC33_PORTING.md)。

### 2.1 请求格式

```c
#pragma pack(push, 1)
struct rwproc_request {   // sizeof = 33
  char     cmd;           // 1 字节命令码
  uint64_t param1, param2, param3, buf_size;
};
#pragma pack(pop)

read(fd, buf, 33 + data_size);   // 头在 buf[0..32]，数据区在 buf[33..]
                                 // 返回值 = 结果长度；结果/句柄写回 buf+33
```

**`read()` 的 count 必须 ≥ `33 + 期望回写量`**，请求负载长度与回写长度并不总是相等 ——
`OPEN_PROCESS` 发 0 字节负载却要收回 8 字节句柄。`driver.c` 用
`rwproc_call_ex(..., resp_cap)` 把两个长度分开；标量返回命令走 `rwproc_call(out=NULL)`。

返回值语义：

| 返回 | 含义 | 处理 |
|---|---|---|
| `> 0` | 回写字节数 | 按 `min(r, out_cap)` 拷 |
| `0` | 成功但不报长度（OPEN / INST / COUNT 类） | 按 `out_cap` 拷 |
| `< 0` | `-errno` | 失败 |
| `> out_cap` | 协议错位 | 直接失败，不截断 |

### 2.2 内存模块命令（`agentd/driver.h` `RWPROC_CMD_*`，1–16）

| 码 | 命令 | 参数 / 说明 |
|---:|---|---|
| 1 | INIT_DEVICE_INFO | 必须首个执行；回写 1053 字节设备信息，驱动据此自动纠正内核结构体偏移 |
| 2 | OPEN_PROCESS | param1=pid → 句柄写回数据区（后续命令的 param1） |
| 3 | READ_PROCESS_MEMORY | param1=句柄, param2=地址, param3=is_force（本项目恒 0）, buf_size=长度 |
| 4 | WRITE_PROCESS_MEMORY | 同上，数据在 buf+33 |
| 5 | CLOSE_PROCESS | param1=句柄 |
| 6 / 7 | GET_PROCESS_MAPS_COUNT / LIST | **未接入**（maps 走 `/proc/<pid>/maps` 自行解析），全仓无调用点 |
| 8 | CHECK_PROCESS_ADDR_PHY | **未接入** |
| 9 / 11 / 12 | GET_PID_LIST / GET_PROCESS_RSS / GET_PROCESS_CMDLINE_ADDR | **未接入** |
| 10 | SET_PROCESS_ROOT | **已下线（2026-11-27，R3）**：`DispatchCommand` 返回 `-EOPNOTSUPP`(95)，实现（`proc_root.h` / `proc_root_auto_offset.h`）已删除，命令号保留不复用。将来若需要提权，只做调用者自提权（`commit_creds(prepare_kernel_cred(current))`，要求 pid==getpid），不做任意 pid |
| 13 | HIDE_KERNEL_MODULE | 从 `/proc/modules` 与 sysfs 摘除自身 |
| 14 | ANON_GET_FD | 在当前进程装匿名 inode fd，返回值=fd 号（环通道用） |
| 15 / 16 | GGTOUCH_TAP / GGTOUCH_SWIPE | display 坐标，驱动内换算 raw 后注入 input；结构 12 / 20 字节 |

⚠️ `ko/` 快照基线**不含 GG-TOUCH 补丁**：快照里 15 是 `UNHIDE_KERNEL_MODULE`、16 不存在；
设备上实际驱动用 15/16 做触摸。`check_kernel_cmd_sync.py` 把这条登记为已知分叉。

### 2.3 断点模块命令（`RWBP_CMD_*`，1–16）

| 码 | 命令 | 说明 |
|---:|---|---|
| 1 / 2 | OPEN / CLOSE_PROCESS | 句柄与内存模块**不通用** |
| 3 / 4 | GET_NUM_BRPS / GET_NUM_WRPS | 本机 6 / 4；**命令码基准探测**见 §2.5 |
| 5 | INST_PROCESS_HWBP | param2=地址, param3=`len \| (type << 8)`；type：R=1 / W=2 / RW=3 / X=4 |
| 6 | UNINST_PROCESS_HWBP | param1=断点 ID |
| 7 / 8 | SUSPEND / RESUME | 语义 = 暂停/恢复**记录**，不动硬件 |
| 9 | GET_HWBP_HIT_COUNT | 回写 16 字节 `{hit_total_count, hit_item_arr_count}` |
| 10 | GET_HWBP_HIT_DETAIL | param3=起始索引, buf_size=`N * 312`；返回**字节数**（不是条数） |
| 11 | SET_HOOK_PC | 未接入 |
| 12 | HIDE_KERNEL_MODULE | |
| 13 | INST_PROCESS_HWBP_ALL | **已下线（2026-11-27）：驱动恒返回 `-EOPNOTSUPP`**。原实现依赖 `group_leader`/`next_thread` inline，构建设置漂移时会把 `mm` 当 `task_struct` 遍历、调用即崩；agentd 本来也不调用它（自己在用户态逐线程 `OPEN→INST→CLOSE`） |
| 14 | UNHIDE_KERNEL_MODULE | 驱动侧逃生舱；agentd 不发送 |
| 15 | ANON_GET_FD | 断点模块自己的匿名通道 |
| 16 | CLEAR_HIT_BUF | 清命中缓冲 |

**命中条目** `HWBP_HIT_ITEM`（packed，sizeof **312**）：

```c
struct my_user_pt_regs {   // sizeof 288
  uint64_t regs[31];       // x0-x30
  uint64_t sp, pc, pstate, orig_x0, syscallno;
};
struct HWBP_HIT_ITEM {     // 312
  uint64_t task_id;        // 命中线程 tid
  uint64_t hit_addr;       // 实现里 = 命中指令 pc
  uint64_t hit_time;
  struct my_user_pt_regs regs_info;
};
```

- 命中列表在新模块里可 `CLEAR_HIT_BUF` 清空；老模块无清除命令、累计到 1024 需调用方去重。
- 断点模块**没有密钥门控**（proc 节点 key 是编译期宏），与内存模块的 AUTH_KEY 语义不同。

### 2.4 已删除的三型后端（hook / dev / qx）

2026-10-21 整条删除，只剩 rwproc33。原因见 `DRIVER_MATRIX.md` §4，摘要：

- 三型都**没有对应可用的 KO**，代码从未在真机执行过。
- hook 型自检用 `process_vm_readv` 读自己，必然成功 → `state=ko-hook` 是假阳性。
- 维护成本：四套通道语义各写一遍，实际只有一套在跑。

协议细节（dev 型 `0x7e1a/0x7e1b` ioctl、qx 型 `0x800–0x803`）只在 git 历史里可查。

### 2.5 命令码基准的运行时探测

断点模块的历史版本枚举**从 0 起**（afei prebuilt），而 agentd 按 1 起发。直接发 `cmd=1`
会落到 `CLOSE_PROCESS` → `put_pid((struct pid*)1)` 解引用野指针 → 整机重启。

所以 agentd 首次 `watch_set` 时探测一次：

```
cmd=3 (GET_NUM_BRPS) → 自编译/现役模块返回 6（执行断点槽数）
                     → 0 起始的旧模块返回 4（那条实际是 GET_NUM_WRPS）
```

只有探到 6 才放行，否则 `GGERR_DEGRADED`。**绝不探测 `cmd=4`** —— 0 起始枚举下那是
`INST_PROCESS_HWBP`，参数全零属高危路径。

### 2.6 自检判据（`gg_kernel_status`）

| 场景 | state | 值 |
|---|---|---|
| 节点可打开 + 回环读通过 | `kernel-driver (rwproc33)` | 1 |
| 其它一切（未 root / 模块未加载 / 节点名不对 / 读写失败） | `unavailable` | 4 |

自检方法：`OPEN_PROCESS(getpid())` + 读自身静态变量回环校验。`2 / 3 / 5`
（`ST_PROC_VM` / `ST_PROC_MEM` / `ST_KO_HOOK`）是已删除的降级态，枚举保留数字但不产生。

### 2.7 `rwproc_buf` 与并发

`rwproc_buf` 是**进程级共享缓冲**（搜索线程池 + 冻结线程都用），请求写入 → `read()` → 结果
拷出必须整段在 `rwproc_mtx` 内，`check_rwproc_locking.py` 守这条。

## 3. 兼容性注意

- 仅 arm64（`__aarch64__`）；32 位目标不支持（驱动结构 64 位布局）。
- KO 必须与设备内核**完全同版本**（`install_ko.sh` 按 `uname -r` 的 x.y.z 精确匹配）。
  内核一升级就得重编 KO，构建链见 `TOOLCHAIN.md` §7。
- **无降级**：驱动不可用时读写直接报错，不回落用户态通道。
- 模糊搜索快照内存上限 256MB（`GG_FUZZY_MAX_BYTES`），超出部分不纳入扫描。
