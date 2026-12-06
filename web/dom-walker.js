// dom-walker.js — 把受控手册主体（真实 DOM）线性化为 search-core 的 pieces 流。
//
// 规则（materials/requirements.md）：
//   - 只处理手册主体；不搜索 script/style/template/noscript 与表单控件值；
//   - 行内标签不打断文本流：相邻文本节点直接拼接，再由核心分字素簇；
//   - 块边界（块级元素开合、<br>）插入一个 '\n' 标记，使 <p>ab</p><p>cd</p>
//     的投影成为 "ab\n\ncd"，"abcd" 不会跨块命中；
//   - getComputedStyle display:none 的子树整体跳过（含 hidden 属性、
//     内联 display:none、样式表 .is-hidden 等所有来源）。

// DOM 节点类型常量（与浏览器 Node 常量一致；写成数值以便同一份遍历器在 Node 测试中运行）。
const TEXT_NODE = 3;
const ELEMENT_NODE = 1;

const SKIP_TAGS = new Set([
  'SCRIPT', 'STYLE', 'TEMPLATE', 'NOSCRIPT',
  'INPUT', 'TEXTAREA', 'SELECT', 'OPTION', 'OPTGROUP',
  'HEAD', 'META', 'LINK', 'TITLE',
]);

const BLOCK_TAGS = new Set([
  'ADDRESS', 'ARTICLE', 'ASIDE', 'BLOCKQUOTE', 'DD', 'DIV', 'DL', 'DT',
  'FIELDSET', 'FIGCAPTION', 'FIGURE', 'FORM', 'H1', 'H2', 'H3', 'H4', 'H5',
  'H6', 'HEADER', 'HR', 'LI', 'MAIN', 'MENU', 'NAV', 'OL', 'P', 'PRE',
  'SECTION', 'TABLE', 'TBODY', 'TFOOT', 'TD', 'TH', 'THEAD', 'TR', 'UL',
  'DETAILS', 'SUMMARY',
]);

// 计算样式中按块级盒子处理的 display 值（即使作者把 span 设成 display:block）。
const BLOCK_DISPLAY = new Set([
  'block', 'list-item', 'table', 'table-row', 'table-cell', 'table-caption',
  'table-header-group', 'table-footer-group', 'table-row-group',
  'table-column-group', 'table-column', 'flex', 'grid',
]);

/**
 * @param {Element} root 手册主体根节点
 * @param {{getComputedStyle?: (el: Element) => CSSStyleDeclaration}} [env]
 *        可注入 getComputedStyle（Node 测试用替身）；浏览器默认走全局。
 * @returns {Array<{kind:'text', value:string, ref:Text}|{kind:'break'}>}
 */
export function collectPieces(root, env) {
  const gcs = env?.getComputedStyle ?? globalThis.getComputedStyle;
  /** @type {Array<{kind:'text', value:string, ref:Text}|{kind:'break'}>} */
  const pieces = [];
  const pushBreak = () => pieces.push({ kind: 'break' });

  const walk = (node) => {
    const children = node.childNodes;
    for (let i = 0; i < children.length; i += 1) {
      const child = children[i];

      if (child.nodeType === TEXT_NODE) {
        const data = child.data;
        if (data.length > 0) pieces.push({ kind: 'text', value: data, ref: child });
        continue;
      }

      if (child.nodeType !== ELEMENT_NODE) continue;

      const el = /** @type {Element} */ (child);
      const tag = el.tagName;

      if (SKIP_TAGS.has(tag)) continue;

      const display = gcs ? gcs(el).display : '';
      if (display === 'none') continue; // display:none 子树不搜索

      if (tag === 'BR') {
        pushBreak();
        continue;
      }

      const isBlock = BLOCK_TAGS.has(tag) || BLOCK_DISPLAY.has(display);
      if (isBlock) pushBreak();
      walk(el);
      if (isBlock) pushBreak();
    }
  };

  walk(root);
  return pieces;
}
