// search-core.mjs — 手册查找的纯逻辑核心，不依赖 DOM。
//
// 投影定义（与 materials/requirements.md 一致）：
//   1. 以浏览器 Intl.Segmenter(granularity: 'grapheme') 切出字素簇；
//   2. 对每个字素簇做 NFD 规范化；
//   3. 去掉 Unicode 组合标记（属性 M，含 Mn/Mc/Me）；
//   4. 只把 ASCII 大写字母 A-Z 改成小写（非 ASCII 大写保持原样）。
// 原文与原始字素簇始终保留；匹配在投影串上按从左到右取不重叠结果，
// 映回 token 序列时向外扩展到所有相交的完整字素簇。
//
// 该模块同时被浏览器端（reader.mjs / app.js）和 test/checks.mjs 使用，
// 因此可以在 Node 下直接对真实实现做断言。

const MARK_RE = /\p{M}/gu;
const ASCII_UPPER_RE = /[A-Z]/g;

function createGraphemeSegmenter() {
  const Ctor = globalThis.Intl && globalThis.Intl.Segmenter;
  if (!Ctor) return null;
  // grapheme 粒度的边界由 UAX #29 定义，与语言无关；zh-Hans 是受控手册的主语言。
  try {
    return new Ctor('zh-Hans', { granularity: 'grapheme' });
  } catch {
    try {
      return new Ctor('en', { granularity: 'grapheme' });
    } catch {
      return null;
    }
  }
}

const segmenter = createGraphemeSegmenter();

// 极简兜底切分：仅在没有 Intl.Segmenter 的极旧环境使用。
// 现代浏览器与 Node 16+ 都走 Intl.Segmenter 主路径。
function fallbackGraphemes(text) {
  const out = [];
  let clusterStart = 0;
  let cluster = '';
  let i = 0;
  const isMark = (cp) => {
    try { return /\p{M}/u.test(String.fromCodePoint(cp)); } catch { return false; }
  };
  while (i < text.length) {
    const cp = text.codePointAt(i);
    const ch = String.fromCodePoint(cp);
    const utf16Len = ch.length;
    if (cluster === '') {
      clusterStart = i;
      cluster = ch;
    } else if (isMark(cp) || cp === 0x200D || (cp >= 0x1F1E6 && cp <= 0x1F1FF)) {
      // 组合标记、ZWJ 连接、区域指示符对继续并入当前簇。
      cluster += ch;
    } else {
      out.push({ text: cluster, start: clusterStart, end: clusterStart + cluster.length });
      cluster = ch;
      clusterStart = i;
    }
    i += utf16Len;
  }
  if (cluster !== '') out.push({ text: cluster, start: clusterStart, end: clusterStart + cluster.length });
  return out;
}

// 把一段原文切成字素簇，返回 UTF-16 偏移区间（Text node 的 data 偏移口径）。
export function splitGraphemes(text) {
  if (segmenter) {
    const out = [];
    for (const part of segmenter.segment(text)) {
      out.push({ text: part.segment, start: part.index, end: part.index + part.segment.length });
    }
    return out;
  }
  return fallbackGraphemes(text);
}

// 单个字素簇 -> 投影串。注意顺序严格为 NFD -> 去 M 标记 -> ASCII 小写。
export function projectCluster(cluster) {
  return cluster
    .normalize('NFD')
    .replace(MARK_RE, '')
    .replace(ASCII_UPPER_RE, (ch) => ch.toLowerCase());
}

// 任意查询串 -> 同一投影规则后的字符串。
export function projectText(text) {
  if (typeof text !== 'string') return '';
  return splitGraphemes(text)
    .map((g) => projectCluster(g.text))
    .join('');
}

// 世代守卫：异步换文档 / 迟到搜索用它判定结果是否仍属于当前页面。
// 每次切换文档 bump() 获得新 token；迟到的异步回调持有旧 token，
// isCurrent(oldToken) 为 false，不得再绘制。
export function createEpoch(initial = 0) {
  let current = initial;
  return {
    bump() {
      current += 1;
      return current;
    },
    get value() {
      return current;
    },
    isCurrent(token) {
      return Number.isInteger(token) && token === current;
    },
  };
}

// 在 token 序列上执行投影匹配。
//
// tokens 由 DOM 扫描器构造，每项形如：
//   { kind: 'g',  text: 原字素簇, proj: 投影簇, node, start, end }
//   { kind: 'nl', proj: '\n' }              // 块边界插入的换行
// 本函数只依赖 proj 字段（DOM 引用原样保留在 token 上供映回使用）。
//
// 返回 hits：{ projStart, projEnd, tokenStart, tokenEnd }，
// token 区间已向外扩展到与投影匹配区间相交的每个完整字素簇 token。
export function findTokenMatches(tokens, query) {
  const queryProjection = projectText(query);
  // 查询投影为空（例如只输入组合标记）时返回空结果：
  // 不产生零宽匹配，也不进入 indexOf 死循环。
  if (queryProjection.length === 0) return [];

  let projection = '';
  const spans = new Array(tokens.length);
  for (let i = 0; i < tokens.length; i += 1) {
    const piece = tokens[i].proj ?? '';
    spans[i] = [projection.length, projection.length + piece.length];
    projection += piece;
  }

  const hits = [];
  let searchFrom = 0;
  let pos;
  // 从左到右；每次命中后从匹配结尾继续，取不重叠结果。
  while ((pos = projection.indexOf(queryProjection, searchFrom)) !== -1) {
    const end = pos + queryProjection.length;

    // 映回原文：凡投影跨度与 [pos, end) 相交的 token 都纳入，
    // 于是一个投影字符可能来自多字符投影簇（如 Ǆ -> dz），
    // 或匹配边界落在多字符投影簇内部时，都会覆盖整个原字素簇。
    let tokenStart = -1;
    let tokenEnd = -1;
    for (let i = 0; i < tokens.length; i += 1) {
      const [spanStart, spanEnd] = spans[i];
      if (spanStart < end && spanEnd > pos) {
        if (tokenStart === -1) tokenStart = i;
        tokenEnd = i;
      }
    }
    // 理论上 indexOf 命中必然落在某个 token 的投影内；防御性跳过空映射。
    if (tokenStart !== -1) {
      hits.push({ projStart: pos, projEnd: end, tokenStart, tokenEnd });
    }
    searchFrom = end;
  }
  return hits;
}

// 把命中的 token 区间规划成“同一 Text 节点内的连续片段”包装计划。
// 跨 inline 标签的一次命中会产生多个 segment（每个真实文本节点一段；
// 一个跨 Text 节点的字素簇也会按 parts 拆成多段），它们共享同一个 rid，
// 渲染为同组 mark；点击时再合并成一个真实 Range。
//
// 返回按文档顺序排列的 segments：
//   { rid, node, start, end }  （start/end 是相对该 Text node data 的 UTF-16 偏移）
export function planWrapSegments(tokens, hits) {
  const segments = [];
  hits.forEach((hit, rid) => {
    const raw = [];
    for (let i = hit.tokenStart; i <= hit.tokenEnd; i += 1) {
      const tok = tokens[i];
      if (tok.kind !== 'g') continue;
      const parts = tok.parts
        || (tok.node && typeof tok.start === 'number'
          ? [{ node: tok.node, start: tok.start, end: tok.end }]
          : []);
      for (const part of parts) {
        if (part.node && typeof part.start === 'number' && part.end > part.start) {
          raw.push({ rid, node: part.node, start: part.start, end: part.end });
        }
      }
    }
    // 同一 rid 下，同一 Text 节点内相邻的簇片段合并为一次包装。
    for (const seg of raw) {
      const last = segments[segments.length - 1];
      if (last && last.rid === rid && last.node === seg.node && last.end === seg.start) {
        last.end = seg.end;
      } else {
        segments.push({ ...seg });
      }
    }
  });
  return segments;
}

// 命中区间对应的原文拼接（完整原字素，不做任何标准化）。
export function originalHitText(tokens, hit) {
  let out = '';
  for (let i = hit.tokenStart; i <= hit.tokenEnd; i += 1) {
    const tok = tokens[i];
    if (tok.kind === 'g') out += tok.text;
    else if (tok.kind === 'nl') out += '\n';
  }
  return out;
}

// 构造结果列表用的原文片段（带上下文），返回匹配在片段中的偏移，
// 供 UI 用真实文本节点 + <mark> 渲染，绝不显示标准化后的内容。
export function snippetView(tokens, hit, radiusClusters = 14) {
  const first = Math.max(0, hit.tokenStart - radiusClusters);
  const last = Math.min(tokens.length - 1, hit.tokenEnd + radiusClusters);
  let text = '';
  let matchStart = -1;
  let matchEnd = -1;
  for (let i = first; i <= last; i += 1) {
    const tok = tokens[i];
    const piece = tok.kind === 'nl' ? ' ' : tok.text;
    if (i === hit.tokenStart) matchStart = text.length;
    text += piece;
    if (i === hit.tokenEnd) matchEnd = text.length;
  }
  const leadingEllipsis = first > 0;
  const trailingEllipsis = last < tokens.length - 1;
  const prefix = leadingEllipsis ? '…' : '';
  const suffix = trailingEllipsis ? '…' : '';
  return {
    text: prefix + text + suffix,
    matchStart: matchStart === -1 ? 0 : matchStart + prefix.length,
    matchEnd: matchEnd === -1 ? 0 : matchEnd + prefix.length,
  };
}
