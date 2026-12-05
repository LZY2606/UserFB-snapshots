#!/usr/bin/env bash
# 命令行全流程演示：在临时副本上验证歧义选位、相邻块、混合行尾、
# 重叠整体拒绝与撤销字节恢复。不启动网络服务，全部离线。
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"
BIN=".build/patchreview"
mkdir -p .build
go build -o "$BIN" ./cmd/patchreview

TMP="$(mktemp -d "${TMPDIR:-/tmp}/patchreview-walk-XXXXXX")"
trap 'rm -rf "$TMP"' EXIT
pass=0
ok() { echo "  PASS: $*"; pass=$((pass+1)); }

copy_example() { # $1=example name -> echoes dir
  local d="$TMP/$1"; mkdir -p "$d"
  cp "examples/$1/base.conf" "examples/$1/work.conf" "examples/$1/patch.json" "$d/"
  echo "$d"
}

echo "== 1. 重复段落：歧义候选 [2,3] / [6,7]，未选择拒绝写入 =="
D="$(copy_example duplicate-paragraph)"
"$BIN" analyze --base "$D/base.conf" --work "$D/work.conf" --patch "$D/patch.json" --state-dir "$D/state" \
  | grep -q '"status": "ambiguous"' && ok "分析报告歧义"
cp "$D/work.conf" "$D/work.orig"
set +e
"$BIN" apply --base "$D/base.conf" --work "$D/work.conf" --patch "$D/patch.json" --state-dir "$D/state" >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 3 ] && ok "未选择位置 apply 退出码 3"
cmp "$D/work.conf" "$D/work.orig" && ok "歧义拒绝后文件不变"
"$BIN" apply --base "$D/base.conf" --work "$D/work.conf" --patch "$D/patch.json" --state-dir "$D/state" --choose 0=6 >/dev/null
grep -q '^backup_retention_days: 30$' "$D/work.conf" && ok "选择第 6-7 行候选后第二处改为 30"
[ "$(grep -c '^backup_retention_days: 7$' "$D/work.conf")" -eq 1 ] && ok "第一处相同说明保持 7（未被静默替换）"
"$BIN" undo --work "$D/work.conf" --state-dir "$D/state" >/dev/null
cmp "$D/work.conf" "$D/work.orig" && ok "撤销后逐字节恢复"

echo "== 2. 相邻块：偏移映射后 [4,5] 与 [6] 首尾相接，一起应用 =="
D="$(copy_example adjacent-hunks)"
cp "$D/work.conf" "$D/work.orig"
"$BIN" apply --base "$D/base.conf" --work "$D/work.conf" --patch "$D/patch.json" --state-dir "$D/state" >/dev/null
grep -q '^listen_addr: 127.0.0.1$' "$D/work.conf" && ok "块1 经 LCS 偏移定位到第 4-5 行"
grep -q '^request_timeout_seconds: 60$' "$D/work.conf" && ok "块2 定位到第 6 行"
"$BIN" undo --work "$D/work.conf" --state-dir "$D/state" >/dev/null
cmp "$D/work.conf" "$D/work.orig" && ok "相邻块撤销逐字节恢复"

echo "== 3. 混合行尾：CRLF/LF 与末尾无换行原样保留 =="
D="$(copy_example mixed-eol)"
cp "$D/work.conf" "$D/work.orig"
"$BIN" apply --base "$D/base.conf" --work "$D/work.conf" --patch "$D/patch.json" --state-dir "$D/state" >/dev/null
expected_sha="$(printf '# 混合行尾示例：工作副本（CRLF 开头）\r\n# 前置插入的无关行（LF）\nkey_a: 1\r\nkey_b: 20\nkey_c: 3\r\nkey_d: 4' | shasum -a 256 | cut -d' ' -f1)"
actual_sha="$(shasum -a 256 "$D/work.conf" | cut -d' ' -f1)"
[ "$expected_sha" = "$actual_sha" ] && ok "输出字节与预期完全一致（含混合 EOL、无末尾换行）"
"$BIN" undo --work "$D/work.conf" --state-dir "$D/state" >/dev/null
cmp "$D/work.conf" "$D/work.orig" && ok "混合行尾文件撤销逐字节恢复"

echo "== 4. 重叠块：[3,5] 与 [5,6] 共享第 5 行，整体拒绝 =="
D="$(copy_example overlap-reject)"
cp "$D/work.conf" "$D/work.orig"
set +e
"$BIN" apply --base "$D/base.conf" --work "$D/work.conf" --patch "$D/patch.json" --state-dir "$D/state" >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 4 ] && ok "重叠 apply 退出码 4"
cmp "$D/work.conf" "$D/work.orig" && ok "拒绝后文件逐字节不变"
[ ! -e "$D/state/manifest.json" ] && ok "拒绝发生在备份/写盘之前"

echo
echo "CLI_WALKTHROUGH_OK assertions=$pass"
