// engine.mjs — 双窗格对照的纯核心：组内比例投影 + 对应表校验。
// 不依赖 DOM，浏览器（app.js）与 Node 检查（test/checks.mjs）共用本文件，
// 保证 checks 调用的就是应用使用的同一套实现。
//
// 规则（materials/requirements.md）：
//  - 每组左右可含多块，按文档顺序递增，组间不得交叉，块不跨组共享；
//  - 比例 = 主窗格顶部在组内的像素偏移 / 该侧“当前可见块”总高；
//  - 目标偏移 = 同一比例 × 目标侧可见块总高，并夹到组范围；
//  - 折叠块高度按 0 计；目标组总高为 0 时不移动并给出“无可见对照”；
//  - 未进入任何组的块 / 空侧组：保持目标位置，显示“无对照”，绝不按相似度跳转。

export const EPS = 0.5;

export function clamp(v, min, max) {
  if (Number.isNaN(v)) return min;
  return Math.min(max, Math.max(min, v));
}

/** 可见块总高；折叠/缺失块以 0 计，负数与非数按 0 处理。 */
export function sumHeights(heights) {
  return (heights || []).reduce((acc, h) => acc + (Number.isFinite(h) && h > 0 ? h : 0), 0);
}

/**
 * 在块高序列中定位偏移量落在第几块、块内多少像素。
 * 偏移恰好落在边界时归入后一块；等于总高时归入最后一块（块内 = 块高）。
 */
export function locateBlock(heights, offset) {
  const total = sumHeights(heights);
  if (total <= 0) return { index: -1, within: 0, total: 0 };
  const o = clamp(offset, 0, total);
  let acc = 0;
  for (let i = 0; i < heights.length; i += 1) {
    const h = Number.isFinite(heights[i]) && heights[i] > 0 ? heights[i] : 0;
    if (o <= acc + h || i === heights.length - 1) {
      return { index: i, within: clamp(o - acc, 0, h), total };
    }
    acc += h;
  }
  const last = heights.length - 1;
  return { index: last, within: Math.max(0, heights[last] || 0), total };
}

/**
 * 组内比例投影（与 cases.json normal 用例同一函数）。
 *
 * @param {number} sourceOffset 主窗格顶部相对源组块栈的像素偏移
 * @param {number[]} sourceHeights 源组各块当前真实高度（折叠为 0）
 * @param {number[]} targetHeights 目标组各块当前真实高度（折叠为 0）
 * @returns {{ok:boolean, reason?:string, ratio:number, sourceTotal:number,
 *           targetTotal:number, targetOffset:number, targetBlockIndex:number, withinBlock:number}}
 */
export function projectGroupRatio({ sourceOffset, sourceHeights, targetHeights }) {
  const sourceTotal = sumHeights(sourceHeights);
  const targetTotal = sumHeights(targetHeights);
  if (sourceTotal <= 0) {
    return { ok: false, reason: 'source-empty', ratio: 0, sourceTotal, targetTotal,
      targetOffset: 0, targetBlockIndex: -1, withinBlock: 0 };
  }
  const ratio = clamp((Number.isFinite(sourceOffset) ? sourceOffset : 0) / sourceTotal, 0, 1);
  if (targetTotal <= 0) {
    return { ok: false, reason: 'target-empty', ratio, sourceTotal, targetTotal,
      targetOffset: 0, targetBlockIndex: -1, withinBlock: 0 };
  }
  const targetOffset = clamp(ratio * targetTotal, 0, targetTotal);
  const loc = locateBlock(targetHeights, targetOffset);
  return {
    ok: true, ratio, sourceTotal, targetTotal, targetOffset,
    targetBlockIndex: loc.index, withinBlock: loc.within,
  };
}

/**
 * 把视口顶部 y 映射到组内“块高坐标”：
 * 找到 y 所在的成员块，返回累计块高 + 块内偏移。
 * 折叠成员（height=0）的占位条不参与高度坐标，等价于折叠块不占高度。
 */
export function stackOffsetAt(group, y) {
  const members = group.members || [];
  if (!members.length) return 0;
  let idx = 0;
  for (let i = 0; i < members.length; i += 1) {
    if (y + EPS >= (members[i].top ?? 0)) idx = i;
    else break;
  }
  const m = members[idx] || {};
  const before = members
    .slice(0, idx)
    .reduce((s, x) => s + (Number.isFinite(x.height) && x.height > 0 ? x.height : 0), 0);
  const h = Number.isFinite(m.height) && m.height > 0 ? m.height : 0;
  const within = clamp(y - (m.top ?? 0), 0, h);
  return before + within;
}

/**
 * 主导窗格在 scrollTop=y 时的完整投影决策。app.js 用真实 DOM 测量构造
 * source/target 两个 PaneLayout 后调用本函数；test/checks.mjs 用合成布局调用。
 *
 * PaneLayout: { paneId, maxScroll, groups: GroupGeom[] }
 * GroupGeom: { id, members: MemberGeom[], heights:number[], start, end }
 * MemberGeom: { id, top, height, visible }
 *
 * 决策：
 *  - 顶部不在任何对应组跨度内（未对应段落/未映射区）→ hold + 无对照，目标不动；
 *  - 源组可见总高为 0（全折叠/空侧）→ hold；
 *  - 目标组缺失或可见总高为 0 → hold + “无可见对照”；
 *  - 否则 project：给出目标滚动像素 targetScrollY（用目标块真实 top + 块内偏移）。
 */
export function decideDrive(source, target, y) {
  const sourceY = Number.isFinite(y) ? y : 0;
  const hit = (source.groups || []).find(
    (g) => sourceY >= g.start - EPS && sourceY <= g.end + EPS,
  );
  if (!hit) {
    return { action: 'hold', reason: 'unmatched', notice: '无对照', sourceY, groupId: null };
  }
  const sourceTotal = sumHeights(hit.heights);
  if (sourceTotal <= 0) {
    return {
      action: 'hold', reason: 'source-empty', groupId: hit.id, sourceY,
      notice: '主窗格所在组已全部折叠（折叠块不占高度），不产生投影',
    };
  }
  const targetGroup = (target.groups || []).find((g) => g.id === hit.id);
  if (!targetGroup) {
    return { action: 'hold', reason: 'no-target-group', groupId: hit.id, sourceY, notice: '无对照' };
  }
  const targetTotal = sumHeights(targetGroup.heights);
  if (targetTotal <= 0) {
    return {
      action: 'hold', reason: 'target-empty', groupId: hit.id, sourceY, ratio: null,
      notice: '无可见对照：另一侧该组为空或块已全部折叠，目标保持原位',
    };
  }

  const sourceOffset = stackOffsetAt(hit, sourceY);
  const p = projectGroupRatio({
    sourceOffset,
    sourceHeights: hit.heights,
    targetHeights: targetGroup.heights,
  });
  if (!p.ok) {
    return { action: 'hold', reason: p.reason, groupId: hit.id, sourceY, notice: '无对照' };
  }

  let bi = p.targetBlockIndex;
  let member = targetGroup.members[bi];
  // 落点若恰好落在折叠（0 高）成员上，回退到最近的可见块底部语义。
  if (!member || !(member.height > 0)) {
    let k = bi;
    while (k >= 0 && !(targetGroup.members[k] && targetGroup.members[k].height > 0)) k -= 1;
    if (k < 0) {
      return {
        action: 'hold', reason: 'target-empty', groupId: hit.id, sourceY,
        notice: '无可见对照：目标组没有可见块',
      };
    }
    bi = k;
    member = targetGroup.members[k];
  }
  const within = clamp(p.withinBlock, 0, member.height);
  const maxScroll = Number.isFinite(target.maxScroll) ? target.maxScroll : Infinity;
  const targetScrollY = clamp((member.top ?? 0) + within, 0, maxScroll);

  return {
    action: 'project',
    groupId: hit.id,
    sourceY,
    ratio: p.ratio,
    sourceOffset,
    sourceTotal,
    targetOffset: p.targetOffset,
    targetTotal,
    targetBlockIndex: bi,
    withinBlock: p.withinBlock,
    targetBlockId: member.id,
    targetScrollY,
    sourceHeights: hit.heights,
    targetHeights: targetGroup.heights,
  };
}

/** 构造 blockId -> 文档位置 的索引。docs 为 Document 数组（含 id/blocks）。 */
export function buildDocIndex(docs) {
  const byId = new Map();
  const positions = new Map(); // docId -> Map(blockId -> index)
  for (const doc of docs || []) {
    const pos = new Map();
    (doc.blocks || []).forEach((b, i) => {
      byId.set(b.id, { docId: doc.id, block: b, index: i });
      pos.set(b.id, i);
    });
    positions.set(doc.id, pos);
  }
  return { byId, positions };
}

/**
 * 人工对应表校验（与 Go 端 ValidateMapping 同规则）：
 *  - 组 id 唯一；每组左右不得同时为空；
 *  - 引用块必须存在；块在同一侧不得被多组共享；
 *  - 按 groups 顺序拼接每侧块 id，文档位置必须严格递增（顺序不交叉）。
 * 返回 { ok, errors, groupCount, mappedBlocks }。
 */
export function validateMapping(docs, mapping) {
  const errors = [];
  if (!mapping || typeof mapping !== 'object') {
    return { ok: false, errors: ['对应表不是 JSON 对象'], groupCount: 0, mappedBlocks: 0 };
  }
  const { positions } = buildDocIndex(docs);
  const groups = Array.isArray(mapping.groups) ? mapping.groups : [];
  if (groups.length === 0) errors.push('对应表没有任何组');

  const groupIds = new Set();
  const used = { left: new Set(), right: new Set() };
  let mappedBlocks = 0;

  groups.forEach((g, gi) => {
    const gid = g && g.id ? String(g.id) : `#${gi + 1}`;
    if (!g || typeof g !== 'object') {
      errors.push(`第 ${gi + 1} 组不是对象`);
      return;
    }
    if (!g.id) errors.push(`第 ${gi + 1} 组缺少 id`);
    else if (groupIds.has(g.id)) errors.push(`组 id 重复：${g.id}`);
    groupIds.add(g.id);

    const left = Array.isArray(g.left) ? g.left : [];
    const right = Array.isArray(g.right) ? g.right : [];
    if (left.length === 0 && right.length === 0) {
      errors.push(`组 ${gid} 左右两侧同时为空`);
    }

    for (const side of ['left', 'right']) {
      const ids = side === 'left' ? left : right;
      const docId = side === 'left' ? 'original' : 'rewrite';
      const pos = positions.get(docId) || new Map();
      let prev = -1;
      ids.forEach((bid) => {
        if (typeof bid !== 'string' || !bid) {
          errors.push(`组 ${gid} ${side} 含非法块 id：${JSON.stringify(bid)}`);
          return;
        }
        if (!pos.has(bid)) {
          errors.push(`组 ${gid} 引用了${side === 'left' ? '原文' : '改写版'}中不存在的块：${bid}`);
          return;
        }
        if (used[side].has(bid)) {
          errors.push(`块 ${bid} 在${side === 'left' ? '原文' : '改写版'}中被多个组共享`);
        }
        used[side].add(bid);
        mappedBlocks += 1;
        const p = pos.get(bid);
        if (p <= prev) {
          errors.push(`组 ${gid} 的 ${side} 侧块顺序与文档顺序不一致（${bid} 位置 ${p} ≤ 上一块位置 ${prev}）`);
        }
        prev = p;
      });
    }
  });

  // 跨组不交叉：按表中组顺序拼接每侧位置，必须整体严格递增。
  for (const side of ['left', 'right']) {
    const docId = side === 'left' ? 'original' : 'rewrite';
    const pos = positions.get(docId) || new Map();
    let prevGroupPos = -1;
    groups.forEach((g) => {
      const ids = g && Array.isArray(g[side]) ? g[side] : [];
      ids.forEach((bid) => {
        if (!pos.has(bid)) return;
        const p = pos.get(bid);
        if (p <= prevGroupPos) {
          errors.push(`对应组顺序在${side === 'left' ? '原文' : '改写版'}侧交叉：块 ${bid}（文档位置 ${p}）出现在更靠后的组序中`);
        }
        prevGroupPos = p;
      });
    });
  }

  return { ok: errors.length === 0, errors, groupCount: groups.length, mappedBlocks };
}

/** 建立块 -> 组 的索引，供渲染徽标使用。 */
export function buildMappingIndex(mapping) {
  const groupById = new Map();
  const blockGroup = new Map(); // `${side}:${blockId}` -> groupId
  (mapping?.groups || []).forEach((g) => {
    groupById.set(g.id, g);
    (g.left || []).forEach((id) => blockGroup.set(`left:${id}`, g.id));
    (g.right || []).forEach((id) => blockGroup.set(`right:${id}`, g.id));
  });
  return { groupById, blockGroup };
}
