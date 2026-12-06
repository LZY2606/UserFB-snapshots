#!/usr/bin/env bash
# 一键运行材料完整性检查、Go 测试与任务要求的应用检查入口。
set -euo pipefail
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_DIR"

echo "== 1/3 材料完整性 =="
node task_support/check-inputs.mjs

echo "== 2/3 Go 单元/HTTP 处理测试 =="
go test ./...

echo "== 3/3 test/checks.mjs（normal / counterexample / recovery） =="
node task_support/run-checks.mjs

echo "VERIFY_ALL_OK"
