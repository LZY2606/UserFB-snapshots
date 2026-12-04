// dom-search.mjs — 浏览器 DOM 适配层：把受控手册主体扫描成 search-core
// 需要的 token 流，并负责运行时高亮包装、真实 Range 与用户选区保持。
//
// 设计约束：
//  - 不修改 Go 提供的手册源文件，<mark> 只在搜索时由本模块动态包裹；
//  - 高亮按“同一 Text 节点内的完整字素簇片段”包裹，跨 inline 标签的
//    一次命中由多个同 rid 的 mark 组成，点击时合并为一个真实 Range；
//  - 更新高亮前后用“正文纯文本偏移”保存/恢复用户选区，DOM 拆分与
//    mark 包裹不会清掉用户已有的文本选区。

import { splitGraphemes, projectCluster } from './search-core.mjs';

// 块级元素：在每个块级子元素之前插入一个换行 token。
const BLOCK_TAGS = new Set([
  'ADDRESS', 'ARTICLE', 'ASIDE', 'BLOCKQUOTE', 'DD', 'DIV', 'DL', 'DT',
  'FIELDSET', 'FIGCAPTION', 'FIGURE', 'FOOTER', 'FORM', 'H1', 'H2', 'H3',
  'H4', 'H5', 'H6', 'HEADER', 'HR', 'LI', 'MAIN', 'NAV', 'OL', 'P',
  'PRE', 'SECTION', 'TABLE', 'TBODY', 'TFOOT', 'THEAD', 'TR', 'TD', 'TH',
  'UL', 'CAPTION',
]);

// 不搜索的子树：脚本、样式、模板、 noscript 以及表单控件的值。
const SKIP_TAGS = new Set([
  'SCRIPT', 'STYLE', 'TEMPLATE', 'NOSCRIPT',
  'INPUT', 'TEXTAREA', 'SELECT', 'OPTION', 'OPTGROUP',
]);

const DOCUMENT_POSITION_PRECEDING = 0x02;
const DOCUMENT_POSITION_FOLLOWING = 0x04;

function defaultView(root) {
  if (root && root.ownerDocument && root.ownerDocument.defaultView) {
    return root.ownerDocument.defaultView;
  }
  return globalThis.window || null;
}

// 判断元素子树是否不可搜索：hidden 属性、内联 display:none、
// 计算样式 display:none（覆盖样式表中的 .xxx { display:none }）。
export function isHiddenElement(el, view) {
  if (!el || el.nodeType !== 1) return false;
  if (el.hasAttribute && el.hasAttribute('hidden')) return true;
  const inlineDisplay = el.style && el.style.display;
  if (inlineDisplay === 'none') return true;
  const win = view || defaultView(el);
  if (win && typeof win.getComputedStyle === 'function') {
    let computed = null;
    try {
      computed = win.getComputedStyle(el);
    } catch {
      computed = null;
    }
    if (computed && computed.display === 'none') return true;
  }
  return false;
}

// 扫描手册主体，返回 tokens 与统计信息。
//
// 关键顺序（requirements.md 明确要求）：先按文档顺序把所有文本节点拼成
// 同一文本流（块边界插入 '\n' 标记），再对整条流做 Intl.Segmenter
// grapheme 切分。这样即使组合记号恰好落在另一个 Text 节点
// （如 <strong>e</strong> 之后的 U+0301），也不会在 text 节点边界被拆开。
// 每个字素簇再映射回它重叠的一个或多个真实 Text 节点片段（parts）。
export function scanArticle(root, view) {
  const win = view || defaultView(root);
  const pieces = []; // { kind:'text', node, text, start, end } 或 { kind:'nl', start, end }
  let flow = '';
  const stats = { clusters: 0, textNodes: 0, hiddenSubtrees: 0, blockBoundaries: 0 };

  const addTextNode = (node) => {
    const text = node.data;
    pieces.push({ kind: 'text', node, text, start: flow.length, end: flow.length + text.length });
    flow += text;
    stats.textNodes += 1;
  };

  const pushNewline = () => {
    pieces.push({ kind: 'nl', start: flow.length, end: flow.length + 1 });
    flow += '\n';
    stats.blockBoundaries += 1;
  };

  const walkNode = (node) => {
    if (node.nodeType === 3) {
      addTextNode(node);
      return;
    }
    if (node.nodeType !== 1) return;

    const tag = node.tagName;
    if (SKIP_TAGS.has(tag)) return;

    if (tag === 'BR') {
      pushNewline();
      return;
    }

    if (isHiddenElement(node, win)) {
      stats.hiddenSubtrees += 1;
      return; // display:none / hidden 子树整体不搜索
    }

    // 关闭的 <details> 只有 summary 可见；其余内容按隐藏处理。
    if (tag === 'DETAILS' && !node.hasAttribute('open')) {
      for (const child of node.childNodes) {
        if (child.nodeType === 1 && child.tagName === 'SUMMARY') walkNode(child);
      }
      return;
    }

    if (BLOCK_TAGS.has(tag)) pushNewline();

    for (const child of node.childNodes) walkNode(child);
  };

  // root 本身（<article>）不额外插入边界换行。
  for (const child of root.childNodes) walkNode(child);

  // 对整条拼接流切字素簇，再把每个簇映射回流中的 DOM 片段。
  const tokens = [];
  for (const cluster of splitGraphemes(flow)) {
    const overlap = pieces.filter((p) => p.end > cluster.start && p.start < cluster.end);
    const parts = [];
    let clusterText = '';
    for (const piece of overlap) {
      if (piece.kind === 'nl') {
        clusterText += '\n';
        continue;
      }
      const localStart = Math.max(cluster.start, piece.start) - piece.start;
      const localEnd = Math.min(cluster.end, piece.end) - piece.start;
      clusterText += piece.text.slice(localStart, localEnd);
      parts.push({ node: piece.node, start: localStart, end: localEnd });
    }

    // 块边界换行本身成为一个虚拟 nl token（查询为单行输入时不会被命中）。
    if (clusterText === '\n' && parts.length === 0) {
      tokens.push({ kind: 'nl', proj: '\n' });
      continue;
    }

    tokens.push({
      kind: 'g',
      text: clusterText,          // 完整原字素簇（可能跨 Text 节点，含组合重音）
      proj: projectCluster(clusterText),
      parts,                      // 映回真实 DOM 的一个或多个 Text 片段
      // 单节点簇保留便捷字段（reader 的面包屑等使用）。
      node: parts.length === 1 ? parts[0].node : (parts[0]?.node ?? null),
      start: parts.length === 1 ? parts[0].start : undefined,
      end: parts.length === 1 ? parts[0].end : undefined,
    });
    stats.clusters += 1;
  }

  return { tokens, stats };
}

// 清除所有运行时高亮 mark：把 mark 的子节点移回原位后移除 mark。
// 我们的 mark 只包裹单个 Text 节点，因此原文本节点对象会被保留。
export function clearHighlights(root) {
  const marks = root.querySelectorAll('mark.search-hit');
  marks.forEach((mark) => {
    const parent = mark.parentNode;
    if (!parent) return;
    while (mark.firstChild) {
      parent.insertBefore(mark.firstChild, mark);
    }
    parent.removeChild(mark);
  });
}

// 按计划包裹高亮片段。segments 必须按文档顺序；这里逆序处理，
// 使同一 Text 节点上的多次 splitText 不会让左侧片段的偏移失效。
//
// splitText 的语义：调用节点保留 offset 之前的内容，返回的新节点承载
// offset 之后的内容。因此两次切分后，段文本留在第一次切分的返回节点
// （即第二次 splitText 的调用者）中，包装的是它而不是第二次的返回值。
export function applyWrapSegments(root, segments) {
  const doc = root.ownerDocument || globalThis.document;
  if (!doc) return;
  for (let i = segments.length - 1; i >= 0; i -= 1) {
    const seg = segments[i];
    const node = seg.node;
    if (!node || node.nodeType !== 3 || !node.parentNode) continue;
    const length = seg.end - seg.start;
    if (length <= 0 || seg.end > node.data.length) continue;

    const afterStart = node.splitText(seg.start); // node 留下 [0,start)
    afterStart.splitText(length);                  // afterStart 留下 [start,end)

    const mark = doc.createElement('mark');
    mark.className = 'search-hit';
    mark.setAttribute('data-rid', String(seg.rid));
    mark.dataset.rid = String(seg.rid);

    afterStart.parentNode.insertBefore(mark, afterStart);
    mark.appendChild(afterStart);
  }
}

function firstTextChild(element) {
  for (const child of element.childNodes) {
    if (child.nodeType === 3) return child;
  }
  return null;
}

// 为每个结果 rid 合并其全部 mark 片段，构造一个覆盖完整命中的真实 Range。
// 跨 strong 等 inline 节点时，Range 起点在最左片段的文本开头、
// 终点在最右片段的文本末尾，range.toString() 即未标准化的原文。
export function collectResultRanges(root) {
  const doc = root.ownerDocument || globalThis.document;
  const byRid = new Map();
  root.querySelectorAll('mark.search-hit').forEach((mark) => {
    const rid = Number(mark.getAttribute('data-rid'));
    if (!Number.isInteger(rid)) return;
    if (!byRid.has(rid)) byRid.set(rid, []);
    byRid.get(rid).push(mark); // querySelectorAll 已按文档顺序返回
  });

  const ranges = new Map();
  for (const [rid, marks] of byRid) {
    const firstText = firstTextChild(marks[0]);
    const lastText = firstTextChild(marks[marks.length - 1]);
    if (!firstText || !lastText || !doc) continue;
    const range = doc.createRange();
    range.setStart(firstText, 0);
    range.setEnd(lastText, lastText.data.length);
    ranges.set(rid, range);
  }
  return ranges;
}

// 切换当前活动结果的视觉状态（同 rid 的所有片段一起高亮）。
export function setActiveResult(root, rid) {
  root.querySelectorAll('mark.search-hit').forEach((mark) => {
    const active = Number(mark.getAttribute('data-rid')) === rid;
    mark.classList.toggle('hit-current', active);
  });
}

export function flashResult(root, rid) {
  setActiveResult(root, rid);
  root.querySelectorAll(`mark.search-hit[data-rid="${rid}"]`).forEach((mark) => {
    mark.classList.remove('hit-flash');
    // 重新触发动画
    void mark.offsetWidth;
    mark.classList.add('hit-flash');
  });
}

// ---- 用户选区的“正文纯文本偏移”保存与恢复 ----

function collectTextNodes(root) {
  const nodes = [];
  let total = 0;
  const walk = (node) => {
    if (node.nodeType === 3) {
      nodes.push({ node, base: total });
      total += node.data.length;
      return;
    }
    if (node.nodeType === 1) {
      for (const child of node.childNodes) walk(child);
    }
  };
  walk(root);
  return { nodes, total };
}

// 计算某个 Range 边界在 root 全文拼接序列中的字符偏移。
function boundaryToOffset(index, root, container, offset) {
  if (container.nodeType === 3) {
    const rec = index.nodes.find((item) => item.node === container);
    return rec ? rec.base + offset : null;
  }
  // 元素容器：offset 是子节点下标，边界位于 container.childNodes[offset] 之前。
  let total = 0;
  for (const rec of index.nodes) {
    const textNode = rec.node;
    if (container.contains(textNode)) {
      let child = textNode;
      while (child.parentNode !== container) child = child.parentNode;
      const childIndex = Array.prototype.indexOf.call(container.childNodes, child);
      if (childIndex < offset) total += textNode.data.length;
    } else if ((container.compareDocumentPosition(textNode) & DOCUMENT_POSITION_FOLLOWING) === 0) {
      // 文本节点不在 container 内且不位于 container 之后 => 位于边界之前。
      if (container.compareDocumentPosition(textNode) & DOCUMENT_POSITION_PRECEDING) {
        total += textNode.data.length;
      }
    }
  }
  return total;
}

// 若用户当前选区（或光标）位于 root 内，返回可在重绘后还原的偏移区间。
export function captureSelectionOffsets(root, win) {
  const view = win || defaultView(root);
  const selection = view && typeof view.getSelection === 'function' ? view.getSelection() : null;
  if (!selection || selection.rangeCount === 0) return null;
  const range = selection.getRangeAt(0);
  if (!root.contains(range.startContainer) || !root.contains(range.endContainer)) return null;

  const index = collectTextNodes(root);
  const start = boundaryToOffset(index, root, range.startContainer, range.startOffset);
  const end = boundaryToOffset(index, root, range.endContainer, range.endOffset);
  if (start == null || end == null) return null;
  return { start: Math.min(start, end), end: Math.max(start, end) };
}

function offsetToPoint(index, offset) {
  for (const rec of index.nodes) {
    if (offset <= rec.base + rec.node.data.length) {
      const local = Math.max(0, offset - rec.base);
      return { node: rec.node, offset: Math.min(local, rec.node.data.length) };
    }
  }
  const last = index.nodes[index.nodes.length - 1];
  return last ? { node: last.node, offset: last.node.data.length } : null;
}

// 按偏移区间重建 Range 并恢复选区；返回是否成功。
export function restoreSelectionOffsets(root, win, saved) {
  if (!saved) return false;
  const view = win || defaultView(root);
  const selection = view && typeof view.getSelection === 'function' ? view.getSelection() : null;
  if (!selection) return false;
  const index = collectTextNodes(root);
  const startPoint = offsetToPoint(index, saved.start);
  const endPoint = offsetToPoint(index, saved.end);
  if (!startPoint || !endPoint) return false;

  const doc = root.ownerDocument || globalThis.document;
  if (!doc) return false;
  const range = doc.createRange();
  range.setStart(startPoint.node, startPoint.offset);
  range.setEnd(endPoint.node, endPoint.offset);
  selection.removeAllRanges();
  try {
    selection.addRange(range);
  } catch {
    return false;
  }
  return true;
}

// 找到命中节点之前最近的标题，用作结果面包屑。
export function nearestHeadingBefore(root, textNode) {
  const headings = root.querySelectorAll('h1,h2,h3,h4');
  let best = null;
  for (const heading of headings) {
    if (heading.compareDocumentPosition(textNode) & DOCUMENT_POSITION_FOLLOWING) {
      best = heading;
    } else {
      break; // headings 按文档顺序排列，之后的标题都在节点之后
    }
  }
  const label = best ? best.textContent.replace(/\s+/g, ' ').trim() : '';
  return label || '正文';
}

// 把 Range 滚动到可视区域中央（真实 DOM Range 的滚动）。
export function scrollRangeIntoView(range) {
  if (!range) return;
  if (typeof range.scrollIntoView === 'function') {
    try {
      range.scrollIntoView({ behavior: 'smooth', block: 'center' });
      return;
    } catch {
      // 某些环境不支持参数对象，回退到无参调用。
    }
  }
  try {
    range.scrollIntoView();
  } catch {
    /* 无布局环境（如 Node 测试）下忽略 */
  }
}
