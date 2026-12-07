#!/usr/bin/env node
// checks.mjs — application checks for the Fingrid dynamic-array workbook.
//
// Every check drives the real Go engine through cmd/sheetcli, which imports
// the same engine/server packages as the browser UI, and asserts on the
// resulting cell text. The browser walkthrough in docs/browser-demo.md uses
// the same operations via the page's JSON API.
//
// "reset" gives an empty workbook; "seed" models opening a workbook file
// (values written independently of formulas, so a stored value inside an
// array rectangle yields the blocked state).

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const TIMEOUT_MS = 120000;
const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function runEngine(ops) {
  const res = spawnSync(process.execPath, [path.join(REPO, 'bin', 'sheetcli.mjs')], {
    cwd: REPO,
    input: JSON.stringify(ops),
    encoding: 'utf8',
    timeout: TIMEOUT_MS,
    maxBuffer: 8 * 1024 * 1024,
  });
  if (res.error) throw res.error;
  if (res.status !== 0) {
    throw new Error(`engine exited ${res.status}: ${(res.stderr || '').trim()}`);
  }
  const out = JSON.parse(res.stdout);
  if (!out || typeof out !== 'object') throw new Error('engine returned non-object');
  return out;
}

// Convenience: start from the bundled sample and edit cells.
function fresh(ops) {
  return runEngine([{op: 'reset'}, ...ops]);
}

function text(state, addr) {
  const c = state.cells[addr];
  return c ? c.text : '';
}

function kind(state, addr) {
  const c = state.cells[addr];
  return c ? c.kind : 'empty';
}

function colName(col) {
  let s = '';
  for (let n = col; n > 0; n = Math.floor((n - 1) / 26)) {
    s = String.fromCharCode(65 + ((n - 1) % 26)) + s;
  }
  return s;
}

// ---- normal group ---------------------------------------------------------

async function normal(c) {
  // SEQ fills row-major and increments across rows.
  {
    const out = fresh([{op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'}]);
    const s = out.state;
    c.equal(out.results.at(-1).ok, true, 'SEQ 应被接受');
    c.equal(text(s, 'A1'), '1', 'A1 应为 1');
    c.equal(text(s, 'B1'), '2', 'B1 应为 2');
    c.equal(text(s, 'A2'), '3', 'A2 应为 3');
    c.equal(text(s, 'B2'), '4', 'B2 应为 4');
    c.equal(kind(s, 'B2'), 'result', 'B2 应为数组结果格');
    c.equal(s.arrays[0].spec.rows, 2, '数组记录行数');
    c.equal(s.arrays[0].spec.cols, 2, '数组记录列数');
  }
  // Scalar arithmetic with precedence and parentheses, reading overflow
  // result cells and the empty 0 rule.
  {
    const out = fresh([
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'D1', text: '=A1+B2*3'},
      {op: 'edit', cell: 'D2', text: '=(A1+1)*2'},
      {op: 'edit', cell: 'D3', text: '=Z9+5'},
    ]);
    const s = out.state;
    c.equal(text(s, 'D1'), '13', '乘法优先：A1+B2*3 = 1+12');
    c.equal(text(s, 'D2'), '4', '(A1+1)*2 = 4');
    c.equal(text(s, 'D3'), '5', '空值按 0 计算');
  }
  // The normal case from materials, loaded as workbook data: the sheet stores
  // A1=SEQ(2,2,1) and B2=9. The source shows 阻挡B2, released A2/B1 are empty
  // and B2 keeps its 9.
  {
    const out = runEngine([
      {op: 'reset'},
      {op: 'seed', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'seed', cell: 'B2', text: '9'},
    ]);
    const s = out.state;
    c.equal(text(s, 'A1'), '阻挡B2', '源格显示阻挡地址');
    c.equal(text(s, 'B2'), '9', '阻挡物保留');
    c.equal(lenOfRect(s, 1, 1, 2, 2), 2, '只有源格与被阻挡的手写值有内容');
    for (const addr of ['B1', 'A2']) {
      c.equal(kind(s, addr), 'empty', `旧溢出格 ${addr} 已释放`);
    }
  }
  // Referencing a released cell reads 0, and the array's own values are
  // unaffected by references written elsewhere.
  {
    const out = fresh([
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'D1', text: '=A2'},
      {op: 'edit', cell: 'A1', text: '=SEQ(1,1,7)'},
    ]);
    const s = out.state;
    c.equal(text(s, 'A1'), '7', '缩小后的源格');
    c.equal(text(s, 'D1'), '0', '引用被释放格按空值 0');
  }
}

function lenOfRect(state, r1, c1, r2, c2) {
  let n = 0;
  for (let r = r1; r <= r2; r++) {
    for (let c = c1; c <= c2; c++) {
      if (text(state, colName(c) + r) !== '') n++;
    }
  }
  return n;
}

// ---- counterexample group -------------------------------------------------
// Behaviours that look plausible but are wrong; assert they do NOT happen.

async function counterexample(c) {
  // Wrong: shrinking the array leaves stale values in B1/A2/B2, or an old
  // result remains uneditable. Correct: released cells are empty and editable.
  {
    const out = fresh([
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'A1', text: '=SEQ(1,1,7)'},
    ]);
    const s = out.state;
    c.equal(text(s, 'A1'), '7', '源格为 7');
    for (const addr of ['B1', 'A2', 'B2']) {
      c.ok(text(s, addr) === '', `${addr} 不得残留数组值`);
    }
    // Released cells accept manual edits.
    const e = runEngine([
      {op: 'reset'},
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'A1', text: '=SEQ(1,1,7)'},
      {op: 'edit', cell: 'B2', text: '42'},
    ]);
    c.equal(e.results.at(-1).ok, true, '释放格 B2 可手工编辑');
    c.equal(text(e.state, 'B2'), '42', 'B2 写入后为 42');
  }
  // Wrong: a failed whole-rectangle claim may publish part of the block.
  // Correct: when a blocker exists, the array publishes nothing at all.
  {
    const out = fresh([
      {op: 'edit', cell: 'A1', text: '=SEQ(3,2,10)'},
      {op: 'edit', cell: 'A1', text: ''},
      {op: 'edit', cell: 'B3', text: '7'},
      {op: 'edit', cell: 'A1', text: '=SEQ(3,2,10)'},
    ]);
    const s = out.state;
    c.equal(text(s, 'A1'), '阻挡B3', '源格显示阻挡');
    c.equal(text(s, 'B3'), '7', '阻挡值不被覆盖');
    c.equal(text(s, 'B1'), '', 'B1 不得部分发布');
    c.equal(text(s, 'A2'), '', 'A2 不得部分发布');
    c.equal(text(s, 'B2'), '', 'B2 不得部分发布');
    c.equal(text(s, 'A3'), '', 'A3 不得部分发布');
  }
  // Wrong: overlapping arrays overwrite one another or only partly publish.
  // Correct: the first array keeps its rectangle; the later source is blocked
  // at its anchor with the blocking address.
  {
    const out = fresh([
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'E1', text: '=SEQ(2,2,10)'},
      {op: 'edit', cell: 'D1', text: '=SEQ(2,2,20)'},
    ]);
    const s = out.state;
    c.equal(text(s, 'D1'), '阻挡E1', 'D1 源格被 E1 阻挡');
    c.equal(text(s, 'A1'), '1', '第一个数组仍然有效');
    c.equal(text(s, 'B2'), '4', '第一个数组结果未受影响');
    c.equal(text(s, 'D2'), '', '后加入的数组不发布结果');
    c.equal(text(s, 'E2'), '12', 'E1 数组仍正常计算');
  }
  // Wrong: array formula nested inside arithmetic, e.g. =SEQ(...)+1, is
  // silently accepted. Correct: parser rejects it.
  {
    const out = runEngine([{op: 'reset'}, {op: 'edit', cell: 'A1', text: '=SEQ(1,1,1)+1'}]);
    const r = out.results.at(-1);
    c.equal(r.ok, false, 'SEQ 不能在根部以外使用');
    c.ok(/根部/.test(r.message), '错误信息说明根部限制');
  }
}

// ---- recovery group -------------------------------------------------------

async function recovery(c) {
  // Deleting the blocker automatically restores the array.
  {
    const out = fresh([
      {op: 'edit', cell: 'A1', text: '=SEQ(3,2,10)'},
      {op: 'edit', cell: 'A1', text: ''},
      {op: 'edit', cell: 'B3', text: '7'},
      {op: 'edit', cell: 'A1', text: '=SEQ(3,2,10)'},
      {op: 'clear', cell: 'B3'},
    ]);
    const s = out.state;
    const a = s.arrays.find(x => x.anchor.r === 1 && x.anchor.c === 1);
    c.equal(a.live, true, '删除阻挡物后数组恢复');
    c.equal(text(s, 'A1'), '10', 'A1 恢复为 10');
    c.equal(text(s, 'B3'), '15', 'B3 恢复为 15');
  }
  // Editing a result cell is refused, names the source, and adds no undo
  // entry (no phantom history step).
  {
    const out = runEngine([
      {op: 'reset'},
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'B2', text: '5'},
    ]);
    const r = out.results.at(-1);
    c.equal(r.ok, false, '结果格编辑被拒绝');
    c.ok(/源格 A1/.test(r.message), '拒绝信息指出源格 A1');
    c.equal(text(out.state, 'B2'), '4', '结果格内容不变');
    c.equal(out.state.canUndo, true, '仍有可撤销的真实操作');
    // The undo stack length did not grow: one edit remains, so a single
    // undo returns to a pristine reset state.
    const undone = runEngine([
      {op: 'reset'},
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'B2', text: '5'},
      {op: 'undo'},
    ]);
    c.equal(text(undone.state, 'A1'), '', '撤销一次即回到无数组状态（无伪修改）');
    c.equal(text(undone.state, 'B2'), '', '撤销后 B2 也回到空');
    c.equal(undone.state.canUndo, false, '撤销栈耗尽');
  }
  // Moving a source carries the formula; references stay absolute and read
  // the old location as 0. A move whose target rectangle is occupied keeps
  // the original rectangle intact.
  {
    const out = fresh([
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'D1', text: '=B2'},
      {op: 'move', from: 'A1', to: 'D2'},
    ]);
    const s = out.state;
    c.equal(text(s, 'D2'), '1', '移动后源格在 D2');
    c.equal(text(s, 'E3'), '4', '移动后矩形完整');
    c.equal(text(s, 'A1'), '', '旧源格释放');
    c.equal(text(s, 'D1'), '0', '绝对引用未跟随源格，读到空值 0');
  }
  {
    const mv = runEngine([
      {op: 'reset'},
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'D2', text: '9'},
      {op: 'move', from: 'A1', to: 'C1'},
    ]);
    c.equal(mv.results.at(-1).ok, false, '目标矩形含手写值时移动整体失败');
    c.equal(text(mv.state, 'A1'), '1', '失败后原数组保持');
    c.equal(text(mv.state, 'B2'), '4', '失败后原矩形完整');
    c.equal(text(mv.state, 'D2'), '9', '阻挡物未被覆盖');
  }
  // Undo after a block restores the live array without ghost ownership;
  // repeated move/shrink/undo/redo leaves each rectangle accounted for.
  {
    const out = runEngine([
      {op: 'reset'},
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'edit', cell: 'A1', text: ''},
      {op: 'edit', cell: 'B2', text: '9'},
      {op: 'edit', cell: 'A1', text: '=SEQ(2,2,1)'},
      {op: 'undo'},
      {op: 'undo'},
      {op: 'redo'},
      {op: 'move', from: 'A1', to: 'D4'},
      {op: 'edit', cell: 'D4', text: '=SEQ(1,1,5)'},
      {op: 'undo'},
      {op: 'undo'},
    ]);
    const s = out.state;
    c.equal(text(s, 'B2'), '', '回到无手写值状态');
    c.equal(text(s, 'A1'), '', '回到无源格状态');
    c.equal(kind(s, 'D4'), 'empty', '撤销后移动位置也释放');
    for (const addr of ['A1', 'B1', 'A2', 'B2', 'D4', 'E4', 'D5', 'E5']) {
      if (text(s, addr) !== '') c.ok(false, `${addr} 不应有幽灵占用`);
    }
    c.equal(s.arrays.length, 0, '没有残留数组记录');
  }
  // Cycle detection: two formulas referring to each other show #CYCLE and
  // leave no partial result, then recover.
  {
    const out = fresh([
      {op: 'edit', cell: 'J1', text: '=J2'},
      {op: 'edit', cell: 'J2', text: '=J1'},
    ]);
    c.equal(text(out.state, 'J1'), '#CYCLE', 'J1 循环显示 #CYCLE');
    c.equal(text(out.state, 'J2'), '#CYCLE', 'J2 循环显示 #CYCLE');
    const fixed = runEngine([
      {op: 'reset'},
      {op: 'edit', cell: 'J1', text: '=J2'},
      {op: 'edit', cell: 'J2', text: '41'},
    ]);
    c.equal(text(fixed.state, 'J1'), '41', '打破循环后恢复计算');
  }
}

export const checks = [
  {name: 'normal', run: normal},
  {name: 'counterexample', run: counterexample},
  {name: 'recovery', run: recovery},
];
