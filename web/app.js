/* 判定表规则审阅 — 原生 JavaScript，无框架、无外部依赖。
 * 所有分析都调用本地 Go 后端；本文件只负责状态、渲染与交互。
 */
'use strict';

const state = {
  published: null,   // 随包 table.json，只读基线
  review: null,      // 当前审阅表（可能来自草稿/示例），绝不回写 published
  stale: false,      // 规则修改后旧结论是否已过期
  examples: [],
};

const $ = (sel) => document.querySelector(sel);

async function api(path, body) {
  const resp = await fetch(path, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  const data = await resp.json().catch(() => ({}));
  if (!resp.ok) {
    throw new Error(data.error || `HTTP ${resp.status}`);
  }
  return data;
}

function fieldOrder(spec) {
  // 后端已按字段 ID 的 ASCII 顺序排序；完整配置的字典序以此为准。
  return spec.fields.map((f) => f.id);
}

function configText(cfg, spec) {
  return fieldOrder(spec)
    .map((id) => `${id}=${cfg[id]}`)
    .join(', ');
}

function rowMap(spec) {
  const m = new Map();
  for (const r of spec.rows) m.set(r.id, r);
  return m;
}

function setStale(stale) {
  state.stale = stale;
  $('#stale-banner').classList.toggle('hidden', !stale);
  for (const el of document.querySelectorAll('.stamp')) {
    el.classList.toggle('stale-dim', stale);
  }
}

/* ---------------- 1. 判定表渲染 ---------------- */

function renderSpec() {
  const spec = state.review;
  const fields = spec.fields;
  let html = '<table><thead><tr><th>规则 ID</th><th>动作</th>';
  for (const f of fields) {
    const dom = f.kind === 'integer'
      ? `整数 [${f.min}, ${f.max}]`
      : `枚举 {${f.values.join(', ')}}`;
    html += `<th>${esc(f.id)}<br><span class="sub">${dom}</span></th>`;
  }
  html += '</tr></thead><tbody>';
  for (const row of spec.rows) {
    html += `<tr><td>${esc(row.id)}</td><td><b>${esc(row.action)}</b></td>`;
    for (const f of fields) {
      const c = row.conditions[f.id];
      if (c === undefined) {
        html += '<td><span class="pill">全域（省略）</span></td>';
      } else if (f.kind === 'integer') {
        html += `<td><code>[${c[0]}, ${c[1]}]</code></td>`;
      } else {
        html += `<td>${c.map((v) => `<span class="pill">${esc(v)}</span>`).join('')}</td>`;
      }
    }
    html += '</tr>';
  }
  html += '</tbody></table>';
  $('#spec-view').innerHTML = html;
}

function esc(s) {
  return String(s).replace(/[&<>"']/g, (ch) => (
    { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]
  ));
}

/* ---------------- 2. 穷尽分析 ---------------- */

async function runAnalysis() {
  const view = $('#analysis-view');
  view.innerHTML = '<p class="sub">分析中…</p>';
  try {
    const res = await api('/api/analyze', state.review);
    setStale(false);
    renderAnalysis(res);
  } catch (e) {
    view.innerHTML = `<p class="msg-error">分析失败：${esc(e.message)}</p>`;
  }
}

function renderAnalysis(res) {
  const view = $('#analysis-view');
  $('#analyze-meta').textContent =
    `穷尽分区 ${res.regions} 个区域（${res.cells} 个分区单元），exhaustive=${res.exhaustive}，未使用随机采样`;
  let html = '';
  if (res.gaps.length === 0 && res.conflicts.length === 0) {
    html += '<p><span class="pill ok">✓ 完整覆盖且无冲突</span></p>';
  }
  if (res.gaps.length) {
    html += `<h3 class="stamp">覆盖漏洞（${res.gaps.length} 个区域）</h3>`;
    for (const f of res.gaps) html += findingNode(f, 'gap');
  }
  if (res.conflicts.length) {
    html += `<h3 class="stamp">动作冲突（${res.conflicts.length} 个区域）</h3>`;
    for (const f of res.conflicts) html += findingNode(f, 'conflict');
  }
  view.innerHTML = html;
  bindWitnessToggles(view);
}

function findingNode(f, kind) {
  const label = kind === 'gap' ? '覆盖漏洞（无任何规则命中）' : `冲突动作：${f.actions.join(' / ')}`;
  const tpl = $('#tpl-witness').content.cloneNode(true);
  tpl.querySelector('.witness').classList.add(kind);
  tpl.querySelector('.witness-head').textContent =
    `最小完整配置（按字段字典序）：${configText(f.witness.config, state.review)}`;
  const body = tpl.querySelector('.witness-body');
  body.dataset.config = JSON.stringify(f.witness.config);
  body.dataset.kind = kind;
  const node = document.createElement('div');
  node.className = `finding ${kind} stamp`;
  node.innerHTML = `<h3>${label}</h3>`;
  node.appendChild(tpl);
  return node.outerHTML;
}

function bindWitnessToggles(root) {
  root.querySelectorAll('.witness-toggle').forEach((btn) => {
    btn.addEventListener('click', async () => {
      const body = btn.parentElement.querySelector('.witness-body');
      body.classList.toggle('hidden');
      if (!body.classList.contains('hidden') && !body.dataset.loaded) {
        await loadWitnessRows(body);
      }
    });
  });
}

async function loadWitnessRows(body) {
  const cfg = JSON.parse(body.dataset.config);
  body.innerHTML = '<p class="sub">查询实际命中行…</p>';
  try {
    const res = await api('/api/match', { spec: state.review, config: cfg });
    const rows = rowMap(state.review);
    if (res.rowIds.length === 0) {
      body.innerHTML = '<p>该完整配置<b>不命中任何规则行</b>（落空）。</p>';
      return;
    }
    let html = `<p>实际命中 ${res.rowIds.length} 行：</p><ul class="match-rows">`;
    for (const id of res.rowIds) {
      const r = rows.get(id);
      html += `<li><code>${esc(id)}</code> → 动作 <b>${esc(r ? r.action : '?')}</b></li>`;
    }
    html += '</ul>';
    body.innerHTML = html;
    body.dataset.loaded = '1';
  } catch (e) {
    body.innerHTML = `<p class="msg-error">查询失败：${esc(e.message)}</p>`;
  }
}

/* ---------------- 3. 部分输入 ---------------- */

function renderPartialForm() {
  const form = $('#partial-form');
  let html = '';
  for (const f of state.review.fields) {
    html += `<div class="partial-field" data-field="${esc(f.id)}" data-kind="${f.kind}">
      <label>${esc(f.id)} <span class="sub">${f.kind === 'integer' ? `[${f.min},${f.max}]` : `{${f.values.join(',')}}`}</span></label>
      <div>`;
    html += `<label class="sub"><input type="checkbox" class="known" checked> 已知</label> `;
    if (f.kind === 'integer') {
      html += `<span class="partial-range">
        <input type="number" class="lo" min="${f.min}" max="${f.max}" value="${f.min}">
        <span>..</span>
        <input type="number" class="hi" min="${f.min}" max="${f.max}" value="${f.max}">
      </span>`;
    } else {
      html += f.values.map((v) =>
        `<label class="sub" style="margin-right:8px"><input type="checkbox" class="enumv" value="${esc(v)}" checked> ${esc(v)}</label>`
      ).join('');
    }
    html += '</div></div>';
  }
  form.innerHTML = html;
  form.querySelectorAll('.partial-field').forEach((div) => {
    const known = div.querySelector('.known');
    const toggle = () => div.querySelectorAll('input:not(.known)').forEach((i) => { i.disabled = !known.checked; });
    known.addEventListener('change', toggle);
    toggle();
  });
}

function collectPartial() {
  const partial = {};
  const errors = [];
  for (const div of $('#partial-form').querySelectorAll('.partial-field')) {
    const fid = div.dataset.field;
    const field = state.review.fields.find((f) => f.id === fid);
    if (!div.querySelector('.known').checked) continue; // 省略 = 未知，绝不默认赋值
    if (div.dataset.kind === 'integer') {
      const lo = Number(div.querySelector('.lo').value);
      const hi = Number(div.querySelector('.hi').value);
      if (!Number.isInteger(lo) || !Number.isInteger(hi)) {
        errors.push(`${fid}：需要整数边界`);
        continue;
      }
      if (lo > hi) {
        errors.push(`${fid}：区间下界 ${lo} 大于上界 ${hi}`);
        continue;
      }
      if (lo < field.min || hi > field.max) {
        errors.push(`${fid}：超出域 [${field.min},${field.max}]`);
        continue;
      }
      partial[fid] = { integerRange: [lo, hi] };
    } else {
      const vals = [...div.querySelectorAll('.enumv:checked')].map((i) => i.value);
      if (vals.length === 0) {
        errors.push(`${fid}：已知枚举字段至少选择一个值`);
        continue;
      }
      partial[fid] = { enumValues: vals };
    }
  }
  return { partial, errors };
}

async function runPartial() {
  const view = $('#partial-view');
  const { partial, errors } = collectPartial();
  if (errors.length) {
    view.innerHTML = `<p class="msg-error">输入错误（未发送分析）：\n${errors.map(esc).join('\n')}</p>`;
    return;
  }
  view.innerHTML = '<p class="sub">分析中…</p>';
  try {
    const res = await api('/api/partial', { spec: state.review, partial });
    renderPartial(res, partial);
  } catch (e) {
    view.innerHTML = `<p class="msg-error">分析失败：${esc(e.message)}</p>`;
  }
}

function renderPartial(res, partial) {
  const knownCount = Object.keys(partial).length;
  let html = `<p class="sub stamp">已提供 ${knownCount} 个字段，其余 ${state.review.fields.length - knownCount} 个保持未知（按全域探索，而非空串/默认值）；穷尽 ${res.regions} 个兼容区域。</p>`;
  html += `<p>可能动作：${
    res.possibleActions.length
      ? res.possibleActions.map((a) => `<span class="pill ok">${esc(a)}</span>`).join('')
      : '<span class="pill gap">无（任何完整配置都落空）</span>'
  }</p>`;
  html += `<p>是否可能落空：<span class="pill ${res.gapPossible ? 'gap' : 'ok'}">${res.gapPossible ? '是' : '否'}</span>
           是否可能冲突：<span class="pill ${res.conflictPossible ? 'conflict' : 'ok'}">${res.conflictPossible ? '是' : '否'}</span></p>`;
  if (res.gapWitness) {
    html += '<h3 class="stamp">落空见证（可展开为完整配置）</h3>';
    html += witnessHtml(res.gapWitness, 'gap');
  }
  if (res.conflictWitness) {
    html += '<h3 class="stamp">冲突见证（可展开为完整配置）</h3>';
    html += witnessHtml(res.conflictWitness, 'conflict');
  }
  if (res.actionWitnesses.length) {
    html += '<h3 class="stamp">各动作的最小完整见证</h3>';
    for (const w of res.actionWitnesses) html += witnessHtml(w, 'action');
  }
  $('#partial-view').innerHTML = html;
  bindWitnessToggles($('#partial-view'));
}

function witnessHtml(w, kind) {
  const tpl = $('#tpl-witness').content.cloneNode(true);
  tpl.querySelector('.witness').classList.add(kind);
  tpl.querySelector('.witness-head').textContent = configText(w.config, state.review);
  const body = tpl.querySelector('.witness-body');
  body.dataset.config = JSON.stringify(w.config);
  body.dataset.kind = kind;
  const wrap = document.createElement('div');
  wrap.appendChild(tpl);
  return wrap.innerHTML;
}

/* ---------------- 4. 草稿编辑 ---------------- */

function syncDraftText() {
  $('#draft').value = JSON.stringify(state.review, null, 2);
  $('#btn-apply').disabled = true;
  $('#draft-msg').innerHTML = '';
}

async function validateDraft() {
  const msg = $('#draft-msg');
  let parsed;
  try {
    parsed = JSON.parse($('#draft').value);
  } catch (e) {
    // 非法 JSON：草稿原样保留，已发布表不动。
    msg.innerHTML = `<p class="msg-error">JSON 解析失败，草稿已保留：${esc(e.message)}</p>`;
    $('#btn-apply').disabled = true;
    showDraftBanner(true);
    return;
  }
  try {
    const res = await api('/api/validate', parsed);
    if (res.valid) {
      msg.innerHTML = '<p class="msg-ok">校验通过，可以应用为审阅表（不会覆盖随包已发布表）。</p>';
      $('#btn-apply').disabled = false;
      showDraftBanner(false);
    } else {
      msg.innerHTML = `<p class="msg-error">校验未通过，草稿已保留、已发布表不受影响：\n${res.errors.map(esc).join('\n')}</p>`;
      $('#btn-apply').disabled = true;
      showDraftBanner(true);
    }
  } catch (e) {
    msg.innerHTML = `<p class="msg-error">请求失败：${esc(e.message)}</p>`;
    $('#btn-apply').disabled = true;
  }
}

function showDraftBanner(bad) {
  const b = $('#draft-banner');
  b.classList.toggle('hidden', !bad);
}

function applyDraft() {
  let parsed;
  try {
    parsed = JSON.parse($('#draft').value);
  } catch (e) {
    $('#draft-msg').innerHTML = `<p class="msg-error">JSON 解析失败：${esc(e.message)}</p>`;
    return;
  }
  state.review = parsed;
  $('#published-note').classList.remove('hidden');
  // 规则已变：旧结论明确过期。
  setStale(true);
  $('#analysis-view').innerHTML = '<p class="sub">结论已过期，请重新运行穷尽分析。</p>';
  $('#partial-view').innerHTML = '';
  renderSpec();
  renderPartialForm();
  syncDraftText();
}

function resetPublished() {
  state.review = JSON.parse(JSON.stringify(state.published));
  $('#published-note').classList.add('hidden');
  showDraftBanner(false);
  setStale(true);
  $('#analysis-view').innerHTML = '<p class="sub">已恢复已发布表，旧结论已过期，请重新分析。</p>';
  $('#partial-view').innerHTML = '';
  renderSpec();
  renderPartialForm();
  syncDraftText();
}

/* ---------------- 5. 交互示例 ---------------- */

function renderExamples() {
  const view = $('#examples-view');
  let html = '';
  for (const ex of state.examples) {
    html += `<div class="example" data-id="${esc(ex.id)}">
      <h3>${esc(ex.title)}</h3>
      <p class="sub">${esc(ex.description)}</p>
      <p class="sub">预期：${esc(ex.expect)}</p>
      <div class="row-actions">
        <button type="button" class="secondary ex-load">载入到审阅表</button>
        <button type="button" class="ex-run">载入并运行分析</button>
      </div>
    </div>`;
  }
  view.innerHTML = html;
  view.querySelectorAll('.example').forEach((div) => {
    const ex = state.examples.find((x) => x.id === div.dataset.id);
    div.querySelector('.ex-load').addEventListener('click', () => loadExample(ex));
    div.querySelector('.ex-run').addEventListener('click', async () => {
      if (ex.draft) {
        loadExample(ex);
        await validateDraft();
        return;
      }
      loadExample(ex);
      await runAnalysis();
      if (ex.partial) {
        applyExamplePartial(ex.partial);
        await runPartial();
      }
    });
  });
}

function loadExample(ex) {
  if (ex.draft) {
    // 非法草稿只放进编辑框：保留草稿，审阅表/已发布表都不变。
    $('#draft').value = JSON.stringify(ex.draft, null, 2);
    $('#btn-apply').disabled = true;
    $('#draft-msg').innerHTML = '<p class="sub">草稿已载入，请点击“校验草稿”观察拒绝行为。</p>';
    return;
  }
  state.review = JSON.parse(JSON.stringify(ex.spec));
  $('#published-note').classList.remove('hidden');
  setStale(true);
  $('#analysis-view').innerHTML = '';
  $('#partial-view').innerHTML = '';
  renderSpec();
  renderPartialForm();
  syncDraftText();
}

function applyExamplePartial(partial) {
  for (const div of $('#partial-form').querySelectorAll('.partial-field')) {
    const fid = div.dataset.field;
    const cond = partial[fid];
    const known = div.querySelector('.known');
    known.checked = !!cond;
    known.dispatchEvent(new Event('change'));
    if (!cond) continue;
    if (div.dataset.kind === 'integer') {
      div.querySelector('.lo').value = cond.integerRange[0];
      div.querySelector('.hi').value = cond.integerRange[1];
    } else {
      const want = new Set(cond.enumValues);
      div.querySelectorAll('.enumv').forEach((i) => { i.checked = want.has(i.value); });
    }
  }
}

/* ---------------- 6. 小域暴力枚举核对 ---------------- */

async function runCrossCheck() {
  const view = $('#crosscheck-view');
  const small = state.examples.find((x) => x.id === 'small-enum');
  if (!small) {
    view.innerHTML = '<p class="msg-error">缺少 small-enum 示例。</p>';
    return;
  }
  view.innerHTML = '<p class="sub">分别调用分区引擎与独立暴力枚举器…</p>';
  try {
    const [engineRes, brute] = await Promise.all([
      api('/api/analyze', small.spec),
      api('/api/enumerate', small.spec),
    ]);
    // 逐配置核对：暴力枚举的每个配置经 /api/match 分类必须一致。
    let mismatch = 0;
    const checked = [];
    for (const [key, rows] of Object.entries(brute.configRows || {})) {
      const cfg = keyToConfig(small.spec, key);
      const m = await api('/api/match', { spec: small.spec, config: cfg });
      const a = [...rows].sort();
      const b = [...m.rowIds].sort();
      if (JSON.stringify(a) !== JSON.stringify(b)) mismatch++;
      checked.push({ cfg, rows: m.rowIds });
    }
    const ok =
      mismatch === 0 &&
      engineRes.gaps.length === brute.gaps.length &&
      engineRes.conflicts.length === brute.conflicts.length;
    let html = `<p><span class="pill ${ok ? 'ok' : 'conflict'}">${ok ? '✓ 核对一致' : '✗ 发现不一致'}</span>
      引擎缺口区域 ${engineRes.gaps.length} / 暴力缺口配置 ${brute.gaps.length}；
      引擎冲突区域 ${engineRes.conflicts.length} / 暴力冲突配置 ${brute.conflicts.length}；
      逐配置核对 ${checked.length} 个，不一致 ${mismatch} 个。</p>`;
    html += `<pre>${esc(JSON.stringify({ engine: engineRes, bruteForce: brute }, null, 2))}</pre>`;
    view.innerHTML = html;
  } catch (e) {
    view.innerHTML = `<p class="msg-error">核对失败：${esc(e.message)}</p>`;
  }
}

// 与 Go enumerate 的 configKey 对齐：按字段顺序用 "|" 连接。
function keyToConfig(spec, key) {
  const parts = key.split('|');
  const cfg = {};
  spec.fields.forEach((f, i) => {
    cfg[f.id] = f.kind === 'integer' ? Number(parts[i]) : parts[i];
  });
  return cfg;
}

/* ---------------- 启动 ---------------- */

async function init() {
  state.published = await fetch('/api/spec').then((r) => r.json());
  state.review = JSON.parse(JSON.stringify(state.published));
  state.examples = await fetch('examples.json').then((r) => r.json());
  renderSpec();
  renderPartialForm();
  syncDraftText();
  renderExamples();
  $('#btn-analyze').addEventListener('click', runAnalysis);
  $('#btn-partial').addEventListener('click', runPartial);
  $('#btn-partial-clear').addEventListener('click', () => {
    $('#partial-form').querySelectorAll('.known').forEach((k) => {
      k.checked = false;
      k.dispatchEvent(new Event('change'));
    });
    $('#partial-view').innerHTML = '';
  });
  $('#btn-validate').addEventListener('click', validateDraft);
  $('#btn-apply').addEventListener('click', applyDraft);
  $('#btn-reset').addEventListener('click', resetPublished);
  $('#btn-crosscheck').addEventListener('click', runCrossCheck);
  // 任何草稿文本变化都使“应用”按钮失效，需要重新校验；不影响已发布表。
  $('#draft').addEventListener('input', () => {
    $('#btn-apply').disabled = true;
    $('#draft-msg').innerHTML = '<p class="sub">草稿已修改，请重新校验。</p>';
  });
}

init().catch((e) => {
  document.body.insertAdjacentHTML('afterbegin',
    `<p class="msg-error">初始化失败：${esc(e.message)}</p>`);
});
