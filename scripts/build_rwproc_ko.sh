#!/usr/bin/env bash
# 兼容旧入口；构建逻辑统一在 build_ko.sh。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
exec bash "$ROOT/scripts/build_ko.sh" rwproc "$@"
