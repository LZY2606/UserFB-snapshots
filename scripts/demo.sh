#!/usr/bin/env bash
# 构建并启动本地补丁审阅应用（浏览器 UI）。
# 全程离线：仅使用 Go 标准库与浏览器原生 API，不访问网络。
#
# 为避免浏览器演示中的“确认写入”改动仓库里的示例原件，本脚本把
# examples/ 复制到一个临时工作区，并以该目录为服务器 root；
# 撤销备份也写在该临时工作区内。
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

mkdir -p .build
echo "[demo] 构建 patchreview ..."
go build -o .build/patchreview ./cmd/patchreview

ADDR="${ADDR:-127.0.0.1:8787}"
DEMO_PARENT="$(mktemp -d "${TMPDIR:-/tmp}/patchreview-demo-XXXXXX")"
DEMO_ROOT="$DEMO_PARENT/workspace"
mkdir -p "$DEMO_ROOT/examples"
cp -R examples/. "$DEMO_ROOT/examples/"
STATE_DIR="$DEMO_ROOT/state"

cat <<EOF

[demo] 补丁审阅应用已启动
  地址:        http://$ADDR/
  演示工作区:  $DEMO_ROOT （examples 的独立副本，写入不影响仓库原件）
  撤销备份:    $STATE_DIR
  停止:        Ctrl+C

浏览器打开后会自动载入“重复段落”示例并分析；
也可点击工具栏示例按钮切换：相邻块 / 混合行尾 / 重叠拒绝。
详细操作步骤见 docs/BROWSER_DEMO.md。
EOF

exec .build/patchreview serve -addr "$ADDR" -root "$DEMO_ROOT" -state-dir "$STATE_DIR"
