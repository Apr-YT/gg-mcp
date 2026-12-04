#!/usr/bin/env bash
# 兼容旧入口；构建逻辑统一在 build_ko.sh。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if [ -n "${1:-}" ]; then export KERN_SRC="$1"; fi
if [ -n "${2:-}" ]; then export DEVICE_CONFIG="$2"; fi
exec bash "$ROOT/scripts/build_ko.sh" hwbp
