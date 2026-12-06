// search-core.js — 手册查找的纯逻辑核心（无 DOM 依赖，浏览器与 Node 测试共用）。
//
// 投影定义（与 materials/requirements.md 一致）：
//   1. 以 Intl.Segmenter granularity=grapheme 切出字素簇；
//   2. 每个字素簇做 NFD 规范化；
//   3. 去掉 Unicode 属性 M（\p{M}，即结合标记，含 Mn/Mc/Me）；
//   4. 只把 ASCII 大写 A-Z 改成小写（不做 locale 大小写折叠）。
// 原文（raw）始终保留不动；匹配在投影串上从左到右取不重叠结果，
// 映回原文时覆盖命中区间涉及的全部完整字素簇。

const segmenter = new Intl.Segmenter('en', { granularity: 'grapheme' });

/**
 * 把单个字素簇映射为投影字符串。
 * @param {string} cluster 一个完整字素簇（可能含基字 + 多个组合标记）
 * @returns {string}
 */
export function projectGrapheme(cluster) {
  return cluster
    .normalize('NFD')
    .replace(/\p{M}/gu, '')
    .replace(/[A-Z]/g, (ch) => ch.toLowerCase());
}

/**
 * 对任意查询/文本做相同投影：先按字素簇切分再逐簇投影后拼接。
 * @param {string} text
 * @returns {string}
 */
export function projectString(text) {
  let out = '';
  for (const seg of segmenter.segment(String(text ?? ''))) {
    out += projectGrapheme(seg.segment);
  }
  return out;
}

/**
 * 由有序“文本片 / 块边界”构造线性文本模型。
 *
 * pieces 按文档顺序给出：
 *   { kind: 'text', value: string, ref: unknown }  一个可见文本节点的完整 data，
 *                                                  ref 为宿主文本节点（浏览器）或测试替身；
 *   { kind: 'break' }                             块边界，线性流中插入一个 '\n'。
 *
 * 注意：行内标签不产生 break，因此相邻文本节点会先拼接成同一文本流再分字素簇，
 * 不会在 text 节点边界拆开组合符。
 *
 * @param {Array<{kind:'text', value:string, ref?:unknown}|{kind:'break'}>} pieces
 */
export function buildTextModel(pieces) {
  /** @type {Array<{ref:unknown, offset:number}|{break:true}>} 每个 raw UTF-16 码元对应的源点 */
  const unitPoint = [];
  let raw = '';

  for (const piece of pieces) {
    if (piece.kind === 'break') {
      raw += '\n';
      unitPoint.push({ break: true });
      continue;
    }
    const value = piece.value;
    for (let i = 0; i < value.length; i += 1) {
      unitPoint.push({ ref: piece.ref ?? null, offset: i });
    }
    raw += value;
  }

  /** @type {Array<{rawStart:number, rawEnd:number, projStart:number, projEnd:number, projection:string, segment:string}>} */
  const clusters = [];
  /** @type {number[]} 每个 projection UTF-16 码元所属的簇下标 */
  const projUnitCluster = [];
  let projection = '';

  for (const seg of segmenter.segment(raw)) {
    const index = clusters.length;
    const projected = projectGrapheme(seg.segment);
    const projStart = projection.length;
    for (let i = 0; i < projected.length; i += 1) projUnitCluster.push(index);
    clusters.push({
      rawStart: seg.index,
      rawEnd: seg.index + seg.segment.length,
      projStart,
      projEnd: projStart + projected.length,
      projection: projected,
      segment: seg.segment,
    });
    projection += projected;
  }

  return { raw, projection, clusters, unitPoint, projUnitCluster };
}

/**
 * 在模型投影上做从左到右、不重叠的字面量子串匹配。
 * 查询先经过同一投影；投影为空时返回空结果（不产生零宽匹配或死循环）。
 *
 * @returns {{queryProjection:string, matches: Array<{
 *   pStart:number, pEnd:number, cFirst:number, cLast:number,
 *   rawStart:number, rawEnd:number
 * }>}}
 */
export function findMatches(model, query) {
  const queryProjection = projectString(query);
  if (queryProjection.length === 0) {
    return { queryProjection, matches: [] };
  }

  const qLen = queryProjection.length;
  const matches = [];
  let from = 0;

  while (from + qLen <= model.projection.length) {
    const at = model.projection.indexOf(queryProjection, from);
    if (at === -1) break;

    const pEnd = at + qLen;
    const cFirst = model.projUnitCluster[at];
    const cLast = model.projUnitCluster[pEnd - 1];
    matches.push({
      pStart: at,
      pEnd,
      cFirst,
      cLast,
      // 映回原文：覆盖首/末命中簇的完整 raw 区间（含全部组合标记）。
      rawStart: model.clusters[cFirst].rawStart,
      rawEnd: model.clusters[cLast].rawEnd,
    });

    // 不重叠：下一次从本次投影终点继续。
    from = pEnd;
  }

  return { queryProjection, matches };
}

/**
 * 把一个匹配映射为两端的文本源点（供 DOM 层构造真实 Range）。
 * 正常匹配不会跨越插入的块换行；若边界落在 break 码元上则返回 null。
 */
export function getMatchPoints(model, match) {
  const startPoint = model.unitPoint[match.rawStart];
  const endPoint = model.unitPoint[match.rawEnd - 1];
  if (!startPoint || !endPoint || startPoint.break || endPoint.break) return null;
  return { start: startPoint, end: endPoint };
}

/**
 * 轻量代际守卫：异步换文档 / 迟到搜索用它判定结果是否仍属于当前页。
 * app.js 与 test/checks.mjs 的 recovery 组共用同一份实现。
 */
export function createGeneration() {
  let current = 0;
  return {
    /** 开启新一代（换文档 / 新一轮搜索），返回该代 token */
    next() {
      current += 1;
      return current;
    },
    get current() {
      return current;
    },
    isStale(token) {
      return token !== current;
    },
  };
}
