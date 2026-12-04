// model.js —— 前端纯逻辑，不触碰 DOM，因此同一份代码既能被浏览器
// 界面使用，也能被 Node 下的自动化检查直接 import 验证。
//
// 这里集中实现本教学工具最关键的判断：
//   - 每个栈帧必须按自己持有的函数版本（compId）取源码，绝不用最新版本；
//   - 断点分 active / suspended，悬置项必须人工确认，绝不自动同行迁移。

export function currentComp(snapshot, fnName) {
  return (snapshot.compilations || []).find(
    (c) => c.fnName === fnName && c.current === true,
  ) || null;
}

export function compById(snapshot, compId) {
  return (snapshot.compilations || []).find((c) => c.id === compId) || null;
}

// frameSource 返回某帧“实际执行版本”的源码行。主帧 compId 为 0，
// 其源码已随快照的 frame.lines 给出（初始整程序）。
export function frameSource(snapshot, frame) {
  if (frame.compId === 0) {
    return { label: '主程序', lines: frame.lines || [], isMain: true };
  }
  const comp = compById(snapshot, frame.compId);
  if (!comp) {
    return { label: frame.label, lines: [], missing: true };
  }
  // 严格使用帧自己的版本，而不是 currentComp(frame.fnName)。
  return { label: comp.label, lines: comp.lines, isMain: false, version: comp.version };
}

// frameVersionTable 给出栈中每个帧绑定的版本标签，用于直观展示
// “同一个函数名在不同帧里可能是不同版本”。
export function frameVersionTable(snapshot) {
  return (snapshot.frames || []).map((f) => ({
    index: f.index,
    fnName: f.fnName || '主程序',
    label: f.label,
    compId: f.compId,
    version: f.version || 0,
    line: f.line,
  }));
}

export function groupBreakpoints(snapshot) {
  const active = [];
  const suspended = [];
  for (const bp of snapshot.breakpoints || []) {
    if (bp.state === 'suspended') suspended.push(bp);
    else active.push(bp);
  }
  return { active, suspended };
}

export function needsConfirm(bp) {
  return bp && bp.state === 'suspended';
}

// statementsOnLine 列出某版本某一行上的可断点语句；多于一条时 UI
// 必须让用户选择，不能擅自挑一条。
export function statementsOnLine(comp, line) {
  return (comp?.stmts || []).filter((s) => s.line === line);
}

export function findStatement(comp, stmtId) {
  return (comp?.stmts || []).find((s) => s.stmt === stmtId) || null;
}

// versionCounts 统计当前目录里每个函数有几个版本，便于展示 f@1/f@2 共存。
export function versionCounts(snapshot) {
  const counts = {};
  for (const c of snapshot.compilations || []) {
    counts[c.fnName] = (counts[c.fnName] || 0) + 1;
  }
  return counts;
}

export function escapeHtml(s) {
  return String(s)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

// activeVersionMismatch 是教学核心判定：栈里若存在某函数的帧，而该帧
// compId 不等于该函数的当前版本，说明“旧调用仍在跑旧代码”。
export function activeVersionMismatch(snapshot) {
  const mismatches = [];
  for (const f of snapshot.frames || []) {
    if (f.compId === 0) continue;
    const cur = currentComp(snapshot, f.fnName);
    if (cur && cur.id !== f.compId) {
      mismatches.push({
        frameIndex: f.index,
        fnName: f.fnName,
        frameCompId: f.compId,
        currentCompId: cur.id,
        frameLabel: f.label,
        currentLabel: cur.label,
      });
    }
  }
  return mismatches;
}

export function toReplayScript(initial, actions) {
  return { schema: 1, initial, actions };
}

export function parseReplayScript(text) {
  const data = JSON.parse(text);
  if (data.schema !== 1 || typeof data.initial !== 'string' || !Array.isArray(data.actions)) {
    throw new Error('重放脚本格式不正确');
  }
  return data;
}
