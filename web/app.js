// app.js — 手册查找侧栏控制器（原生 JS，无搜索库）。
//
// 高亮不向正文插入任何 <mark>：匹配被映射为真实 DOM Range 后，
// 通过 CSS Custom Highlight API（CSS.highlights + ::highlight）绘制，
// 正文 DOM 树与用户选区都不会被更新高亮打断。

import {
  buildTextModel,
  findMatches,
  getMatchPoints,
  createGeneration,
} from './search-core.js';
import { collectPieces } from './dom-walker.js';

const HITS_NAME = 'manual-search-hits';
const CURRENT_NAME = 'manual-search-current';
const CONTEXT_CHARS = 18;

// materials/cases.json 中 normal / counterexample 两个可直接注入的材料用例。
// normal 的材料原文是分解形式：ca + <strong>f e U+0301</strong>（e 与组合尖重音同簇）。
// recovery 是异步竞态，由侧栏手册切换 + 代际守卫演示（见 scripts/browser-demo.mjs）。
const MATERIAL_CASES = {
  normal: { html: '<p>ca<strong>fe\u0301</strong></p>', query: 'CAFE' },
  counterexample: { html: '<p>ab</p><p>cd</p>', query: 'abcd' },
};

class ManualSearchApp {
  constructor() {
    this.root = document.getElementById('manual-view');
    this.scrollEl = document.getElementById('manual-scroll');
    this.searchInput = document.getElementById('search-input');
    this.clearBtn = document.getElementById('search-clear');
    this.countEl = document.getElementById('result-count');
    this.summaryEl = document.getElementById('results-summary');
    this.resultList = document.getElementById('result-list');
    this.resultEmpty = document.getElementById('result-empty');
    this.docList = document.getElementById('doc-list');
    this.docTitle = document.getElementById('doc-title');
    this.docSubtitle = document.getElementById('doc-subtitle');
    this.statusEl = document.getElementById('statusbar');
    this.diagEl = document.getElementById('diag-output');
    this.prevBtn = document.getElementById('prev-match');
    this.nextBtn = document.getElementById('next-match');
    this.editBtn = document.getElementById('edit-toggle');
    this.reloadBtn = document.getElementById('reload-doc');
    this.loadingBar = document.getElementById('loading-bar');

    this.docs = [];
    this.currentDoc = null;
    this.model = null;
    /** @type {Array<{match:object, range:Range|null, original:string}>} */
    this.results = [];
    this.currentIndex = -1;
    this.editMode = false;

    // 文档代际：每次异步换文档 +1；迟到的旧文档响应据此丢弃。
    this.session = createGeneration();
    // 搜索代际：每次执行搜索 +1；迟到搜索渲染前校验。
    this.searchGen = createGeneration();

    this.debounceTimer = null;
    this.editDebounceTimer = null;
    this.abortController = null;
    this.lastQuery = null;
    this.lastQueryProjection = '';

    this.highlightSupported =
      typeof CSS !== 'undefined' &&
      CSS.highlights != null &&
      typeof Highlight !== 'undefined';

    this.bindEvents();
    this.init();
  }

  async init() {
    this.setStatus('正在读取手册清单…');
    try {
      const res = await fetch('/api/manuals', { cache: 'no-store' });
      if (!res.ok) throw new Error(`清单 HTTP ${res.status}`);
      this.docs = await res.json();
    } catch (err) {
      this.setStatus(`手册清单加载失败：${err.message}（请确认 Go 服务已启动）`);
      this.docList.innerHTML = '';
      return;
    }
    this.renderDocNav();
    const first = this.docs[0];
    if (first) await this.loadDocument(first.id);
  }

  // ---------------------------------------------------------------- 事件绑定

  bindEvents() {
    this.searchInput.addEventListener('input', () => {
      this.clearBtn.hidden = this.searchInput.value.length === 0;
      this.scheduleSearch();
    });
    this.searchInput.addEventListener('keydown', (e) => this.onSearchKeydown(e));

    this.clearBtn.addEventListener('click', () => {
      this.searchInput.value = '';
      this.clearBtn.hidden = true;
      this.clearSearch('已清空搜索');
      this.searchInput.focus();
    });

    this.docList.addEventListener('click', (e) => {
      const item = e.target.closest('[data-doc-id]');
      if (item) this.loadDocument(item.dataset.docId);
    });

    this.resultList.addEventListener('click', (e) => {
      const copyBtn = e.target.closest('[data-copy-index]');
      if (copyBtn) {
        e.stopPropagation();
        this.copyOriginal(Number(copyBtn.dataset.copyIndex), copyBtn);
        return;
      }
      const item = e.target.closest('[data-result-index]');
      if (item) this.selectResult(Number(item.dataset.resultIndex), { scroll: true });
    });

    this.prevBtn.addEventListener('click', () => this.moveCurrent(-1));
    this.nextBtn.addEventListener('click', () => this.moveCurrent(1));

    this.editBtn.addEventListener('click', () => this.toggleEdit());
    this.reloadBtn.addEventListener('click', () => {
      if (this.currentDoc) this.loadDocument(this.currentDoc.id, { force: true });
    });

    // 手册内的声明式演示控件（演示搜索词芯片、动态隐藏段落按钮等），
    // 事件委托在主体根上，换文档注入新内容后依然有效。
    this.root.addEventListener('click', (e) => {
      const caseBtn = e.target.closest('[data-material-case]');
      if (caseBtn && this.root.contains(caseBtn)) {
        this.runMaterialCase(caseBtn.dataset.materialCase);
        return;
      }

      const chip = e.target.closest('[data-search-term]');
      if (chip && this.root.contains(chip)) {
        const term = chip.dataset.searchTerm ?? '';
        this.searchInput.value = term;
        this.clearBtn.hidden = term.length === 0;
        this.search(term);
        return;
      }

      const toggle = e.target.closest('[data-demo-toggle]');
      if (!toggle || !this.root.contains(toggle)) return;
      const target = document.getElementById(toggle.dataset.demoToggle);
      if (!target) return;
      const willHide = !target.hasAttribute('hidden');
      if (willHide) target.setAttribute('hidden', '');
      else target.removeAttribute('hidden');
      toggle.setAttribute('aria-expanded', String(!willHide));
      toggle.textContent = willHide
        ? toggle.dataset.textHide ?? toggle.textContent
        : toggle.dataset.textShow ?? toggle.textContent;
      this.invalidateAndReindex(willHide ? '段落隐藏' : '段落显示');
    });

    // 正文编辑（contentEditable）：防抖重建索引并重跑当前查询；
    // 搜索/高亮全程不改动正文 DOM，用户选区不会被清掉。
    this.root.addEventListener('input', () => {
      if (!this.editMode) return;
      this.invalidateResults('正文已编辑，正在重建索引…');
      clearTimeout(this.editDebounceTimer);
      this.editDebounceTimer = setTimeout(() => {
        this.rebuildModel();
        this.performSearch();
      }, 220);
    });
  }

  onSearchKeydown(e) {
    if (e.key === 'Escape') {
      this.searchInput.value = '';
      this.clearBtn.hidden = true;
      clearTimeout(this.debounceTimer);
      this.clearSearch('已清空搜索');
      return;
    }
    if (e.key === 'Enter') {
      e.preventDefault();
      clearTimeout(this.debounceTimer);
      const query = this.searchInput.value;
      if (e.shiftKey) {
        // Shift+Enter：跳到上一个结果（必要时先立即执行一次搜索）。
        if (query === this.lastQuery && this.results.length > 0) {
          this.moveCurrent(-1);
        } else {
          this.performSearch().then(() => {
            if (this.results.length > 0) this.selectResult(this.results.length - 1, { scroll: true });
          });
        }
        return;
      }
      // 普通 Enter：相同查询重复回车 = 下一个；新查询先搜索并定位首个。
      if (query === this.lastQuery && this.results.length > 0) {
        this.moveCurrent(1);
      } else {
        this.performSearch().then(() => {
          if (this.results.length > 0) this.selectResult(0, { scroll: true });
        });
      }
    } else if (e.key === 'ArrowDown') {
      if (this.results.length > 0) {
        e.preventDefault();
        this.moveCurrent(1);
      }
    } else if (e.key === 'ArrowUp') {
      if (this.results.length > 0) {
        e.preventDefault();
        this.moveCurrent(-1);
      }
    }
  }

  scheduleSearch() {
    clearTimeout(this.debounceTimer);
    this.debounceTimer = setTimeout(() => this.performSearch(), 130);
  }

  // ---------------------------------------------------------------- 文档加载

  renderDocNav() {
    this.docList.replaceChildren();
    for (const doc of this.docs) {
      const li = document.createElement('li');
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'doc-item';
      btn.dataset.docId = doc.id;
      btn.setAttribute('data-testid', `doc-item-${doc.id}`);
      const title = document.createElement('span');
      title.className = 'doc-item-title';
      title.textContent = doc.title;
      const file = document.createElement('span');
      file.className = 'doc-item-file';
      file.textContent = doc.file;
      btn.append(title, file);
      li.append(btn);
      this.docList.append(li);
    }
  }

  async loadDocument(id, { force = false } = {}) {
    const meta = this.docs.find((d) => d.id === id);
    if (!meta) {
      this.setStatus(`未知手册：${id}`);
      return;
    }
    // 注意：不能对“当前已显示的同一文档”做短路返回——当另一个文档的请求仍在途时，
    // 用户点回当前文档本身就是一次新的导航意图，必须开启新代际并中止旧请求，
    // 否则迟到的旧响应会通过 isStale 检查并覆盖新页（recovery 竞态）。
    // force 保留给“重新载入”按钮；本地内嵌手册每次导航都重新拉取，代价可忽略。
    void force;

    // 新代际：任何在途的旧文档响应/旧搜索渲染都将失效。
    const epoch = this.session.next();
    this.abortController?.abort();
    const ac = new AbortController();
    this.abortController = ac;

    this.loadingBar?.classList.add('is-loading');
    this.docTitle.textContent = `加载中… ${meta.title}`;
    this.docSubtitle.textContent = meta.subtitle ?? '';
    this.setActiveDocNav(id);
    this.clearHighlights();
    this.results = [];
    this.currentIndex = -1;
    this.renderResultList();
    this.updateCount();

    let html;
    try {
      const res = await fetch(`/manuals/${encodeURIComponent(meta.file)}`, {
        signal: ac.signal,
        cache: 'no-store',
      });
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      html = await res.text();
    } catch (err) {
      if (ac.signal.aborted || this.session.isStale(epoch)) return;
      this.loadingBar?.classList.remove('is-loading');
      this.docTitle.textContent = meta.title;
      this.setStatus(`手册加载失败：${err.message}`);
      return;
    }

    // 迟到的 v1 响应：当前已是 v2，整页丢弃，绝不绘制到新页。
    if (this.session.isStale(epoch)) return;

    const parsed = new DOMParser().parseFromString(html, 'text/html');
    const body = parsed.querySelector('article.manual-body') ?? parsed.body;
    this.root.innerHTML = body.innerHTML;

    this.currentDoc = meta;
    this.docTitle.textContent = meta.title;
    this.docSubtitle.textContent = meta.subtitle ?? parsed.querySelector('title')?.textContent ?? '';
    this.root.setAttribute('aria-busy', 'false');
    this.loadingBar?.classList.remove('is-loading');
    this.setActiveDocNav(id);

    this.rebuildModel();
    this.setStatus(`已加载《${meta.title}》：索引 ${this.model.clusters.length} 个完整字素簇`);
    await this.performSearch();
  }

  setActiveDocNav(id) {
    for (const btn of this.docList.querySelectorAll('.doc-item')) {
      const active = btn.dataset.docId === id;
      btn.classList.toggle('is-active', active);
      btn.setAttribute('aria-current', active ? 'page' : 'false');
    }
  }

  rebuildModel() {
    this.model = buildTextModel(collectPieces(this.root));
  }

  // ---------------------------------------------------------------- 搜索

  async performSearch() {
    const runToken = this.searchGen.next();
    const query = this.searchInput.value;
    const model = this.model;
    if (!model) {
      this.paintEmpty('手册尚未加载');
      return;
    }

    const { queryProjection, matches } = findMatches(model, query);

    // 让出一个事件循环节拍：换文档/重建可能在此期间发生。
    await new Promise((resolve) => setTimeout(resolve, 0));

    // 迟到搜索不得覆盖新页：搜索代际过期或模型已被替换都直接丢弃。
    if (this.searchGen.isStale(runToken) || this.model !== model) return;

    this.paintSearch(query, queryProjection, matches);
  }

  paintSearch(query, queryProjection, matches) {
    this.lastQuery = query;
    this.lastQueryProjection = queryProjection;

    const results = [];
    for (const m of matches) {
      const points = getMatchPoints(this.model, m);
      let range = null;
      let original = this.model.raw.slice(m.rawStart, m.rawEnd);
      if (points) {
        range = document.createRange();
        range.setStart(points.start.ref, points.start.offset);
        range.setEnd(points.end.ref, points.end.offset + 1);
        // Range.toString() 即真实 DOM 范围内的原字（含组合重音），不是投影串。
        if (range.toString().length > 0) original = range.toString();
      }
      results.push({ match: m, range, original });
    }

    this.results = results;
    this.currentIndex = results.length > 0 ? 0 : -1;

    if (this.highlightSupported) {
      this.applyHighlights(results.map((r) => r.range).filter(Boolean));
      this.applyCurrentHighlight();
    } else {
      this.setStatus('当前浏览器不支持 CSS Custom Highlight API，高亮不可用（结果与跳转仍可用）');
    }

    this.renderResultList();
    this.updateCount();
    this.renderDiagnostics(query, queryProjection);

    if (results.length > 0) {
      this.setStatus(`找到 ${results.length} 个不重叠结果；点击结果可滚动到真实 DOM 范围`);
    } else if (queryProjection.length === 0 && query.length > 0) {
      this.setStatus('查询投影为空（例如只含组合标记）：返回空结果');
    } else {
      this.setStatus(`未找到与 “${query}” 匹配的内容（投影：${queryProjection || '∅'}）`);
    }
  }

  clearSearch(message = '输入关键词开始搜索') {
    this.lastQuery = null;
    this.lastQueryProjection = '';
    this.results = [];
    this.currentIndex = -1;
    this.clearHighlights();
    this.renderResultList(message);
    this.updateCount();
    this.diagEl.textContent = '';
    this.setStatus(message);
  }

  invalidateResults(message) {
    this.results = [];
    this.currentIndex = -1;
    this.clearHighlights();
    this.renderResultList(message);
    this.updateCount();
    this.setStatus(message);
  }

  // ---------------------------------------------------------------- 高亮

  applyHighlights(ranges) {
    if (!this.highlightSupported) return;
    CSS.highlights.delete(HITS_NAME);
    CSS.highlights.delete(CURRENT_NAME);
    if (ranges.length > 0) {
      CSS.highlights.set(HITS_NAME, new Highlight(...ranges));
    }
  }

  applyCurrentHighlight() {
    if (!this.highlightSupported) return;
    CSS.highlights.delete(CURRENT_NAME);
    const current = this.results[this.currentIndex];
    if (current?.range) CSS.highlights.set(CURRENT_NAME, new Highlight(current.range));
  }

  clearHighlights() {
    if (!this.highlightSupported) return;
    CSS.highlights.delete(HITS_NAME);
    CSS.highlights.delete(CURRENT_NAME);
  }

  // ---------------------------------------------------------------- 结果列表

  renderResultList(customEmpty) {
    this.resultList.replaceChildren();

    if (this.results.length === 0) {
      this.resultEmpty.hidden = false;
      if (customEmpty) {
        this.resultEmpty.textContent = customEmpty;
      } else if (this.searchInput.value.length === 0) {
        this.resultEmpty.textContent = '在上方输入关键词；匹配会跨越 strong 等行内标签，并忽略重音。';
      } else if (this.lastQueryProjection.length === 0) {
        this.resultEmpty.textContent = '查询经过 NFD / 去结合标记后为空，没有可匹配的字素。';
      } else {
        this.resultEmpty.textContent = '当前手册中没有匹配结果。';
      }
      return;
    }

    this.resultEmpty.hidden = true;

    this.results.forEach((r, i) => {
      const li = document.createElement('li');
      li.className = 'result-item';
      li.dataset.resultIndex = String(i);
      li.setAttribute('data-testid', 'result-item');
      if (i === this.currentIndex) li.classList.add('is-current');

      const main = document.createElement('button');
      main.type = 'button';
      main.className = 'result-main';
      main.dataset.resultIndex = String(i);
      main.setAttribute('data-testid', 'result-select');
      main.setAttribute('aria-label', `第 ${i + 1} 个结果：${r.original}`);

      const head = document.createElement('span');
      head.className = 'result-head';
      const num = document.createElement('span');
      num.className = 'result-num';
      num.textContent = String(i + 1);
      const meta = document.createElement('span');
      meta.className = 'result-meta';
      const clusters = r.match.cLast - r.match.cFirst + 1;
      meta.textContent = `${this.currentDoc?.title ?? ''} · 覆盖 ${clusters} 个字素簇`;
      head.append(num, meta);

      const snippet = this.buildSnippet(r);
      snippet.className = 'result-snippet';

      main.append(head, snippet);

      const copy = document.createElement('button');
      copy.type = 'button';
      copy.className = 'copy-original';
      copy.dataset.copyIndex = String(i);
      copy.setAttribute('data-testid', 'copy-original');
      copy.textContent = '复制原字';
      copy.title = '复制真实原文（保留重音与组合标记），而非标准化投影';

      li.append(main, copy);
      this.resultList.append(li);
    });
  }

  /** 用真实 Range 所在块构造带原文 <mark> 的摘要（mark 只出现在侧栏，不碰正文）。 */
  buildSnippet(r) {
    const frag = document.createDocumentFragment();
    if (!r.range) {
      const mark = document.createElement('mark');
      mark.className = 'snip-hit';
      mark.textContent = r.original;
      frag.append(mark);
      return frag;
    }

    const block = this.findBlockContainer(r.range.startContainer);
    const prefix = document.createRange();
    prefix.selectNodeContents(block);
    prefix.setEnd(r.range.startContainer, r.range.startOffset);
    const beforeLength = prefix.toString().length;
    const blockText = block.textContent ?? '';
    const matchLength = r.original.length;

    const start = Math.max(0, beforeLength - CONTEXT_CHARS);
    const end = Math.min(blockText.length, beforeLength + matchLength + CONTEXT_CHARS);

    if (start > 0) frag.append(document.createTextNode('…'));
    if (beforeLength > start) {
      frag.append(document.createTextNode(blockText.slice(start, beforeLength)));
    }
    const mark = document.createElement('mark');
    mark.className = 'snip-hit';
    mark.textContent = blockText.slice(beforeLength, beforeLength + matchLength) || r.original;
    frag.append(mark);
    if (beforeLength + matchLength < end) {
      frag.append(document.createTextNode(blockText.slice(beforeLength + matchLength, end)));
    }
    if (end < blockText.length) frag.append(document.createTextNode('…'));
    return frag;
  }

  findBlockContainer(node) {
    const selector = 'p, li, h1, h2, h3, h4, h5, h6, blockquote, td, th, dd, dt, figcaption, pre, section, article, div';
    let el = node.nodeType === 1 ? node : node.parentElement;
    while (el && el !== this.root) {
      if (el.matches?.(selector)) return el;
      el = el.parentElement;
    }
    return this.root;
  }

  updateCount() {
    const n = this.results.length;
    if (this.searchInput.value.length === 0) {
      this.countEl.textContent = '待搜索';
      this.summaryEl.textContent = '';
    } else if (n === 0) {
      this.countEl.textContent = '0 个结果';
      this.summaryEl.textContent = '';
    } else {
      this.countEl.textContent = `${n} 个结果`;
      this.summaryEl.textContent = `第 ${this.currentIndex + 1} / ${n}`;
    }
    this.prevBtn.disabled = n === 0;
    this.nextBtn.disabled = n === 0;
  }

  moveCurrent(delta) {
    if (this.results.length === 0) return;
    const n = this.results.length;
    const next = (this.currentIndex + delta + n) % n;
    this.selectResult(next, { scroll: true });
  }

  selectResult(index, { scroll = false } = {}) {
    const r = this.results[index];
    if (!r) return;
    this.currentIndex = index;
    this.applyCurrentHighlight();
    for (const li of this.resultList.querySelectorAll('.result-item')) {
      li.classList.toggle('is-current', Number(li.dataset.resultIndex) === index);
    }
    this.updateCount();
    if (scroll && r.range) this.scrollRangeIntoView(r.range);
    this.setStatus(`第 ${index + 1}/${this.results.length} 个结果：原文 “${r.original}”，覆盖 ${r.match.cLast - r.match.cFirst + 1} 个完整字素簇`);
  }

  /** 把真实 DOM Range 滚动进手册滚动容器（不依赖 Range.scrollIntoView 的浏览器差异）。 */
  scrollRangeIntoView(range) {
    const scroller = this.scrollEl;
    const rect = range.getBoundingClientRect();
    if (rect.width === 0 && rect.height === 0) return;
    const box = scroller.getBoundingClientRect();
    const margin = 88;
    if (rect.top < box.top + margin) {
      scroller.scrollTop -= box.top + margin - rect.top;
    } else if (rect.bottom > box.bottom - margin) {
      scroller.scrollTop += rect.bottom - (box.bottom - margin);
    }
    // 若结果在横向也溢出（长代码行），做最小横向对齐。
    if (rect.left < box.left + 24) scroller.scrollLeft -= box.left + 24 - rect.left;
    else if (rect.right > box.right - 24) scroller.scrollLeft += rect.right - (box.right - 24);
  }

  async copyOriginal(index, btn) {
    const r = this.results[index];
    if (!r) return;
    const text = r.original; // 真实原字，绝不是 queryProjection
    let ok = false;
    try {
      await navigator.clipboard.writeText(text);
      ok = true;
    } catch {
      try {
        const ta = document.createElement('textarea');
        ta.value = text;
        ta.setAttribute('readonly', '');
        ta.style.position = 'fixed';
        ta.style.opacity = '0';
        document.body.append(ta);
        ta.select();
        ok = document.execCommand('copy');
        ta.remove();
      } catch {
        ok = false;
      }
    }
    if (btn) {
      const old = btn.textContent;
      btn.textContent = ok ? '已复制原文 ✓' : '复制失败';
      setTimeout(() => { btn.textContent = old; }, 1300);
    }
    this.setStatus(ok ? `已复制原字：${JSON.stringify(text)}` : '剪贴板不可用，可直接在正文选中高亮文字复制');
  }

  // ---------------------------------------------------------------- 编辑模式

  toggleEdit(force) {
    this.editMode = typeof force === 'boolean' ? force : !this.editMode;
    this.root.contentEditable = this.editMode ? 'true' : 'false';
    this.root.classList.toggle('is-editing', this.editMode);
    this.editBtn.setAttribute('aria-pressed', String(this.editMode));
    this.editBtn.textContent = this.editMode ? '完成编辑' : '编辑正文';
    if (this.editMode) {
      this.root.focus();
      this.setStatus('编辑模式：直接修改正文，索引会自动重建，旧结果立即失效');
    } else {
      clearTimeout(this.editDebounceTimer);
      this.rebuildModel();
      this.performSearch();
      this.setStatus('已退出编辑模式并重建索引');
    }
  }

  invalidateAndReindex(reason) {
    this.invalidateResults(`${reason}：正在重建索引…`);
    this.rebuildModel();
    this.performSearch();
  }

  // ---------------------------------------------------------------- 诊断 / 状态

  renderDiagnostics(query, queryProjection) {
    const lines = [
      `query        = ${JSON.stringify(query)}`,
      `projection   = ${JSON.stringify(queryProjection)}`,
      `model        = raw ${this.model.raw.length} UTF-16 units / ${this.model.clusters.length} grapheme clusters`,
      `matches      = ${this.results.length}`,
    ];
    this.results.slice(0, 20).forEach((r, i) => {
      const m = r.match;
      const clusters = this.model.clusters.slice(m.cFirst, m.cLast + 1)
        .map((c) => c.segment)
        .join('|');
      lines.push(`  #${i + 1} raw[${m.rawStart}..${m.rawEnd}) original=${JSON.stringify(r.original)} clusters=[${clusters}]`);
    });
    if (this.results.length > 20) lines.push(`  … 其余 ${this.results.length - 20} 条省略`);
    this.diagEl.textContent = lines.join('\n');
  }

  setStatus(message) {
    this.statusEl.textContent = message;
  }

  // ---------------------------------------------------------------- 测试/演示钩子

  getState() {
    return {
      docId: this.currentDoc?.id ?? null,
      query: this.searchInput.value,
      queryProjection: this.lastQueryProjection,
      count: this.results.length,
      currentIndex: this.currentIndex,
      editMode: this.editMode,
      highlightSupported: this.highlightSupported,
      highlights: this.highlightSupported
        ? { hits: CSS.highlights.get(HITS_NAME)?.size ?? 0, current: CSS.highlights.get(CURRENT_NAME)?.size ?? 0 }
        : null,
      results: this.results.map((r) => ({
        original: r.original,
        docId: this.currentDoc?.id ?? null,
        rawStart: r.match.rawStart,
        rawEnd: r.match.rawEnd,
        clusterCount: r.match.cLast - r.match.cFirst + 1,
        hasRange: Boolean(r.range),
      })),
    };
  }

  /** 程序化搜索（浏览器演示脚本 / 控制台使用）。 */
  async search(query) {
    this.searchInput.value = query ?? '';
    this.clearBtn.hidden = this.searchInput.value.length === 0;
    clearTimeout(this.debounceTimer);
    await this.performSearch();
    return this.getState();
  }

  /**
   * 用任意 HTML 片段走真实 DOM 遍历 + 搜索管线（真机浏览器验证三个材料用例时使用）。
   * 片段需包含 <p> 等正文标签；会被注入受控主体 #manual-view。
   */
  async loadHTMLFixture(html, options = {}) {
    const epoch = this.session.next();
    const parsed = new DOMParser().parseFromString(html, 'text/html');
    const body = parsed.querySelector('article.manual-body') ?? parsed.body;
    this.root.innerHTML = body.innerHTML;
    this.currentDoc = {
      id: options.id ?? 'fixture',
      title: options.title ?? '测试夹具',
      file: null,
      fixture: true,
    };
    this.docTitle.textContent = this.currentDoc.title;
    this.docSubtitle.textContent = '材料用例夹具';
    this.setActiveDocNav(this.currentDoc.id);
    this.rebuildModel();
    if (epoch !== this.session.current) return this.getState();
    await this.performSearch();
    return this.getState();
  }

  /** 运行 materials/cases.json 的内置材料用例（替换为隔离夹具后搜索）。 */
  async runMaterialCase(name) {
    const c = MATERIAL_CASES[name];
    if (!c) {
      this.setStatus(`未知材料用例：${name}`);
      return this.getState();
    }
    await this.loadHTMLFixture(c.html, { id: `case-${name}`, title: `材料用例 ${name}` });
    return this.search(c.query);
  }
}

// 浏览器启动；Node 导入本模块（test/checks.mjs 只导入 core/walker）时不触碰 DOM。
// 模块脚本默认 defer：执行时 readyState 通常已是 interactive，因此立即启动；
// 仅当脚本在解析阶段（readyState=loading）才等 DOMContentLoaded。
// 用 ManualSearch 单例守卫，避免任何路径下重复构造导致双重事件委托。
if (typeof document !== 'undefined') {
  const boot = () => {
    if (!window.ManualSearch) window.ManualSearch = new ManualSearchApp();
  };
  if (document.readyState === 'loading') {
    window.addEventListener('DOMContentLoaded', boot, { once: true });
  } else {
    boot();
  }
}

export { ManualSearchApp, HITS_NAME, CURRENT_NAME };
