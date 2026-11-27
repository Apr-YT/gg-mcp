# CF 逆向合集（ESP 数据面 + Pandora Lua）

> 基线：`3de08a2`（2026-11-27）｜本文性质：**研究笔记（仅限本仓内部，不外发）**
>
> 2026-11-27 由 2 篇合并而成，**正文逐字保留**，仅把原标题降为二级标题。原文件已删除。
>
> | 原文件 | 现章节 |
> |---|---|
> | `CF-ESP代码框架.md` | ## CF ESP 代码框架（dump.cs 结构 + 运行时偏移，2026-08-20） |
> | `CF-Pandora-Lua.md` | ## CF Pandora SDK Lua 逆向（_G 全局表定位） |
>
> 前者是**数据面**（对象结构、偏移、W2S/遍历），后者是**脚本层**（Pandora SDK 的 _G 表
> 与 pua_State）。两篇的偏移只对当时版本成立，方法可复用。

---

## CF ESP 代码框架（dump.cs 结构 + 运行时偏移，2026-08-20）

> 授权安全研究/防御分析用对抗样本框架。数据面基于 `cf_runtime_offsets.tsv`（302515 字段偏移，运行时提取）与 dump.cs 类结构。
> 状态：**结构/偏移已定死，对象基址待实测注入**（m_NickName 锚定法）。
> ⚠️ 铁律：**只读直读（内核通道），绝不写/冻结**；字符串搜索+指针反查有封号前科（08-18 封 7 天），操作要少而精准。

---

## 一、数据面（已验证偏移，直接可用）

### 1.1 对象入口链

```
EntityStateSyncManager(15127)          LogicalEntityCenter(15132)
  m_localPawnPos @ 0x3c  ← 本地坐标     m_EntityDic @ 0x18 ← 实体字典
  m_ThreadEntitys @ 0x18 ← 实体列表      (Dictionary<int,LogicalEntity>)
  m_viewPos      @ 0x30  ← 视图位置
```

### 1.2 实体结构（LogicalEntity 基类 → PawnEntity 派生）

```
LogicalEntity(15131):
  +0x10 EntityType        (u32)
  +0x18 EntityID          (u64)
  +0x20 IsRelevant        (u8)
  +0x24 Position          (Vector3, 12B)   ← 实体坐标
  +0x30 Rotation          (Vector3, 12B)
  +0x3c IsPendingRemove   (u8)
  +0x40 DataIndex         (u32)

PawnEntity(15134):  // : LogicalEntity，字段续排
  +0x44 Camp              (u32)             ← 阵营过滤
  +0x48 RoleID            (u32)
  +0x50 RespawnType       (u32)
  +0x54 RespawnTime       (u32)
  +0x58 IsAlive           (u32)             ← 死亡过滤
  +0x5c LastServerRespawnTime (u32)
  +0x78 Data              (引用)
```

### 1.3 本地玩家

```
LocalPlayer(15090):
  +0x18 m_NickName        (String 引用)     ← 基址锚定用（搜昵称字符串→反查指针）
  +0x20 m_Camp            (u32)
  +0x28 m_PlayerController(引用)
```

### 1.4 ViewMatrix —— 读取公式已实锤（对象地址待定）

- `UnityEngine.Camera` C# 实例字段只有事件（onPreCull@0/onPreRender@0x8/onPostRender@0x10），**矩阵在 native Camera 对象**（il2cpp 的 worldToCameraMatrix/projectionMatrix 是方法，矩阵存 C++ 侧）
- **2026-08-20 运行时逆向实锤（libunity.so）**：
  - **native Camera = C# Camera 对象 + 0x10**（`0x789b8300e4` 转换函数 `ldr x0,[x0,#0x10]` = m_CachedPtr）
  - **native Camera + 0x48 = 64B 矩阵副本**（`0x789b398dc4` 拷贝：源 `[x1+0x0..0x30]` → 目标 `[x0+0x48..0x78]`）
  - **native Camera + 0x358 = 矩阵缓存区**（w2cm 核心 `0x789b39cc38` memcpy 源），+0x350 版本号 / +0x398 矩阵索引
  - **libunity GOT（0x789c24xxxx）可读** → 真实函数地址可解析
  - 读取公式：`Camera对象 + 0x10 → native Camera → +0x48 或 +0x358 读 64B 矩阵`
- **⚠️ 卡点（对象定位）**：C# Camera 对象地址未锚定。CF 防读面：libunity 数据区（0x789c42~0x789c45）PTE 拦截、懒绑定槽防读、矩阵非标准布局（投影矩阵特征 idx14=-1.0 搜索被堆对象结构干扰）
- **✅ 替代方案：角度法 W2S（FPS 不需要矩阵！）**——已确认 CF 是 FPS + FOV=55°（PlayerController+0x1d8 实测）：
  ```
  屏幕X = 屏宽/2 + (敌yaw - 己yaw) / (FOV/2) × (屏宽/2)
  屏幕Y = 屏高/2 + (敌pitch - 己pitch) / (FOV/2) × (屏高/2)
  ```
  只需：自己坐标 + 自己视角(yaw/pitch) + 敌人坐标 + FOV + 分辨率。yaw/pitch 在玩家控制对象（比 Camera 好定位）
- 矩阵语义（若走矩阵路线）：Unity 是 **Column-Major**，W2S 用 `row = M[col*4+row]` 取行

---

## 二、结构体定义（C++，偏移已核）

```cpp
#include <cstdint>
#include <string>
#include <vector>

// ---------- 基础 ----------
struct Vec3 { float x, y, z; };

// 4x4 矩阵（Unity 列主序，m[col*4+row]）
struct Mat4x4 { float m[16]; };

// ---------- 读取层（只读，走内核驱动 gg_read） ----------
// 按游戏对象基址 + 偏移读任意字段；CF 铁律：只读不写
uint64_t  R64(uint64_t base, uint32_t off);       // 读 8B 引用/指针
uint32_t  R32(uint64_t base, uint32_t off);       // 读 u32
uint8_t   R8 (uint64_t base, uint32_t off);       // 读 u8
Vec3      RV3(uint64_t base, uint32_t off);       // 读 12B 向量
std::string RStr(uint64_t base, uint32_t off);    // 读字符串（NickName 锚定用）

// ---------- 结构偏移（cf_runtime_offsets.tsv 实锤） ----------
namespace CF {
    constexpr uint32_t ESSM_THREAD_ENTITYS = 0x18;  // EntityStateSyncManager.m_ThreadEntitys (List)
    constexpr uint32_t ESSM_LOCAL_PAWN_POS = 0x3C;  // EntityStateSyncManager.m_localPawnPos (Vec3)
    constexpr uint32_t LEC_ENTITY_DIC      = 0x18;  // LogicalEntityCenter.m_EntityDic (Dictionary)

    constexpr uint32_t LE_ENTITY_ID    = 0x18;
    constexpr uint32_t LE_IS_RELEVANT  = 0x20;
    constexpr uint32_t LE_POSITION     = 0x24;  // Vec3
    constexpr uint32_t LE_ROTATION     = 0x30;  // Vec3

    constexpr uint32_t PE_CAMP    = 0x44;
    constexpr uint32_t PE_ROLE_ID = 0x48;
    constexpr uint32_t PE_IS_ALIVE= 0x58;

    constexpr uint32_t LP_NICKNAME  = 0x18;  // LocalPlayer.m_NickName
    constexpr uint32_t LP_CAMP      = 0x20;
    constexpr uint32_t LP_CONTROLLER= 0x28;
}

// ---------- il2cpp 容器布局（标准结构） ----------
// List<T>:  { T* _items(Array); int _size; int _version; }
//   List @0x0:  klass@0 monitor@0x8 _items@0x10 _size@0x18 _version@0x1c
//   Array    :  klass@0 monitor@0x8 length@0x10 data@0x18
struct ListHeader { uint64_t klass; uint64_t monitor; uint64_t items; int32_t size; };
struct ArrayHeader{ uint64_t klass; uint64_t monitor; int32_t length; };

// Dictionary<K,V>: { int* buckets; Entry[] entries; int count; ... }
//   Entry: { int hashCode; int next; K key; V value; }   (泛型内联)
struct DictHeader { uint64_t klass; uint64_t monitor; uint64_t buckets; uint64_t entries; int32_t count; };

// ---------- 游戏对象基址（运行时注入，见第四节锚定法） ----------
struct CF_Base {
    uint64_t entityStateSyncMgr;   // EntityStateSyncManager 实例
    uint64_t localPlayer;          // LocalPlayer 实例（可选）
    uint64_t worldCamera;          // UnityEngine.Camera 实例（矩阵 TODO）
};
```

---

## 三、核心算法

### 3.1 WorldToScreen（Unity 列主序）

```cpp
// matrix: native Camera 的 view*proj（列主序）。Unity 世界坐标 → 屏幕
bool WorldToScreen(const Vec3& world, const Mat4x4& m, int sw, int sh, float& sx, float& sy, float& dist) {
    // 列主序取行：row_i = { m[0*4+i], m[1*4+i], m[2*4+i], m[3*4+i] }
    float cx = m[0]*world.x + m[4]*world.y + m[8]*world.z + m[12];
    float cy = m[1]*world.x + m[5]*world.y + m[9]*world.z + m[13];
    float cw = m[3]*world.x + m[7]*world.y + m[11]*world.z + m[15];
    if (cw < 0.001f) return false;                 // 镜头后方剔除
    float inv = 1.f / cw;
    float nx = cx * inv, ny = cy * inv;            // NDC
    sx = (sw * 0.5f) + nx * sw * 0.5f;
    sy = (sh * 0.5f) - ny * sh * 0.5f;             // Y 翻转
    dist = cw;
    return true;
}
```

### 3.2 实体遍历 —— 优先 List（m_ThreadEntitys），字典兜底

```cpp
// 路线 A：EntityStateSyncManager.m_ThreadEntitys 是 List<LogicalEntity>（引用数组）
std::vector<uint64_t> ReadEntityList(uint64_t essm) {
    std::vector<uint64_t> out;
    uint64_t list = R64(essm, CF::ESSM_THREAD_ENTITYS);
    if (!list) return out;
    ListHeader lh = ReadT<ListHeader>(list);
    if (!lh.items || lh.size <= 0 || lh.size > 4096) return out;   // 上限保护
    ArrayHeader ah = ReadT<ArrayHeader>(lh.items);
    int n = (ah.length < lh.size) ? ah.length : lh.size;
    for (int i = 0; i < n; i++)
        out.push_back(R64(lh.items + 0x18 + (size_t)i * 8));       // 元素引用
    return out;
}

// 路线 B（兜底）：LogicalEntityCenter.m_EntityDic 是 Dictionary<int,LogicalEntity>
// entries 元素 = { hashCode u32, next u32, key u32(填充), value u64 } = 24B
std::vector<uint64_t> ReadEntityDict(uint64_t lec) {
    std::vector<uint64_t> out;
    uint64_t dict = R64(lec, CF::LEC_ENTITY_DIC);
    if (!dict) return out;
    DictHeader dh = ReadT<DictHeader>(dict);
    if (!dh.entries || dh.count <= 0 || dh.count > 4096) return out;
    for (int i = 0; i < dh.count; i++) {
        uint64_t e = dh.entries + 0x18 + (size_t)i * 24;
        uint64_t val = R64(e, 16);                 // Entry.value @ +16
        if (val) out.push_back(val);
    }
    return out;
}
```

### 3.3 主循环（每帧）

```cpp
void EspTick(CF_Base& b, int sw, int sh) {
    // 1. 读矩阵（TODO：ViewMatrix 定位后实现）
    Mat4x4 vp = ReadViewMatrix(b.worldCamera);     // TODO
    // 2. 本地坐标（过滤用：距离）
    Vec3 localPos = RV3(b.entityStateSyncMgr, CF::ESSM_LOCAL_PAWN_POS);
    // 3. 遍历实体
    for (uint64_t ent : ReadEntityList(b.entityStateSyncMgr)) {
        if (!ent) continue;
        if (!R8(ent, CF::LE_IS_RELEVANT)) continue;
        uint32_t camp = R32(ent, CF::PE_CAMP);     // 阵营（PawnEntity）
        uint32_t alive = R32(ent, CF::PE_IS_ALIVE);
        if (camp == myCamp || !alive) continue;    // 过滤
        Vec3 pos = RV3(ent, CF::LE_POSITION);
        float sx, sy, dist;
        if (!WorldToScreen(pos, vp, sw, sh, sx, sy, dist)) continue;
        DrawBox(sx, sy, dist);                     // 绘制（Overlay 层）
    }
}
```

---

## 四、对象基址定位（m_NickName 锚定法，⚠️ 有封号风险）

日志 08-18 定位方案（未实测）：

```
1. gg 搜本地玩家昵称字符串（bytes）→ 得到字符串地址 S
2. gg 搜 qword=S（指针反查）→ 命中处即引用 S 的地方
3. 从命中地址 -0x18 即可能为 LocalPlayer 实例基址（m_NickName @ 0x18）
4. 验证：+0x28 m_PlayerController 读出的指针能解引用 → 确认
5. EntityStateSyncManager 实例：沿 m_PlayerController 或另锚定
```

**风险标注**：08-18 封号（7 天）的触发动作正是"昵称字符串搜索 + qword 反查"。若本账号已解封，**操作前权衡**；优先改为：
- 只读直读已初始化对象（不做字符串搜索）：进对局后先试 `m_localPawnPos` 特征（本地玩家坐标浮点变化）定位 ESSM
- 或复用 08-19 已验证的 Il2CppClass 链（FieldInfo 反查，只读）替代字符串反查

---

## 五、待办清单（按序）

| # | 项 | 方法 | 依赖 |
|---|---|---|---|
| 1 | **ViewMatrix 定位** | r2 反汇编 Camera::worldToCameraMatrix / 运行时矩阵特征搜索 | 游戏开着（主界面即可） |
| 2 | **ESSM 实例基址** | m_localPawnPos 浮点变化法 / NickName 锚定（风险） | 进对局 |
| 3 | **实体列表验证** | 读 m_ThreadEntitys 长度/元素，对照对局人数 | 进对局 |
| 4 | 完整跑通 | 矩阵 + 基址 + 列表三合一 | 1-3 完成 |

---

*对抗样本框架，仅限授权安全研究/防御分析。*

---

## CF Pandora SDK Lua 逆向（_G 全局表定位）

> 日期：2026-08-20 | 状态：**_G 定位成功（实锤）**
> 配套脚本：`ai_workspace/scripts/cf_pandora_*.py`（pandora_disasm 反汇编 / globals3 批量读 / globals5 字符串反推 / g_dump 全链 dump）

## 一、为什么是 Pandora

- CF 游戏逻辑跑在腾讯 **Pandora SDK 自带 Lua**（libpandora.so，479KB，585 导出，类型 `pua_State`），**不是** libxlua（影子，方法区全 udf）。
- C# 侧是 xLua 桩（`<>xLuaBaseProxy_*`），真实玩家状态/游戏逻辑全在 Lua 表。
- **铁律不变**：绝不 gg_attach（注入=封号），全程内核只读直读。

## 二、全链（全部运行时实锤，2026-08-20）

```
LuaSvr C++ 实例 (luaState@0x10)
  -> pua_State = 0x7b02dedb50        (主状态, 特征扫描命中)
  -> registry Table = 0x7ab27ed660   (L+0x160 槽)
  -> _G 全局表 = 0x7ab27eded0        (L+0x78 槽, 自引用铁证)
```

| 对象 | 地址 | 验证 |
|---|---|---|
| pua_State | 0x7b02dedb50 | alloc@0xd0=libpandora+0x1bd5c + 自指@0x170 |
| registry | 0x7ab27ed660 | C# 类型注册表（UnityEngine.*/com.tencent.* 256 node）|
| **_G** | **0x7ab27eded0** | `_G._G == 自己` + print/require/pairs + 游戏模块全在 |

## 三、pua_State 布局（0x270B，pua_newstate@0x2e228 反汇编）

| 偏移 | 字段 | 说明 |
|---|---|---|
| +0x00 | GCObject next | GC 链 |
| +0x08 | tt=8 / marked | 头 |
| +0x10 | top | 栈顶（TValue* 或索引）|
| +0x18 | base | 栈底 |
| **+0x20** | **-> L+0xc0** | **l_G 内嵌结构指针（自引用）** |
| +0x28 | ci 数组尾 | CallInfo 数组结束指针（步长 0x28）|
| +0x38 | 当前 func 槽 | 栈相关 |
| +0x40 | stack 基址 | |
| +0x50 | ci 数组基址 | |
| +0x78 | **_G 槽** | `{value=0x7ab27eded0, tt=5}`（getfield -10002 分支）|
| +0x88 | 模块 env 缓存 | `{value=package表0x7ab27eedd0, tt=5}`（getfield -10001 分支）|
| +0xc0 | strt.hash | stringtable 哈希数组 |
| +0xc8/+0xcc | strt.nuse/size | |
| +0xd0/+0xd8 | allocator/ud | pua_newstate 参数 |
| +0x160/+0x168 | **registry TValue** | {value, tt=5} |
| +0x170 | 自指 | = L 自身 |
| +0x1a0 | metatable 区 | 0x48B |

> 修正历史认知：registry 在 **L+0x160**（=[L+0x20]+0xa0=L+0xc0+0xa0），此前一度误判 l_G 是外部对象；[L+0x20] 实际指向 L 内部 L+0xc0。

## 四、Table / Node / TString 布局（Pandora 紧凑魔改版）

### Table（0x40B 头，luaH_get@0x31474 反汇编）

| 偏移 | 字段 | 标准 Lua 5.4 |
|---|---|---|
| +0x0b | lsizenode（1B）| +0x11 |
| **+0x10** | **metatable 指针** | +0x30（前移！）|
| +0x18 | array（TValue*, 16B/元素）| +0x18 ✓ |
| +0x20 | node（Node*, **0x28B/元素**）| +0x20 ✓ |
| +0x28 | lastfree | +0x28 ✓ |
| +0x38 | alimit（u32）| +0x14（后移！）|

### Node（0x28B = 40B，标准 32B）

```
+0x00  value.value (8B)
+0x08  value.tt   (4B)
+0x10  key.value  (8B)   ← 字符串 key 时 = TString 指针
+0x18  key.tt     (4B)   ← 4=string
+0x20  next       (8B)   ← 独立 next 指针（标准版在 tt 高位）
```

### TString（0x18B 头 + data）

```
+0x00  next（strt 链）
+0x08  tt=4 / +0x09 marked
+0x0c  hash（u32）← 标准 luaS_hash(seed=0)
+0x10  len（u64）
+0x18  data[]
```

### 字符串哈希（重要，2026-08-20 验证）

**标准 Lua 公式，seed=0**：`h ^= ((h<<5) + (h>>2) + byte)`，尾部每 `(len>>5)+1` 步取 1 字节，初值 h=len。
（曾误读 0x2e690 反汇编为 `h=(h*33+b)^h`，用存储 hash 对比后纠正——**务必用 TString+0xc 存储值验证**。）

## 五、伪索引体系（pua_getfield@0x18c04 反汇编）

| idx | 含义 | 取址逻辑 |
|---|---|---|
| -10000 (0x2710) | registry | `[L+0x20]+0xa0` = L+0x160 |
| **-10001 (0x2711)** | 模块 env（L+0x88 缓存）| `[L+0x28]->+8->[0]->+0x18` 存 L+0x88 |
| **-10002 (0x2712)** | **_G 槽** | `L+0x78` |

> 注：`pua_getglobal`/`pua_getregistry` 未导出；内部无代码调 pua_getfield（VM 解释器直访表）。_G 定位最终走**字符串反推法**（见下）而非伪索引。

## 六、_G 定位方法（字符串反推法，可复用）

```
1. 哈希定位 TString: 本地算 "print" 哈希 -> strt.hash[slot] 链上找到 TString=0x7b12e5c380
2. 搜引用: SEARCH_RANGE(min=max=TString, type=4) -> 3 个引用
3. 找 node: 0x7b429bcf50 = {value=print函数0x7b93095b50, tt=6, key=print TS, tt=4}
4. 反推表: node 桶索引 = [TS+0xc] & ((1<<lsizenode)-1) -> 枚举 lsizenode
   -> 桶=70 -> node 基址候选=0x7b429bc460 -> 搜引用 -> 命中 Table+0x20 字段
   -> Table = 0x7ab27eded0（=_G！lsizenode=8 n=256）
5. 验证: 表含 "_G" 自引用键 + print/require/pairs + 游戏模块
```

## 七、_G 内容（174 键，dump 见 cf_g_dump.tsv）

- **标准库**：os/debug/string/table/math/io/coroutine/bit/package + print/require/pairs/ipairs/type/tostring/tonumber/assert/pcall/xpcall/load/loadstring/loadfile/collectgarbage/gcinfo/getfenv/setfenv/module/unpack/next/rawequal/rawset/newproxy
- **游戏全局 `gb_*`**：gb_account(账号str)/gb_myCur(2.0)/gb_myMax(1.0)/gb_total(7.0)/gb_whole(2.0)/gb_curre(0.0|1.0|表)/gb_redPo/gb_share/gb_pageD/gb_shopH/gb_today/gb_subPa...
- **游戏模块表**：APICtrl/GameBook/HallLoop/MainPage/UserCent/CardCtrl/RecordDe/Logger/JsonMana/FlowData/StatsRep/LimitedT/ActSetPa/FullVide/WatchGam/LifeCirc/TableToo/SingleCh/MultiChi/Common/SetAdapt/BaseExt*/Yingyong/cfm2024M...
- **Pandora 特殊**：com/UnityEng/System/this/userData/import/include/__LuaDel/__main_s(=pua_State)/_VERSION

## 八、搜索技术栈（本轮踩坑固化）

- **SEARCH_RANGE**: `{min: 值, max: 值, type: 4, region: 3}` 搜精确 qword 引用（十进制！type=4 必需，type=0 报错）。GET_RESULTS 大分页 + CLEAR_RESULTS。
- **批量读**：一次 READ 拉 0x8000（server 自动分段），比逐字段小读快 ~100 倍（9 分钟 → 数秒）。**严禁逐 node/逐字段小读**。
- pua_State 特征扫描（alloc@0xd0∈libpandora+0x1000 起 + 自指@0x170 + registry@0x160 tt==5）约 8 分钟，可用已知地址跳过。

## 九、下一步

- [ ] `gb_*` 变量语义确认（gb_myCur/gb_myMax/gb_total 疑似局内状态）
- [ ] 游戏模块表深挖：APICtrl/GameBook/HallLoop/MainPage/UserCent 内部结构
- [ ] 定位实时玩家数据（坐标/视角）→ 实体表可能挂在某模块表上
- [ ] Pandora VM 解释器（OP_GETTABUP）反汇编，摸清 getglobal 直接路径
