#!/usr/bin/env bash
# 启动可演示的安装向导（首次/重置演示环境）。
# 只在 $IW_ROOT（默认 $TMPDIR/install-wizard-demo）内写文件；
# 浏览器打开脚本打印的 WIZARD_READY URL。
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_DIR"

echo "[demo] 构建 Go 安装器（仅标准库，无网络依赖）..."
mkdir -p bin
go build -o bin/installwizard .

ROOT="${IW_ROOT:-${TMPDIR:-/tmp}/install-wizard-demo}"
ADDR="${IW_ADDR:-127.0.0.1:18080}"
mkdir -p "$ROOT"

echo "[demo] 演示根目录（唯一可写范围）: $ROOT"
echo "[demo] 材料包: $REPO_DIR/materials"
echo "[demo] 监听: $ADDR （若端口占用，可 IW_ADDR=127.0.0.1:0 bash scripts/demo.sh）"

exec "$REPO_DIR/bin/installwizard" demo \
  --root "$ROOT" \
  --package "$REPO_DIR/materials" \
  --addr "$ADDR" \
  --step-delayms "${IW_DELAY_MS:-450}"
