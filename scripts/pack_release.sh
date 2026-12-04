#!/usr/bin/env bash
# pack_release.sh — 把两个 ko + 两个 key 打成一个自解压 .sh
#
# 参照 LQ/TwT 的 makeself 分发形态（shell 头 + gzip tar），但不引入加密、
# 完整性远程策略和 ELF 头篡改——本地交付只需要"一个文件"和"不裸传 key"。
#
# 用法：
#   bash scripts/pack_release.sh <输出.sh> [--ko-dir DIR] [--conf FILE]
#   bash scripts/pack_release.sh --dry-run                 # 只打印会打哪些文件
#   bash scripts/pack_release.sh --verify <包.sh>          # 自解到临时目录并校验
#
# 包内布局（解到 $DIR=/data/adb/GG-Ghost）：
#   ko/rw-driver_<ver>.ko   ko/brk-driver_<ver>.ko
#   agentd.conf            0600，含 NK_MEM / NK_BRK
#   install_ko.sh          原样放进包，unchanged
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT=""
KO_DIR="$ROOT/build/ko_built"
CONF=""
INSTALL="$ROOT/scripts/install_ko.sh"
MODE="pack"
VERIFY_TARGET=""

die() { echo "[ERR] $*" >&2; exit 1; }

while [ $# -gt 0 ]; do
  case "$1" in
    --ko-dir)    KO_DIR="$2"; shift 2 ;;
    --conf)      CONF="$2"; shift 2 ;;
    --dry-run)   MODE="dry"; shift ;;
    --verify)    MODE="verify"; VERIFY_TARGET="$2"; shift 2 ;;
    -h|--help)   sed -n '2,16p' "$0"; exit 0 ;;
    *)           [ -z "$OUT" ] && OUT="$1" || die "多余参数: $1"; shift ;;
  esac
done

# 包里的两个 ko 由 build_ko.sh 落位；文件名带完整 release。
# --verify 只看包内容，不依赖本机的 ko；pipefail 下无匹配不能让脚本静默退出，
# 交给下面的 dry/pack 分支给出明确错误。
MEM_KO="$(ls "$KO_DIR"/rw-driver_*.ko 2>/dev/null | head -1 || true)"
BP_KO="$(ls "$KO_DIR"/brk-driver_*.ko 2>/dev/null | head -1 || true)"

if [ "$MODE" = dry ]; then
  echo "[dry] ko-dir: $KO_DIR"
  echo "[dry] mem: ${MEM_KO:-(未找到)}"
  echo "[dry] bp : ${BP_KO:-(未找到)}"
  echo "[dry] conf: ${CONF:-(未指定 -> 从环境/现有 agentd.conf 取)}"
  echo "[dry] install: $INSTALL"
  exit 0
fi

if [ "$MODE" = verify ]; then
  [ -f "$VERIFY_TARGET" ] || die "包不存在: $VERIFY_TARGET"
  tmp="$(mktemp -d)"
  # 头是固定行数，标记之后才是 gzip 流；用 awk 找到标记行号再 tail。
  skip="$(grep -an '^__PAYLOAD_BELOW__$' "$VERIFY_TARGET" | head -1 | cut -d: -f1)"
  [ -n "$skip" ] || die "包里没有 __PAYLOAD_BELOW__ 标记，不是本脚本产物"
  tail -n "+$((skip + 1))" "$VERIFY_TARGET" | tar -xz -C "$tmp"
  echo "[verify] 解包到 $tmp"
  find "$tmp" -type f -printf '  %P %s bytes\n' | sort
  ls "$tmp"/ko/rw-driver_*.ko  >/dev/null 2>&1 || die "包内缺 rw-driver_*.ko"
  ls "$tmp"/ko/brk-driver_*.ko >/dev/null 2>&1 || die "包内缺 brk-driver_*.ko"
  for f in install_ko.sh agentd.conf; do
    [ -f "$tmp/$f" ] || die "包内缺文件: $f"
  done
  grep -q '^NK_MEM=' "$tmp/agentd.conf" || die "agentd.conf 缺 NK_MEM"
  grep -q '^NK_BRK=' "$tmp/agentd.conf" || die "agentd.conf 缺 NK_BRK"
  echo "[verify] OK：两个 ko + install_ko.sh + 完整 key 都在"
  exit 0
fi

[ -n "$OUT" ] || die "用法: pack_release.sh <输出.sh>"
[ -n "$MEM_KO" ] || die "$KO_DIR 下没有 rw-driver_*.ko，先跑 build_ko.sh"
[ -n "$BP_KO" ] || die "$KO_DIR 下没有 brk-driver_*.ko，先跑 build_ko.sh"
[ -f "$INSTALL" ] || die "缺 install_ko.sh: $INSTALL"

# key 来源：显式 --conf > 环境变量 > 拒绝打包。
# 绝不把 key 明文写进脚本注释或 dry-run 输出。
mem_key="${NK_MEM:-}"
bp_key="${NK_BRK:-}"
if [ -n "$CONF" ]; then
  [ -r "$CONF" ] || die "conf 不可读: $CONF"
  . "$CONF"
  mem_key="${NK_MEM:-}"; bp_key="${NK_BRK:-}"
fi
case "$mem_key$bp_key" in
  '') die "缺 key：设 NK_MEM/NK_BRK 或传 --conf <file>" ;;
  *[!0-9a-fA-F]*) die "key 不是十六进制" ;;
esac

stage="$(mktemp -d)"
mkdir -p "$stage/payload/ko"
cp "$MEM_KO" "$BP_KO" "$stage/payload/ko/"
cp "$INSTALL" "$stage/payload/install_ko.sh"
umask 077
printf 'NK_MEM=%s\nNK_BRK=%s\n' "$mem_key" "$bp_key" > "$stage/payload/agentd.conf"
chmod 600 "$stage/payload/agentd.conf"

# 自解压头：解到 /data/adb/GG-Ghost，保留 agentd.conf 的 0600。
cat > "$stage/head.sh" <<'HEAD'
#!/system/bin/sh
# 自解包：解开后调用 install_ko.sh 加载两个 ko。
# 用法：su -c 'sh GG-release.sh'
set -e
DIR=/data/adb/GG-Ghost
umask 077
mkdir -p "$DIR"
cd "$DIR"
echo "[GG] 解包到 $DIR"
__skip=$(grep -an '^__PAYLOAD_BELOW__$' "$0" | head -1 | cut -d: -f1)
tail -n "+$((__skip + 1))" "$0" | tar -xz -C "$DIR"
chmod 600 "$DIR/agentd.conf"
chmod 755 "$DIR/install_ko.sh"
echo "[GG] 加载驱动"
sh "$DIR/install_ko.sh"
HEAD
echo '__PAYLOAD_BELOW__' >> "$stage/head.sh"

tar -czf "$stage/payload.tar.gz" -C "$stage/payload" .
cat "$stage/head.sh" "$stage/payload.tar.gz" > "$OUT"
chmod 755 "$OUT"
echo "[pack] -> $OUT ($(wc -c < "$OUT") bytes)"
echo "[pack] ko: $(basename "$MEM_KO") + $(basename "$BP_KO")"
rm -rf "$stage"
