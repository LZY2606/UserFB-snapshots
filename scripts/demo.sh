#!/usr/bin/env bash
# scripts/demo.sh — 命令行走查固件编辑训练台的核心行为。
# 会在本机启动 Go 服务（默认 127.0.0.1:18080），用 curl 演示：
#   1) 内置样本（00 7F 80 FF + 不完整末行）的分页行视图
#   2) normal：单个半字节预览不提交，保存仍为 12
#   3) counterexample：EOF 覆盖 A+B -> 12AB，一次撤销回到 12
#   4) recovery：[1,3) 删除 00112233 -> 0033（选区折叠@1），撤销恢复
# 完整断言由 `node task_support/run-checks.mjs`（test/checks.mjs）执行；
# 真实浏览器操作见 README「浏览器演示步骤」与 `node test/browser-demo.mjs`。
set -euo pipefail
cd "$(dirname "$0")/.."

PORT="${HEXEDIT_TEST_PORT:-18080}"
BASE="http://127.0.0.1:${PORT}"
DATA_ROOT="${HEXEDIT_DATA_DIR:-${TMPDIR:-/tmp}/hexedit-demo-data}"
BIN="${HEXEDIT_SERVER_BIN:-./bin/hexedit}"
mkdir -p "$DATA_ROOT"

if [ ! -x "$BIN" ]; then
  echo "[demo] 未找到 $BIN，先 go build ..."
  GOCACHE="${GOCACHE:-${TMPDIR:-/tmp}/hexedit-check-gocache}" go build -o "$DATA_ROOT/hexedit" .
  BIN="$DATA_ROOT/hexedit"
fi

echo "[demo] 启动 Go 服务 $BASE（数据目录 $DATA_ROOT）"
HEXEDIT_ADDR="127.0.0.1:${PORT}" HEXEDIT_DATA_DIR="$DATA_ROOT/sessions" "$BIN" >"$DATA_ROOT/server.log" 2>&1 &
SRV_PID=$!
trap 'kill "$SRV_PID" 2>/dev/null || true' EXIT

for _ in $(seq 1 100); do
  curl -fsS "$BASE/api/health" >/dev/null 2>&1 && break
  sleep 0.2
done
curl -fsS "$BASE/api/health" | node -e 'let d="";process.stdin.on("data",c=>d+=c).on("end",()=>{const h=JSON.parse(d);console.log("[demo] health ok: maxFileSize="+h.maxFileSize+" rowWidth="+h.rowWidth)})'

# node 辅助：从 stdin 的 JSON 取字段；以及把 rows 渲染成 hex/ascii 对照。
jget() { node -e 'let d="";process.stdin.on("data",c=>d+=c).on("end",()=>{const o=JSON.parse(d);let v=o;for(const k of process.argv[1].split("."))v=v?.[k];process.stdout.write(v==null?"":String(v))})' "$1"; }
render_rows() {
  node -e 'let d="";process.stdin.on("data",c=>d+=c).on("end",()=>{const r=JSON.parse(d);for(const row of r.rows){const h=row.bytes.map(b=>b.toString(16).padStart(2,"0").toUpperCase()).join(" ");const a=row.bytes.map(b=>(b>=32&&b<=126)?String.fromCharCode(b):".").join("");console.log(row.offset.toString(16).padStart(8,"0")+"  "+h.padEnd(47)+"  "+a)}})'
}

echo; echo "== 1) 演示样本 firmware（20 字节，末行仅 4 字节） =="
S=$(curl -fsS -X POST "$BASE/api/sessions/sample" -H 'Content-Type: application/json' -d '{"kind":"firmware"}')
SID=$(printf '%s' "$S" | jget id)
echo "session=$SID name=$(printf '%s' "$S" | jget name) size=$(printf '%s' "$S" | jget size)"
curl -fsS "$BASE/api/sessions/$SID/rows?start=0&count=2" | render_rows
echo "    （ASCII 中 00/7F/80/FF/0A 均显示为点，但每个点对应真实偏移）"

echo; echo "== 2) normal：上传 12；UI 中首个 A 只是预览（API 层无提交），保存仍为 12 =="
printf '\x12' | curl -fsS -X POST "$BASE/api/sessions?name=normal.bin" --data-binary @- > "$DATA_ROOT/n.json"
NID=$(jget id < "$DATA_ROOT/n.json")
echo "work.bin: $(xxd -p "$DATA_ROOT/sessions/$NID/work.bin" 2>/dev/null || node -e 'console.log(require("fs").readFileSync(process.argv[1]).toString("hex"))' "$DATA_ROOT/sessions/$NID/work.bin")"

echo; echo "== 3) counterexample：偏移 1（EOF，覆盖模式）提交 AB -> 12AB =="
curl -fsS -X POST "$BASE/api/sessions/$NID/byte" -H 'Content-Type: application/json' \
  -d '{"offset":1,"value":171,"mode":"overwrite","selBefore":{"start":1,"end":1}}' >/dev/null
echo "work.bin: $(node -e 'console.log(require("fs").readFileSync(process.argv[1]).toString("hex"))' "$DATA_ROOT/sessions/$NID/work.bin")  (期望 12ab；A+B 两次按键 = 一次操作)"
curl -fsS -X POST "$BASE/api/sessions/$NID/undo" -H 'Content-Type: application/json' -d '{}' > "$DATA_ROOT/u.json"
echo "undo 返回 selBefore=$(jget op.selBefore < "$DATA_ROOT/u.json" 2>/dev/null || true)"
echo "work.bin: $(node -e 'console.log(require("fs").readFileSync(process.argv[1]).toString("hex"))' "$DATA_ROOT/sessions/$NID/work.bin")  (一次撤销回到 12，选区恢复 {1,1})"

echo; echo "== 4) recovery：上传 00112233，删除区间 [1,3) =="
printf '\x00\x11\x22\x33' | curl -fsS -X POST "$BASE/api/sessions?name=recovery.bin" --data-binary @- > "$DATA_ROOT/r.json"
RID=$(jget id < "$DATA_ROOT/r.json")
curl -fsS -X POST "$BASE/api/sessions/$RID/delete" -H 'Content-Type: application/json' \
  -d '{"start":1,"end":3,"selBefore":{"start":1,"end":3}}' > "$DATA_ROOT/d.json"
echo "删除后 selAfter=$(jget op.selAfter < "$DATA_ROOT/d.json")  work.bin=$(node -e 'console.log(require("fs").readFileSync(process.argv[1]).toString("hex"))' "$DATA_ROOT/sessions/$RID/work.bin")  (期望 0033，选区折叠@1)"
curl -fsS "$BASE/api/sessions/$RID/rows?start=0&count=1" | render_rows
curl -fsS -X POST "$BASE/api/sessions/$RID/undo" -H 'Content-Type: application/json' -d '{}' > "$DATA_ROOT/ru.json"
echo "撤销后 selBefore=$(jget op.selBefore < "$DATA_ROOT/ru.json")  work.bin=$(node -e 'console.log(require("fs").readFileSync(process.argv[1]).toString("hex"))' "$DATA_ROOT/sessions/$RID/work.bin")  (期望 00112233 + 原选区 [1,3))"

echo; echo "[demo] 完成。浏览器演示：打开 $BASE ，点击「载入演示样本」，按 README 的步骤操作。"
