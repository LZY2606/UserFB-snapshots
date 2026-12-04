// reader.mjs — 查找侧栏的编排控制器（DOM 绑定在构造参数中注入）。
//
// 浏览器入口 web/app.js 用真实 DOM 元素与 fetch 构造它；
// test/checks.mjs 用 jsdom 元素与可控 fetch 构造同一个类做真实集成断言。
//
// 竞态约定：
//  - 每次异步换文档 loadManual() 都 bump 文档世代 docEpoch；
//    迟到的 fetch 响应 / 携带旧 epoch 的搜索在绘制前被拒绝；
//  - 正文编辑（contenteditable 的 input）使当前结果立即失效；
//  - 搜索本身是同步流水线，输入用防抖合并；换文档时取消待发防抖。

import {
  createEpoch,
  findTokenMatches,
  planWrapSegments,
  snippetView,
  originalHitText,
} from './search-core.mjs';
import {
  scanArticle,
  clearHighlights,
  applyWrapSegments,
  collectResultRanges,
  setActiveResult,
  flashResult,
  captureSelectionOffsets,
  restoreSelectionOffsets,
  nearestHeadingBefore,
  scrollRangeIntoView,
} from './dom-search.mjs';

const DEFAULT_DEBOUNCE_MS = 120;

function setText(el, text) {
  if (el) el.textContent = text;
}

export class ReaderApp {
  constructor(options) {
    this.o = options;
    this.root = options.root;
    this.doc = (this.root && this.root.ownerDocument) || globalThis.document;
    this.win = (this.root && this.root.ownerDocument && this.root.ownerDocument.defaultView) || globalThis.window;

    this.manuals = Array.isArray(options.manuals) ? options.manuals : [];
    this.fetchImpl = options.fetchImpl || ((url, init) => globalThis.fetch(url, init));
    this.debounceMs = options.debounceMs ?? DEFAULT_DEBOUNCE_MS;

    this.docEpoch = createEpoch(0);
    this.currentId = null;
    this.currentMeta = null;
    this.results = []; // [{ rid, hit, range, snippet, heading, original }]
    this.activeRid = -1;
    this.lastQuery = '';
    this.editing = false;
    this.debounceTimer = null;
    this.abortController = null;

    this._onSearchInput = this._onSearchInput.bind(this);
    this._onSearchKeydown = this._onSearchKeydown.bind(this);
    this._onListClick = this._onListClick.bind(this);
    this._onArticleInput = this._onArticleInput.bind(this);

    this._bind();
  }

  init(initialId) {
    this.renderNav();
    const firstId = initialId || (this.manuals[0] && this.manuals[0].id);
    if (firstId) this.loadManual(firstId);
    return this;
  }

  // ---- 事件绑定 ----

  _bind() {
    const o = this.o;
    if (o.input) {
      o.input.addEventListener('input', this._onSearchInput);
      o.input.addEventListener('keydown', this._onSearchKeydown);
    }
    if (o.clearBtn) {
      o.clearBtn.addEventListener('click', () => {
        if (o.input) {
          o.input.value = '';
          o.input.focus();
        }
        this.search('');
      });
    }
    if (o.list) o.list.addEventListener('click', this._onListClick);
    if (o.nav) {
      o.nav.addEventListener('click', (event) => {
        const btn = event.target.closest && event.target.closest('button[data-doc-id]');
        if (btn) this.loadManual(btn.dataset.docId);
      });
    }
    if (o.toggleHiddenBtn) {
      o.toggleHiddenBtn.addEventListener('click', () => this.toggleDemoParagraph());
    }
    if (o.editBtn) {
      o.editBtn.addEventListener('click', () => this.setEditMode(!this.editing));
    }
    if (o.reloadBtn) {
      o.reloadBtn.addEventListener('click', () => {
        if (this.currentId) this.loadManual(this.currentId);
      });
    }
    if (o.prevBtn) o.prevBtn.addEventListener('click', () => this.moveActive(-1));
    if (o.nextBtn) o.nextBtn.addEventListener('click', () => this.moveActive(1));
    if (this.root) {
      this.root.addEventListener('input', this._onArticleInput);
      this.root.addEventListener('click', (event) => {
        const link = event.target.closest && event.target.closest('a[data-doc-link]');
        if (link && this.root.contains(link)) {
          event.preventDefault();
          this.loadManual(link.dataset.docLink);
        }
      });
    }
  }

  _onSearchInput() {
    const value = this.o.input ? this.o.input.value : '';
    if (this.o.clearBtn) this.o.clearBtn.hidden = value.length === 0;
    if (this.debounceTimer) clearTimeout(this.debounceTimer);
    this.debounceTimer = setTimeout(() => {
      this.debounceTimer = null;
      this.search(value);
    }, this.debounceMs);
  }

  _onSearchKeydown(event) {
    if (event.key === 'Enter') {
      event.preventDefault();
      if (this.results.length > 0) this.moveActive(1, { fromKeyboard: true });
      else this.search(this.o.input ? this.o.input.value : '');
    } else if (event.key === 'ArrowDown') {
      event.preventDefault();
      if (this.results.length === 0) this.search(this.o.input ? this.o.input.value : '');
      this.moveActive(1);
    } else if (event.key === 'ArrowUp') {
      event.preventDefault();
      this.moveActive(-1);
    } else if (event.key === 'Escape' && this.o.input) {
      this.o.input.value = '';
      this.search('');
    }
  }

  _onListClick(event) {
    const btn = event.target.closest && event.target.closest('button.result-item');
    if (!btn || !this.o.list.contains(btn)) return;
    const rid = Number(btn.dataset.rid);
    if (Number.isInteger(rid)) this.gotoResult(rid);
  }

  _onArticleInput(event) {
    // 仅在正文编辑模式下把编辑视为内容变更；输入法组词期间不失效。
    if (!this.editing) return;
    if (event && event.isComposing) return;
    this.invalidateResults('正文已编辑，旧结果已失效；重新输入关键词即可搜索新正文。');
  }

  clearDebounce() {
    if (this.debounceTimer) {
      clearTimeout(this.debounceTimer);
      this.debounceTimer = null;
    }
  }

  setStatus(message) {
    setText(this.o.status, message);
  }

  // ---- 手册导航与异步换文档 ----

  renderNav() {
    const nav = this.o.nav;
    if (!nav) return;
    nav.innerHTML = '';
    for (const meta of this.manuals) {
      const btn = this.doc.createElement('button');
      btn.type = 'button';
      btn.className = 'doc-nav-item';
      btn.dataset.docId = meta.id;
      const title = this.doc.createElement('span');
      title.className = 'doc-nav-title';
      title.textContent = meta.title;
      const summary = this.doc.createElement('span');
      summary.className = 'doc-nav-summary';
      summary.textContent = meta.summary || '';
      btn.appendChild(title);
      btn.appendChild(summary);
      nav.appendChild(btn);
    }
    this.renderNavActive(this.currentId);
  }

  renderNavActive(id) {
    if (!this.o.nav) return;
    this.o.nav.querySelectorAll('button[data-doc-id]').forEach((btn) => {
      const active = btn.dataset.docId === id;
      btn.classList.toggle('active', active);
      if (active) btn.setAttribute('aria-current', 'page');
      else btn.removeAttribute('aria-current');
    });
  }

  async loadManual(id) {
    const meta = this.manuals.find((m) => m.id === id)
      || { id, title: id, file: id.endsWith('.html') ? id : `${id}.html`, summary: '' };

    // 新世代：任何旧请求/旧搜索回调之后都会被守卫拒绝。
    const epoch = this.docEpoch.bump();
    this.currentId = meta.id;
    this.currentMeta = meta;
    this.clearDebounce();
    this.invalidateResults();
    this.renderNavActive(meta.id);
    setText(this.o.docTitle, meta.title);
    this.setStatus(`正在加载《${meta.title}》…`);

    if (this.abortController) {
      try { this.abortController.abort(); } catch { /* noop */ }
    }
    const controller = (this.win && this.win.AbortController) ? new this.win.AbortController() : new AbortController();
    this.abortController = controller;

    const url = '/' + String(meta.file).replace(/^\/+/, '');
    try {
      const response = await this.fetchImpl(url, { signal: controller.signal });
      if (!response || !response.ok) {
        throw new Error(`手册请求失败：HTTP ${response ? response.status : 'no-response'}`);
      }
      const html = await response.text();

      // 迟到的旧文档响应：不得覆盖当前新页。
      if (!this.docEpoch.isCurrent(epoch)) {
        return { stale: true, id: meta.id };
      }

      this.root.innerHTML = html;
      this.setEditMode(false);
      this._resetToggleButton();
      this.setStatus(`已加载《${meta.title}》。${meta.summary || ''}`);

      if (this.o.input && this.o.input.value.trim() !== '') {
        await this.search(this.o.input.value, epoch);
      } else {
        this._renderCountHint();
      }
      return { stale: false, meta };
    } catch (error) {
      if (error && error.name === 'AbortError') return { aborted: true };
      if (!this.docEpoch.isCurrent(epoch)) return { stale: true };
      this.setStatus(`加载《${meta.title}》失败：${error.message || error}`);
      throw error;
    }
  }

  // ---- 正文编辑与动态隐藏演示 ----

  setEditMode(on) {
    this.editing = !!on;
    this.root.setAttribute('contenteditable', on ? 'true' : 'false');
    this.root.classList.toggle('is-editing', this.editing);
    if (this.o.editBtn) {
      this.o.editBtn.textContent = this.editing ? '完成编辑' : '编辑正文';
      this.o.editBtn.setAttribute('aria-pressed', String(this.editing));
      this.o.editBtn.classList.toggle('tool-btn-active', this.editing);
    }
    if (this.editing) {
      this.setStatus('编辑模式：可直接修改正文；每次修改都会使当前查找结果失效。');
    }
  }

  _resetToggleButton() {
    const btn = this.o.toggleHiddenBtn;
    if (!btn) return;
    btn.textContent = '隐藏演示段落';
    btn.setAttribute('aria-pressed', 'false');
  }

  toggleDemoParagraph() {
    const paragraph = this.root.querySelector('#demo-dynamic-p');
    if (!paragraph) {
      this.setStatus('当前手册没有动态隐藏演示段落（#demo-dynamic-p）。');
      return;
    }
    const willHide = !paragraph.hasAttribute('hidden');
    if (willHide) paragraph.setAttribute('hidden', '');
    else paragraph.removeAttribute('hidden');

    const btn = this.o.toggleHiddenBtn;
    if (btn) {
      btn.textContent = willHide ? '显示演示段落' : '隐藏演示段落';
      btn.setAttribute('aria-pressed', String(willHide));
    }
    this.setStatus(willHide
      ? '演示段落已隐藏：display:none/hidden 子树不进入搜索投影。'
      : '演示段落已显示：其中的暗号词重新可被搜索。');

    // 可见性改变后旧结果可能已失效；有查询则立即按新 DOM 重搜。
    const query = this.o.input ? this.o.input.value : '';
    if (query.trim() !== '') this.search(query);
    else this.invalidateResults('演示段落可见性已变化。');
  }

  // ---- 结果失效 ----

  invalidateResults(message) {
    clearHighlights(this.root);
    this.results = [];
    this.activeRid = -1;
    if (this.o.list) this.o.list.innerHTML = '';
    if (this.o.prevBtn) this.o.prevBtn.disabled = true;
    if (this.o.nextBtn) this.o.nextBtn.disabled = true;
    setText(this.o.count, message || '输入关键词开始搜索（忽略重音，可跨行内标签）');
    if (this.o.stats) this.o.stats.textContent = '';
  }

  _renderCountHint() {
    setText(this.o.count, '输入关键词开始搜索（忽略重音，可跨行内标签）');
    if (this.o.stats) this.o.stats.textContent = '';
    if (this.o.prevBtn) this.o.prevBtn.disabled = true;
    if (this.o.nextBtn) this.o.nextBtn.disabled = true;
  }

  // ---- 搜索主流水线 ----
  //
  // query: 查询串；epoch: 调用方所属文档世代（默认当前世代）。
  // 返回 { count, stale? }。携带旧 epoch 的迟到调用在触碰 DOM 前拒绝。
  async search(queryRaw, epoch = this.docEpoch.value) {
    const query = typeof queryRaw === 'string' ? queryRaw : (this.o.input ? this.o.input.value : '');
    this.lastQuery = query;

    // 1) 先在当前 DOM 上扫描与匹配（旧 mark 是 inline 元素，不打断流）。
    const scan = scanArticle(this.root, this.win);
    const hits = findTokenMatches(scan.tokens, query);

    // 2) 世代守卫：迟到搜索不得覆盖新页（不清除、不绘制任何东西）。
    if (!this.docEpoch.isCurrent(epoch)) {
      return { count: 0, stale: true };
    }

    // 3) 空投影查询：清空旧结果，不产生零宽匹配。
    if (query.length === 0 || hits.length === 0) {
      const savedSelection = captureSelectionOffsets(this.root, this.win);
      clearHighlights(this.root);
      this.results = [];
      this.activeRid = -1;
      if (this.o.list) this.o.list.innerHTML = '';
      if (this.o.prevBtn) this.o.prevBtn.disabled = true;
      if (this.o.nextBtn) this.o.nextBtn.disabled = true;
      if (query.length === 0) {
        this._renderCountHint();
      } else {
        setText(this.o.count, `没有找到与 “${query}” 匹配的内容`);
        if (this.o.stats) {
          this.o.stats.textContent = `扫描 ${scan.stats.clusters} 个字素簇 · 跳过 ${scan.stats.hiddenSubtrees} 个隐藏子树`;
        }
      }
      restoreSelectionOffsets(this.root, this.win, savedSelection);
      return { count: 0 };
    }

    // 4) 保存用户在正文里的既有选区（按纯文本偏移），随后清旧高亮。
    const savedSelection = captureSelectionOffsets(this.root, this.win);
    clearHighlights(this.root);

    // 5) 规划并应用新高亮（片段引用的 Text 节点在 unwrap 后仍存活）。
    const segments = planWrapSegments(scan.tokens, hits);
    applyWrapSegments(this.root, segments);

    // 6) 合并每个 rid 的真实 Range，并组装结果视图模型。
    const ranges = collectResultRanges(this.root);
    this.results = hits.map((hit, rid) => {
      const firstToken = scan.tokens[hit.tokenStart];
      const snippet = snippetView(scan.tokens, hit);
      return {
        rid,
        hit,
        range: ranges.get(rid) || null,
        snippet,
        heading: firstToken && firstToken.node ? nearestHeadingBefore(this.root, firstToken.node) : '正文',
        original: originalHitText(scan.tokens, hit),
      };
    });
    this.activeRid = -1;

    // 7) 渲染侧栏结果列表。
    this._renderResultList();

    // 8) 计数与扫描统计。
    setText(this.o.count, `找到 ${this.results.length} 个结果`);
    if (this.o.stats) {
      this.o.stats.textContent =
        `扫描 ${scan.stats.clusters} 个字素簇 · ${scan.stats.blockBoundaries} 个块边界 · 跳过 ${scan.stats.hiddenSubtrees} 个 display:none 子树`;
    }
    if (this.o.prevBtn) this.o.prevBtn.disabled = this.results.length === 0;
    if (this.o.nextBtn) this.o.nextBtn.disabled = this.results.length === 0;

    // 9) 还原用户原有文本选区（高亮结构变化后仍选中同样的原文字）。
    restoreSelectionOffsets(this.root, this.win, savedSelection);

    return { count: this.results.length };
  }

  _renderResultList() {
    const list = this.o.list;
    if (!list) return;
    list.innerHTML = '';
    this.results.forEach((result, index) => {
      const li = this.doc.createElement('li');
      const button = this.doc.createElement('button');
      button.type = 'button';
      button.className = 'result-item';
      button.dataset.rid = String(result.rid);
      button.setAttribute('aria-current', 'false');

      const indexBadge = this.doc.createElement('span');
      indexBadge.className = 'result-index';
      indexBadge.textContent = String(index + 1);

      const body = this.doc.createElement('span');
      body.className = 'result-body';

      const snippet = this.doc.createElement('span');
      snippet.className = 'result-snippet';
      const view = result.snippet;
      snippet.appendChild(this.doc.createTextNode(view.text.slice(0, view.matchStart)));
      const snippetMark = this.doc.createElement('mark');
      snippetMark.className = 'snippet-hit';
      snippetMark.textContent = view.text.slice(view.matchStart, view.matchEnd);
      snippet.appendChild(snippetMark);
      snippet.appendChild(this.doc.createTextNode(view.text.slice(view.matchEnd)));

      const heading = this.doc.createElement('span');
      heading.className = 'result-heading';
      heading.textContent = result.heading;

      body.appendChild(snippet);
      body.appendChild(heading);
      button.appendChild(indexBadge);
      button.appendChild(body);
      li.appendChild(button);
      list.appendChild(li);
    });
  }

  // ---- 结果定位 ----

  gotoResult(rid) {
    const result = this.results[rid];
    if (!result) return;
    this.activeRid = rid;
    flashResult(this.root, rid);
    if (result.range) scrollRangeIntoView(result.range);

    // 把真实 DOM Range 设为当前选区：复制（Cmd/Ctrl+C）得到的是
    // Range.toString() 的原文（含完整字素簇与重音），而非投影串。
    const selection = this.win && typeof this.win.getSelection === 'function'
      ? this.win.getSelection()
      : (this.doc.defaultView && this.doc.defaultView.getSelection && this.doc.defaultView.getSelection());
    if (selection && result.range) {
      try {
        selection.removeAllRanges();
        selection.addRange(result.range);
      } catch {
        /* 某些无布局环境不支持 Selection，滚动与高亮仍然有效 */
      }
    }

    if (this.o.list) {
      this.o.list.querySelectorAll('button.result-item').forEach((btn) => {
        btn.setAttribute('aria-current', Number(btn.dataset.rid) === rid ? 'true' : 'false');
      });
    }
    const activeBtn = this.o.list && this.o.list.querySelector(`button.result-item[data-rid="${rid}"]`);
    if (activeBtn && typeof activeBtn.scrollIntoView === 'function') {
      // 侧栏列表自身保持可滚动到当前项。
      try { activeBtn.scrollIntoView({ block: 'nearest' }); } catch { /* noop */ }
    }
  }

  moveActive(delta, options = {}) {
    if (this.results.length === 0) {
      if (this.o.input && this.o.input.value.trim() !== '') this.search(this.o.input.value);
      return;
    }
    let next;
    if (this.activeRid < 0) next = delta > 0 ? 0 : this.results.length - 1;
    else next = (this.activeRid + delta + this.results.length) % this.results.length;
    this.gotoResult(next);
    if (options.fromKeyboard && this.o.input) {
      // 焦点留在搜索框时，确保页面滚动发生在正文。
    }
  }
}
