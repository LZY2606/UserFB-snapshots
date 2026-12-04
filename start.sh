#!/usr/bin/env bash
# 启动本地死键布局编辑器 + Go 校验服务。
# 用法：./start.sh [端口]   （默认 127.0.0.1:8090）
set -euo pipefail
cd "$(dirname "$0")"
PORT="${1:-8090}"
echo "==> 构建并启动 Go 校验服务，前端目录 web/"
echo "==> 浏览器打开 http://127.0.0.1:${PORT}"
exec go run ./server -addr "127.0.0.1:${PORT}" -web web
