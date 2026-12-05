# AGENTS.server.md — wire 协议 / PC server / UI

> 只写"不能怎么改"和"改完怎么验"。工具清单见 `PROJECT_MAP.md`。

## 1. 帧与分片：三条不可违反的规则

单帧上限 `GGWM_MAX_PAYLOAD` 1MiB，重组上限 `GGWM_MAX_REASSEMBLED` 8MiB。
超限不能直接发（帧头 `payload_len` 是 uint32，超限帧被拒发，客户端只能等到超时，
从外部完全看不出"结果太大"）——要回 `GGERR_CAP` 并带上实际字节数。

分片规则：

1. 只有 `GGWF_RESP` 能带 `GGWF_MORE`；同一响应所有分片共用 seq，最后一片不带 MORE。
2. **XOR 必须逐片独立做**。整体加密后再切，从第二片起偏移全错。
3. **整组分片在同一把发送锁持有期间发完**。中途插入别的响应，接收端按 seq 拼错。

客户端在 AUTH 里带 `frag:1` 才分片，不带仍按单帧上限（超限回 `GGERR_CAP`），
旧客户端行为不变。

**半帧语义**：重组到一半失败时，对端已经执行过命令并发出过前 N 字节，所以
不能当"没收到响应"处理——客户端不重放、不报超时，对外 `GGERR_NO_DEVICE` +
`OutcomeUnknown`，`last_error` 写明已重组字节数，半截 payload 一律不交给上层。
驱动侧按"命令已执行"对待，重复请求会造成副作用（`memko_write` 写两次）。

## 2. 小帧 40ms：Nagle + delayed ACK

症状：单点 `READ` 稳定 40.0ms，64KB `READ_BYTES` 却只要 19ms——数据少的反而慢。
判据：延迟与数据量无关、抖动 < 0.2ms ⇒ 是定时器不是负载。

根因：`send_frame` 分两次 send（先 20B 头、再 payload）。小 payload 的第二个包卡在
"前一个包未确认"，触发 Nagle，对端 delayed ACK 正好 40ms。

修法两件套，**缺一个仍退化**：`send_hdr_payload()` 一次 send 发完 header+payload
＋ accept 后 `setsockopt(TCP_NODELAY)`（NDK 的 `arpa/inet.h` 不带，要 `<netinet/tcp.h>`）。
实测 READ 40.0→0.44ms、MCP 路径 42.9→2.25ms。

wire 层任何"分两次写"的东西（header/body 分开、分片、chunked）都要先考虑 Nagle。
量延迟一律直连（`tests/integration/lat_probe.py`），HTTP + 本机脚本会把 ms 级差异埋掉。

## 3. 重连与重放：只按"整帧是否发完"判断

- **`wr < 0` 才重放**，`wr == 0` 绝不重放（对端可能已执行）。实测失败通常是 `wr=-1`
  （帧头进了缓冲、payload 阶段断），不是零字节，所以不能只判零字节。
- **AUTH 期间断连 ≠ 鉴权被拒**。`auth_locked` 的 ERR 帧分支返回 -2（配置问题，不重试），
  传输失败保持 -1（走退避重试）。两者混成同一个返回值，会让断线被误报 `GGERR_PERM`
  且永不重试。
- 七态 `CallOutcome`：只有 `ConnectFailed` 允许重放一次。
- `ensure_connected_retry()` 指数退避，总预算 `min(30s, deadline)`，auth 拒绝不重试。

调试：`GG_LOG_LEVEL=1` 才出日志（默认 2），且必须重定向到文件——管道给 `tail`
看不到实时输出。

## 4. 鉴权：空 key 是 fail-closed

未指定 `--wire-key` / `--wire-key-file` 时生成 16 字节临时密钥，落盘
`/data/adb/memko/wire.key.ephemeral`（0600）并复用，stderr 打印。
`/dev/urandom` 不可读就拒绝启动。AUTH 的空 key 分支直接拒绝。

手工调试：不传 key 启动时，客户端要用启动日志里那串临时 key（或读设备上的 `.ephemeral`）。
`start_agentd.sh start` 在端口被别的实例占用时会误报"已启动"（只按 pidfile 判断），
手工 `setsid` 起过实例后先 `kill $(pidof memko-agentd)`。

`ct_equal` 必须常量时间，密钥永不进日志。

## 5. 工具参数：两道防线，都别拆

「schema 声明了、agentd 也实现了、session.cpp 忘了塞进 params」这类缺陷会完全静默：
AI 传了没反应，还以为改到了行为。两条互补的检查：

- **`check_tool_params.py`（静态）**：schema 的 properties 顶层键 ↔ handler 在 `args`
  上读的键（含 `for (const char* k : {...})` 动态键循环）双向差集。
  handler 读但 schema 没声明 = ERR（AI 永远传不出该参数）；schema 声明但 handler 不读 = WARN。
  白名单必须写理由（`force` 是故意拒绝守卫；`annotate_add` 整包委派给 store）。
- **`test_tool_payloads.cpp`（端到端）**：本机起假 agentd（端口 bind 0），走真
  `Session::call_tool` → 真 `AgentClient`，截下真正发出的帧，断言键名与**规范化后的值**
  （addr 数字→"0x..."、枚举字符串→整数、aligned→0/1、缺省参数不许凭空出现）。

`aligned` 的 null 语义：判据是 `contains("aligned") && !is_null()`，
null 与缺省等价。照搬 `parse_flag01` 会把"不传 = 1、传 null = 0"，默认值被悄悄翻成逐字节。

历史上这套检查抓出三个真问题：`memko_search_range.aligned` 从未转发、
`memko_hex_dump.save_to` 未声明、`memko_get_results.type` 已废弃仍挂着。

## 6. 传输类单测：不要用紧墙钟阈值

墙钟只能卡"数量级"错误（3s 预算别变成 30s），精确到百毫秒的窗口一律换成
"对端观察到的事件计数"这类不变量。

- d2 原来断言 `elapsed_ms < 400`（"没有 200ms 退避"），真实证据是"对端在观察窗内
  只 accept 了一次"（`connections == 1`）；保留宽松上限 3000（= call 自身预算）。
- d1 原来断言 `elapsed_ms < 2900`，换成 `conns == 2` 直接证明"auth 阶段断连后重连了一次"。
- d3（写失败重放）的前提"压 `SO_RCVBUF` 就能让写必然失败"已被证伪：
  Windows 上 listen socket 的 `SO_RCVBUF` 不被 accept 继承，1MiB 单帧内也构造不出
  必失败条件（取决于客户端 sndbuf 自适应）。现改为"按分支分类 + 有界重试（最多 8 轮）"，
  8 轮都没覆盖到目标分支才判失败，且失败信息写 `premise not met`，**不伪装成产品失败**。

**假对端框架坑（Windows）**：`closesocket(listen)` 不会打断阻塞中的 `accept`，
关连接也不会让阻塞的 `recv` 自己醒——两处都要主动掐，否则 `join()` 永久挂住
（现象是"断言全过但进程不退出"）。accept 侧用 50ms `select` 轮询 stop 标志。
stdout 重定向时默认全缓冲，用例挂住会整体丢输出，必须 `setvbuf(_IOLBF)`。

## 7. UI：与 server 同库，不走 wire

`memko-ui` 直接链接 `server/session.cpp`，调 `Session::call_tool(name, args)`。
协议、参数校验、新工具自动继承，加前端不用碰 wire。

- **imgui 必须用稳定 tag**（当前 vendored v1.91.9）。用 master（1.93 WIP）时字体加载成功、
  界面中文全是方块。
- **字形范围用 `ImFontGlyphRangesBuilder` 手动拼**（Default + 常用 2500 字），
  只传自己列的字符表一定漏字。
- **字体文件放 `build/`**：直接从 `C:\Windows\Fonts\msyh.ttc` 加载会失败，复制一份就正常
  （19MB，不入库，`build_ui.bat` 自动复制）。
- 窗口标题带 `font=<路径> nfonts=<数量>`，字体出问题截图就能区分"没加载"和"glyph 没烘进去"。

**异步队列**（`ui/async_runner.h`，单 worker + exec/apply）：

- 单 worker 串行；apply 只在 `drain_completed()` 的调用线程（UI）执行；
  不可取消；shutdown 丢弃未开始、跑完当前。
- **铁律：worker 绝不碰 `g_app` / `logf` / `ui_publish`**。入参在 post 时快照进 job，
  worker 跑的时候用户可能在改输入框。`g_app` 的一切变更保持 UI 单线程语义。
- 慢操作走 `post_*`（搜索家族 / attach / connect / 进程与模块列表 / 指针三件套），
  快操作（单地址读写、冻结、undo、翻页）保持同步。
- **AI 指令路径与启动 auto-\* 用同步入口**：它们要立即读结果判断成败，别把 `do_*` 删了。
- connect 的 swap 只在 UI 线程：worker new Session，apply 里 delete 旧的再接管；
  busy 时连接按钮禁用。

**UI ↔ AI 联动**：`build/gg-shared/{context,cmd,cmd_result}.json`，实现 `server/shared_ctx.h`
（header-only）。用文件不用 socket：崩溃后文件还在、零依赖、`cat` 就知道谁写了什么；
原子写是 tmp+rename。

- `memko_context` 让 AI 读人的上下文，`memko_ui_command` 让 AI 驱动窗口
  （attach/search/refine/select/read/export/refresh）。**故意不含 write/freeze**——
  改内存只走 `memko_write` 那条有 safe_mode 和审计的路径。
- `search.mode` 必须传：range 模式下 `value` 是 `"90-110"`，不标模式 AI 会当字面量。
- `ui_alive` 不能只看 ts：正常退出写 `closed:true`，强杀不会，所以还要 ts 3 秒过期兜底。
- UI 没开时 `memko_ui_command` 直接报错，不能把命令埋进队列（否则下次开 UI 会执行一条
  几十分钟前的 attach）；UI 侧也校验 30 秒过期。

## 8. 已知限制

- `force=1` 永久禁用：`is_force_read` 在本机内核 panic，schema 已不声明该参数，
  传了直接 `BAD_REQUEST`。
- `memko_get_results` limit=10000 约 510–740KB，离 8MiB 重组上限还有余量，
  但上调前先看 `GGWM_MAX_REASSEMBLED`。
- 负载混淆是滚动 XOR（seed 固定 `0xA5`），**是混淆不是加密**。
- wire 头结构体依赖两端同为小端，没有显式 encode/decode。
- UI 结果不分页（只显示前 N 条）、无 watch 面板。
