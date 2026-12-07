#!/usr/bin/env bash
# 组件树编辑台启动脚本：编译 Java 后端（仅 JDK 标准库，无依赖）并启动本地服务。
# 用法：./run.sh            （默认 http://127.0.0.1:8080）
#       PORT=9090 ./run.sh
#       DATA_DIR=/path/to/data ./run.sh
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PORT="${PORT:-8080}"
DATA_DIR="${DATA_DIR:-$DIR/data}"
WEB_DIR="$DIR/web"
CLASSES="$DIR/build/classes"

mkdir -p "$CLASSES" "$DATA_DIR"

echo "[run] 编译 server/src 下的 Java 源码（javac -encoding UTF-8）..."
find "$DIR/server/src" -name '*.java' -print0 \
  | xargs -0 javac -encoding UTF-8 -d "$CLASSES"

echo "[run] 启动 Java 本地服务"
echo "[run]   浏览器打开 : http://127.0.0.1:${PORT}/"
echo "[run]   数据文件   : ${DATA_DIR}/store.json（首次启动自动写入演示数据）"
echo "[run]   静态前端   : ${WEB_DIR}"
echo "[run]   按 Ctrl+C 停止"

exec java -Dfile.encoding=UTF-8 -cp "$CLASSES" app.Server "$PORT" "$DATA_DIR" "$WEB_DIR"
