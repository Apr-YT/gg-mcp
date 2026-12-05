# UE4_REFLECTION.md — 不装 frida 定位 UE4 对象

> 方法（签名 → 命中 → 反汇编 → 全局地址 → 解引用）通用；文中偏移只对当时那个游戏版本成立。
> `memko_aob_resolve` 的实战来源就是本文。工具：`scripts/arm64_globals.py`、
> `scripts/ue4_esp_probe.py`。

## 为什么不用 frida

设备与本机都装不上 frida-server（网络不通），而且它干的三件事我们都能替代：

| frida | 替代 | 状态 |
|---|---|---|
| `Module.findExportByName` | `memko_module_base` + `llvm-readelf` 查 `.dynsym` | ✓ |
| `Memory.scanSync`（带 `??`） | `memko_search(type=bytes)` | ✓ |
| `Instruction.parse`（ADRP/ADD） | `scripts/arm64_globals.py` 自己解码 | ✓ |

## 1. GName 的弯路（重要教训）

`_Zeq12FNameEntryId5EName` 反汇编里出现 `adrp x8, 0xa8f7000; add x8,#0x940`，
社区脚本 hook 到 `+0x8` 读 x8，把 `0xA8F7940` 当 GName 传下去。
**实测 `0xA8F7940` 读出来是 0，`0xA8F7A00` 才有数据**——那是 NameHash 表，
`+0x18040` 才是数据区。它不是 FNamePool 入口，那条 hook 只对特定游戏成立。

接着四条路全试过，都不成立：`.dynsym` 里没有 GName（只有 `GEngine` / `FNamePool::NumSlots`
这类成员函数，`this` 由调用方传，反汇编拿不到全局地址）；扫 `.bss` 找块指针数组得 6303 个
候选（特征太弱）；搜 "None" 得 542 命中，全是堆里的普通字符串，没有一个符合
UE 4.23+ 的 `FNameEntryHeader` 布局（`len=4, wide=0`）。

**结论：这个游戏的 GName 不能靠通用套路拿，得逐游戏摸。**

## 2. GUObjectArray（打通的部分）

签名 `e1 ?? 40 b9 e2 ?? 40 b9 e3 ?? 40 39`，离线扫 `libUE4.so` 唯一命中于文件偏移
`0x686F80C`；运行时 `memko_search` 带通配验证：命中地址 = base + 0x686F80C，完全一致（462ms）。

算全局地址：`arm64_globals.py 0x686F7F0` → `0x686F818 adrp+ldr 0xA76B028`，
`base + 0xA76B028` 读出 `GUObjectArray` 指针。

`FUObjectArray` 实测布局：

| 偏移 | 值 | 含义 |
|---|---|---|
| +0x00 | 15003 | ObjFirstGCIndex（对象总数） |
| +0x04 | 15002 | ObjLastNonGCIndex |
| +0x08 | 15003 | MaxObjectsNotConsideredByGC |
| +0x10 | 堆指针 | ObjObjects.Objects（chunk 指针数组） |

`FUObjectItem` = 0x18 字节：`{UObject* Object; int32 Flags; int32 ClusterRootIndex;
int32 SerialNumber}`。chunk[0] 的 `[0]` 带 `flags=0x40000000`，是 CDO，符合 UE4 惯例。

到这里"枚举所有 UObject"已经可做。

## 3. GWorld 路线（正路）

UE4 拿实体走 **GWorld → ULevel → Actor**，根本不需要 FName。

实测偏移（只对该版本成立）：

```
GWorld        = libUE4.so + 0xAAB2D50   （.dynsym 有导出）
UWorld + 0x30 = ULevel
ULevel + 0x98 = TArray<AActor*> data
ULevel + 0xA0 = TArray count
AActor + 0x2D0 = FVector 世界坐标
```

实测：66 个 Actor，13 个有有效世界坐标，分布 X∈[-4421,1546] Y∈[-7681,1728]
Z∈[576,2179]，符合地图尺度。

**换游戏怎么重扫**：

| 目标 | 方法 |
|---|---|
| GWorld | `.dynsym` 搜 `GWorld`；没有就 Pattern 扫 |
| UWorld → ULevel | 扫 UWorld 前 0x100 的指针，挑"内部含 TArray、data[0] 指向堆"的 |
| Actors | 在 ULevel 前 0x200 找 `(data_ptr, count)` 相邻组合，且 data[0] 有效 |
| 坐标 | 遍历所有 Actor，统计哪个偏移在最多 Actor 里出现合理三元组（实测 +0x2D0 命中 13/66，次高 7） |

**别抄别的游戏的偏移**：暗区突围那套（GWorld 0xf429248、坐标 0x128、血量 0xD18）
在这个游戏上全不适用。换游戏必须重扫，但链路结构通用。

## 4. 拿不到类名时的替代路线

1. **行为特征识别**：玩家坐标会随移动变化。`unknown_init` → 走两步 →
   `refine changed`，收敛出的就是坐标；再 `pointer_scan lookback=对象大小` 反推所属对象。
   不需要类名，只需要"它在动"。
2. **走 GEngine → UWorld → PlayerArray**：对象图版本固定，偏移要试但结构确定。
3. **按 Class 聚类 + 数量特征**：玩家类实例数少（训练场 1 个、对战几十个），
   道具资源类成百上千。78 个类里实例数 ≤ 10 的那批就是候选。

## 5. 方法论

1. **签名 → 命中 → 反汇编 → 全局地址 → 解引用**，这条链不需要 hook、不需要注入，
   只要"读内存"和"解码指令"两个原语。
2. **社区脚本里的偏移不可信**，必须自己验证读出来是不是合理值。
3. **`.dynsym` 里没有的符号不代表不存在**，可能只是没导出——这时用签名，别用符号名猜。
4. **偏移按类不同**：抽样 80 个对象扫 `+0x28..+0x400`，每个偏移都只出现一次，
   不存在"一个全局坐标偏移通吃"。

## 6. 还差

- **ViewProjection 矩阵**（W2S 必需）：文档给的 `libUE4 + 0xf3dac88 → +0x20 → +0x2A0`
  在本游戏要重找。
- 血量 / 阵营：属性偏移逐个逆。
