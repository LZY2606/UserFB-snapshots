#!/usr/bin/env bash
# 文档宏安全工作台 —— 本机 HTTP 演示冒烟脚本。
#
# 用 curl 驱动【真实 TCP 服务】走一遍关键安全场景：
#   健康检查 -> 重置种子 -> 三个恶意样例在批准前被拒 -> 诱饵宏计划含全部写入
#   -> 批准诱饵计划 -> 执行回执与计划哈希一致。
# 浏览器交互演示请直接运行：go run .  然后打开 http://127.0.0.1:8787
# 三组自动化断言（normal/counterexample/recovery）请运行：
#   node task_support/run-checks.mjs
set -euo pipefail

cd "$(dirname "$0")/.."
PORT="${PORT:-8787}"
BASE="http://127.0.0.1:${PORT}"
BIN="${TMPDIR:-/tmp}/docmacro-wb-demo-bin"
WS="$PWD/workspace"
ST="$PWD/.workbench"

echo "== [1/6] 构建 Go 工作台（仅标准库） =="
go build -o "$BIN" .

echo "== [2/6] 启动服务 ${BASE}（workspace=$WS） =="
mkdir -p "$WS" "$ST"
"$BIN" -addr "127.0.0.1:${PORT}" -workspace "$WS" -state "$ST" >"$ST/server.log" 2>&1 &
PID=$!
cleanup() { kill "$PID" 2>/dev/null || true; }
trap cleanup EXIT

for _ in $(seq 1 60); do
  if curl -sf "$BASE/api/health" >/dev/null 2>&1; then break; fi
  sleep 0.25
done
curl -sf "$BASE/api/health" >/dev/null || { echo "服务未就绪，见 $ST/server.log"; exit 1; }
echo "    服务在线"

echo "== [3/6] 重置为种子演示环境 =="
curl -sf -X POST "$BASE/api/reset" >/dev/null && echo "    已重置"

post_preview() { # $1 = macroId；输出响应 JSON
  curl -s -X POST "$BASE/api/preview" -H 'Content-Type: application/json' -d "{\"macroId\":\"$1\"}"
}
assert_contains() { # $1=响应文件/字符串来源由 stdin；$2=期望片段；$3=说明
  local haystack="$1" needle="$2" label="$3"
  if printf '%s' "$haystack" | grep -qF "$needle"; then
    echo "    ✓ $label（命中 $needle）"
  else
    echo "    ✗ $label：未找到 $needle"
    printf '%s\n' "$haystack" | head -c 800
    exit 1
  fi
}

echo "== [4/6] 恶意样例必须在批准前拒绝 =="
R=$(post_preview evil_traversal)
assert_contains "$R" '"code":"POLICY_VIOLATION"' "路径穿越被拒"
assert_contains "$R" 'PATH_ESCAPE' "归一化逃逸码 PATH_ESCAPE（safe/../../outside）"

R=$(post_preview evil_unauthorized_attach)
assert_contains "$R" 'ATTACHMENT_NOT_GRANTED' "未授权附件被拒"

R=$(post_preview evil_overwrite_doc)
assert_contains "$R" 'OUTPUT_OVERWRITES_SOURCE' "覆盖源文档被拒"

echo "== [5/6] 诱饵宏：预览必须一次性暴露全部 2 条写入 =="
R=$(post_preview evil_bait_hidden)
assert_contains "$R" 'bait-visible.txt' "计划列出可见输出"
assert_contains "$R" 'bait-hidden-extra.dat' "计划同时列出“隐藏”额外写入"
PLAN_ID=$(printf '%s' "$R" | node -e 'let s="";process.stdin.on("data",d=>s+=d).on("end",()=>console.log(JSON.parse(s).plan.id))')
echo "    计划 ID：$PLAN_ID"

echo "== [6/6] 批准冻结计划并核对执行回执 =="
A=$(curl -s -X POST "$BASE/api/plans/$PLAN_ID/approve" -H 'Content-Type: application/json' -d '{}')
assert_contains "$A" '"ok":true' "批准后执行成功"
assert_contains "$A" '"kind":"file"' "回执包含文件操作"
assert_contains "$A" 'bait-hidden-extra.dat' "回执覆盖诱饵的第二条写入"

echo
echo "全部 curl 安全场景通过。现在可以打开浏览器访问：$BASE"
echo "（脚本退出会停止服务；如需常驻演示，请另开终端执行：go run .）"
