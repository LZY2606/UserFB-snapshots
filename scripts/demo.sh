#!/usr/bin/env bash
# 本地演示脚本：构建 → 安全自检 →（可选）启动服务并跑一遍 API 流程。
# 仅使用 Go 标准库构建；不依赖网络。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

export GOCACHE="${GOCACHE:-$TMPDIR/macrobench-gocache}"
export GOTELEMETRY=off
export GOTOOLCHAIN=local
mkdir -p "$GOCACHE"

echo "==> 1/4 构建"
go build -o bin/macrobench ./cmd/workbench

echo "==> 2/4 Go 单元测试"
go test ./...

echo "==> 3/4 恶意样例与安全性质自检（12 项场景）"
./bin/macrobench demo

echo "==> 4/4 任务检查入口 test/checks.mjs（normal/counterexample/recovery）"
node task_support/run-checks.mjs

if [[ "${1:-}" == "--serve" ]]; then
  echo "==> 启动浏览器工作台: http://127.0.0.1:8080/"
  exec ./bin/macrobench -addr 127.0.0.1:8080 -workspace "$ROOT/demo-workspace"
fi

cat <<'EOF'

全部自动化验证完成。启动浏览器工作台：
  go run ./cmd/workbench            # 或 ./bin/macrobench
然后打开 http://127.0.0.1:8080/ ，按 README.md「浏览器演示脚本」操作。
EOF
