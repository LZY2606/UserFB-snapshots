#!/usr/bin/env bash
# 启动安装向导的浏览器服务（真实 Go HTTP 服务 + 内嵌页面）。
# 用法:
#   scripts/demo.sh                 # 使用 $TMPDIR 下的独立演示目录
#   WIZARD_ADDR=127.0.0.1:18081 scripts/demo.sh
#   WIZARD_ROOT=/path/to/empty/dir scripts/demo.sh
# 然后用浏览器打开脚本打印的 http://127.0.0.1:PORT/ ，按 docs/browser-demo.md 操作。
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PKG_DIR="$REPO_ROOT/package"
ROOT="${WIZARD_ROOT:-${TMPDIR:-/tmp}/intranet-wizard-demo/target}"
ADDR="${WIZARD_ADDR:-127.0.0.1:18080}"
BIN_DIR="${TMPDIR:-/tmp}/wizard-demo"
BIN="$BIN_DIR/wizard"

mkdir -p "$ROOT" "$BIN_DIR"
echo "[demo] building wizard binary..."
( cd "$REPO_ROOT" && go build -o "$BIN" . )

echo "[demo] package : $PKG_DIR"
echo "[demo] root    : $ROOT  (the ONLY writable directory)"
echo "[demo] browser : http://$ADDR/"
exec "$BIN" serve -addr "$ADDR" -root "$ROOT" -package "$PKG_DIR"
