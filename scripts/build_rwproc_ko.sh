#!/usr/bin/env bash
# build_rwproc_ko.sh — 在 Linux VM 里重建 rwProcMem33 两个模块（rwProcMem + hwBreakpoint）
#
# 背景: 模块必须在与设备内核同源的 Linux 构建环境里编译（本机 Windows checkout 无内核构建产物）。
# 设备: REDMI myron, 内核 6.12.69-android16-6-4k（GKI android16-6.12, SUBLEVEL=69,
#       CONFIG_CFI_ICALL_NORMALIZE_INTEGERS=y 已开启 —— 见 docs/engineering/RWPROC33_ADAPTER.md §十）
#
# 用法:
#   KERN_SRC=/path/to/android16-6.12 \
#   DEV_KO_DIR=/path/to/device_vendor_kos \
#   bash scripts/build_rwproc_ko.sh
#
# 环境变量:
#   KERN_SRC    内核源码树（已 make gki_defconfig + 生成 vmlinux/Module.symvers + auto.conf）
#   DEV_KO_DIR  设备厂商模块目录（*.ko, 用于 patch_ko_versions.py 建符号→CRC 映射;
#               Windows 侧样例在 build/devmod/all/）
#   NDK         可选: Android NDK 根目录（默认自动探测 PATH 里的 clang）
#   OUT_DIR     可选: 输出目录（默认 build/ko）
#
# 产物:
#   $OUT_DIR/rwNova33.ko  $OUT_DIR/hwBreakpointProc_module.ko（已 CRC 修补）
#
# 注意: 若在 Windows checkout 上运行, 先处理 CRLF（sed -i 's/\r$//' 本脚本与全部 .c/.h）,
#       并补齐大小写撞名文件（见 RWPROC33_ADAPTER.md §十 构建节）。
set -euo pipefail

: "${KERN_SRC:?需要 KERN_SRC=<内核源码树路径>}"
: "${DEV_KO_DIR:?需要 DEV_KO_DIR=<设备厂商模块目录>}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/build/rwProcMem33"
HWBP_DIR="$SRC/hwBreakpointProcModule/hwBreakpointProc_module"
RWMEM_DIR="$SRC/rwProcMem33Module/rwProcMem_module"
OUT_DIR="${OUT_DIR:-$ROOT/build/ko}"
mkdir -p "$OUT_DIR"

# ---- 工具链探测 ----
if [ -n "${NDK:-}" ]; then
  CLANG="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang"
  export PATH="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH"
else
  CLANG="${CLANG:-clang}"
fi
command -v "$CLANG" >/dev/null || { echo "[ERR] 找不到 clang: $CLANG（装 NDK 或 clang-18, 或设 NDK=...）"; exit 1; }
echo "[build] clang: $CLANG"
"$CLANG" --version | head -1

# LLVM 工具（llvm-ar/llvm-nm/ld.lld）须在 PATH
for t in llvm-ar llvm-nm ld.lld llvm-strip; do command -v "$t" >/dev/null || { echo "[ERR] 缺 $t（LLVM 工具链不完整）"; exit 1; }; done

# ---- 强制校验：结构体布局必须等于设备真值 ----
# 构建树 .config 一旦漂移，模块里的编译期偏移就整体错位，内核不会报错
# （2026-11-27 事故：编出的 .ko 里 task_struct.pid 是 0x648，设备是 0x708）。
# 探针 include scripts/ko_layout_assert.h，把设备 BTF 的偏移写成 _Static_assert。
echo "== 结构体布局强制校验（设备真值）=="
PROBE=/root/ko-layout-probe
rm -rf "$PROBE"; mkdir -p "$PROBE"
printf 'obj-m += probe.o\nccflags-y += -Wno-error\n' > "$PROBE/Makefile"
# 探针是完整模块：必须有 MODULE_LICENSE，否则 modpost 直接 error 退出。
printf '#include <linux/module.h>\n#include "%s/scripts/ko_layout_assert.h"\nMODULE_LICENSE("GPL");\n' \
    "$ROOT" > "$PROBE/probe.c"
if ! make -C "$KERN_SRC" M="$PROBE" ARCH=arm64 LLVM=1 CC="$CLANG" \
        KBUILD_MODPOST_WARN=1 modules > /tmp/gg_layout_probe.log 2>&1; then
  echo "[ERR] 结构体布局与设备真值不一致 —— 构建树 .config 漂移，拒绝构建"
  grep -m5 -E 'GG_LAYOUT|error:' /tmp/gg_layout_probe.log | sed 's/^/  /'
  exit 1
fi
echo "  OK: 12 项布局与设备 BTF 一致"

build_mod() { # $1=模块目录 $2=模块名
  local dir="$1" name="$2"
  echo "== 构建 $name =="
  # 防 CRLF（Windows checkout 常见）
  find "$dir" -name '*.c' -o -name '*.h' | xargs sed -i 's/\r$//' 2>/dev/null || true
  if ! make -C "$KERN_SRC" M="$dir" ARCH=arm64 LLVM=1 CC="$CLANG" \
       KBUILD_MODPOST_WARN=1 modules -j"$(nproc)"; then
    # modpost 在版本表为空时会把 __version_ext_names 生成成 `= ;`（非法 C），
    # clang 报 "expected expression"。这是上游缺陷，见 RWPROC33_ADAPTER.md §10.4.1。
    # 修补后重编一次即可 —— 不修的话换台机器永远编不出能用的 .ko。
    if [ -f "$dir/$name.mod.c" ]; then
      echo "  [fix] modpost 版本表为空导致的 __version_ext_names 缺陷，修补后重试"
      python3 "$ROOT/scripts/fix_modc.py" "$dir/$name.mod.c"
      make -C "$KERN_SRC" M="$dir" ARCH=arm64 LLVM=1 CC="$CLANG" \
           KBUILD_MODPOST_WARN=1 modules -j"$(nproc)"
    else
      echo "  [ERR] 构建失败且没有生成 $name.mod.c，无法自动修补"
      return 1
    fi
  fi
  cp "$dir/$name.ko" "$OUT_DIR/$name.ko"
  # 内核 CONFIG_DEBUG_INFO=y 时 ccflags -g0 压不住，编译后 strip 掉 .debug_*
  # （保留 .symtab/__versions）。换机器重编也能保证产物不带构建机调试信息。
  llvm-strip --strip-debug "$OUT_DIR/$name.ko"
  echo "  -> $OUT_DIR/$name.ko"
}

# 2026-10-23: 模块改名 rwProcMem_module -> rwNova33（源文件名仍是 rwProcMem_module.c）。
# 产物跟模块名走；apr_dlkm 是上游原始名，不要再产生。
#
# Makefile 的**唯一事实源是 ko/rwProcMem33/ 快照**（它入库、带完整注释）：
# build/ 整体被 .gitignore 忽略，在里面改 Makefile 换台机器就丢（试过 git add -f，
# 索引里加不进去）。历史上脚本自己 printf 一份、快照又有一份，导致
# check_ko_src_sync 常态报 Makefile 漂移（2026-11-27 收口：改成直接 cp 快照版）。
# 快照版里已含 -g0 与 -ffile-prefix-map=$(src)=/build（不生成 DWARF、重写 __FILE__）。
cp "$ROOT/ko/rwProcMem33/rwProcMem33Module/rwProcMem_module/Makefile" "$RWMEM_DIR/Makefile"
build_mod "$RWMEM_DIR" "rwNova33"
# hwbp 在完整 GKI 树上会因 anti_ptrace_detection.h 的两个未使用 static 函数
# 被 -Werror 判死（KCFLAGS 压不住内核自带的 -Werror），快照版 Makefile 里
# 用模块级 ccflags-y += -Wno-error 解决。同样以快照为唯一事实源。
cp "$ROOT/ko/rwProcMem33/hwBreakpointProcModule/hwBreakpointProc_module/Makefile" "$HWBP_DIR/Makefile"
build_mod "$HWBP_DIR"  "hwBreakpointProc_module"   || echo "[WARN] hwbp 编译失败，沿用已有 rwNova_6.12.69.ko"

echo "== CRC 修补（对齐设备 Xiaomi 内核的 MODVERSIONS）=="
python3 "$ROOT/scripts/patch_ko_versions.py" "$DEV_KO_DIR" \
       "$OUT_DIR/hwBreakpointProc_module.ko" \
       "$OUT_DIR/rwNova33.ko"

echo "== 完成 =="
ls -l "$OUT_DIR"/*.ko
echo "下一步: 把两个 .ko push 到设备 /data/adb/GG-Ghost/ko/ 后执行 install_ko.sh"
