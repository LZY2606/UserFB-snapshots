// app.js — 双窗格对照应用主逻辑（原生 ESM，无第三方依赖）。
// 职责：拉取 Go 提供的文档/对应表、按稳定块 ID 渲染、用真实 DOM 高度测量、
// 调用 engine.mjs 做组比例投影、用 arbitrator.mjs 仲裁输入主导权与回声。

import { decideDrive, buildMappingIndex, validateMapping } from './engine.mjs';
import { SyncArbitrator } from './arbitrator.mjs';
import { mountReplayConsole } from './replay.mjs';

const PANES = ['left', 'right'];
const OTHER = { left: 'right', right: 'left' };
const DOC_ID = { left: 'original', right: 'rewrite' };
const PANE_NAME = { left: '原文（左）', right: '改写版（右）' };

// 组徽标 / 描边配色（按对应表组序取色，仅用于视觉区分，不参与任何匹配）。
const PALETTE = [
  '#2563eb', '#0d9488', '#b45309', '#7c3aed', '#dc2626',
  '#0891b2', '#65a30d', '#db2777', '#ea580c', '#4f46e5',
  '#0f766e', '#9333ea', '#a16207',
];
const KIND_LABEL = { h2: '章节', p: '段落', list: '列表', note: '提示' };

const esc = (s) => String(s ?? '')
  .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
  .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));

export class CompareApp {
  constructor() {
    this.$ = (id) => document.getElementById(id);
    this.scrollers = { left: this.$('scroll-left'), right: this.$('scroll-right') };
    this.contentEls = { left: this.$('content-left'), right: this.$('content-right') };

    this.docs = [];
    this.docsById = {};
    this.blockPane = new Map();
    this.mapping = null;
    this.mappingIndex = null;
    this.mappingToken = 0;
    this.collapsed = new Set();
    this.state = { link: true, selected: 'left', split: 50 };
    this.lastDecision = null;
    this.replayController = null;
    this._logCount = 0;
    this._scrollRecordThrottle = new Map();

    this.arb = new SyncArbitrator({
      initialPane: 'left',
      linkEnabled: true,
      scrollTo: (pane, value) => { this.scrollers[pane].scrollTop = value; },
    });
    this.arb.onEvent((ev) => this.onArbEvent(ev));
    this.arb.setFlush((payload) => this.flushSync(payload));

    this.bindStaticUi();
    this.boot();
  }

  // ---------------------------------------------------------------- 启动

  async boot() {
    try {
      const [original, rewrite, mapResp] = await Promise.all([
        fetch('/api/documents/original').then((r) => {
          if (!r.ok) throw new Error(`文档接口 ${r.status}`);
          return r.json();
        }),
        fetch('/api/documents/rewrite').then((r) => {
          if (!r.ok) throw new Error(`文档接口 ${r.status}`);
          return r.json();
        }),
        fetch('/api/mapping').then((r) => {
          if (!r.ok) throw new Error(`对应表接口 ${r.status}`);
          return r.json();
        }),
      ]);
      this.docs = [original, rewrite];
      this.docsById = { original, rewrite };
      this.blockPane = new Map();
      this.docs.forEach((d) => d.blocks.forEach((b) => this.blockPane.set(b.id, d.id === 'original' ? 'left' : 'right')));

      this.mapping = mapResp.mapping;
      this.mappingIndex = buildMappingIndex(this.mapping);

      this.renderAll();
      this.bindPaneEvents();
      mountReplayConsole(this);
      this.observeLayout();
      this.updateLinkUi();
      this.updateSourceUi();
      this.renderMappingList();
      this.fillMappingEditor();

      // 字体加载 / 首帧后真实行高可能变化，基于稳定 ID 重新测量一次。
      if (document.fonts && document.fonts.ready) {
        document.fonts.ready.then(() => this.arb.invalidateLayout('fonts-ready'));
      }
      requestAnimationFrame(() => requestAnimationFrame(() => {
        this.arb.invalidateLayout('initial-layout');
      }));

      const params = new URLSearchParams(location.search);
      const demo = params.get('demo');
      if (demo) {
        setTimeout(() => { this.runScenario(demo).catch((e) => this.showToast(`回放失败：${e.message}`, 'err')); }, 500);
      }
    } catch (err) {
      this.setNotice(`初始化失败：${err.message}（请确认通过 go run . 启动并访问 http://127.0.0.1:8080/）`);
      this.showToast(`初始化失败：${err.message}`, 'err');
    }
  }

  // ---------------------------------------------------------------- 渲染

  groupColor(gid) {
    const i = (this.mapping?.groups || []).findIndex((g) => g.id === gid);
    return PALETTE[(i >= 0 ? i : 0) % PALETTE.length];
  }

  renderAll() {
    for (const pane of PANES) this.renderPane(pane);
    this.$('title-left').textContent = this.docsById.original?.title || '原文';
    this.$('title-right').textContent = this.docsById.rewrite?.title || '改写版';
    this.$('subtitle-left').textContent = this.docsById.original?.subtitle || '';
    this.$('subtitle-right').textContent = this.docsById.rewrite?.subtitle || '';
    this.$('count-left').textContent = `${this.docsById.original?.blocks.length ?? 0} 块`;
    this.$('count-right').textContent = `${this.docsById.rewrite?.blocks.length ?? 0} 块`;
    this.$('stat-version').textContent = `表 ${this.mapping?.version || '—'}`;
  }

  blockChips(pane, blockId) {
    const gid = this.mappingIndex?.blockGroup.get(`${pane}:${blockId}`);
    if (!gid) return `<span class="chip chip-none" title="该块不在人工对应表中：保留原位，显示无对照，不做相似匹配">无对照</span>`;
    const g = this.mappingIndex.groupById.get(gid);
    const color = this.groupColor(gid);
    const leftN = g.left?.length || 0;
    const rightN = g.right?.length || 0;
    const sideEmpty = pane === 'left' ? rightN === 0 : leftN === 0;
    if (sideEmpty) {
      return `<span class="chip chip-empty-side" style="--gc:${color}" title="该组在${pane === 'left' ? '改写版' : '原文'}侧没有块（空侧视为无对照）">${gid} · 仅${pane === 'left' ? '原文' : '改写'}（空侧无对照）</span>`;
    }
    return `<button type="button" class="chip chip-group chip-btn" style="--gc:${color}" data-locate-gid="${esc(gid)}" title="点击在两栏定位到 ${gid}">${gid} · ${leftN}→${rightN}</button>`;
  }

  renderPane(pane) {
    const doc = this.docsById[DOC_ID[pane]];
    const root = this.contentEls[pane];
    if (!doc) { root.innerHTML = '<p class="drawer-hint">文档未加载。</p>'; return; }
    const html = doc.blocks.map((b) => {
      if (this.collapsed.has(b.id)) {
        return `<button type="button" class="fold-marker" data-fold-open="${esc(b.id)}" aria-label="展开折叠段落 ${esc(b.id)}">
          <span aria-hidden="true">▸</span>
          <span>段落已折叠：${esc(KIND_LABEL[b.type] || b.type)} · <span class="fm-id">${esc(b.id)}</span></span>
          <span class="fm-badge">点击展开</span>
        </button>`;
      }
      const gid = this.mappingIndex?.blockGroup.get(`${pane}:${b.id}`);
      const gc = gid ? this.groupColor(gid) : '#b9b2a0';
      const body = this.blockBodyHtml(b);
      const foldBtn = b.foldable
        ? `<button type="button" class="fold-btn" data-fold-id="${esc(b.id)}" aria-expanded="true" title="折叠后该块高度按 0 计，投影基于稳定块 ID 重算">折叠</button>`
        : '';
      return `<article class="block" data-block-id="${esc(b.id)}" data-type="${esc(b.type)}"${gid ? ` data-group-id="${esc(gid)}"` : ''} style="--gc:${gc}">
        <div class="block-head">
          <span class="block-kind">${esc(KIND_LABEL[b.type] || b.type)}</span>
          <span class="block-id">${esc(b.id)}</span>
          <span class="block-spacer"></span>
          ${this.blockChips(pane, b.id)}
          ${foldBtn}
        </div>
        <div class="block-body">${body}</div>
      </article>`;
    }).join('');
    root.innerHTML = html;
  }

  blockBodyHtml(b) {
    if (b.type === 'list' && Array.isArray(b.items)) {
      return `<ul>${b.items.map((it) => `<li>${esc(it)}</li>`).join('')}</ul>`;
    }
    if (b.type === 'note') {
      return `<p><span class="note-tag">提示</span>${esc(b.text || '')}</p>`;
    }
    return `<p>${esc(b.text || '')}</p>`;
  }

  renderMappingList() {
    const el = this.$('mapping-list');
    if (!this.mapping) return;
    el.innerHTML = this.mapping.groups.map((g) => {
      const color = this.groupColor(g.id);
      const ids = (side, arr, cls, label) => {
        if (!arr || arr.length === 0) return `<span class="map-empty">${label}：空（无对照）</span>`;
        return `<span class="side-tag ${cls}">${label}</span> ${arr.map((x) => `<span>${esc(x)}</span>`).join('、')}`;
      };
      return `<div class="map-row" style="--gc:${color}" data-row-gid="${esc(g.id)}" role="button" tabindex="0" aria-label="定位组 ${esc(g.id)}">
        <div class="map-row-head">
          <span class="map-gid">${esc(g.id)}</span>
          <span class="map-count">原文 ${g.left?.length || 0} 块 · 改写 ${g.right?.length || 0} 块</span>
        </div>
        ${g.note ? `<p class="map-note">${esc(g.note)}</p>` : ''}
        <div class="map-ids">${ids('left', g.left, 'side-l', '原文')}<br>${ids('right', g.right, 'side-r', '改写')}</div>
      </div>`;
    }).join('');
  }

  fillMappingEditor() {
    this.$('mapping-json').value = JSON.stringify(this.mapping, null, 2);
  }

  // ---------------------------------------------------------------- 事件绑定

  bindStaticUi() {
    this.$('btn-link').addEventListener('click', () => this.setLink(!this.state.link));
    this.$('btn-source-left').addEventListener('click', () => this.selectPane('left', true));
    this.$('btn-source-right').addEventListener('click', () => this.selectPane('right', true));
    this.$('mapping-version').addEventListener('change', (e) => {
      if (e.target.value !== 'custom') this.loadMappingVersion(e.target.value);
    });
    this.$('btn-mapping-drawer').addEventListener('click', () => this.setDrawerOpen(true));
    document.querySelectorAll('[data-close-drawer]').forEach((el) =>
      el.addEventListener('click', () => this.setDrawerOpen(false)));
    this.$('btn-validate-json').addEventListener('click', () => this.validateEditorJson());
    this.$('btn-apply-json').addEventListener('click', () => this.applyEditorJson());
    this.$('btn-reload-json').addEventListener('click', () => { this.fillMappingEditor(); this.setMappingMsg('已重新载入当前生效对应表。', 'ok'); });
    this.$('btn-reset-view').addEventListener('click', () => this.resetDemo());
    this.$('btn-clear-log').addEventListener('click', () => { this.$('trace-list').innerHTML = ''; });

    // 抽屉内事件委托：组行点击 / 键盘 / 块徽标点击
    this.$('mapping-list').addEventListener('click', (e) => {
      const row = e.target.closest('[data-row-gid]');
      if (row) this.locateGroup(row.dataset.rowGid);
    });
    this.$('mapping-list').addEventListener('keydown', (e) => {
      if (e.key === 'Enter' || e.key === ' ') {
        const row = e.target.closest('[data-row-gid]');
        if (row) { e.preventDefault(); this.locateGroup(row.dataset.rowGid); }
      }
    });

    // 栏宽拖条
    const resizer = this.$('resizer');
    let dragging = false;
    const onMove = (e) => {
      if (!dragging) return;
      const box = this.$('workspace').getBoundingClientRect();
      const pct = ((e.clientX - box.left) / box.width) * 100;
      this.setSplit(pct);
    };
    const onUp = () => {
      if (!dragging) return;
      dragging = false;
      resizer.classList.remove('dragging');
      document.body.classList.remove('resizing');
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
      this.arb.invalidateLayout('split-drag-end');
    };
    resizer.addEventListener('pointerdown', (e) => {
      dragging = true;
      resizer.classList.add('dragging');
      document.body.classList.add('resizing');
      resizer.setPointerCapture?.(e.pointerId);
      window.addEventListener('pointermove', onMove);
      window.addEventListener('pointerup', onUp);
      e.preventDefault();
    });
    resizer.addEventListener('keydown', (e) => {
      if (e.key === 'ArrowLeft') { this.setSplit(this.state.split - 2); e.preventDefault(); }
      if (e.key === 'ArrowRight') { this.setSplit(this.state.split + 2); e.preventDefault(); }
      if (e.key === 'Home') this.setSplit(50);
    });
  }

  bindPaneEvents() {
    for (const pane of PANES) {
      const sc = this.scrollers[pane];
      // 滚轮：passive，不阻止原生滚动；输入即取得主导权。
      sc.addEventListener('wheel', (e) => {
        const dy = e.deltaMode === 1 ? e.deltaY * 16 : e.deltaY; // 行模式换算为像素
        this.applyInput({ pane, kind: 'wheel', deltaY: Math.round(dy) });
      }, { passive: true });
      sc.addEventListener('touchstart', () => this.applyInput({ pane, kind: 'touchstart' }), { passive: true });
      sc.addEventListener('touchmove', (e) => {
        const t = e.touches?.[0];
        this.applyInput({ pane, kind: 'touchmove', deltaY: t ? Math.round(t.clientY) : 0 });
      }, { passive: true });
      sc.addEventListener('keydown', (e) => this.onPaneKey(pane, e));
      sc.addEventListener('pointerdown', () => this.applyInput({ pane, kind: 'pointer' }));
      sc.addEventListener('scroll', () => this.onScroll(pane));

      // 栏头点击 = 显式选定该窗格为恢复联动的主窗格。
      const head = document.querySelector(`[data-pane-select="${pane}"]`);
      head.addEventListener('click', () => this.selectPane(pane, true));

      // 内容区事件委托：折叠 / 展开 / 组徽标定位
      this.contentEls[pane].addEventListener('click', (e) => {
        const foldBtn = e.target.closest('[data-fold-id]');
        if (foldBtn) { this.toggleCollapse(foldBtn.dataset.foldId); return; }
        const openMarker = e.target.closest('[data-fold-open]');
        if (openMarker) { this.toggleCollapse(openMarker.dataset.foldOpen, { collapsed: false }); return; }
        const chip = e.target.closest('[data-locate-gid]');
        if (chip) this.locateGroup(chip.dataset.locateGid);
      });
    }
  }

  onPaneKey(pane, e) {
    if (e.target.closest('button, input, textarea, select, a, [contenteditable="true"]')) return;
    const scrollKeys = new Set(['ArrowUp', 'ArrowDown', 'PageUp', 'PageDown', 'Home', 'End', ' ']);
    if (scrollKeys.has(e.key)) this.applyInput({ pane, kind: 'key', key: e.key });
  }

  observeLayout() {
    // 栏宽变化、窗口变化、字体/内容重排都会改变真实高度：防抖后升布局代次重算。
    const ro = new ResizeObserver(() => this.scheduleLayoutRevalidate('resize-observer'));
    for (const pane of PANES) {
      ro.observe(this.scrollers[pane]);
      ro.observe(this.contentEls[pane]);
    }
    window.addEventListener('resize', () => this.scheduleLayoutRevalidate('window-resize'));
  }

  scheduleLayoutRevalidate(reason) {
    clearTimeout(this._roTimer);
    this._roTimer = setTimeout(() => this.arb.invalidateLayout(reason), 120);
  }

  // ---------------------------------------------------------------- 输入管线

  /** 所有用户输入 / 重放输入的唯一入口：分配序号、取得主导、记录（录制时）。 */
  applyInput(ev) {
    const seq = this.arb.userInput(ev.pane, ev.kind || 'input', ev);
    this.recordAction({ ...ev, seq });
    this.updateSourceUi();
    return seq;
  }

  onScroll(pane) {
    const y = this.scrollers[pane].scrollTop;
    const res = this.arb.handleScroll(pane, y);
    if (res.kind === 'scroll' && this.replayController?.recording) {
      const now = performance.now();
      const last = this._scrollRecordThrottle.get(pane) || 0;
      if (now - last > 40) {
        this._scrollRecordThrottle.set(pane, now);
        this.recordAction({ type: 'scroll-to', pane, y: Math.round(y) });
      }
    }
  }

  onArbEvent(ev) {
    if (ev.type === 'user-input') {
      this.updateSeqBadge();
      if (ev.kind.startsWith('replay') || ev.kind === 'select-header') {
        this.appendTraceRow('t-info',
          `<span class="t-seq">#${String(ev.seq).padStart(3, '0')}</span> <span class="t-pane t-${ev.pane[0]}">${ev.pane === 'left' ? 'L' : 'R'}</span> 输入 ${esc(ev.kind)}`);
      }
    } else if (ev.type === 'resume-from-selected') {
      this.updateSeqBadge();
      this.appendTraceRow('t-info', `恢复联动：以选定窗格 <b>${ev.pane}</b> 为主导（序号 #${ev.seq}）`);
    } else if (ev.type === 'echo-suppressed' || ev.type === 'echo-suppressed-window') {
      this.appendTraceRow('t-echo',
        `回声抑制 <span class="t-pane t-${ev.pane[0]}">${ev.pane === 'left' ? 'L' : 'R'}</span> scrollTop=${Math.round(ev.value)} = 程序投影期望值 ${Math.round(ev.expected)}，不反向同步`);
    } else if (ev.type === 'stale-discarded') {
      this.appendTraceRow('t-stale',
        `丢弃迟到投影（${ev.why}）：目标 ${ev.targetPane}，旧 ${ev.why === 'input-seq' ? `seq=${ev.sourceSeq} 当前 #${ev.driverSeq}` : `rev=${ev.layoutRev} 当前 ${ev.currentRev}`} —— 不把用户拉回旧布局`);
    } else if (ev.type === 'layout-invalidate') {
      this.appendTraceRow('t-info', `布局重算代次 rev=${ev.rev}（${esc(ev.reason)}），按稳定块 ID 重新测量`);
    } else if (ev.type === 'link') {
      this.updateLinkUi();
    }
  }

  // ---------------------------------------------------------------- 测量与投影

  /** 用真实 DOM 几何构造某一侧的 GroupGeom 列表（折叠块高度为 0）。 */
  measurePane(pane) {
    const sc = this.scrollers[pane];
    const sr = sc.getBoundingClientRect();
    const toContentY = (el) => {
      const r = el.getBoundingClientRect();
      return r.top - sr.top + sc.scrollTop;
    };
    const geomById = new Map();
    const items = [];
    sc.querySelectorAll('.block[data-block-id]').forEach((el) => {
      const id = el.dataset.blockId;
      const top = toContentY(el);
      const height = el.offsetHeight;
      geomById.set(id, { id, top, height, visible: true });
      items.push({ id, top, bottom: top + height, kind: 'block', el });
    });
    sc.querySelectorAll('.fold-marker[data-fold-id]').forEach((mk) => {
      const id = mk.dataset.foldId;
      const top = toContentY(mk);
      geomById.set(id, { id, top, height: 0, visible: false, markerBottom: top + mk.offsetHeight });
      items.push({ id, top, bottom: top + mk.offsetHeight, kind: 'marker', el: mk });
    });
    items.sort((a, b) => a.top - b.top);

    const groups = (this.mapping?.groups || []).map((g, gi) => {
      const ids = g[pane === 'left' ? 'left' : 'right'] || [];
      const members = ids.map((id) => geomById.get(id) || { id, top: 0, height: 0, visible: false });
      const heights = members.map((m) => m.height);
      const tops = members.map((m) => m.top).filter((v) => Number.isFinite(v));
      const bottoms = members.map((m) => (m.visible ? m.top + m.height : (m.markerBottom ?? m.top)));
      const hasBlocks = ids.length > 0;
      return {
        id: g.id, index: gi, hasBlocks,
        members, heights,
        start: hasBlocks && tops.length ? Math.min(...tops) : NaN,
        end: hasBlocks && bottoms.length ? Math.max(...bottoms) : NaN,
        color: PALETTE[gi % PALETTE.length],
      };
    });

    return {
      paneId: pane,
      maxScroll: Math.max(0, sc.scrollHeight - sc.clientHeight),
      scrollTop: sc.scrollTop,
      groups,
      items,
    };
  }

  /** 每帧由仲裁器调用：以最新主导窗格的实时位置做一次组比例投影。 */
  flushSync({ driver, layoutRev }) {
    if (!this.state.link) return { skipped: 'link-off' };
    const srcId = driver.pane;
    const dstId = OTHER[srcId];
    const srcLayout = this.measurePane(srcId);
    const dstLayout = this.measurePane(dstId);
    const y = this.scrollers[srcId].scrollTop;
    const decision = decideDrive(srcLayout, dstLayout, y);
    this.lastDecision = decision;
    this.updateStatus(driver, layoutRev, srcId, dstId, y, decision);
    this.appendDecisionRow(driver, srcId, dstId, y, decision);

    if (decision.action === 'project') {
      const res = this.arb.applyProjection({
        targetPane: dstId,
        value: decision.targetScrollY,
        sourceSeq: driver.seq,
        layoutRev,
      });
      if (res.applied) this.flashGroup(dstId, decision.groupId);
      return decision;
    }

    // 未对应 / 空组 / 全折叠：目标窗格保持原位，只显示无对照类提示。
    this.pulseSourceItem(srcLayout, y);
    if (decision.reason === 'target-empty' || decision.reason === 'source-empty') {
      this.showToast(decision.notice, 'warn');
    }
    return decision;
  }

  pulseSourceItem(layout, y) {
    const item = layout.items.find((it) => y >= it.top - 1 && y <= it.bottom + 1)
      || [...layout.items].reverse().find((it) => it.top <= y);
    if (item?.el) {
      item.el.classList.remove('block-flash');
      void item.el.offsetWidth; // 重置动画
      item.el.classList.add('block-flash');
    }
  }

  flashGroup(pane, gid) {
    const els = this.contentEls[pane].querySelectorAll(`.block[data-group-id="${CSS.escape(gid)}"]`);
    els.forEach((el) => {
      el.classList.remove('block-flash');
      void el.offsetWidth;
      el.classList.add('block-flash');
    });
  }

  // ---------------------------------------------------------------- 状态条 / 日志

  updateSeqBadge() {
    const d = this.arb.driver;
    this.$('stat-driver').textContent = d
      ? `输入序号 #${String(this.arb.seq).padStart(3, '0')} · 主导：${PANE_NAME[d.pane]}${d.kind ? `（${d.kind}）` : ''}`
      : '输入序号 #0 · 主导：—';
    this.$('btn-source-left').classList.toggle('is-active', this.state.selected === 'left');
    this.$('btn-source-right').classList.toggle('is-active', this.state.selected === 'right');
    for (const pane of PANES) {
      this.$(`pane-${pane}`).classList.toggle('is-source', this.arb.driver?.pane === pane);
    }
    this.$('active-tag-left').textContent = this.arb.driver?.pane === 'left' ? '主窗格' : '选定';
    this.$('active-tag-right').textContent = this.arb.driver?.pane === 'right' ? '主窗格' : '选定';
  }

  updateSourceUi() {
    this.state.selected = this.arb.selectedPane;
    this.updateSeqBadge();
  }

  updateLinkUi() {
    this.state.link = this.arb.linkEnabled;
    const btn = this.$('btn-link');
    btn.setAttribute('aria-pressed', String(this.state.link));
    this.$('link-label').textContent = this.state.link ? '联动：开' : '联动：关（可分别阅读）';
    const stat = this.$('stat-link');
    stat.textContent = this.state.link ? '联动开' : '联动关';
    stat.className = `stat ${this.state.link ? 'ok' : 'warn'}`;
  }

  updateStatus(driver, rev, srcId, dstId, y, d) {
    const notice = this.$('stat-notice');
    const readout = this.$('stat-projection');
    if (d.action === 'project') {
      notice.textContent = '';
      readout.textContent =
        `#${driver.seq} ${srcId === 'left' ? '左' : '右'} 顶部 y=${Math.round(y)} → 组 ${d.groupId} ` +
        `比例 ${(d.ratio * 100).toFixed(1)}%（源可见块总高 ${Math.round(d.sourceTotal)}）→ ` +
        `${dstId === 'left' ? '左' : '右'} 组内偏移 ${Math.round(d.targetOffset)}/${Math.round(d.targetTotal)}，` +
        `落点 ${d.targetBlockId} 块内 ${Math.round(d.withinBlock)}px → scrollTop=${Math.round(d.targetScrollY)}（rev=${rev}）`;
      readout.className = 'stat stat-grow ok';
    } else {
      notice.textContent = d.notice || '无对照';
      const dstY = Math.round(this.scrollers[dstId].scrollTop);
      readout.textContent =
        `#${driver.seq} ${srcId === 'left' ? '左' : '右'} 顶部 y=${Math.round(y)}：${d.notice || '无对照'}；` +
        `目标窗格保持 scrollTop=${dstY}，不跳转相近文字（rev=${rev}）`;
      readout.className = 'stat stat-grow warn';
    }
  }

  appendDecisionRow(driver, srcId, dstId, y, d) {
    const seq = `#${String(driver.seq).padStart(3, '0')}`;
    const s = srcId === 'left' ? 'L' : 'R';
    const t = dstId === 'left' ? 'L' : 'R';
    if (d.action === 'project') {
      this.appendTraceRow('t-project',
        `<span class="t-seq">${seq}</span> <span class="t-pane t-${srcId[0]}">${s}</span> y=${Math.round(y)} ` +
        `→ 组 <b>${d.groupId}</b> r=${(d.ratio * 100).toFixed(1)}% ` +
        `[${d.sourceHeights.map((h) => Math.round(h)).join(',')}] → ` +
        `<span class="t-pane t-${dstId[0]}">${t}</span> 偏移 ${Math.round(d.targetOffset)} ` +
        `落点 ${d.targetBlockId}+${Math.round(d.withinBlock)} → y=${Math.round(d.targetScrollY)}`);
    } else {
      this.appendTraceRow('t-hold',
        `<span class="t-seq">${seq}</span> <span class="t-pane t-${srcId[0]}">${s}</span> y=${Math.round(y)} ` +
        `→ <b>${d.reason}</b> ${d.groupId ? `组 ${d.groupId} ` : ''}${esc(d.notice || '无对照')}；${t} 保持不动`);
    }
  }

  appendTraceRow(cls, html) {
    const list = this.$('trace-list');
    if (!list) return;
    const li = document.createElement('li');
    li.className = cls;
    li.innerHTML = html;
    list.appendChild(li);
    this._logCount += 1;
    while (list.children.length > 140) list.removeChild(list.firstChild);
    list.scrollTop = list.scrollHeight;
  }

  logInfo(text) { this.appendTraceRow('t-info', esc(text)); }

  showToast(msg, kind = '') {
    const t = this.$('toast');
    t.textContent = msg;
    t.className = `toast show ${kind ? `toast-${kind}` : ''}`;
    clearTimeout(this._toastTimer);
    this._toastTimer = setTimeout(() => { t.className = 'toast'; }, 2600);
  }

  setNotice(msg) { this.$('stat-notice').textContent = msg; }

  // ---------------------------------------------------------------- 对外操作 API（回放 / 自动化 / 按钮共用）

  setLink(on) {
    this.arb.setLink(!!on);
    this.updateLinkUi();
    this.recordAction({ type: 'link', on: !!on });
  }

  selectPane(pane, lead = false) {
    this.arb.selectPane(pane, lead);
    this.state.selected = pane;
    this.updateSourceUi();
    this.recordAction({ type: 'select', pane, lead });
  }

  setSplit(pct) {
    this.state.split = clamp(Number(pct) || 50, 22, 78);
    this.$('workspace').style.setProperty('--split', `${this.state.split}%`);
    this.recordAction({ type: 'split', pct: this.state.split });
    clearTimeout(this._splitTimer);
    this._splitTimer = setTimeout(() => this.arb.invalidateLayout('column-width'), 90);
  }

  toggleCollapse(id, opts = {}) {
    const pane = this.blockPane.get(id);
    if (!pane) { this.showToast(`未知块 ID：${id}`, 'err'); return; }
    const nowCollapsed = opts.collapsed === undefined ? !this.collapsed.has(id) : !!opts.collapsed;
    if (nowCollapsed) this.collapsed.add(id); else this.collapsed.delete(id);
    this.renderPane(pane);
    if (opts.replay) this.applyInput({ pane, kind: 'replay-collapse', id, collapsed: nowCollapsed });
    this.arb.invalidateLayout(`collapse:${id}=${nowCollapsed ? 1 : 0}`);
    this.recordAction({ type: 'collapse', id, collapsed: nowCollapsed });
    this.appendTraceRow('t-info',
      `折叠状态变更：<b>${id}</b>（${PANE_NAME[pane]}）→ ${nowCollapsed ? '折叠（高度 0，占位条替代）' : '展开'}，已按稳定 ID 重算`);
  }

  replayWheel(pane, deltaY) {
    const sc = this.scrollers[pane];
    sc.scrollTop = clamp(sc.scrollTop + deltaY, 0, sc.scrollHeight - sc.clientHeight);
    this.applyInput({ pane, kind: 'replay-wheel', deltaY });
  }

  replayTouch(pane, deltaY) {
    const sc = this.scrollers[pane];
    sc.scrollTop = clamp(sc.scrollTop + deltaY, 0, sc.scrollHeight - sc.clientHeight);
    this.applyInput({ pane, kind: 'replay-touch', deltaY });
  }

  replayKey(pane, key) {
    const sc = this.scrollers[pane];
    const step = key === 'PageDown' || key === ' ' ? sc.clientHeight * 0.85
      : key === 'PageUp' ? -sc.clientHeight * 0.85
        : key === 'ArrowDown' ? 48 : key === 'ArrowUp' ? -48 : 0;
    if (key === 'Home') sc.scrollTop = 0;
    else if (key === 'End') sc.scrollTop = sc.scrollHeight - sc.clientHeight;
    else sc.scrollTop = clamp(sc.scrollTop + step, 0, sc.scrollHeight - sc.clientHeight);
    this.applyInput({ pane, kind: 'replay-key', key });
  }

  replayScrollTo(pane, y) {
    const sc = this.scrollers[pane];
    sc.scrollTop = clamp(y, 0, sc.scrollHeight - sc.clientHeight);
    this.applyInput({ pane, kind: 'replay-record', y: sc.scrollTop });
  }

  replayGotoGroup(pane, gid, ratio = 0) {
    const layout = this.measurePane(pane);
    const g = layout.groups.find((x) => x.id === gid);
    if (!g || !Number.isFinite(g.start)) {
      this.showToast(`组 ${gid} 在${PANE_NAME[pane]}中没有可见块`, 'warn');
      this.applyInput({ pane, kind: 'replay-goto', gid, ratio });
      return;
    }
    const y = clamp(g.start + ratio * (g.end - g.start), 0, layout.maxScroll);
    this.scrollers[pane].scrollTop = y;
    this.applyInput({ pane, kind: 'replay-goto', gid, ratio });
  }

  replayGotoBlock(pane, blockId) {
    const layout = this.measurePane(pane);
    const item = layout.items.find((it) => it.id === blockId);
    if (!item) { this.showToast(`块 ${blockId} 不存在或已折叠`, 'warn'); return; }
    const y = clamp(item.top - 4, 0, layout.maxScroll);
    this.scrollers[pane].scrollTop = y;
    this.applyInput({ pane, kind: 'replay-goto-block', blockId });
  }

  async loadMappingVersion(version) {
    const token = ++this.mappingToken;
    try {
      const resp = await fetch(`/api/mapping?version=${encodeURIComponent(version)}`);
      const data = await resp.json();
      if (!resp.ok || !data.mapping) throw new Error(data.error || `HTTP ${resp.status}`);
      if (token !== this.mappingToken) {
        this.appendTraceRow('t-stale', `旧对应表请求（${version}）晚于新操作返回，已丢弃，不覆盖当前表`);
        return;
      }
      this.applyMapping(data.mapping, { select: version });
      this.$('mapping-version').value = version === 'v1' || version === 'alt' ? version : 'custom';
      this.showToast(`已载入对应表 ${data.mapping.version}（${data.mapping.groups.length} 组），按稳定块 ID 重算`, 'ok');
      this.recordAction({ type: 'mapping', version });
    } catch (err) {
      this.showToast(`对应表加载失败：${err.message}`, 'err');
    }
  }

  applyMapping(mapping, { select = 'custom' } = {}) {
    const check = validateMapping(this.docs, mapping);
    if (!check.ok) {
      this.setMappingMsg(`客户端校验未通过：\n- ${check.errors.join('\n- ')}`, 'err');
      return false;
    }
    this.mapping = mapping;
    this.mappingIndex = buildMappingIndex(mapping);
    this.renderAll();
    this.renderMappingList();
    this.fillMappingEditor();
    this.setMappingMsg(`已应用 ${mapping.version}：${check.groupCount} 组，引用 ${check.mappedBlocks} 个块次，顺序与共享校验通过。`, 'ok');
    this.arb.invalidateLayout(`mapping:${mapping.version}`);
    if (select) this.$('mapping-version').value = select;
    return true;
  }

  async validateEditorJson() {
    const text = this.$('mapping-json').value;
    let parsed;
    try { parsed = JSON.parse(text); } catch (e) { this.setMappingMsg(`JSON 解析失败：${e.message}`, 'err'); return; }
    try {
      const resp = await fetch('/api/mapping/validate', {
        method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(parsed),
      });
      const data = await resp.json();
      if (data.ok) this.setMappingMsg(`Go 校验通过：${data.groupCount} 组，顺序不交叉、ID 均存在、无共享块。`, 'ok');
      else this.setMappingMsg(`Go 校验失败：\n- ${(data.errors || []).join('\n- ')}`, 'err');
    } catch (err) {
      // 服务不可用时退回同规则的客户端校验。
      const check = validateMapping(this.docs, parsed);
      this.setMappingMsg(check.ok ? `（Go 不可达）客户端校验通过：${check.groupCount} 组。`
        : `客户端校验失败：\n- ${check.errors.join('\n- ')}`, check.ok ? 'ok' : 'err');
    }
  }

  async applyEditorJson() {
    const text = this.$('mapping-json').value;
    let parsed;
    try { parsed = JSON.parse(text); } catch (e) { this.setMappingMsg(`JSON 解析失败：${e.message}`, 'err'); return; }
    try {
      const resp = await fetch('/api/mapping', {
        method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(parsed),
      });
      const data = await resp.json();
      if (!resp.ok || !data.ok) {
        this.setMappingMsg(`Go 拒绝该对应表：\n- ${(data.errors || ['未知错误']).join('\n- ')}`, 'err');
        return;
      }
      this.mappingToken += 1;
      this.applyMapping(data.mapping, { select: 'custom' });
      this.showToast('自定义对应表已由 Go 校验并应用', 'ok');
      this.recordAction({ type: 'mapping-json', json: parsed });
    } catch (err) {
      // 离线兜底：用同规则客户端校验后应用。
      if (this.applyMapping(parsed, { select: 'custom' })) {
        this.showToast('Go 不可达，已用内置同规则校验并应用', 'warn');
      }
    }
  }

  setMappingMsg(text, kind) {
    const el = this.$('mapping-msg');
    el.textContent = text;
    el.className = `mapping-msg ${kind || ''}`;
  }

  setDrawerOpen(open) {
    this.$('mapping-drawer').classList.toggle('open', open);
    this.$('mapping-drawer').setAttribute('aria-hidden', String(!open));
  }

  locateGroup(gid) {
    for (const pane of PANES) {
      const layout = this.measurePane(pane);
      const g = layout.groups.find((x) => x.id === gid);
      if (!g || !Number.isFinite(g.start)) continue;
      const y = clamp(g.start, 0, layout.maxScroll);
      this.arb.applyProjection({ targetPane: pane, value: y, sourceSeq: this.arb.seq, layoutRev: this.arb.layoutRev });
      this.flashGroup(pane, gid);
    }
    this.appendTraceRow('t-info', `人工对应表定位：两栏直达组 <b>${gid}</b> 组首（程序滚动同样登记回声、不抢主导）`);
    this.setDrawerOpen(false);
  }

  async resetDemo() {
    this.collapsed.clear();
    this.state.selected = 'left';
    this.arb.reset();
    this.arb.selectedPane = 'left';
    this.arb.linkEnabled = true;
    this.renderPane('left');
    this.renderPane('right');
    this.$('trace-list').innerHTML = '';
    this._logCount = 0;
    if (this.mapping?.version !== 'manual-v1') {
      await this.loadMappingVersion('v1');
    } else {
      this.renderAll();
      this.renderMappingList();
      this.fillMappingEditor();
    }
    this.setSplit(50);
    this.$('workspace').style.setProperty('--split', '50%');
    this.scrollers.left.scrollTop = 0;
    this.scrollers.right.scrollTop = 0;
    this.updateLinkUi();
    this.updateSourceUi();
    this.$('stat-notice').textContent = '';
    this.arb.invalidateLayout('reset');
    this.appendTraceRow('t-info', '演示已重置：v1 对应表、全部展开、50/50 栏宽、联动开、两栏回到顶部');
  }

  recordAction(ev) {
    this.replayController?.record?.(ev);
  }

  async runScenario(id) {
    return this.replayController?.runScenario(id);
  }
}

// 模块脚本在 body 末尾加载，DOM 已就绪。
const app = new CompareApp();
window.CompareApp = CompareApp;
window.__compareApp = app;
