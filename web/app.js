/*
 * app.js — 判定表规则审阅页面（原生 JavaScript，无构建、无框架）。
 *
 * 职责：
 *  - 从 Go 后端加载随包 JSON 表 / 例子，调用 /api/review 做穷尽分析；
 *  - 草稿编辑器：非法区间只保留在草稿与本地存储中，发布校验失败不覆盖已发布表；
 *  - 草稿相对已发布表有修改时，旧结论明确标记“已过期”；
 *  - 部分字段试配：空值=未知，绝不按空串/默认值处理；
 *  - 用 enumcheck.js 的独立小域枚举在浏览器内复核 Go 结果。
 */
'use strict';

(function () {
  const PUB_KEY = 'rr.published.v1';
  const DRAFT_KEY = 'rr.draft.v1';
  const PAGE_SIZE = 20;

  let bundledTable = null;
  let published = null;       // 最近一次成功发布（已分析）的规范表
  let report = null;          // 与 published 对应的 Go 报告
  let version = 0;
  let draft = null;           // 编辑器模型（区间边界保留原始字符串）
  let publishAttempted = false;
  let partialRaw = {};        // fieldId -> 输入框原始字符串（'' = 未知）
  let partialTimer = null;
  const pagerState = { gap: 0, conflict: 0, same: 0 };

  const $ = (sel, root) => (root || document).querySelector(sel);
  const $$ = (sel, root) => Array.from((root || document).querySelectorAll(sel));

  function esc(v) {
    return String(v == null ? '' : v).replace(/[&<>"']/g, (ch) => ({
      '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
    }[ch]));
  }
  function byId(a, b) { return a.id < b.id ? -1 : a.id > b.id ? 1 : 0; }
  function sortedFields(table) { return (table.fields || []).slice().sort(byId); }
  function sig(o) { return JSON.stringify(o); }
  function clone(o) { return JSON.parse(JSON.stringify(o)); }
  function saveJSON(key, value) { try { localStorage.setItem(key, JSON.stringify(value)); } catch (_) { /* 存储不可用时仅保留内存态 */ } }
  function loadJSON(key) { try { const s = localStorage.getItem(key); return s ? JSON.parse(s) : null; } catch (_) { return null; } }
  function isValidTable(t) { return t && Array.isArray(t.fields) && t.fields.length > 0 && Array.isArray(t.rows) && t.rows.length > 0; }
  function isValidDraft(d) { return d && Array.isArray(d.fields) && Array.isArray(d.rows); }

  function setStatus(msg, kind) {
    const el = $('#status-line');
    el.textContent = msg;
    el.className = 'status-line' + (kind ? ' ' + kind : '');
  }

  async function getJSON(url) {
    const res = await fetch(url, { cache: 'no-store' });
    if (!res.ok) throw new Error('GET ' + url + ' -> HTTP ' + res.status);
    return res.json();
  }

  async function postReview(table, partial) {
    const body = partial === undefined ? { table } : { table, partial };
    const res = await fetch('/api/review', {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify(body)
    });
    const data = await res.json().catch(() => null);
    if (!res.ok) {
      const err = new Error('HTTP ' + res.status);
      err.status = res.status;
      err.data = data;
      throw err;
    }
    return data;
  }

  function apiErrorText(err) {
    const details = err && err.data && err.data.details;
    if (Array.isArray(details) && details.length) {
      return details.slice(0, 4).map((d) => (d.field ? d.field + ': ' : '') + d.message).join('；');
    }
    return err && err.message ? err.message : '未知错误';
  }

  /* ---------------- 草稿模型与序列化 / 校验 ---------------- */

  function newCondModel(f) {
    if (f.kind === 'integer') return { on: false, lo: String(f.min), hi: String(f.max) };
    return { values: [] };
  }

  function modelFromTable(table) {
    const fields = sortedFields(table);
    return {
      fields: fields.map((f) => ({
        id: f.id, kind: f.kind,
        min: f.min, max: f.max,
        values: f.values ? f.values.slice() : undefined
      })),
      rows: (table.rows || []).map((r, i) => ({
        id: r.id || ('row-' + (i + 1)),
        action: r.action || '',
        cond: Object.fromEntries(fields.map((f) => {
          const c = r.conditions && r.conditions[f.id];
          if (f.kind === 'integer') {
            if (Array.isArray(c) && c.length === 2) {
              return [f.id, { on: true, lo: String(c[0]), hi: String(c[1]) }];
            }
            return [f.id, { on: false, lo: String(f.min), hi: String(f.max) }];
          }
          const sel = Array.isArray(c) ? c.slice() : [];
          return [f.id, { values: (f.values || []).filter((v) => sel.indexOf(v) >= 0) }];
        }))
      }))
    };
  }

  function parseBound(raw, f) {
    const s = String(raw == null ? '' : raw).trim();
    if (s === '') return { error: '区间边界不能为空' };
    if (!/^[+-]?\d+$/.test(s)) return { error: '“' + s + '”不是整数（禁止小数 / 空串）' };
    const n = Number(s);
    if (!Number.isSafeInteger(n)) return { error: '整数超出可表示范围' };
    if (n < f.min || n > f.max) return { error: n + ' 越出字段域 [' + f.min + ', ' + f.max + ']' };
    return { value: n };
  }

  // Returns {table, errors}; errors never mutate the draft.
  function validateAndSerialize(d) {
    const errors = [];
    const fields = d.fields.slice().sort(byId);
    const tableFields = fields.map((f) => {
      const out = { id: f.id, kind: f.kind };
      if (f.kind === 'integer') { out.min = Number(f.min); out.max = Number(f.max); }
      else out.values = (f.values || []).slice();
      return out;
    });

    if (d.rows.length === 0) errors.push({ rowIndex: 0, fieldId: null, message: '至少需要一条规则' });
    if (d.rows.length > 12) errors.push({ rowIndex: 0, fieldId: null, message: '规则数最多 12' });
    if (fields.length > 4) errors.push({ rowIndex: 0, fieldId: null, message: '字段数最多 4' });

    const rows = d.rows.map((r, ri) => {
      const action = String(r.action || '').trim();
      if (!action) errors.push({ rowIndex: ri, fieldId: null, message: '动作 action 不能为空' });
      const conditions = {};
      fields.forEach((f) => {
        const m = r.cond[f.id];
        if (!m) return;
        if (f.kind === 'integer') {
          if (!m.on) return; // 省略条件 = 全域
          const lo = parseBound(m.lo, f);
          const hi = parseBound(m.hi, f);
          if (lo.error) errors.push({ rowIndex: ri, fieldId: f.id, message: '下界：' + lo.error });
          if (hi.error) errors.push({ rowIndex: ri, fieldId: f.id, message: '上界：' + hi.error });
          if (!lo.error && !hi.error && lo.value > hi.value) {
            errors.push({ rowIndex: ri, fieldId: f.id, message: '非法区间 [' + lo.value + ', ' + hi.value + ']：下界大于上界' });
          }
          if (!lo.error && !hi.error && lo.value <= hi.value) conditions[f.id] = [lo.value, hi.value];
        } else {
          const vals = (m.values || []).filter((v) => (f.values || []).indexOf(v) >= 0);
          if (vals.length > 0) conditions[f.id] = vals.slice().sort(); // 不勾选 = 省略
        }
      });
      return {
        id: String(r.id || '').trim() || ('row-' + (ri + 1)),
        action,
        conditions
      };
    });

    return { table: { fields: tableFields, rows }, errors };
  }

  function draftIsDirty() {
    return sig(draft) !== sig(modelFromTable(published || { fields: [], rows: [] }));
  }

  function updateStale() {
    const dirty = !!published && draftIsDirty();
    $('#stale-banner').hidden = !dirty;
    $('#stale-text').textContent =
      '草稿相对已发布表 v' + version + ' 有未发布修改；下方结论对应上次成功发布的表，' +
      '在点击“发布并重新分析”之前，旧结论明确标记为过期。非法区间不会发布、不会覆盖已发布表。';
    const tag = $('#report-version');
    tag.textContent = '已发布 v' + version + (dirty ? ' · 结论已过期' : ' · 当前结论');
    tag.classList.toggle('stale', dirty);
    const card = $('.findings-card');
    if (card) card.classList.toggle('is-stale', dirty);
  }

  function onDraftChanged() {
    saveJSON(DRAFT_KEY, draft);
    updateStale();
    if (publishAttempted) {
      const { errors } = validateAndSerialize(draft);
      renderEditorErrors(errors);
    }
  }

  /* ---------------- 编辑器渲染 ---------------- */

  function domainChipHTML(f) {
    if (f.kind === 'integer') {
      return '<div class="domain-chip"><span class="fid">' + esc(f.id) + '</span>' +
        '<span class="kind-tag">integer</span>' +
        '<span class="domain-range">整数闭区间 [' + esc(f.min) + ', ' + esc(f.max) + ']</span></div>';
    }
    return '<div class="domain-chip"><span class="fid">' + esc(f.id) + '</span>' +
      '<span class="kind-tag kind-enum">enum</span>' +
      '<span class="enum-values">' + (f.values || []).map((v) => '<span class="enum-value-chip">' + esc(v) + '</span>').join('') + '</span></div>';
  }

  function condBlockHTML(r, f) {
    const m = r.cond[f.id] || newCondModel(f);
    if (f.kind === 'integer') {
      const disabled = m.on ? '' : 'disabled';
      return '<div class="cond-block ' + (m.on ? '' : 'cond-off') + '" data-field="' + esc(f.id) + '">' +
        '<div class="cond-block-title"><code>' + esc(f.id) + '</code>' +
        '<label class="cond-toggle"><input type="checkbox" class="cond-toggle-input" data-field="' + esc(f.id) + '" ' + (m.on ? 'checked' : '') + '>限定区间</label>' +
        '<span class="hint">域 [' + esc(f.min) + ', ' + esc(f.max) + ']</span></div>' +
        '<div class="interval-inputs">' +
        '<input class="interval-lo" data-field="' + esc(f.id) + '" inputmode="numeric" value="' + esc(m.lo) + '" placeholder="下界" aria-label="' + esc(f.id) + ' 下界" ' + disabled + '>' +
        '<span class="interval-dash">—</span>' +
        '<input class="interval-hi" data-field="' + esc(f.id) + '" inputmode="numeric" value="' + esc(m.hi) + '" placeholder="上界" aria-label="' + esc(f.id) + ' 上界" ' + disabled + '>' +
        '</div><div class="field-error" data-error-for="' + esc(f.id) + '"></div></div>';
    }
    const selected = m.values || [];
    return '<div class="cond-block" data-field="' + esc(f.id) + '">' +
      '<div class="cond-block-title"><code>' + esc(f.id) + '</code><span class="hint">勾选枚举集合；一个都不勾＝省略该字段（全域）</span></div>' +
      '<div class="enum-checks">' + (f.values || []).map((v) =>
        '<label><input type="checkbox" class="enum-check" data-field="' + esc(f.id) + '" value="' + esc(v) + '" ' + (selected.indexOf(v) >= 0 ? 'checked' : '') + '>' + esc(v) + '</label>'
      ).join('') + '</div>' +
      '<div class="field-error" data-error-for="' + esc(f.id) + '"></div></div>';
  }

  function rowHTML(r, ri) {
    return '<div class="rule-row" data-row-index="' + ri + '">' +
      '<div class="rule-row-head">' +
      '<span class="row-index">' + (ri + 1) + '</span>' +
      '<input class="row-id-input" value="' + esc(r.id) + '" placeholder="行 ID（可选）" aria-label="第 ' + (ri + 1) + ' 行 ID">' +
      '<input class="action-input" value="' + esc(r.action) + '" placeholder="动作 action，如 compact / FULL" aria-label="第 ' + (ri + 1) + ' 行动作">' +
      '<div class="row-actions">' +
      '<button class="btn btn-tiny btn-soft" data-row-action="dup" type="button">复制此行</button>' +
      '<button class="btn btn-tiny btn-danger-text" data-row-action="delete" type="button">删除</button>' +
      '</div></div>' +
      '<div class="cond-grid">' + draft.fields.map((f) => condBlockHTML(r, f)).join('') + '</div>' +
      '<div data-row-error="' + ri + '"></div></div>';
  }

  function renderEditor() {
    $('#field-domains').innerHTML = draft.fields.map(domainChipHTML).join('');
    $('#rows-editor').innerHTML = draft.rows.map(rowHTML).join('');
    if (!publishAttempted) $('#editor-error-summary').hidden = true;
  }

  function renderEditorErrors(errors) {
    $$('#rows-editor .field-error').forEach((n) => { n.textContent = ''; });
    $$('#rows-editor [data-row-error]').forEach((n) => { n.innerHTML = ''; });
    $$('#rows-editor .invalid-input').forEach((n) => n.classList.remove('invalid-input'));
    $$('#rows-editor .rule-row.invalid').forEach((n) => n.classList.remove('invalid'));

    const sum = $('#editor-error-summary');
    if (!errors || errors.length === 0) { sum.hidden = true; sum.textContent = ''; return; }
    sum.hidden = false;
    sum.textContent = errors.length + ' 处问题（草稿已保留，未覆盖已发布表）：' +
      errors.slice(0, 3).map((e) => '第 ' + (e.rowIndex + 1) + ' 行' + (e.fieldId ? ' / ' + e.fieldId : '') + '：' + e.message).join('；') +
      (errors.length > 3 ? ' 等' : '');

    errors.forEach((e) => {
      const rowEl = $('#rows-editor .rule-row[data-row-index="' + e.rowIndex + '"]');
      if (!rowEl) return;
      rowEl.classList.add('invalid');
      if (e.fieldId) {
        const block = rowEl.querySelector('.cond-block[data-field="' + cssEscape(e.fieldId) + '"]');
        if (block) {
          const slot = block.querySelector('.field-error');
          if (slot) slot.textContent = e.message;
          block.querySelectorAll('.interval-lo, .interval-hi').forEach((inp) => inp.classList.add('invalid-input'));
        }
      } else {
        const slot = rowEl.querySelector('[data-row-error="' + e.rowIndex + '"]');
        if (slot) slot.innerHTML = '<div class="field-error">' + esc(e.message) + '</div>';
        const ai = rowEl.querySelector('.action-input');
        if (ai) ai.classList.add('invalid-input');
      }
    });
  }

  function cssEscape(s) {
    if (window.CSS && typeof window.CSS.escape === 'function') return window.CSS.escape(s);
    return String(s).replace(/"/g, '\\"');
  }

  /* ---------------- 报告渲染 ---------------- */

  function formatVal(v) { return typeof v === 'string' ? v : String(v); }

  function chipsForValues(fields, values) {
    return fields.map((f, i) =>
      '<span class="cfg-chip"><span class="cfg-field">' + esc(f.id) + '=</span>' + esc(formatVal(values[i])) + '</span>').join('');
  }

  function reportChips(values) { return chipsForValues(report.table.fields, values); }

  function fmtCondArray(arr) { return '[' + arr.map((x) => esc(typeof x === 'string' ? '"' + x + '"' : String(x))).join(', ') + ']'; }

  function condsHTML(conditions) {
    const keys = Object.keys(conditions || {}).sort();
    if (!keys.length) return '<span class="hint">（无条件：匹配全部）</span>';
    return keys.map((fid) => '<code>' + esc(fid) + ' = ' + fmtCondArray(conditions[fid]) + '</code>').join('<br>');
  }

  function hitRowsHTML(rows) {
    if (!rows || rows.length === 0) {
      return '<div class="no-hit">没有任何规则行命中该配置 —— 这就是覆盖漏洞见证。</div>';
    }
    return '<table class="hit-table"><thead><tr><th>#</th><th>行 ID</th><th>动作</th><th>条件（按字段）</th></tr></thead><tbody>' +
      rows.map((r) => '<tr><td>' + r.rowIndex + '</td><td><code>' + esc(r.id) + '</code></td>' +
        '<td><strong>' + esc(r.action) + '</strong></td><td>' + condsHTML(r.conditions) + '</td></tr>').join('') +
      '</tbody></table>';
  }

  function rowViewFromPublished(ri) {
    const r = published.rows[ri] || {};
    return { rowIndex: ri, id: r.id || ('row-' + (ri + 1)), action: r.action || '?', conditions: r.conditions || {} };
  }

  function fillButtonHTML(values) {
    return '<button class="btn btn-soft btn-tiny" type="button" data-fill-partial=\'' + esc(JSON.stringify(values)) + '\'>填入下方试配器</button>';
  }

  function minWitnessHTML(kind, w) {
    const isGap = kind === 'gap';
    const title = isGap ? '最小覆盖漏洞见证 · 按字段顺序字典序最小' : '最小动作冲突见证 · 按字段顺序字典序最小';
    return '<div class="issue-card issue-' + kind + '">' +
      '<h3 class="issue-title">' + title +
      '<span class="pill pill-' + kind + '">' + (isGap ? '覆盖漏洞' : '动作冲突') + '</span>' +
      '<span class="issue-count">该原子区域含 ' + esc(w.regionSize) + ' 个完整配置</span></h3>' +
      '<div class="witness-config">' + reportChips(w.values) + '</div>' +
      (w.actions && w.actions.length ? '<div class="action-chips">' +
        w.actions.map((a) => '<span class="action-chip ' + (isGap ? '' : 'action-bad') + '">' + esc(a) + '</span>').join('') + '</div>' : '') +
      '<details class="witness-details"><summary>点此查看实际命中的行（' + w.rows.length + ' 行）</summary>' + hitRowsHTML(w.rows) + '</details>' +
      '<div class="witness-actions-row">' + fillButtonHTML(w.values) + '</div></div>';
  }

  function cleanCardHTML(kind, title, text) {
    return '<div class="issue-card issue-clean"><h3 class="issue-title">' + title +
      '<span class="pill pill-ok">无问题</span></h3><p class="issue-count" style="margin:0">' + text + '</p></div>';
  }

  function witnessListHTML(key, title, witnesses) {
    if (!witnesses || witnesses.length === 0) {
      return '<div class="witness-list"><div class="witness-list-title">' + title + '</div><div class="empty-note">无</div></div>';
    }
    const page = pagerState[key] || 0;
    const start = page * PAGE_SIZE;
    const slice = witnesses.slice(start, start + PAGE_SIZE);
    const items = slice.map((w, idx) => {
      const gi = start + idx;
      const rows = w.rowIndexes.map(rowViewFromPublished);
      return '<div class="witness-item"><div class="witness-line">' +
        chipsForValues(sortedFields(published), w.values) +
        '<span class="action-chips" style="margin:0">' + w.actions.map((a) =>
          '<span class="action-chip ' + (key === 'conflict' ? 'action-bad' : '') + '">' + esc(a) + '</span>').join('') + '</span>' +
        '<span class="issue-count">#' + (gi + 1) + ' · 区域 ' + esc(w.regionSize) + ' 配置</span></div>' +
        '<details class="witness-details"><summary>查看实际命中的行（' + w.rowIndexes.length + ' 行）</summary>' + hitRowsHTML(rows) + '</details></div>';
    }).join('');
    const pages = Math.ceil(witnesses.length / PAGE_SIZE);
    const pager = pages > 1
      ? '<div class="pager"><button class="btn btn-tiny" type="button" data-pager="' + key + '" data-page="' + (page - 1) + '" ' + (page === 0 ? 'disabled' : '') + '>上一页</button>' +
        '<span>第 ' + (page + 1) + '/' + pages + ' 页 · 共 ' + witnesses.length + ' 个区域见证（按字段序）</span>' +
        '<button class="btn btn-tiny" type="button" data-pager="' + key + '" data-page="' + (page + 1) + '" ' + (page >= pages - 1 ? 'disabled' : '') + '>下一页</button></div>'
      : '<div class="pager"><span>共 ' + witnesses.length + ' 个区域见证（按字段顺序穷尽排列）</span></div>';
    return '<div class="witness-list"><div class="witness-list-title">' + title + '</div>' + items + pager + '</div>';
  }

  function renderSummary() {
    const s = report.summary;
    const stats = [
      { cls: '', value: s.fields + ' 字段 / ' + s.rows + ' 规则', label: '规则划分出 ' + s.atomicRegions + ' 个原子区域（每字段段数 ' + s.cellSegments.join(' × ') + '）' },
      { cls: 'stat-gap', value: s.gapRegions, label: '覆盖漏洞区域 · 共 ' + s.gapConfigs + ' 个完整配置' },
      { cls: 'stat-conflict', value: s.conflictRegions, label: '动作冲突区域 · 共 ' + s.conflictConfigs + ' 个完整配置' },
      { cls: 'stat-info', value: s.sameActionRegions, label: '同动作重叠区域（允许）· ' + s.sameActionConfigs + ' 个配置' },
      { cls: 'stat-ok', value: s.singleRowRegions, label: '仅单行命中区域 · ' + s.singleRowConfigs + ' 个配置' },
      { cls: '', value: s.totalConfigs, label: '完整配置域大小（压缩前的笛卡尔积）' }
    ];
    $('#summary-panel').innerHTML = stats.map((st) =>
      '<div class="stat ' + st.cls + '"><div class="stat-value">' + esc(st.value) + '</div><div class="stat-label">' + esc(st.label) + '</div></div>').join('');
  }

  function renderFindings() {
    const panel = $('#findings-panel');
    if (!report) { panel.innerHTML = '<div class="loading">分析结果加载中…</div>'; return; }
    let html = '';
    html += report.minGap
      ? minWitnessHTML('gap', report.minGap)
      : cleanCardHTML('gap', '未发现覆盖漏洞', '区域穷尽分析表明：域内每个完整配置都至少命中一行规则；相邻区间边界不会造成假缺口。');
    html += report.minConflict
      ? minWitnessHTML('conflict', report.minConflict)
      : cleanCardHTML('conflict', '未发现动作冲突', '所有多行重叠区域中的动作都一致；同动作重叠与完全重复行均允许。');

    html += '<div class="issue-card issue-gap">' +
      '<h3 class="issue-title">全部覆盖漏洞区域 <span class="pill pill-gap">' + report.gapWitnesses.length + '</span></h3>' +
      witnessListHTML('gap', '缺口区域见证列表（首个即全局最小）', report.gapWitnesses) + '</div>';

    html += '<div class="issue-card issue-conflict">' +
      '<h3 class="issue-title">全部动作冲突区域 <span class="pill pill-conflict">' + report.conflictWitnesses.length + '</span></h3>' +
      witnessListHTML('conflict', '冲突区域见证列表（首个即全局最小）', report.conflictWitnesses) + '</div>';

    html += '<div class="issue-card issue-info">' +
      '<h3 class="issue-title">同动作重叠 / 重复行 <span class="pill pill-info">' + report.sameActionWitnesses.length + '</span></h3>' +
      '<p class="issue-count" style="margin:0 0 4px">同动作重叠允许，此处列出供团队核对重复规则；它们不计为问题。</p>' +
      witnessListHTML('same', '同动作重叠区域见证', report.sameActionWitnesses) + '</div>';

    panel.innerHTML = html;
  }

  function crossBoxHTML(title, cc, kind) {
    if (!cc) return '';
    const verdict = cc.eligible ? (cc.consistent ? '✓ 一致' : '✗ 不一致') : '枚举跳过';
    const cls = cc.eligible ? (cc.consistent ? 'ok' : 'bad') : 'skip';
    const lines = (cc.checks || []).map((l) => '<li>' + esc(l) + '</li>').join('') +
      (cc.reason ? '<li>' + esc(cc.reason) + '</li>' : '');
    return '<div class="crosscheck-box"><h3>' + title + '<span class="cc-verdict ' + cls + '">' + verdict + '</span></h3>' +
      '<ul class="cc-lines">' + lines + '</ul></div>';
  }

  function renderCrosscheck() {
    const goBox = crossBoxHTML('Go 独立暴力枚举（与区域引擎不同代码路径）', report.crossCheck);
    let jsBox = '<div class="crosscheck-box"><h3>浏览器 JS 独立枚举</h3><ul class="cc-lines"><li>enumcheck.js 未加载</li></ul></div>';
    if (window.RREnumCheck) {
      const cmp = window.RREnumCheck.compareWithReport(published, report);
      const verdict = cmp.ok === null ? '枚举跳过' : (cmp.ok ? '✓ 一致' : '✗ 不一致');
      const cls = cmp.ok === null ? 'skip' : (cmp.ok ? 'ok' : 'bad');
      jsBox = '<div class="crosscheck-box"><h3>浏览器 JS 独立枚举（enumcheck.js）<span class="cc-verdict ' + cls + '">' + verdict + '</span></h3>' +
        '<ul class="cc-lines">' + cmp.lines.map((l) => '<li>' + esc(l) + '</li>').join('') + '</ul></div>';
    }
    $('#crosscheck-panel').innerHTML = '<div class="crosscheck-grid">' + goBox + jsBox + '</div>';
  }

  /* ---------------- 部分输入试配 ---------------- */

  function renderPartialForm() {
    const fields = sortedFields(published);
    $('#partial-form').innerHTML = fields.map((f) => {
      const cur = partialRaw[f.id] !== undefined ? partialRaw[f.id] : '';
      let control;
      if (f.kind === 'integer') {
        control = '<input type="text" inputmode="numeric" data-pf="' + esc(f.id) + '" value="' + esc(cur) + '" placeholder="未指定（未知）" aria-label="' + esc(f.id) + ' 部分输入">';
      } else {
        control = '<select data-pf="' + esc(f.id) + '" aria-label="' + esc(f.id) + ' 部分输入">' +
          '<option value=""' + (cur === '' ? ' selected' : '') + '>未指定（未知）</option>' +
          f.values.map((v) => '<option value="' + esc(v) + '"' + (cur === v ? ' selected' : '') + '>' + esc(v) + '</option>').join('') +
          '</select>';
      }
      const domain = f.kind === 'integer' ? 'integer 域 [' + f.min + ', ' + f.max + ']' : 'enum ' + f.values.length + ' 个值';
      return '<div class="partial-field"><label><code>' + esc(f.id) + '</code> <span class="hint">' + domain + '</span></label>' +
        control + '<div class="pf-hint">留空 / “未指定”＝未知，不会当作空串或默认值</div>' +
        '<div class="field-error" data-pf-error="' + cssEscape(f.id) + '"></div></div>';
    }).join('');
  }

  function collectPartial() {
    const values = {};
    const errors = [];
    sortedFields(published).forEach((f) => {
      const raw = partialRaw[f.id] == null ? '' : String(partialRaw[f.id]);
      if (f.kind === 'integer') {
        const s = raw.trim();
        if (s === '') return;
        if (!/^[+-]?\d+$/.test(s)) { errors.push({ field: f.id, msg: '“' + s + '”不是整数（类型错误）' }); return; }
        const n = Number(s);
        if (n < f.min || n > f.max) { errors.push({ field: f.id, msg: n + ' 越出域 [' + f.min + ', ' + f.max + ']' }); return; }
        values[f.id] = n;
      } else {
        if (raw === '') return;
        if ((f.values || []).indexOf(raw) < 0) { errors.push({ field: f.id, msg: '“' + raw + '”不在枚举域中' }); return; }
        values[f.id] = raw;
      }
    });
    return { values, errors };
  }

  function renderPartialErrors(errors) {
    $$('#partial-form [data-pf-error]').forEach((n) => { n.textContent = ''; });
    $$('#partial-form [data-pf]').forEach((el) => el.classList.remove('invalid-input'));
    errors.forEach((e) => {
      const slot = $('#partial-form [data-pf-error="' + cssEscape(e.field) + '"]');
      if (slot) slot.textContent = e.msg;
      const ctrl = $('#partial-form [data-pf="' + cssEscape(e.field) + '"]');
      if (ctrl) ctrl.classList.add('invalid-input');
    });
  }

  function partialVerdictHTML(kind, possible, w) {
    const isGap = kind === 'gap';
    const title = isGap ? '是否可能覆盖落空' : '是否可能动作冲突';
    const state = possible ? (isGap ? '可能落空 ✓ 存在见证' : '可能冲突 ✓ 存在见证') : (isGap ? '不会落空' : '不会冲突');
    let body;
    if (possible && w) {
      body = '<div class="verdict-line">最小完整见证（字段序字典序最小）：</div>' +
        '<div class="witness-config">' + chipsForValues(sortedFields(published), w.values) + '</div>' +
        (w.actions && w.actions.length ? '<div class="action-chips">' + w.actions.map((a) =>
          '<span class="action-chip ' + (isGap ? '' : 'action-bad') + '">' + esc(a) + '</span>').join('') + '</div>' : '') +
        '<details class="witness-details"><summary>展开完整见证 · 查看实际命中的行（' + w.rows.length + ' 行）</summary>' + hitRowsHTML(w.rows) + '</details>' +
        '<div class="witness-actions-row">' + fillButtonHTML(w.values) + '</div>';
    } else {
      body = '<div class="verdict-line">当前部分输入下，所有符合它的完整扩展结论一致。</div>';
    }
    return '<div class="partial-verdict ' + (possible ? 'possible' : 'impossible') + '"><h3>' + title + '：' + state + '</h3>' + body + '</div>';
  }

  function renderPartialResult(values, pr) {
    const actions = (pr.possibleActions || []).length
      ? pr.possibleActions.map((a) => '<span class="action-chip">' + esc(a) + '</span>').join('')
      : '<span class="empty-note">没有任何行能匹配该 partial 的扩展（规则条件与已知值矛盾）</span>';
    $('#partial-result').innerHTML =
      '<div class="partial-result-grid">' +
      '<div class="partial-verdict impossible"><h3>所有可能动作（并集）</h3>' +
      '<div class="action-chips">' + actions + '</div>' +
      '<div class="verdict-line">覆盖 ' + pr.extensionRegions + ' 个规则区域 · ' + pr.extensionConfigs + ' 个完整扩展配置</div></div>' +
      partialVerdictHTML('gap', pr.gapPossible, pr.gapWitness) +
      partialVerdictHTML('conflict', pr.conflictPossible, pr.conflictWitness) +
      '</div>' +
      '<div id="partial-cross">' + crossBoxHTML('Go 枚举核对（partial 扩展）', pr.crossCheck) + '<div id="partial-js-check"></div></div>';

    if (window.RREnumCheck) {
      const cmp = window.RREnumCheck.compareWithPartial(published, values, pr);
      const verdict = cmp.ok === null ? '枚举跳过' : (cmp.ok ? '✓ 一致' : '✗ 不一致');
      const cls = cmp.ok === null ? 'skip' : (cmp.ok ? 'ok' : 'bad');
      $('#partial-js-check').innerHTML = '<div class="crosscheck-box" style="margin-top:12px"><h3>浏览器 JS 独立枚举（partial）<span class="cc-verdict ' + cls + '">' + verdict + '</span></h3>' +
        '<ul class="cc-lines">' + cmp.lines.map((l) => '<li>' + esc(l) + '</li>').join('') + '</ul></div>';
    }
  }

  async function runPartial() {
    if (!published) return;
    const { values, errors } = collectPartial();
    renderPartialErrors(errors);
    const statusEl = $('#partial-status');
    if (errors.length) {
      statusEl.className = 'partial-status error';
      statusEl.textContent = '输入错误（类型 / 越域）：' + errors.map((e) => e.field + ' — ' + e.msg).join('；') + '。未把未知字段当作空串或默认值。';
      $('#partial-result').innerHTML = '';
      return;
    }
    statusEl.className = 'partial-status';
    statusEl.textContent = '正在分析部分输入…';
    try {
      const rep = await postReview(published, values);
      const pr = rep.partial;
      renderPartialResult(values, pr);
      statusEl.textContent = '已知字段：' + (pr.knownFields.join('、') || '无（全部未知）') +
        '；未知字段：' + (pr.unknownFields.join('、') || '无');
    } catch (e) {
      statusEl.className = 'partial-status error';
      statusEl.textContent = '部分输入分析失败：' + apiErrorText(e);
      $('#partial-result').innerHTML = '';
    }
  }

  function schedulePartial() {
    clearTimeout(partialTimer);
    partialTimer = setTimeout(runPartial, 220);
  }

  function fillPartialForm(values) {
    const fields = sortedFields(published);
    partialRaw = {};
    fields.forEach((f, i) => { partialRaw[f.id] = values[i] === undefined || values[i] === null ? '' : String(values[i]); });
    renderPartialForm();
    runPartial();
    const card = $('.partial-card');
    if (card) card.scrollIntoView({ behavior: 'smooth', block: 'start' });
  }

  /* ---------------- 发布 / 例子 / 重置 ---------------- */

  async function runAnalysis() {
    setStatus('正在对已发布表做穷尽区域分析…');
    try {
      report = await postReview(published);
      version += 1;
      pagerState.gap = pagerState.conflict = pagerState.same = 0;
      renderSummary();
      renderFindings();
      renderCrosscheck();
      updateStale();
      const cc = report.crossCheck;
      const ccText = cc.eligible ? ('独立枚举核对' + (cc.consistent ? '一致' : '不一致!')) : '大域枚举核对跳过（区域分析已穷尽）';
      setStatus('分析完成（v' + version + '）：' + report.summary.gapRegions + ' 个缺口区域、' + report.summary.conflictRegions +
        ' 个冲突区域、' + report.summary.sameActionRegions + ' 个同动作重叠区域；' + ccText + '。',
        (report.summary.gapRegions || report.summary.conflictRegions) ? 'error' : 'ok');
      return true;
    } catch (e) {
      setStatus('分析失败：' + apiErrorText(e), 'error');
      return false;
    }
  }

  async function publishCurrentDraft() {
    if (!draft) return;
    publishAttempted = true;
    const { table, errors } = validateAndSerialize(draft);
    renderEditorErrors(errors);
    if (errors.length) {
      updateStale();
      setStatus('草稿存在 ' + errors.length + ' 处非法/缺失：草稿与输入内容已保留，未覆盖已发布表；旧结论维持过期标记，修正后再发布。', 'error');
      return;
    }
    setStatus('正在发布并重新分析…');
    try {
      const rep = await postReview(table);
      published = table;
      report = rep;
      version += 1;
      draft = modelFromTable(table); // 规范化回写模型（ID 等），保持脏检查一致
      publishAttempted = false;
      saveJSON(PUB_KEY, published);
      saveJSON(DRAFT_KEY, draft);
      pagerState.gap = pagerState.conflict = pagerState.same = 0;
      renderEditor();
      renderSummary();
      renderFindings();
      renderCrosscheck();
      renderPartialForm();
      updateStale();
      setStatus('已发布并完成重新分析（v' + version + '），旧结论已替换。', 'ok');
      runPartial();
    } catch (e) {
      const details = (e.data && e.data.details) || [];
      renderEditorErrors(details.map((d) => ({ rowIndex: rowIndexByLabel(d.row), fieldId: d.field || null, message: d.message })));
      setStatus('服务端拒绝发布，已发布表未改动：' + apiErrorText(e), 'error');
    }
  }

  function rowIndexByLabel(rowLabel) {
    if (!rowLabel) return 0;
    const idx = draft.rows.findIndex((r) => (r.id || '') === rowLabel);
    return idx >= 0 ? idx : 0;
  }

  async function loadExample(name) {
    try {
      const ex = await getJSON('examples/' + encodeURIComponent(name) + '.json');
      const table = ex.table;
      publishAttempted = false;
      draft = modelFromTable(table);
      partialRaw = {};
      if (ex.partial && typeof ex.partial === 'object') {
        Object.keys(ex.partial).forEach((k) => {
          const v = ex.partial[k];
          partialRaw[k] = v === null || v === undefined ? '' : String(v);
        });
      }
      saveJSON(DRAFT_KEY, draft);
      renderEditor();
      renderEditorErrors([]);

      const rep = await postReview(table);
      published = table;
      report = rep;
      version += 1;
      draft = modelFromTable(table);
      saveJSON(PUB_KEY, published);
      saveJSON(DRAFT_KEY, draft);
      pagerState.gap = pagerState.conflict = pagerState.same = 0;
      renderSummary();
      renderFindings();
      renderCrosscheck();
      renderPartialForm();
      updateStale();
      setStatus('已载入交互例子「' + (ex.title || name) + '」并完成分析。' + (ex.description || ''), 'ok');
      runPartial();
      $('.findings-card').scrollIntoView({ behavior: 'smooth', block: 'start' });
    } catch (e) {
      setStatus('载入例子失败：' + e.message, 'error');
    }
  }

  async function resetToBundled() {
    try {
      const bundled = await getJSON('/api/table');
      localStorage.removeItem(PUB_KEY);
      localStorage.removeItem(DRAFT_KEY);
      bundledTable = bundled;
      published = bundled;
      draft = modelFromTable(bundled);
      partialRaw = {};
      publishAttempted = false;
      renderEditor();
      renderEditorErrors([]);
      renderPartialForm();
      await runAnalysis();
      runPartial();
      setStatus('已重置为随包 materials/table.json（width 0..1000 × quality draft/final；注意 500..600 与 final 的边界重叠冲突）。', 'ok');
    } catch (e) {
      setStatus('重置失败：' + e.message, 'error');
    }
  }

  /* ---------------- 事件绑定与启动 ---------------- */

  function bindEvents() {
    $('#btn-publish').addEventListener('click', publishCurrentDraft);
    $('#btn-stale-publish').addEventListener('click', publishCurrentDraft);
    $('#btn-add-row').addEventListener('click', () => {
      if (!draft) return;
      if (draft.rows.length >= 12) { setStatus('规则行数已达上限 12。', 'error'); return; }
      const row = { id: '', action: '', cond: {} };
      draft.fields.forEach((f) => { row.cond[f.id] = newCondModel(f); });
      draft.rows.push(row);
      renderEditor();
      onDraftChanged();
    });
    $('#btn-reset').addEventListener('click', resetToBundled);

    $('.toolbar-card').addEventListener('click', (e) => {
      const btn = e.target.closest('[data-example]');
      if (btn) loadExample(btn.dataset.example);
    });

    const rowsEditor = $('#rows-editor');
    rowsEditor.addEventListener('input', (e) => {
      const t = e.target;
      const rowEl = t.closest('.rule-row');
      if (!rowEl || !draft) return;
      const ri = Number(rowEl.dataset.rowIndex);
      const row = draft.rows[ri];
      if (!row) return;
      if (t.classList.contains('action-input')) row.action = t.value;
      else if (t.classList.contains('row-id-input')) row.id = t.value;
      else if (t.classList.contains('interval-lo') || t.classList.contains('interval-hi')) {
        const m = row.cond[t.dataset.field];
        if (!m) return;
        if (t.classList.contains('interval-lo')) m.lo = t.value; else m.hi = t.value;
      } else if (t.classList.contains('enum-check')) {
        const fid = t.dataset.field;
        const m = row.cond[fid];
        if (m) m.values = $$('input.enum-check[data-field="' + cssEscape(fid) + '"]:checked', rowEl).map((cb) => cb.value);
      } else return;
      onDraftChanged();
    });
    rowsEditor.addEventListener('change', (e) => {
      const t = e.target;
      if (t.classList.contains('cond-toggle-input')) {
        const rowEl = t.closest('.rule-row');
        const ri = Number(rowEl.dataset.rowIndex);
        const m = draft.rows[ri].cond[t.dataset.field];
        if (m) { m.on = t.checked; renderEditor(); onDraftChanged(); }
        return;
      }
      if (t.classList.contains('enum-check')) {
        // input 事件已处理；change 仅兜底
        const rowEl = t.closest('.rule-row');
        const ri = Number(rowEl.dataset.rowIndex);
        const fid = t.dataset.field;
        const m = draft.rows[ri].cond[fid];
        if (m) m.values = $$('input.enum-check[data-field="' + cssEscape(fid) + '"]:checked', rowEl).map((cb) => cb.value);
        onDraftChanged();
      }
    });
    rowsEditor.addEventListener('click', (e) => {
      const btn = e.target.closest('button[data-row-action]');
      if (!btn) return;
      const rowEl = btn.closest('.rule-row');
      const ri = Number(rowEl.dataset.rowIndex);
      if (btn.dataset.rowAction === 'delete') {
        draft.rows.splice(ri, 1);
        renderEditor();
        onDraftChanged();
      } else if (btn.dataset.rowAction === 'dup') {
        const copy = JSON.parse(JSON.stringify(draft.rows[ri]));
        copy.id = (draft.rows[ri].id || 'row') + '-copy-' + (draft.rows.length + 1);
        draft.rows.splice(ri + 1, 0, copy);
        renderEditor();
        onDraftChanged();
      }
    });

    $('#findings-panel').addEventListener('click', (e) => {
      const pagerBtn = e.target.closest('[data-pager]');
      if (pagerBtn) {
        pagerState[pagerBtn.dataset.pager] = Number(pagerBtn.dataset.page);
        renderFindings();
        return;
      }
      const fill = e.target.closest('[data-fill-partial]');
      if (fill) { try { fillPartialForm(JSON.parse(fill.dataset.fillPartial)); } catch (_) {} }
    });
    $('#partial-result').addEventListener('click', (e) => {
      const fill = e.target.closest('[data-fill-partial]');
      if (fill) { try { fillPartialForm(JSON.parse(fill.dataset.fillPartial)); } catch (_) {} }
    });

    $('#partial-form').addEventListener('input', onPartialInput);
    $('#partial-form').addEventListener('change', onPartialInput);
  }

  function onPartialInput(e) {
    const t = e.target;
    const fid = t.dataset.pf;
    if (!fid) return;
    partialRaw[fid] = t.value;
    const slot = $('#partial-form [data-pf-error="' + cssEscape(fid) + '"]');
    if (slot) slot.textContent = '';
    t.classList.remove('invalid-input');
    schedulePartial();
  }

  async function init() {
    bindEvents();
    $('#summary-panel').innerHTML = '<div class="loading">正在初始化…</div>';
    $('#findings-panel').innerHTML = '<div class="loading">等待 Go 分析内核…</div>';
    try {
      bundledTable = await getJSON('/api/table');
      const storedPub = loadJSON(PUB_KEY);
      published = isValidTable(storedPub) ? storedPub : clone(bundledTable);
      const storedDraft = loadJSON(DRAFT_KEY);
      draft = isValidDraft(storedDraft) ? storedDraft : modelFromTable(published);
      renderEditor();
      renderPartialForm();
      updateStale();
      await runAnalysis();
      runPartial();
    } catch (e) {
      setStatus('初始化失败：' + e.message + '。请确认通过 `go run .` 启动后访问 http://127.0.0.1:8787，而不是直接双击 index.html。', 'error');
      $('#findings-panel').innerHTML = '<div class="loading">无法连接 Go 后端 /api/review。</div>';
    }
  }

  document.addEventListener('DOMContentLoaded', init);
})();
