# 设备端工具链（NDK r30 + Capstone 5.0.1）

> 基线：`3de08a2`（2026-11-27）｜数字口径见 [PROJECT_MAP.md](PROJECT_MAP.md)｜本文性质：**参考（可复制步骤）**
>
> 本文是"换一台机器照着走"的操作手册，不是现状统计。§7（KO 构建链）是 2026-11-27 刚落的
> 实测记录，**以它为准**；其余章节只做了事实校对，未重写。

本文记录 `scripts/build_ndk.bat` 所依赖的完整设备端构建链：工具链实际位置与版本、
Capstone 的获取与交叉编译步骤、批处理参数用法、常见报错处理。换一台机器可以照着走一遍。
§7 另记 KO 内核模块那条**完全独立**的构建链（WSL2 + GKI 内核树 + clang/lld）。

目标产物（全部 aarch64，`android-28`）：

| 产物 | 路径 | 说明 |
|------|------|------|
| `gg-agentd` | `build/agentd/gg-agentd` | 设备端守护进程，动态 PIE 可执行文件 |
| `rwNova33.ko` / `hwBreakpointProc_module.ko` | `build/ko/` | 两个内核模块，**不在本文 §1–§6 的链上**，见 §7 |

---

## 1. 本机工具链现状

| 组件 | 路径 | 版本 |
|------|------|------|
| Android NDK | `D:/Kiln/android-ndk-r30` | r30，`Pkg.Revision = 30.0.16248370` |
| clang / clang++ | `<NDK>/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe` | Clang 21.0.0 |
| CMake | `D:/Kiln/mingw64/bin/cmake.exe` | 4.4.3 |
| Ninja | `D:/Kiln/mingw64/bin/ninja.exe` | 1.13.2 |
| Capstone | `D:/Kiln/capstone/capstone-5.0.1` | 5.0.1（源码自编，aarch64 静态库） |
| adb | `D:/Kiln/platform-tools/adb.exe` | 用于真机验证，构建本身不需要 |

> **关键差异**：NDK r30 的 `toolchains/llvm/prebuilt/windows-x86_64/bin/` 下**不再自带
> `ninja.exe` 和 `cmake.exe`**（r25 及更早版本带）。因此交叉编译 Capstone 时，
> 生成器用主机上的 Ninja（`D:/Kiln/mingw64/bin/ninja.exe`），并通过
> `CMAKE_MAKE_PROGRAM` 显式指过去；NDK 只提供 toolchain 文件与编译器。

目标三元组：`aarch64-linux-android28`（ABI `arm64-v8a`，API 28）。
对应的编译器包装脚本为 `<NDK>/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android28-clang.cmd`。

---

## 2. 获取 Capstone 5.0.1 源码

官方 tag 源码包（codeload 直连可用；国内不通时改用镜像）：

```bash
mkdir -p D:/Kiln/_download
curl -L --fail -o D:/Kiln/_download/capstone-5.0.1.tar.gz \
  "https://codeload.github.com/capstone-engine/capstone/tar.gz/refs/tags/5.0.1"
sha256sum D:/Kiln/_download/capstone-5.0.1.tar.gz
```

本次实际下载结果：

- 地址：`https://codeload.github.com/capstone-engine/capstone/tar.gz/refs/tags/5.0.1`
- 大小：7,654,195 字节
- SHA256：`2b9c66915923fdc42e0e32e2a9d7d83d3534a45bb235e163a70047951890c01a`
- 镜像：**未使用**，直连返回 200 且 4 秒内下完

镜像备选（把上面的 URL 替换为下面任意一条，其余不变）：

```text
https://gh-proxy.com/https://github.com/capstone-engine/capstone/archive/refs/tags/5.0.1.tar.gz
https://ghfast.top/https://github.com/capstone-engine/capstone/archive/refs/tags/5.0.1.tar.gz
```

>`github.com/.../archive/...` 会 302 到 `codeload.github.com`，走镜像时由镜像代为回源；
>下载后务必用 `sha256sum` 与上面的值比对（镜像返回的应是同一份 tar.gz，哈希一致）。

解压（注意：**zip 必须用系统 tar**，msys 自带 tar 不认 zip；`.tar.gz` 两者皆可，这里统一用系统 tar）：

```bash
mkdir -p D:/Kiln/_build/capstone
cd D:/Kiln/_build/capstone
C:/Windows/System32/tar.exe -xzf D:/Kiln/_download/capstone-5.0.1.tar.gz
# 得到 D:/Kiln/_build/capstone/capstone-5.0.1
```

---

## 3. 交叉编译 arm64 静态库

### 3.1 先确认需要哪些架构

`agentd/disasm.c` 只用到一个架构：

```c
cs_open(CS_ARCH_ARM64, CS_MODE_ARM, &handle);
```

即 **仅 AArch64**（`CS_ARCH_ARM64` 是 AArch64 的别名）。没有用到 ARM32/MIPS/x86 等，
因此只开 AArch64 支持，编译量与库体积都最小。

> **坑**：Capstone 5.0.1 的 CMake 选项名是 `CAPSTONE_ARM64_SUPPORT`，**不是**
> `CAPSTONE_AARCH64_SUPPORT`。后者不会报错——CMake 只提示 unused variable 并忽略，
> 配合 `CAPSTONE_ARCHITECTURE_DEFAULT=OFF` 会生成一个**不含任何架构**的
> `libcapstone.a`：链接照样通过（`CS_ARCH_ARM64` 只是枚举值），但运行时 `cs_open()`
> 返回 `CS_ERR_ARCH`，反汇编功能静默失效。

### 3.2 配置

```bash
NDK=D:/Kiln/android-ndk-r30
SRC=D:/Kiln/_build/capstone/capstone-5.0.1
BUILD=D:/Kiln/_build/capstone/build-arm64

D:/Kiln/mingw64/bin/cmake.exe -S "$SRC" -B "$BUILD" -G Ninja \
  -DCMAKE_MAKE_PROGRAM="D:/Kiln/mingw64/bin/ninja.exe" \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-28 \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF \
  -DCAPSTONE_BUILD_TESTS=OFF \
  -DCAPSTONE_BUILD_CSTOOL=OFF \
  -DCAPSTONE_ARCHITECTURE_DEFAULT=OFF \
  -DCAPSTONE_ARM64_SUPPORT=ON \
  -DCMAKE_INSTALL_PREFIX="D:/Kiln/capstone/capstone-5.0.1"
```

配置成功的标志之一是输出里出现：

```text
-- The C compiler identification is Clang 21.0.0
Enabling CAPSTONE_ARM64_SUPPORT
-- Configuring done
```

**只看到 `Enabling CAPSTONE_ARM64_SUPPORT` 这一行架构才说明生效**；如果一行都没有，
说明架构选项名写错了。

### 3.3 编译 + 安装

```bash
D:/Kiln/mingw64/bin/cmake.exe --build "$BUILD"          # 13 个编译单元，约 2 秒
D:/Kiln/mingw64/bin/cmake.exe --install "$BUILD"
```

本机实测：配置 1.0 s，编译 1.6 s，产出 `libcapstone.a` 约 4.6 MB。

### 3.4 目录布局（脚本期望的形状）

`cmake --install` 会把静态库放到 `lib/` 子目录，而 `build_ndk.bat` 检查的是
`%CAPSTONE%\libcapstone.a`（安装根目录下）。所以安装后需要再复制一份到根：

```bash
cp D:/Kiln/capstone/capstone-5.0.1/lib/libcapstone.a \
   D:/Kiln/capstone/capstone-5.0.1/libcapstone.a
```

最终结构：

```text
D:/Kiln/capstone/capstone-5.0.1/
  include/capstone/capstone.h      # 头文件（--include 指向 include/）
  libcapstone.a                    # 构建脚本检查的位置
  lib/libcapstone.a                # cmake --install 的原始输出（保留亦可）
  lib/cmake/capstone/...           # 可选，供 CMake 项目 find_package 用
```

验证静态库确实是 aarch64（不是主机版冒充）：

```bash
BIN=D:/Kiln/android-ndk-r30/toolchains/llvm/prebuilt/windows-x86_64/bin
"$BIN/llvm-readelf.exe" -h D:/Kiln/capstone/capstone-5.0.1/libcapstone.a | grep -E "Class:|Machine:"
#   Class:   ELF64
#   Machine: AArch64
"$BIN/llvm-nm.exe" --defined-only D:/Kiln/capstone/capstone-5.0.1/libcapstone.a | grep AArch64_get_insn_id
#   0000000000000000 T AArch64_get_insn_id
```

---

## 4. `scripts/build_ndk.bat` 用法

```text
usage: build_ndk.bat [NDK dir] [Capstone dir]
  NDK default:      D:\Kiln\android-ndk-r30
  Capstone default: D:\Kiln\capstone\capstone-5.0.1
```

两个参数都可省略；省略时使用上面的默认路径。换机器或用多版本 NDK 时按位置传参：

```bat
scripts\build_ndk.bat D:\Kiln\android-ndk-r30 D:\Kiln\capstone\capstone-5.0.1
```

从 worktree 根目录直接跑（cmd 下）：

```bat
scripts\build_ndk.bat
```

Git Bash 下等价写法（`//c` 防止 msys 把 `/c` 当路径转换）：

```bash
cmd //c "scripts\build_ndk.bat"
```

### 4.1 脚本做了什么

1. 用 `aarch64-linux-android28-clang.cmd` 把 `agentd/*.c` + `third_party/cJSON.c` 编成
   `build/agentd/gg-agentd`（`-O3 -flto`，链接 `libcapstone.a`，`-pie`）。

任一阶段失败会打印 `[FAIL]` 并以非 0 退出，不会留半成品成功提示。

### 4.2 验收

```bash
BIN=D:/Kiln/android-ndk-r30/toolchains/llvm/prebuilt/windows-x86_64/bin
"$BIN/llvm-readelf.exe" -h build/agentd/gg-agentd | grep -E "Class:|Type:|Machine:"
#   Class:   ELF64
#   Type:    DYN (Shared object file)     <- PIE 可执行文件
#   Machine: AArch64
"$BIN/llvm-readelf.exe" -l build/agentd/gg-agentd | grep -A1 INTERP
#   [Requesting program interpreter: /system/bin/linker64]
"$BIN/llvm-readelf.exe" -d build/agentd/gg-agentd | grep FLAGS_1
#   0x... (FLAGS_1)  NOW PIE
```

真机部署另需 `adb devices` 看到设备；无设备时只能验证「编译产得出」。

---

## 5. 常见报错与处理

### `[FAIL] D:\Kiln\capstone\capstone-5.0.1\libcapstone.a not found.`

库没编或只装到了 `lib/` 子目录。按 §3.3–3.4 编译并复制到安装根目录。

### 配置阶段没有任何 `Enabling CAPSTONE_xxx_SUPPORT` 输出

架构选项名写错（例如用了不存在的 `CAPSTONE_AARCH64_SUPPORT`）。改回
`-DCAPSTONE_ARM64_SUPPORT=ON`，删除 `CMakeCache.txt` 后重新配置。

### 编译通过、运行时 `disasm` 返回空

同上：库里没有 AArch64 后端。用 §3.4 的 `llvm-nm | grep AArch64_get_insn_id` 确认。

### `[FAIL] NDK clang not found at ...`

NDK 路径不对/版本不同。检查 `%NDK%\toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android28-clang.cmd`
是否存在；r27d 之类旧默认路径在本机并不存在，传入实际路径即可。

### 批处理里的 `^` 续行莫名失效 / 只编了第一个源文件

`build_ndk.bat` 里有 `^` 续行。**cmd 按 GBK 解析批处理，UTF-8 中文注释会让续行符被吞掉**，
后续行被当成独立命令。因此 `.bat` 内部只允许 ASCII；注释一律写 `rem` 英文。
编辑后自查：

```bash
LC_ALL=C grep -nP "[^\x00-\x7F]" scripts/build_ndk.bat   # 应为空
```

### `cmake: command not found` / `ninja: command not found`

NDK r30 不自带 cmake/ninja。把 `D:/Kiln/mingw64/bin` 加入 PATH，或像 §3.2 那样写全路径。

### Git Bash 里 `-DCMAKE_TOOLCHAIN_FILE=/d/...` 之类路径失效

msys 会把 `/tmp/...`、`/d/...` 改写成本地路径。统一用 `D:/...` 正斜杠形式，
批处理内部用 `D:\...` 反斜杠。

### `file: command not found`

Git Bash 未提供 `file`。用 NDK 的 `llvm-readelf.exe` 看 ELF 头，或直接看扩展名与
`readelf -h` 输出（见 §4.2）。

---

## 6. 换机器清单

1. 安装 NDK r30 到任意目录，记下路径（下文 `<NDK>`）。
2. 安装 CMake ≥ 3.15 与 Ninja，加入 PATH。
3. 按 §2 下载 capstone 5.0.1 并校验 SHA256。
4. 按 §3.2–3.3 交叉编译，按 §3.4 摆放目录。
5. 跑 `scripts\build_ndk.bat <NDK 目录>`（Capstone 在非默认位置时传第二个参数）。
6. 按 §4.2 校验三个产物的 ELF 头。

---

## 7. KO 内核模块构建（WSL2 + GKI 6.12 树）

§1–§6 的链只产出 `gg-agentd`。两个内核模块（`rwNova33.ko` = 内存通道、
`hwBreakpointProc_module.ko` = 硬件断点）必须用**与设备同源的内核树**在 Linux 下编，
和 NDK 那条链没有任何交集。这一节把这条链的环境事实、恢复步骤和待补录变量固定下来，
避免下次又靠翻 `build/` 里的构建痕迹猜。

### 7.1 本机现状（2026-11-27 实测）

| 项 | 事实 |
|---|---|
| 发行版 | WSL2 `Ubuntu 24.04.5`（`wsl -l -v` → `Ubuntu / Stopped / 2`） |
| WSL 内核 | `6.18.58.1-microsoft-standard-WSL2`（`wsl -d Ubuntu -- uname -a` 正常返回） |
| 编译器 | `clang 18.1.3`，`/usr/local/bin/clang` → `/usr/lib/llvm-18/bin/clang` |
| LLVM 工具 | `llvm-ar` / `ld.lld` 在 `/usr/bin`（`llvm-18` 包），`make` / `python3` / `bc` 均在 PATH |
| GKI 树（WSL 内） | `/root/kernel_common-android16-6.12`、`/root/gki` 均已 `olddefconfig`（有 `include/generated/autoconf.h`，`include/config/kernel.release = 6.12.69-android16-6-4k`），**都没有 `vmlinux` / `Module.symvers`** |
| 已编译痕迹 | `/root/gkiko/Module.symvers` 存在（该树曾跑到 modpost） |
| 设备真值 config | 脚本默认路径 `/mnt/c/Windows/Temp/ggdeck_verify/device.config` **当前不存在**，须按 §7.4 第 3 步重新导出 |

`HCS_E_SERVICE_NOT_AVAILABLE` 已出现过：WSL 起不来时 `vmcompute`（Host Compute
Service）/ `hns` 没在跑，或 Hyper-V 平台能力被关。**报告当天（11-27）复测时
`Get-Service vmcompute,hns` 两项均为 `Running`，`wsl -d Ubuntu -- uname -a` 正常**，
故按「可恢复的间歇故障」对待，构建前先跑一次这条命令自检，别把 WSL 没起当成编译失败。

### 7.2 仓库里到底记了哪些路径（核对结论）

| 位置 | 记录内容 | 备注 |
|---|---|---|
| `scripts/build_hwbp_ko.sh` | 默认 `KSRC=/root/kernel_common-android16-6.12`、`DEVCONF=/mnt/c/Windows/Temp/ggdeck_verify/device.config` | **本机 WSL 唯一有成文默认值的一处** |
| `scripts/build_rwproc_ko.sh` | 只认环境变量 `KERN_SRC` / `DEV_KO_DIR` / `OUT_DIR`（默认 `build/ko`），没有默认路径 | 必须显式传 |
| `docs/engineering/GG-GHOST.md` §5.1 | Linux Mint VM `king@192.168.42.128`，内核树 `/opt/gki` | **另一台机器**，本机 WSL 用不上 |
| `ko/rwProcMem33/docs-afei/full_alignment.md` | `/home/king/gki-6.12` | 上游作者环境 |
| `build/rwProcMem33/**/.*.cmd` | 只有 `savedcmd_/mnt/d/project/workbuddy/GG-mcp/build/rwProcMem33/...`（模块目录本身） | 轨迹里**不含** `-C <内核树>` 的绝对路径，无法反推上次用的树 |

结论：**「上次构建用的是哪棵树」不可从仓内痕迹恢复**，只能按 §7.4 重新指定并在
`ko/build.env` 里补录。

### 7.3 恢复步骤（按顺序）

```bash
# 0) WSL 自检（HCS_E_SERVICE_NOT_AVAILABLE 就是卡在这一步）
wsl -d Ubuntu -- uname -a
#   失败时（Windows 侧，管理员 PowerShell）：
#     Get-Service vmcompute,hns        # 应为 Running；否则 Start-Service vmcompute,hns
#     wsl --shutdown                    # 再重试；仍失败则检查
#     dism /online /get-featureinfo /featurename:VirtualMachinePlatform
#     以及 BIOS 里的 VT-x/SVM 是否开启
```

```bash
# 1) 工具链自检
for t in clang llvm-ar ld.lld make python3 bc; do command -v $t || echo "MISSING $t"; done
clang --version | head -1        # 期望 18.x

# 2) 准备内核树：必须是与设备同源的 GKI android16-6.12，且已 olddefconfig
#    （只有 6.12.69 + 设备真值 config，struct module 才是设备的 1600 字节）
cd <GKI 树> && make ARCH=arm64 LLVM=1 olddefconfig
cat include/config/kernel.release   # 期望 6.12.69-android16-6-4k

# 3) 设备真值 config（默认路径丢了就重新导出）
adb exec-out "su -c 'cat /proc/config.gz'" > device_config.gz && gunzip -f device_config.gz
#   放到 build_hwbp_ko.sh 的第二个参数位置（默认 /mnt/c/Windows/Temp/ggdeck_verify/device.config）

# 4) 编两个模块
bash scripts/build_hwbp_ko.sh <GKI 树> <device.config>     # hwbp
KERN_SRC=<GKI 树> DEV_KO_DIR=<设备厂商 ko 目录> bash scripts/build_rwproc_ko.sh

# 5) CRC 修补（设备 CONFIG_MODVERSIONS=y，必须）
python3 scripts/patch_ko_versions.py <DEV_KO_DIR> build/ko/*.ko
```

验收判据（与 `build_hwbp_ko.sh` 第 6 步一致）：

- `.gnu.linkonce.this_module` 段 = `0x640`（1600 字节）。不是这个值 = 树不完整或没用
  设备 config，`insmod` 会被内核拒绝。
- `vermagic` 含 `6.12.69-android16-6-4k`。
- `__versions` / `__version_ext_crcs` 为空属正常（树没编过 `vmlinux` 就没有权威 CRC），
  加载靠 `KBUILD_MODPOST_WARN=1` + 内核对未解析符号按名解析；要真 CRC 必须完整编译内核树。

### 7.4 需要补录的变量

写到 `ko/build.env`（骨架已入库，可直接 `source`）。当前空值项必须本机确认后再填，
**不要抄别人的机器路径**：

| 变量 | 含义 | 现状 |
|---|---|---|
| `KERN_SRC` | 已配置的 GKI 源码树（绝对路径） | 待确认（候选见 §7.1，均未编译过 `vmlinux`） |
| `DEV_KO_DIR` | 设备厂商 `*.ko` 目录（CRC 映射来源） | 待确认（Windows 侧样例在 `build/devmod/all/`） |
| `DEVICE_CONFIG` | 设备真值 `.config` | 默认路径已丢失，须重新导出 |
| `SUBLEVEL` / `LOCALVERSION` / `TARGET_KERNEL_RELEASE` | 版本三元组 | 已确认：`69` / `-android16-6-4k` / `6.12.69-android16-6-4k` |
| `STRUCT_MODULE_SIZE` | `this_module` 段期望大小 | 已确认：`0x640` |
| `CLANG_VERSION` | 编译器版本 | 已确认：`18.1.3` |

### 7.5 常见坑（都在脚本注释里踩过一遍）

| 现象 | 原因 / 处理 |
|---|---|
| `expected expression` 卡在 `*.mod.c` 的 `__version_ext_names` | 树没编过 `vmlinux`，modpost 生成 `= ;`。`build_hwbp_ko.sh` 会自动给 `scripts/mod/modpost.c` 打空串兜底；`build_rwproc_ko.sh` 走 `scripts/fix_modc.py` 重试一次 |
| `-Werror` 判死 `anti_ptrace_detection.h` | 模块级 `ccflags-y += -Wno-error`（脚本自己写 Makefile，别手改） |
| `section size must match ... struct module` | 用了 vanilla / 半套 GKI 头。只有完整 GKI 树 + 设备真值 config 才对到 1600 |
| 源码在 Windows checkout 上带 CRLF | `build_rwproc_ko.sh` 会 `sed -i 's/\r$//'`；手工编时先处理，否则内核头解析会炸 |
| 产物名变成 `rwProcMem_module.ko` | 模块改名 `rwNova33` 由脚本写 Makefile（`build/` 不入库，手改那份不生效） |

---

## 8. 部署（`scripts/deploy.ps1`）前置条件

| 项 | 要求 | 说明 |
|---|---|---|
| PowerShell | **7+（`pwsh`）** | 脚本开头检查 `$PSVersionTable.PSVersion.Major`，<7 时打印明确提示并以退出码 **2** 结束，不进入任何部署动作 |
| adb | 在 PATH，且设备处于 `device` 状态 | 多设备时须传 `-Serial` |
| 设备 root | KernelSU `su` 可用 | 脚本用 `su -c` 写 `/data/adb/GG-Ghost`（该目录 shell 用户不可达） |
| 驱动 key | 设备 `/data/adb/GG-Ghost/agentd.conf` 已有，或首次用 `-RwprocMemKey/-RwprocBpKey` 传入 | key 不入库、不打印，日志里只有长度与 md5 前 8 位 |
| WSL（仅重编 KO 时） | 见 §7 | 部署本身不需要 WSL |

### 8.1 为什么不做 Windows PowerShell 5.1 兼容

不是「懒得改」，而是 5.1 与 7 的**原生命令错误模型 + 引号传参**差异会让脚本到处需要分支：

1. **stderr 语义**：5.1 把原生命令（`adb`）写 stderr 的进度/提示包成
   `NativeCommandError` 并终止管道；7 不会。部署脚本几乎每个 adb 调用都要
   `2>&1` 收输出（`Adb-Sh` 还要从输出里解析远端 `GG_ADB_RC=`），5.1 下这些
   全都要额外的 `try/catch` 或临时改 `$ErrorActionPreference`。
2. **引号穿透**：`Adb-Sh` 把 `su -c "..."` 再裹一层 `sh -c '...'`，中间还夹
   `printf "\nGG_ADB_RC=%s\n"`。5.1 在「PowerShell → adb.exe → 设备 sh」三段
   传参时对双引号的再转义规则与 7 不同，`&&`、`$?` 会被吃掉。
3. **实际症状**：2026-11-27 用 5.1 跑，脚本一路跑到「从设备 agentd.conf 读 key」
   才失败并报 `缺少驱动节点 key`（真因是上面第 1 条的 NativeCommandError 被
   `catch` 吞掉），排查成本远高于「让用户装 pwsh」。

结论：**只支持 7+**，并在开头用一次显式检查把错误提前到第 0 步。

