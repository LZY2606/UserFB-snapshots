// virtual-list.mjs
//
// 不依赖任何现成树/列表组件的通用虚拟化渲染器：
// 容器内只保留视口附近的行 DOM，上下用占位元素撑起完整滚动高度。
// 数据变化时复用同一容器，滚动位置由浏览器自然保留（高度不变即可），
// 从而满足“保留展开位置”的要求。

export class VirtualList {
  // container: 可滚动元素；rowHeight: 行高（px）；renderRow: (item, index) => HTMLElement
  constructor(container, rowHeight, renderRow) {
    this.container = container;
    this.rowHeight = rowHeight;
    this.renderRow = renderRow;
    this.items = [];
    this.overscan = 6;

    this.topSpacer = document.createElement('div');
    this.viewport = document.createElement('div');
    this.bottomSpacer = document.createElement('div');
    this.viewport.className = 'vl-viewport';
    this.container.append(this.topSpacer, this.viewport, this.bottomSpacer);

    this._onScroll = () => this.render();
    this.container.addEventListener('scroll', this._onScroll, { passive: true });
  }

  // 更新数据并按需重绘；默认保留当前 scrollTop（展开/加载新数据时）。
  setItems(items, { preserveScroll = true } = {}) {
    const prevTop = preserveScroll ? this.container.scrollTop : 0;
    this.items = items;
    this.render();
    if (preserveScroll) this.container.scrollTop = Math.min(prevTop, this.scrollMax());
  }

  scrollMax() {
    return Math.max(0, this.items.length * this.rowHeight - this.container.clientHeight);
  }

  // 把某一行滚动到可见区域内（键盘导航时保持焦点可见）。
  ensureVisible(index) {
    const top = index * this.rowHeight;
    const bottom = top + this.rowHeight;
    if (top < this.container.scrollTop) {
      this.container.scrollTop = top;
    } else if (bottom > this.container.scrollTop + this.container.clientHeight) {
      this.container.scrollTop = bottom - this.container.clientHeight;
    }
  }

  scrollToIndex(index) {
    this.container.scrollTop = index * this.rowHeight;
  }

  indexAt(y) {
    return Math.floor((this.container.scrollTop + y) / this.rowHeight);
  }

  render() {
    const total = this.items.length;
    const scrollTop = this.container.scrollTop;
    const viewH = this.container.clientHeight || this.rowHeight * 10;
    const first = Math.max(0, Math.floor(scrollTop / this.rowHeight) - this.overscan);
    const last = Math.min(total, Math.ceil((scrollTop + viewH) / this.rowHeight) + this.overscan);

    this.topSpacer.style.height = `${first * this.rowHeight}px`;
    this.bottomSpacer.style.height = `${(total - last) * this.rowHeight}px`;

    // 尽量复用已有行节点，减少焦点丢失。
    const existing = new Map();
    for (const el of this.viewport.children) existing.set(el.dataset.index, el);
    const used = new Set();
    const frag = document.createDocumentFragment();

    for (let i = first; i < last; i++) {
      const key = String(i);
      let el = existing.get(key);
      if (!el) {
        el = this.renderRow(this.items[i], i);
        el.dataset.index = key;
      }
      used.add(key);
      frag.appendChild(el);
    }
    for (const [key, el] of existing) {
      if (!used.has(key)) el.remove();
    }
    this.viewport.replaceChildren(frag);
  }
}
