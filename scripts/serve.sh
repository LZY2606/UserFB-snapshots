#!/usr/bin/env bash
# 以普通 serve 模式启动（不重置根目录）。
# 用途：在浏览器里触发“真实进程崩溃”（恢复页/计划页的崩溃选项会让 Go 进程
# 以 77 退出）后，用本脚本在同一个 --root 上重新启动，journal.jsonl 仍在，
# 刷新浏览器即可看到“检测到未完成安装”的恢复入口。
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_DIR"

mkdir -p bin
go build -o bin/installwizard .

ROOT="${IW_ROOT:-${TMPDIR:-/tmp}/install-wizard-demo}"
ADDR="${IW_ADDR:-127.0.0.1:18080}"
mkdir -p "$ROOT"

exec "$REPO_DIR/bin/installwizard" serve \
  --root "$ROOT" \
  --package "$REPO_DIR/materials" \
  --addr "$ADDR" \
  --step-delayms "${IW_DELAY_MS:-400}"
