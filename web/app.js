/* DebugLab 浏览器界面。
 * 本文件只负责编辑、渲染与调用 Go 核心的 JSON API；
 * 语言解析、执行、版本与断点语义全部在 Go 端，这里不解释用户代码。
 */
(function () {
  'use strict';

  const $ = (id) => document.getElementById(id);
  const els = {
    stateBadge: $('state-badge'), pauseInfo: $('pause-info'),
    btnLoad: $('btn-load'), btnInto: $('btn-into'), btnOver: $('btn-over'),
    btnOut: $('btn-out'), btnContinue: $('btn-continue'),
    btnReplaceCursor: $('btn-replace-cursor'),
    tabs: document.querySelectorAll('.tab'),
    paneEditor: $('pane-editor'), paneFrame: $('pane-frame'),
    followTop: $('follow-top'), frameTabLabel: $('frame-tab-label'),
    editorInput: $('editor-input'), editorHl: $('editor-hl'),
    editorGutterInner: $('editor-gutter-inner'), editorPos: $('editor-pos'),
    frameSource: $('frame-source'), rebindBanner: $('rebind-banner'),
    rebindBpId: $('rebind-bp-id'), rebindVersion: $('rebind-version'),
    rebindCancel: $('rebind-cancel'),
    output: $('output'), btnClearOutput: $('btn-clear-output'),
    stack: $('stack'), stackCount: $('stack-count'), variables: $('variables'),
    varContext: $('var-context'), versionChips: $('version-chips'),
    bpList: $('bp-list'), bpCount: $('bp-count'),
    exampleSelect: $('example-select'), btnReplayExample: $('btn-replay-example'),
    btnExportLog: $('btn-export-log'), btnImportLog: $('btn-import-log'),
    logFile: $('log-file'), btnStopReplay: $('btn-stop-replay'),
    btnClearLog: $('btn-clear-log'), actionList: $('action-list'),
    toast: $('toast'),
  };

  const state = {
    snap: null,
    draft: '',
    log: [],          // 实时会话录制的动作（最后一次 load 之后）
    lastLoad: null,
    selectedFrameId: null,
    sourceView: null, // {versionId, source, title, line, contextFrameId?}
    pickRebind: null, // 等待点击确认的悬置断点
    replaying: false,
    stopReplay: false,
    examples: [],
    actionCursor: -1,
  };

  /* ---------------- HTTP ---------------- */

  async function apiGet(path) {
    const r = await fetch(path);
    if (!r.ok) throw new Error((await r.json().catch(() => ({}))).error || r.statusText);
    return r.json();
  }
  async function apiPost(path, body) {
    const r = await fetch(path, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body || {}),
    });
    const data = await r.json().catch(() => ({}));
    if (!r.ok) throw new Error(data.error || ('HTTP ' + r.status));
    return data;
  }

  let toastTimer = null;
  function toast(msg, kind) {
    const t = els.toast;
    t.textContent = msg;
    t.className = 'toast ' + (kind || '');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => t.classList.add('hidden'), kind === 'err' ? 9000 : 5200);
  }

  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

  /* ---------------- 语法高亮（仅展示，不执行） ---------------- */

  const HL_RE = /(\/\/[^\n]*)|(\/\*[\s\S]*?\*\/)|(\b(?:let|fn|if|else|return|true|false)\b)|(\bprint\b)|(0x[0-9a-fA-F]+|\d+)|([A-Za-z_][A-Za-z0-9_]*)|(==|!=|<=|>=|&&|\|\||:=|[-+*/%<>=!])|([(){};,])|(\s+)/g;

  function escHtml(s) {
    return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
  }

  function highlightCode(code) {
    let out = '', last = 0, m;
    HL_RE.lastIndex = 0;
    while ((m = HL_RE.exec(code)) !== null) {
      out += escHtml(code.slice(last, m.index));
      const tok = m[0];
      let cls = 'tok-ident';
      if (m[1] || m[2]) cls = 'tok-comment';
      else if (m[3]) cls = 'tok-kw';
      else if (m[4]) cls = 'tok-builtin';
      else if (m[5]) cls = 'tok-num';
      else if (m[7]) cls = 'tok-op';
      else if (m[8]) cls = '';
      else if (m[9]) { out += escHtml(tok); last = HL_RE.lastIndex; continue; }
      // fn 后面的名字高亮为函数名颜色
      if (m[6]) {
        const before = code.slice(Math.max(0, m.index - 4), m.index);
        if (/(^|\s)fn\s*$/.test(before)) cls = 'tok-fn';
      }
      out += '<span class="' + cls + '">' + escHtml(tok) + '</span>';
      last = HL_RE.lastIndex;
    }
    out += escHtml(code.slice(last));
    return out;
  }

  function highlightLines(src) {
    const lines = src.split('\n');
    let inBlock = false;
    return lines.map((line) => {
      if (inBlock) {
        const end = line.indexOf('*/');
        if (end >= 0) { inBlock = false; return '<span class="tok-comment">' + escHtml(line.slice(0, end + 2)) + '</span>' + highlightCode(line.slice(end + 2)); }
        return '<span class="tok-comment">' + escHtml(line) + '</span>';
      }
      const bi = line.indexOf('/*');
      if (bi >= 0) {
        const ei = line.indexOf('*/', bi + 2);
        if (ei >= 0) return highlightCode(line.slice(0, bi)) + '<span class="tok-comment">' + escHtml(line.slice(bi, ei + 2)) + '</span>' + highlightCode(line.slice(ei + 2));
        inBlock = true;
        return highlightCode(line.slice(0, bi)) + '<span class="tok-comment">' + escHtml(line.slice(bi)) + '</span>';
      }
      return highlightCode(line);
    });
  }

  /* ---------------- 轻量顶层 fn 扫描（仅用于编辑器行号标记） ---------------- */

  function scanJsFunctions(src) {
    const ranges = [];
    let i = 0, line = 1, braceDepth = 0;
    let pending = null;
    const n = src.length;
    const peek = (k) => src.slice(i + k, i + k + 2);
    while (i < n) {
      const ch = src[i];
      if (ch === '\n') { line++; i++; continue; }
      if (ch === '/' && src[i + 1] === '/') { while (i < n && src[i] !== '\n') i++; continue; }
      if (ch === '/' && src[i + 1] === '*') {
        i += 2;
        while (i < n && !(src[i] === '*' && src[i + 1] === '/')) { if (src[i] === '\n') line++; i++; }
        i += 2; continue;
      }
      if (ch === '{') { braceDepth++; i++; continue; }
      if (ch === '}') {
        braceDepth--;
        if (pending && pending.endLine === 0 && braceDepth === 0) {
          pending.endLine = line;
          ranges.push(pending);
          pending = null;
        }
        i++; continue;
      }
      if (braceDepth === 0 && /[A-Za-z_]/.test(ch)) {
        const m = /^[A-Za-z_][A-Za-z0-9_]*/.exec(src.slice(i));
        const word = m[0];
        if (word === 'fn') {
          let j = i + word.length;
          while (j < n && /\s/.test(src[j])) { if (src[j] === '\n') line++; j++; }
          const nm = /^[A-Za-z_][A-Za-z0-9_]*/.exec(src.slice(j));
          if (nm) pending = { name: nm[0], startLine: line, endLine: 0 };
        }
        i += word.length; continue;
      }
      i++;
    }
    if (pending && pending.endLine === 0) pending.endLine = line;
    return ranges;
  }

  function lineFromOffset(src, offset) {
    return src.slice(0, offset).split('\n').length;
  }

  /* ---------------- 编辑器渲染 ---------------- */

  function renderEditorChrome() {
    const src = state.draft;
    const lines = src.split('\n');
    els.editorHl.innerHTML = highlightLines(src).join('\n') + '\n';
    const fnRanges = scanJsFunctions(src);
    const cur = state.snap ? state.snap.versions : [];
    const currentOf = {};
    cur.forEach((g) => { currentOf[g.name] = g.currentId; });
    const bpByDraftLine = new Map();
    if (state.snap) {
      for (const bp of state.snap.breakpoints) {
        if (bp.status !== 'active') continue;
        let draftLine = 0;
        if (bp.fnName === '$main') {
          draftLine = bp.line;
        } else {
          const r = fnRanges.find((x) => x.name === bp.fnName);
          if (r && currentOf[bp.fnName] === bp.versionId) draftLine = r.startLine + bp.line - 1;
        }
        if (draftLine > 0) bpByDraftLine.set(draftLine, bp);
      }
    }
    let html = '';
    for (let i = 1; i <= lines.length; i++) {
      const bp = bpByDraftLine.get(i);
      html += '<div class="gutter-row" data-line="' + i + '">' + i +
        (bp ? '<span class="bp-dot"></span>' : '') + '</div>';
    }
    els.editorGutterInner.innerHTML = html;
    updateCursorPos();
  }

  function updateCursorPos() {
    const ta = els.editorInput;
    const pos = ta.selectionStart || 0;
    const before = state.draft.slice(0, pos);
    const line = before.split('\n').length;
    const col = pos - before.lastIndexOf('\n');
    els.editorPos.textContent = '第 ' + line + ' 行 · 第 ' + col + ' 列';
  }

  function syncEditorScroll() {
    const ta = els.editorInput;
    els.editorHl.scrollTop = ta.scrollTop;
    els.editorHl.scrollLeft = ta.scrollLeft;
    els.editorGutterInner.style.transform = 'translateY(' + (-ta.scrollTop) + 'px)';
  }

  /* ---------------- 帧版本源码视图（行号严格属于版本快照） ---------------- */

  function versionSource(versionId) {
    if (!state.snap) return null;
    for (const g of state.snap.versions) {
      for (const v of g.versions) if (v.id === versionId) return v;
    }
    return null;
  }

  function showSourceView(view) {
    state.sourceView = view;
    switchTab('frame');
    renderFrameSource();
  }

  function renderFrameSource() {
    const view = state.sourceView;
    if (!view) { els.frameSource.innerHTML = '<div class="var-empty">选择一个栈帧或断点以查看其实际代码版本源码。</div>'; return; }
    const lines = view.source.split('\n');
    const bpsHere = (state.snap ? state.snap.breakpoints : []).filter((b) => b.versionId === view.versionId);
    const bpLineMap = new Map();
    for (const b of bpsHere) bpLineMap.set(b.line, b);
    const ordMatch = /#v(\d+)$/.exec(view.versionId);
    const ord = ordMatch ? parseInt(ordMatch[1], 10) : 1;
    const tagClass = view.versionId === '$main#v1' ? 'ftag-v1' : 'ftag-v' + Math.min(ord, 3);
    let html = '<div class="frame-version-tag ' + tagClass + '">' +
      escHtml(view.title || view.versionId) + ' · ' + escHtml(view.versionId) +
      '　<span style="opacity:.75">只读快照：行号属于此代码版本，不会画到编辑区当前源码上</span></div>';
    html += '<div class="src-lines">';
    for (let i = 1; i <= lines.length; i++) {
      const bp = bpLineMap.get(i);
      let cls = 'src-line';
      if (view.line && i === view.line) cls += ' pc-line';
      if (bp) cls += bp.status === 'suspended' ? ' bp-suspended-line' : ' bp-line';
      const arrow = (view.line && i === view.line) ? '<span class="pc-arrow">▶</span>' : '';
      html += '<div class="' + cls + '"><div class="src-gutter" data-line="' + i + '">' +
        i + arrow + '</div><div class="src-code">' + (highlightLines(view.source)[i - 1] || ' ') + '</div></div>';
    }
    html += '</div>';
    els.frameSource.innerHTML = html;
    if (view.line) {
      const pcRow = els.frameSource.querySelector('.pc-line');
      if (pcRow) pcRow.scrollIntoView({ block: 'nearest' });
    }
  }

  /* ---------------- 栈与变量 ---------------- */

  function renderStack() {
    const snap = state.snap;
    els.stackCount.textContent = snap && snap.stack.length ? '(' + snap.stack.length + ' 帧)' : '';
    if (!snap || !snap.stack.length) {
      els.stack.innerHTML = '<li class="var-empty">程序未运行或已结束。</li>';
      return;
    }
    let html = '';
    snap.stack.forEach((f, idx) => {
      const selected = f.id === state.selectedFrameId;
      const top = idx === 0 && snap.state === 'paused';
      const vClass = f.isMain ? 'ver-main' : 'ver-v' + Math.min(f.ordinal, 3);
      const args = f.args.map((a) => a.name + '=' + a.value).join(', ');
      html += '<li class="stack-frame' + (selected ? ' selected' : '') + (top ? ' pc-top' : '') +
        '" data-frame-id="' + f.id + '">' +
        '<div class="frame-row1"><span class="frame-caret">' + (top ? '▶' : ' ') + '</span>' +
        '<span class="frame-name">' + escHtml(f.displayName) + '</span>' +
        '<span class="frame-ver ' + vClass + '">' + escHtml(f.versionId) + '</span></div>' +
        '<div class="frame-line"><span class="ln">第 ' + f.line + ' 行</span> · ' + escHtml(f.stmtText || '（语句边界）') + '</div>' +
        (args ? '<div class="frame-args">(' + escHtml(args) + ')</div>' : '') +
        '</li>';
    });
    els.stack.innerHTML = html;
  }

  function selectedFrame() {
    const snap = state.snap;
    if (!snap) return null;
    let f = snap.stack.find((x) => x.id === state.selectedFrameId);
    if (!f) f = snap.stack[0] || null;
    return f;
  }

  function varRows(list) {
    if (!list || !list.length) return '<div class="var-empty">（无）</div>';
    return list.map((v) => '<div class="var-row"><span class="var-name">' + escHtml(v.name) + '</span>' +
      '<span class="var-value">' + escHtml(v.value) + '</span>' +
      '<span class="var-kind">' + escHtml(v.kind) + '</span></div>').join('');
  }

  function renderVariables() {
    const snap = state.snap;
    if (!snap) { els.variables.innerHTML = ''; return; }
    const f = selectedFrame();
    if (!f) {
      els.varContext.textContent = '全局';
      els.variables.innerHTML =
        '<div class="var-group-title">全局名字 / 变量</div>' + varRows(snap.globals);
      return;
    }
    els.varContext.textContent = f.displayName + ' @ ' + f.versionId;
    let html = '<div class="var-group-title">参数</div>' + varRows(f.args);
    html += '<div class="var-group-title">本帧局部 let</div>' + varRows(f.locals);
    if (f.captured && f.captured.length) {
      html += '<div class="var-group-title">捕获环境（闭包创建时）</div>' + varRows(f.captured);
    }
    html += '<div class="var-group-title">全局环境</div>' + varRows(snap.globals);
    els.variables.innerHTML = html;
  }

  /* ---------------- 版本链与断点面板 ---------------- */

  function renderVersionChips() {
    const snap = state.snap;
    if (!snap) { els.versionChips.innerHTML = ''; return; }
    let html = '';
    for (const g of snap.versions) {
      if (g.name === '$main') continue;
      html += '<div class="vgroup"><span class="vgroup-name">' + escHtml(g.name) + '</span>';
      for (const v of g.versions) {
        const cls = 'vchip vc-' + Math.min(v.ordinal, 3) + (v.id === g.currentId ? ' cur' : '');
        html += '<span class="' + cls + '" data-version-id="' + v.id + '" title="查看 ' + v.id + ' 的源码快照与断点">' +
          'v' + v.ordinal + (v.id === g.currentId ? ' ●' : '') + '</span>';
      }
      html += '<button class="btn btn-small vgroup-replace" data-replace-name="' + escHtml(g.name) + '">替换（取编辑区切片）</button></div>';
    }
    els.versionChips.innerHTML = html || '<div class="var-empty">载入含 fn 的程序后，这里显示函数版本链。</div>';
  }

  function renderBreakpoints() {
    const snap = state.snap;
    const bps = snap ? snap.breakpoints : [];
    els.bpCount.textContent = '(' + bps.length + '，悬置 ' + bps.filter((b) => b.status === 'suspended').length + ')';
    if (!bps.length) {
      els.bpList.innerHTML = '<div class="bp-empty">在左侧编辑器行号，或栈帧版本源码的行号上点击，即可按“函数版本 + 语句身份”设置断点。</div>';
      return;
    }
    const ordered = [...bps].sort((a, b) => (a.status === b.status ? a.id.localeCompare(b.id) : a.status === 'suspended' ? -1 : 1));
    els.bpList.innerHTML = ordered.map((bp) => {
      const susp = bp.status === 'suspended';
      return '<div class="bp-item' + (susp ? ' suspended' : '') + '" data-bp-id="' + bp.id + '">' +
        '<span class="bp-dot-lg"></span>' +
        '<div class="bp-body"><div class="bp-title">' + escHtml(bp.fnName) + ' · ' + escHtml(bp.versionId) + ' · 第 ' + bp.line + ' 行</div>' +
        '<div class="bp-sub">' + (susp ? '悬置中：尚未绑定到新版本语句，不会命中' : '已绑定语句身份 ' + escHtml(bp.key)) + '</div>' +
        (susp && bp.suspendReason ? '<div class="bp-reason">' + escHtml(bp.suspendReason) + '</div>' : '') +
        '</div><div class="bp-actions">' +
        (susp ? '<button class="btn btn-small btn-accent" data-bp-action="rebind" data-bp-id="' + bp.id + '">确认重绑</button>' :
                '<button class="btn btn-small" data-bp-action="locate" data-bp-id="' + bp.id + '">定位源码</button>') +
        '<button class="btn btn-small btn-danger-ghost" data-bp-action="remove" data-bp-id="' + bp.id + '">删除</button>' +
        '</div></div>';
    }).join('');
  }

  /* ---------------- 输出 / 状态 ---------------- */

  function renderOutput() {
    const out = state.snap ? state.snap.output : [];
    if (!out.length) { els.output.innerHTML = '<div class="out-empty">print 的输出会显示在这里（当前程序没有 print 调用）。</div>'; return; }
    els.output.innerHTML = out.map((l) => '<div class="out-line">' + escHtml(l) + '</div>').join('');
    els.output.scrollTop = els.output.scrollHeight;
  }

  function renderStatus() {
    const s = state.snap ? state.snap.state : 'idle';
    const map = { idle: ['badge-idle', '未加载'], paused: ['badge-paused', '已暂停 · 语句边界'], running: ['badge-running', '执行中'], finished: ['badge-finished', '程序已结束'], error: ['badge-error', '运行时错误'] };
    const [cls, text] = map[s] || map.idle;
    els.stateBadge.className = 'badge ' + cls;
    els.stateBadge.textContent = text;
    let info = '';
    if (state.snap && state.snap.pause) {
      const p = state.snap.pause;
      const f = state.snap.stack.find((x) => x.id === p.frameId) || state.snap.stack[0];
      const reason = { start: '载入后停在首条语句', step: '单步暂停', breakpoint: '断点命中' + (p.bpId ? '（' + p.bpId + '）' : ''), error: '错误暂停' }[p.reason] || p.reason;
      info = reason + (f ? ' · ' + f.displayName + '@' + f.versionId + ' 第' + f.line + '行' : '');
    } else if (state.snap && state.snap.error) {
      info = state.snap.error.message;
    }
    els.pauseInfo.textContent = info;
    const paused = s === 'paused' && !state.replaying;
    els.btnInto.disabled = !paused;
    els.btnOver.disabled = !paused;
    els.btnOut.disabled = !paused;
    els.btnContinue.disabled = !paused;
    els.btnReplaceCursor.disabled = !paused;
  }

  function renderAll() {
    renderEditorChrome();
    renderStack();
    renderVariables();
    renderVersionChips();
    renderBreakpoints();
    renderOutput();
    renderStatus();
    // 帧源码视图跟随选择
    if (state.sourceView) renderFrameSource();
    else if (els.paneFrame && !els.paneFrame.classList.contains('hidden')) {
      const f = selectedFrame();
      if (f) setSourceViewFromFrame(f);
    }
  }

  function setSourceViewFromFrame(f) {
    state.sourceView = {
      versionId: f.versionId, source: f.source,
      title: f.isMain ? '主程序' : f.displayName,
      line: f.line, contextFrameId: f.id,
    };
    els.frameTabLabel.textContent = f.isMain ? 'main@v1' : f.versionId;
    renderFrameSource();
  }

  function switchTab(name) {
    els.tabs.forEach((t) => t.classList.toggle('active', t.dataset.tab === name));
    els.paneEditor.classList.toggle('hidden', name !== 'editor');
    els.paneFrame.classList.toggle('hidden', name !== 'frame');
  }

  /* ---------------- 动作录制与派发 ---------------- */

  function actionSummary(a) {
    switch (a.type) {
      case 'load': return '载入源码 ' + (a.source || '').length + ' 字符';
      case 'addBreakpoint': return (a.id ? a.id + ' ' : '') + (a.fnName || '$main') + ' 第' + a.line + '行' + (a.versionId ? ' @' + a.versionId : '');
      case 'removeBreakpoint': return '删除断点 ' + a.id;
      case 'step': return '单步 ' + (a.mode || 'continue');
      case 'replaceFunction': return '替换 ' + a.name + '（新源码 ' + (a.source || '').length + ' 字符）';
      case 'rebindBreakpoint': return '确认重绑 ' + a.bpId + ' → ' + (a.fnName || '') + ' 第' + a.line + '行';
      default: return a.type;
    }
  }

  function renderActionList(actions, currentIdx) {
    const list = actions || state.log;
    state.actionCursor = currentIdx == null ? -1 : currentIdx;
    if (!list.length) { els.actionList.innerHTML = '<li class="var-empty">尚无动作；你的每次调试操作都会记录在这里，可导出为 JSON 重放。</li>'; return; }
    els.actionList.innerHTML = list.map((a, i) =>
      '<li class="action-item' + (i === currentIdx ? ' current' : '') + (i < (currentIdx == null ? list.length : currentIdx) ? ' done' : '') + '" data-idx="' + i + '">' +
      '<span class="seq">' + (i + 1) + '</span><span class="atype">' + escHtml(a.type) + '</span>' +
      '<span class="adetail">' + escHtml(actionSummary(a)) + '</span></li>').join('');
    if (currentIdx >= 0) {
      const cur = els.actionList.querySelector('.action-item.current');
      if (cur) cur.scrollIntoView({ block: 'nearest' });
    }
  }

  async function dispatch(action, opts) {
    opts = opts || {};
    if (opts.record !== false) {
      state.log.push(action);
      renderActionList();
    }
    try {
      const data = await apiPost('/api/actions', action);
      state.snap = data.snapshot;
      if (action.type === 'step' && els.followTop.checked && state.snap.stack.length) {
        const top = state.snap.stack[0];
        state.selectedFrameId = top.id;
        setSourceViewFromFrame(top);
        switchTab('frame');
      }
      renderAll();
      const res = data.result;
      if (action.type === 'replaceFunction' && res) {
        const rep = res.replace;
        if (rep && rep.ok) {
          const mapped = (rep.mappings || []).filter((m) => m.status === 'active' || m.status === 'mapped');
          const susp = (rep.mappings || []).filter((m) => m.status === 'suspended');
          let msg = '函数 ' + rep.name + ' 已发布为 ' + rep.versionId + '。';
          if (rep.mappings && rep.mappings.length) {
            msg += ' 断点映射：' + mapped.length + ' 个唯一映射';
            if (susp.length) msg += '，' + susp.length + ' 个无法唯一映射已悬置，请在断点面板确认。';
            else msg += '。';
          }
          toast(msg, susp.length ? 'warn' : 'ok');
        } else {
          toast('新版本被拒绝，当前程序与所有栈帧仍使用旧版本：' + (res.message || '语法错误'), 'err');
        }
      } else if (res && res.ok === false && action.type === 'addBreakpoint') {
        toast(res.message || '断点设置失败', 'err');
      } else if (res && res.ok === false && action.type === 'rebindBreakpoint') {
        toast(res.message || '重绑失败', 'err');
      }
      return data;
    } catch (e) {
      toast('请求 Go 核心失败：' + e.message + '（请确认 `debuglab serve` 正在运行）', 'err');
      throw e;
    }
  }

  /* ---------------- 回放 ---------------- */

  async function startReplay(log) {
    if (state.replaying) return;
    state.replaying = true;
    state.stopReplay = false;
    els.btnStopReplay.classList.remove('hidden');
    renderStatus();
    const load = (log.actions || []).find((a) => a.type === 'load');
    if (load) {
      state.draft = load.source || '';
      els.editorInput.value = state.draft;
      renderEditorChrome();
    }
    renderActionList(log.actions || [], -1);
    let report;
    try {
      report = await apiPost('/api/replay', log);
    } catch (e) {
      toast('回放失败：' + e.message, 'err');
      state.replaying = false;
      els.btnStopReplay.classList.add('hidden');
      renderStatus();
      return;
    }
    const trace = report.trace || [];
    for (let i = 0; i < trace.length; i++) {
      if (state.stopReplay) break;
      const entry = trace[i];
      state.snap = entry.snapshot;
      if (entry.type === 'step' || entry.type === 'replaceFunction' || entry.type === 'rebindBreakpoint' || entry.type === 'addBreakpoint') {
        const top = state.snap.stack[0];
        if (top && els.followTop.checked) { state.selectedFrameId = top.id; setSourceViewFromFrame(top); switchTab('frame'); }
      }
      renderAll();
      renderActionList(log.actions || [], i);
      await sleep(850);
    }
    state.replaying = false;
    els.btnStopReplay.classList.add('hidden');
    renderStatus();
    await refreshState();
    toast('回放完成（共 ' + trace.length + ' 个动作）；界面已回到实时会话，可继续手动调试。', 'ok');
  }

  async function refreshState() {
    try {
      const data = await apiGet('/api/state');
      state.snap = data.snapshot;
      state.selectedFrameId = null;
      const top = state.snap.stack[0];
      if (top) { state.selectedFrameId = top.id; setSourceViewFromFrame(top); }
      renderAll();
    } catch (e) { /* 服务未就绪时忽略 */ }
  }

  /* ---------------- 导出 / 导入 ---------------- */

  function exportLog() {
    const log = {
      schema: 'debuglab-actions/1',
      name: '我的调试动作',
      description: '由 DebugLab 浏览器界面录制，可用“导入并回放”或 `debuglab replay` 重放。',
      actions: state.log,
    };
    const blob = new Blob([JSON.stringify(log, null, 2)], { type: 'application/json' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = 'debuglab-actions-' + new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-') + '.json';
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 4000);
    toast('已导出动作 JSON，可随时重放。', 'ok');
  }

  /* ---------------- 事件绑定 ---------------- */

  function wire() {
    // 标签页
    els.tabs.forEach((t) => t.addEventListener('click', () => switchTab(t.dataset.tab)));

    // 编辑器输入
    els.editorInput.addEventListener('input', () => {
      state.draft = els.editorInput.value;
      renderEditorChrome();
    });
    els.editorInput.addEventListener('scroll', syncEditorScroll);
    els.editorInput.addEventListener('keyup', updateCursorPos);
    els.editorInput.addEventListener('click', updateCursorPos);
    els.editorInput.addEventListener('keydown', (e) => {
      if (e.key === 'Tab') {
        e.preventDefault();
        const ta = els.editorInput;
        const s = ta.selectionStart, en = ta.selectionEnd;
        ta.value = ta.value.slice(0, s) + '  ' + ta.value.slice(en);
        ta.selectionStart = ta.selectionEnd = s + 2;
        state.draft = ta.value;
        renderEditorChrome();
      }
    });

    // 编辑器行号点击：在当前最新版本上切换断点
    els.editorGutterInner.addEventListener('click', (e) => {
      const row = e.target.closest('.gutter-row');
      if (!row || state.replaying) return;
      const line = parseInt(row.dataset.line, 10);
      const ranges = scanJsFunctions(state.draft);
      const r = ranges.find((x) => line >= x.startLine && line <= x.endLine);
      if (r) {
        const rel = line - r.startLine + 1;
        const grp = state.snap && state.snap.versions.find((g) => g.name === r.name);
        const existing = state.snap && state.snap.breakpoints.find((b) =>
          b.fnName === r.name && b.status === 'active' && b.line === rel &&
          (!grp || b.versionId === grp.currentId));
        if (existing) dispatch({ type: 'removeBreakpoint', id: existing.id });
        else dispatch({ type: 'addBreakpoint', fnName: r.name, line: rel });
      } else {
        const existing = state.snap && state.snap.breakpoints.find((b) => b.fnName === '$main' && b.status === 'active' && b.line === line);
        if (existing) dispatch({ type: 'removeBreakpoint', id: existing.id });
        else dispatch({ type: 'addBreakpoint', fnName: '$main', line: line });
      }
    });

    // 帧源码行号点击：绑定到该帧版本；重绑模式优先
    els.frameSource.addEventListener('click', (e) => {
      const g = e.target.closest('.src-gutter');
      if (!g) return;
      const line = parseInt(g.dataset.line, 10);
      if (state.pickRebind) {
        const bp = state.pickRebind;
        state.pickRebind = null;
        els.rebindBanner.classList.add('hidden');
        dispatch({ type: 'rebindBreakpoint', bpId: bp.id, fnName: bp.fnName, line });
        return;
      }
      const view = state.sourceView;
      if (!view) return;
      const existing = state.snap.breakpoints.find((b) => b.versionId === view.versionId && b.line === line && b.status === 'active');
      if (existing) dispatch({ type: 'removeBreakpoint', id: existing.id });
      else dispatch({ type: 'addBreakpoint', versionId: view.versionId, line });
    });

    els.rebindCancel.addEventListener('click', () => {
      state.pickRebind = null;
      els.rebindBanner.classList.add('hidden');
    });

    // 栈帧选择
    els.stack.addEventListener('click', (e) => {
      const item = e.target.closest('.stack-frame');
      if (!item) return;
      state.selectedFrameId = parseInt(item.dataset.frameId, 10);
      els.followTop.checked = false;
      const f = selectedFrame();
      if (f) setSourceViewFromFrame(f);
      renderStack(); renderVariables();
    });
    els.followTop.addEventListener('change', () => {
      if (els.followTop.checked) {
        const top = state.snap && state.snap.stack[0];
        if (top) { state.selectedFrameId = top.id; setSourceViewFromFrame(top); renderStack(); renderVariables(); }
      }
    });

    // 版本芯片：查看旧版本源码；替换按钮：从编辑区切片
    els.versionChips.addEventListener('click', async (e) => {
      const repBtn = e.target.closest('[data-replace-name]');
      if (repBtn) { replaceFunctionFromDraft(repBtn.dataset.replaceName); return; }
      const chip = e.target.closest('.vchip');
      if (chip) {
        const v = versionSource(chip.dataset.versionId);
        if (v) showSourceView({ versionId: v.id, source: v.source, title: chip.closest('.vgroup').querySelector('.vgroup-name').textContent, line: 0 });
      }
    });

    // 断点面板操作
    els.bpList.addEventListener('click', (e) => {
      const btn = e.target.closest('[data-bp-action]');
      if (!btn) return;
      const id = btn.dataset.bpId;
      const bp = state.snap.breakpoints.find((b) => b.id === id);
      if (!bp) return;
      if (btn.dataset.bpAction === 'remove') {
        dispatch({ type: 'removeBreakpoint', id });
      } else if (btn.dataset.bpAction === 'locate') {
        const v = versionSource(bp.versionId);
        if (v) showSourceView({ versionId: v.id, source: v.source, title: bp.fnName, line: bp.line });
      } else if (btn.dataset.bpAction === 'rebind') {
        state.pickRebind = bp;
        const cur = state.snap.versions.find((g) => g.name === bp.fnName);
        const latest = cur ? cur.versions[cur.versions.length - 1] : versionSource(bp.versionId);
        els.rebindBpId.textContent = bp.id + '（旧 ' + bp.versionId + ' 第' + bp.line + '行）';
        els.rebindVersion.textContent = latest ? latest.id : bp.fnName;
        els.rebindBanner.classList.remove('hidden');
        if (latest) showSourceView({ versionId: latest.id, source: latest.source, title: bp.fnName + ' 新版本', line: 0 });
        toast('请在新版本源码中点击目标语句行完成确认；不会自动挪到同一行。', 'warn');
      }
    });

    // 工具栏
    els.btnLoad.addEventListener('click', () => {
      const action = { type: 'load', source: state.draft };
      // 重新开始一段录制：日志以本次 load 开头（dispatch 会把 action 入录一次）。
      state.log = [];
      state.lastLoad = action;
      state.selectedFrameId = null;
      state.sourceView = null;
      state.pickRebind = null;
      els.rebindBanner.classList.add('hidden');
      dispatch(action);
      switchTab('frame');
    });
    els.btnInto.addEventListener('click', () => dispatch({ type: 'step', mode: 'into' }));
    els.btnOver.addEventListener('click', () => dispatch({ type: 'step', mode: 'over' }));
    els.btnOut.addEventListener('click', () => dispatch({ type: 'step', mode: 'out' }));
    els.btnContinue.addEventListener('click', () => dispatch({ type: 'step', mode: 'continue' }));
    els.btnReplaceCursor.addEventListener('click', () => replaceFunctionFromDraft(null));

    els.btnClearOutput.addEventListener('click', () => { state.snap.output = []; renderOutput(); });

    // 动作面板
    els.btnExportLog.addEventListener('click', exportLog);
    els.btnImportLog.addEventListener('click', () => els.logFile.click());
    els.logFile.addEventListener('change', () => {
      const file = els.logFile.files[0];
      if (!file) return;
      const reader = new FileReader();
      reader.onload = () => {
        try {
          const log = JSON.parse(reader.result);
          startReplay(log.actions ? log : { actions: log });
        } catch (err) { toast('JSON 解析失败：' + err.message, 'err'); }
      };
      reader.readAsText(file);
      els.logFile.value = '';
    });
    els.btnStopReplay.addEventListener('click', () => { state.stopReplay = true; });
    els.btnClearLog.addEventListener('click', () => {
      state.log = state.lastLoad ? [state.lastLoad] : [];
      renderActionList();
    });
    els.btnReplayExample.addEventListener('click', replaySelectedExample);
    els.exampleSelect.addEventListener('change', () => {});

    // 键盘快捷键
    document.addEventListener('keydown', (e) => {
      const tag = (e.target.tagName || '').toLowerCase();
      const typing = tag === 'textarea' || tag === 'input' || tag === 'select';
      if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') {
        e.preventDefault();
        if (!els.btnContinue.disabled) dispatch({ type: 'step', mode: 'continue' });
        return;
      }
      if (typing) return;
      if (e.key === 'F11') { e.preventDefault(); if (!els.btnInto.disabled) dispatch({ type: 'step', mode: e.shiftKey ? 'out' : 'into' }); }
      else if (e.key === 'F10') { e.preventDefault(); if (!els.btnOver.disabled) dispatch({ type: 'step', mode: 'over' }); }
      else if (e.key === 'F5') { e.preventDefault(); if (!els.btnContinue.disabled) dispatch({ type: 'step', mode: 'continue' }); }
    });

    window.addEventListener('resize', syncEditorScroll);
  }

  async function replaceFunctionFromDraft(name) {
    let line = 0;
    if (!name) {
      const ta = els.editorInput;
      line = lineFromOffset(state.draft, ta.selectionStart || 0);
    }
    try {
      const data = await apiPost('/api/function-at', name ? { source: state.draft, name } : { source: state.draft, line });
      if (!data.ok) { toast(data.error || '无法定位函数', 'err'); return; }
      const r = data.range;
      dispatch({ type: 'replaceFunction', name: r.name, source: r.source });
    } catch (e) {
      toast('定位函数失败：' + e.message, 'err');
    }
  }

  async function populateExamples() {
    try {
      state.examples = await apiGet('/api/examples');
      els.exampleSelect.innerHTML = state.examples.map((ex, i) =>
        '<option value="' + encodeURIComponent(ex.file) + '">' + escHtml(ex.name) + '</option>').join('');
    } catch (e) {
      els.exampleSelect.innerHTML = '<option>内置示例不可用（需经 Go 服务访问）</option>';
    }
  }

  async function replaySelectedExample() {
    const opt = els.exampleSelect.selectedOptions[0];
    if (!opt) return;
    const file = decodeURIComponent(opt.value);
    try {
      const log = await apiGet(file);
      await startReplay(log);
    } catch (e) {
      toast('读取内置脚本失败：' + e.message, 'err');
    }
  }

  /* ---------------- 启动 ---------------- */

  async function init() {
    wire();
    renderActionList([]);
    try {
      const data = await apiGet('/api/state');
      state.snap = data.snapshot;
      state.draft = state.snap.source || '';
      els.editorInput.value = state.draft;
      state.log = [{ type: 'load', source: state.draft }];
      state.lastLoad = state.log[0];
      const top = state.snap.stack[0];
      if (top) { state.selectedFrameId = top.id; setSourceViewFromFrame(top); }
      renderAll();
      renderActionList();
    } catch (e) {
      toast('无法连接 Go 调试核心（/api/state）。请先运行 `go run ./cmd/debuglab serve` 并打开 http://127.0.0.1:8080。', 'err');
      els.stateBadge.className = 'badge badge-error';
      els.stateBadge.textContent = '核心未连接';
    }
    populateExamples();
  }

  document.addEventListener('DOMContentLoaded', init);
})();
