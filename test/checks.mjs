// test/checks.mjs — 任务要求的三组真实实现检查：normal / counterexample / recovery。
//
// 运行入口：node task_support/run-checks.mjs
// 本文件零第三方依赖：直接导入浏览器与应用共用的真实核心
//   - ../web/search-core.js  投影 / 文本流模型 / 不重叠匹配 / 代际守卫
//   - ../web/dom-walker.js   真实 DOM 线性化规则（块边界换行、display:none 剪枝等）
// 为在 Node 中驱动遍历器，下面用一个极小的 DOM 替身（nodeType/tagName/childNodes/
// data + 可注入 getComputedStyle）表示 materials/cases.json 中给出的 HTML 树；
// 遍历与匹配代码本身就是浏览器里运行的同一份实现。
// 所有重音字符一律用 Unicode 转义书写，避免预组合/分解形式混淆：
//   é = e+ acute（预组合 é）；́ = 组合尖重音；Ü = Ü；Ω = Ω。

import { readFileSync } from 'node:fs';
import {
  buildTextModel,
  findMatches,
  projectGrapheme,
  projectString,
  createGeneration,
} from '../web/search-core.js';
import { collectPieces } from '../web/dom-walker.js';

const here = new URL('.', import.meta.url);

const E_ACUTE = 'é'; // U+00E9 预组合
const E_COMBINING = 'é'; // 基字 e + U+0301 组合尖重音（分解）
const CAFE_PRE = 'café'; // c a f + é(U+00E9)
const CAFE_DECOMP = 'café'; // c a f e + U+0301
const ZURICH = 'ZÜRICH'; // Z + Ü(U+00DC) + R I C H
const OMEGA = 'Ω'; // U+03A9（非 ASCII 大写）
const COMBINING_ACUTE = '́';

// ------------------------------------------------------------ 极小 DOM 替身

function textNode(data) {
  return { nodeType: 3, data, childNodes: [] };
}

const BLOCK_TAGS = new Set([
  'P', 'DIV', 'H1', 'H2', 'H3', 'UL', 'OL', 'LI', 'TABLE', 'TR', 'TD', 'TH',
  'SECTION', 'ARTICLE', 'BLOCKQUOTE', 'PRE', 'HEADER', 'FOOTER', 'NAV', 'MAIN',
]);

function element(tag, children = [], { display = null } = {}) {
  const el = {
    nodeType: 1,
    tagName: tag.toUpperCase(),
    childNodes: Array.isArray(children) ? children : [children],
  };
  el._display = display;
  return el;
}

/** 模拟浏览器 getComputedStyle：默认按标签给出块/行内 display，元素可显式覆盖。 */
function fakeGetComputedStyle(el) {
  return {
    get display() {
      if (el._display) return el._display;
      if (el.tagName === 'BR') return 'inline';
      return BLOCK_TAGS.has(el.tagName) ? 'block' : 'inline';
    },
  };
}

function modelOf(rootChildren) {
  const root = element('ROOT', rootChildren);
  const pieces = collectPieces(root, { getComputedStyle: fakeGetComputedStyle });
  return buildTextModel(pieces);
}

// 读取材料清单，确认三组用例与任务材料一致。
const casesDoc = JSON.parse(
  readFileSync(new URL('../materials/cases.json', here), 'utf8'),
);

// ------------------------------------------------------------ normal

const normal = {
  name: 'normal',
  async run(c) {
    c.equal(
      casesDoc.cases.map((x) => x.name).sort(),
      ['counterexample', 'normal', 'recovery'],
      'materials/cases.json 必须包含三组用例',
    );

    // 材料 normal 用例原样树：<p>ca<strong>fé</strong></p>（é = U+00E9 预组合）。
    const caNode = textNode('ca');
    const fePreNode = textNode(`f${E_ACUTE}`); // "fé"
    const strong = element('STRONG', [fePreNode]);
    const p = element('P', [caNode, strong]);
    const model = modelOf([p]);

    // 投影规则的逐簇单元断言。
    c.equal(projectString('CAFE'), 'cafe', 'CAFE 投影为 cafe（ASCII 大写转小写）');
    c.equal(projectGrapheme(E_ACUTE), 'e', '预组合 é(U+00E9) 经 NFD+去 M 投影为 e');
    c.equal(projectGrapheme(E_COMBINING), 'e', '分解形式 e+U+0301 投影为 e');
    c.equal(projectString(`CAF${E_ACUTE}`), 'cafe', 'CAFÉ 整体投影为 cafe');
    c.equal(projectString(OMEGA), OMEGA, '非 ASCII 大写 Ω 不做小写化（只处理 ASCII A-Z）');
    c.equal(projectString(ZURICH), 'zurich', 'ZÜRICH 投影为 zurich（Ü 经 NFD 分解去标记后 ASCII 小写）');

    const result = findMatches(model, 'CAFE');
    c.equal(result.queryProjection, 'cafe', '查询 CAFE 的投影是 cafe');
    c.equal(result.matches.length, 1, 'normal：CAFE 在 ca+strong(fé) 树中恰好一个结果');

    const m = result.matches[0];
    const original = model.raw.slice(m.rawStart, m.rawEnd);
    c.equal(original, CAFE_PRE, '映回原文必须复制出完整原文 café（保留重音）');

    // 末个命中簇就是带重音的完整字素簇，而不是只命中 e。
    const lastCluster = model.clusters[m.cLast];
    c.equal(lastCluster.segment, E_ACUTE, '末字素簇原文为 é(U+00E9)（含重音的完整簇）');
    c.equal(lastCluster.rawEnd - lastCluster.rawStart, 1, '预组合 é 在 raw 中占 1 个 UTF-16 码元');

    // 映射跨文本节点边界：起点在 "ca" 文本节点，终点在 strong 内 "fé" 文本节点。
    c.ok(model.unitPoint[m.rawStart].ref === caNode, '匹配起点映射到普通文本节点 ca');
    c.ok(model.unitPoint[m.rawEnd - 1].ref === fePreNode, '匹配终点映射到 strong 内文本节点 fé');
    c.equal(model.unitPoint[m.rawEnd - 1].offset, 1, '终点码元 é 在节点 data "fé" 中的偏移为 1');

    // 分解重音变体：<p>ca<strong>fe&#769;</strong></p> -> 文本 cafe + U+0301。
    const combiningNode = textNode(`f${E_COMBINING}`); // f=0 e=1 U+0301=2
    const strong2 = element('STRONG', [combiningNode]);
    const p2 = element('P', [textNode('ca'), strong2]);
    const model2 = modelOf([p2]);
    const r2 = findMatches(model2, 'cafe');
    c.equal(r2.matches.length, 1, '分解形式 cafe+组合重音 同样命中一个结果');
    const m2 = r2.matches[0];
    c.equal(model2.raw.slice(m2.rawStart, m2.rawEnd), CAFE_DECOMP, '原文区间覆盖 e 与组合重音 U+0301');
    const last2 = model2.clusters[m2.cLast];
    c.equal(last2.segment, E_COMBINING, 'Segmenter 把 e+U+0301 判为同一个字素簇');
    c.equal(last2.rawEnd - last2.rawStart, 2, '该完整簇覆盖 2 个 UTF-16 码元（基字 + 组合符）');
    const combiningPoint = model2.unitPoint[m2.rawEnd - 1];
    c.ok(
      combiningPoint.ref === combiningNode && combiningPoint.offset === 2,
      '组合重音标点映射回同一文本节点中 U+0301 的偏移 2',
    );

    // 非重叠贪心："aaa" 查 "aa" 只取最左一个不重叠结果；"aaaa" 取两个。
    const overlapModel = buildTextModel([{ kind: 'text', value: 'aaaa', ref: textNode('aaaa') }]);
    c.equal(findMatches(overlapModel, 'aa').matches.length, 2, '投影匹配从左到右取不重叠结果');
    const overlapModel1 = buildTextModel([{ kind: 'text', value: 'aaa', ref: textNode('aaa') }]);
    c.equal(findMatches(overlapModel1, 'aa').matches.length, 1, '重叠区间不重复取');

    // 查询投影为空时返回空结果，且不产生零宽匹配/循环。
    const emptyQ = findMatches(model, COMBINING_ACUTE);
    c.equal(emptyQ.queryProjection.length, 0, '纯组合标记查询投影为空');
    c.equal(emptyQ.matches.length, 0, '空投影查询返回空结果');
    c.equal(findMatches(model, '').matches.length, 0, '空查询返回空结果');
  },
};

// ------------------------------------------------------------ counterexample

const counterexample = {
  name: 'counterexample',
  async run(c) {
    // 材料 counterexample 原样树：<p>ab</p><p>cd</p>。
    const abNode = textNode('ab');
    const cdNode = textNode('cd');
    const p1 = element('P', [abNode]);
    const p2 = element('P', [cdNode]);
    const model = modelOf([p1, p2]);

    // 块边界插入换行：raw 中 ab 与 cd 之间必须存在 '\n'。
    const abAt = model.raw.indexOf('ab');
    const cdAt = model.raw.indexOf('cd');
    c.ok(abAt !== -1 && cdAt > abAt, '线性流包含 ab 与 cd');
    const between = model.raw.slice(abAt + 2, cdAt);
    c.ok(between.includes('\n'), `块边界必须插入换行，实际间隔=${JSON.stringify(between)}`);
    c.equal(model.projection.includes('abcd'), false, '投影不得把块边界换行删除后拼成 abcd');

    const result = findMatches(model, 'abcd');
    c.equal(result.matches.length, 0, 'counterexample：跨块查询 abcd 必须无结果');

    // 正向对照：块内单词仍可命中。
    c.equal(findMatches(model, 'ab').matches.length, 1, '块内 ab 正常命中');
    c.equal(findMatches(model, 'cd').matches.length, 1, '块内 cd 正常命中');

    // display:none 子树在遍历时整体剪枝：隐藏段落里的词不进入模型。
    const hiddenText = textNode('HiddenWord 隐身词');
    const hiddenP = element('P', [hiddenText], { display: 'none' });
    const visibleP = element('P', [textNode('VisibleWord 可见词')]);
    const modelHidden = modelOf([visibleP, hiddenP]);
    c.equal(modelHidden.raw.includes('HiddenWord'), false, 'display:none 子树文本不进入线性流');
    c.equal(modelHidden.raw.includes('隐身词'), false, 'display:none 子树中的中文同样不搜索');
    c.equal(modelHidden.raw.includes('VisibleWord'), true, '可见子树文本正常进入线性流');
    c.equal(findMatches(modelHidden, 'HiddenWord').matches.length, 0, '隐藏子树中的关键词无结果');
    c.equal(findMatches(modelHidden, 'VisibleWord').matches.length, 1, '可见关键词有结果');

    // 跳过脚本/样式/表单控件。
    const scriptEl = element('SCRIPT', [textNode('ScriptKeyword')]);
    const styleEl = element('STYLE', [textNode('StyleKeyword')]);
    const inputEl = element('INPUT', []);
    inputEl.value = 'InputValueKeyword'; // 表单值不属于文本节点，遍历时整标签跳过
    const bodyP = element('P', [textNode('BodyKeyword')]);
    const modelSkip = modelOf([scriptEl, styleEl, inputEl, bodyP]);
    c.equal(modelSkip.raw.includes('ScriptKeyword'), false, '不搜索 script 内容');
    c.equal(modelSkip.raw.includes('StyleKeyword'), false, '不搜索 style 内容');
    c.equal(modelSkip.raw.includes('InputValueKeyword'), false, '不搜索表单输入值');
    c.equal(findMatches(modelSkip, 'BodyKeyword').matches.length, 1, '受控正文正常搜索');

    // 行内标签不打断：<p>ab<strong>cd</strong></p> 中 "abcd" 可跨标签命中。
    const inlineModel = modelOf([element('P', [textNode('ab'), element('STRONG', [textNode('cd')])])]);
    const inlineResult = findMatches(inlineModel, 'abcd');
    c.equal(inlineResult.matches.length, 1, '行内 strong 不打断匹配');
    c.equal(
      inlineModel.raw.slice(inlineResult.matches[0].rawStart, inlineResult.matches[0].rawEnd),
      'abcd',
      '跨行内标签映回原文为 abcd',
    );
  },
};

// ------------------------------------------------------------ recovery

const recovery = {
  name: 'recovery',
  async run(c) {
    // 对应材料 recovery 输入 { request_document: 'v1', current_document: 'v2' }。
    // v1 是先请求、迟到响应的旧文档（含 LateTerm）；v2 是用户当前所在新文档。
    const v1Model = modelOf([
      element('P', [textNode('v1 manual '), element('STRONG', [textNode('LateTerm')])]),
    ]);
    const v2Model = modelOf([
      element('P', [textNode('v2 current page '), element('STRONG', [textNode('NewTerm')])]),
    ]);

    const v1Search = findMatches(v1Model, 'LateTerm');
    const v2SearchForSameQuery = findMatches(v2Model, 'LateTerm');
    c.equal(v1Search.matches.length, 1, 'v1 文档自身包含 LateTerm（旧结果本可命中）');
    c.equal(v2SearchForSameQuery.matches.length, 0, 'v2 新页不含 LateTerm（查询跨文档延续）');

    // 应用 app.js 实际使用的同一代际守卫。
    const session = createGeneration();
    const v1Token = session.next(); // 发起 request_document=v1
    const v2Token = session.next(); // 用户切换，current_document=v2

    /** 模拟 app 的渲染 sink：过期 token 的结果不得绘制。 */
    const painted = [];
    function paint(token, docId, matches) {
      if (session.isStale(token)) return { painted: false };
      painted.push({ docId, count: matches.length });
      return { painted: true };
    }

    // 真实时序：v2 先返回并绘制；v1 后到。
    const v2Paint = paint(v2Token, 'v2', v2SearchForSameQuery.matches);
    const v1Paint = paint(v1Token, 'v1', v1Search.matches);

    c.equal(v2Paint.painted, true, '当前 v2 结果正常绘制');
    c.equal(v1Paint.painted, false, '迟到的 v1 结果被代际守卫丢弃，不画到 v2');
    c.equal(painted.length, 1, '渲染 sink 只被当前页写入一次');
    c.equal(painted[0].docId, 'v2', '唯一绘制的文档是 v2');
    c.equal(painted[0].count, 0, 'v2 绘制的是基于 v2 模型的结果（0 条），不是 v1 的 1 条');
    c.ok(session.isStale(v1Token), 'v1 token 已过期');
    c.ok(!session.isStale(v2Token), 'v2 token 仍为当前代');

    // 搜索代际守卫同样保证迟到搜索不覆盖新页。
    const searchGen = createGeneration();
    const oldRun = searchGen.next();
    const newRun = searchGen.next();
    c.ok(searchGen.isStale(oldRun), '旧搜索 run token 过期');
    c.ok(!searchGen.isStale(newRun), '新搜索 run token 有效');

    // 源码契约：浏览器入口确实使用 CSS Custom Highlight 且执行代际检查。
    const appSrc = readFileSync(new URL('../web/app.js', here), 'utf8');
    c.ok(appSrc.includes('CSS.highlights.set'), 'app.js 通过 CSS.highlights 注册高亮 Range');
    c.ok(appSrc.includes('new Highlight('), 'app.js 使用 Highlight 对象而非插入 mark');
    c.ok(appSrc.includes('session.isStale(epoch)'), 'app.js 换文档路径执行代际过期检查');
    const cssSrc = readFileSync(new URL('../web/styles.css', here), 'utf8');
    c.ok(cssSrc.includes('::highlight(manual-search-hits)'), '样式定义了搜索高亮伪元素配色');
  },
};

export const checks = [normal, counterexample, recovery];
