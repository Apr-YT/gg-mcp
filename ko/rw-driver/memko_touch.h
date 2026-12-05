/* memko_touch.h — 内核虚拟触摸（复用真实触屏 input_dev 注入）
 *
 * 设计约束（改前必读）：
 *   1. proc/ioctl/ring 回调在原子或持有锁的上下文，绝不能在这里 sleep。
 *      tap/swipe 的时间参数（hold_ms / 分段 ms）只在 workqueue 里等。
 *   2. 命令码走 rw_driver.h 的 MC_* 质数序列，与 agentd/driver.h 三方同步。
 *   3. 坐标是 display 像素（1200x2608），设备 ABS_MT raw 上限是 119999x260799，
 *      即 display×100，换算用整数比例，不引入浮点。
 *   4. 并发：单次 tap 内部有 sleep，两次 tap 可能重叠；用 mutex 串行化，
 *      但 mutex 只在 worker 里拿，回调里绝不拿。
 *
 * ── 伪装口径（2026-12-06）────────────────────────────────────────────────
 * 早期实现注册一个名为 memko-touch 的虚拟 input 设备。它在四个地方留痕，
 * 且都对外可读：
 *   - /proc/bus/input/devices 多一段（0444，任何 app 可读）
 *   - /dev/input/eventN 多一个节点
 *   - dmesg 多一行 `input: memko-touch as /devices/virtual/input/input8`
 *   - dumpsys input 多一个 deviceId
 *
 * 现在改为**不注册任何设备**：按名字找到真实触屏（focaltech_ts）的
 * input_dev，直接 input_event() 注入标准 B 协议（ABS_MT_SLOT + TRACKING_ID）。
 * 上层看到的事件流与手指物理触摸同构，四个痕迹全部消失。
 * 找不到真实触屏时（换机型 / 触屏驱动改名）才退回注册虚拟设备 —— 此时参数
 * 全部对齐真实设备（name / phys / bus / vendor / prop / abs 范围 / 槽数），
 * 只有 sysfs 路径仍是 virtual，属于降级路径的已知残留。
 */
#ifndef MEMKO_TOUCH_H
#define MEMKO_TOUCH_H

#include <linux/types.h>
#include <linux/input.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>

/* display 坐标上限（Redmi myron / 25102RKBEC）。换设备要改这里。 */
#define MEMKO_TOUCH_DISPLAY_MAX_X  1200
#define MEMKO_TOUCH_DISPLAY_MAX_Y  2608

/* 设备 ABS_MT raw 上限（getevent -pl 实测值）。 */
#define MEMKO_TOUCH_RAW_MAX_X      119999
#define MEMKO_TOUCH_RAW_MAX_Y      260799

/* display → raw 的比例。raw 上限恰好是 display×100-1，所以比例是 100 而不是
 * RAW_MAX/DISPLAY_MAX（后者整数除法得 99，整屏偏内 1%）。 */
#define MEMKO_TOUCH_RAW_PER_PX     100

/* 真实触屏的 input_dev name（/proc/bus/input/devices 实测）。 */
#define MEMKO_TOUCH_TARGET_NAME    "focaltech_ts"
/* 真实触屏 focaltech 上报的槽数上限是 9（即 10 槽），见 ABS_MT_SLOT max。 */
#define MEMKO_TOUCH_SLOT_COUNT     10
/* 注入占用的槽：取最后一槽，避开真实手指（0..8）可能占用的位置。 */
#define MEMKO_TOUCH_INJECT_SLOT    (MEMKO_TOUCH_SLOT_COUNT - 1)
/* 上报压力/接触面积，与真实触屏同量级（TOUCH_MAJOR max 255）。 */
#define MEMKO_TOUCH_PRESSURE       6

/* swipe 分段上限：ms 除以步长，最多 64 段，防止 ms 传爆导致 workqueue 卡死。 */
#define MEMKO_TOUCH_SWIPE_MAX_STEPS 64
#define MEMKO_TOUCH_SWIPE_STEP_MS   16

struct memko_touch_work {
	struct work_struct work;
	/* 一次操作 = 按下的 (x,y) + 移动终点 (x2,y2) + 时长 + 是否 swipe */
	uint32_t x, y, x2, y2;
	uint32_t hold_ms;      /* tap: 按住时长；swipe: 总时长 */
	bool     is_swipe;
};

struct memko_touch_state {
	/* 主路径：真实触屏。非空时优先用它注入，虚拟设备不注册。 */
	struct input_dev *target;
	struct device    *target_dev;   /* class_find_device 返回的引用，exit 时 put */
	/* 降级路径：找不到真实触屏时注册的虚拟设备。 */
	struct input_dev *idev;
	struct workqueue_struct *wq;
	struct mutex lock;          /* 串行化 worker，回调里不拿 */
	struct memko_touch_work work;  /* 单次复用：新请求会覆盖未执行的旧请求 */
	uint32_t tracking_id;       /* B 协议 TRACKING_ID 递增计数器 */
};

/* init/exit：在 rwProcMem_dev_init / dev_exit 里调用。
 * input_class 由调用方用 kallsyms 解析后传入（不直接链接该符号：设备厂商
 * .ko 的符号表里没有它，CRC 修补会 missing，链接期引用有加载失败风险）。
 * 传 NULL 表示解析失败，直接走虚拟设备降级路径。
 * init 失败不致命（返回负值只是让触摸不可用，不影响内存/断点主功能）。 */
struct class;
int  memko_touch_init(struct memko_touch_state *st, const struct class *input_class);
void memko_touch_exit(struct memko_touch_state *st);

/* 入队：回调里调用，只做 memcpy + queue_work，不 sleep、不拿 mutex。
 * 返回 0 = 已入队，负值 = 设备不存在/参数越界。 */
int  memko_touch_queue_tap(struct memko_touch_state *st, uint32_t x, uint32_t y,
                        uint32_t hold_ms);
int  memko_touch_queue_swipe(struct memko_touch_state *st, uint32_t x1, uint32_t y1,
                          uint32_t x2, uint32_t y2, uint32_t ms);

#endif /* MEMKO_TOUCH_H */
