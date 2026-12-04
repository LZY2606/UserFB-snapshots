// test/checks.mjs — 任务要求的实现检查，由 task_support/run-checks.mjs 加载。
//
// 导出 checks：normal / counterexample / recovery 三组，每组
//   { name, async run(c) }，c.equal / c.ok 由运行器提供（底层是 node:assert）。
//
// 这些检查不使用搜索库或测试替身重写逻辑：
//   - 投影/匹配/世代守卫直接调用 web/search-core.mjs 的真实导出；
//   - DOM 扫描、片段包装、Range、选区偏移调用 web/dom-search.mjs；
//   - 异步换文档与搜索流水线驱动 web/reader.mjs 的 ReaderApp；
//   - DOM 由 jsdom 提供真实实现（splitText / Range / Selection /
//     compareDocumentPosition / getComputedStyle / dataset 均为真实 DOM 行为）；
//   - normal 组还会载入 Go 服务所嵌入的真实手册 HTML 片段做演示断言。
// 浏览器中的人工演示步骤见仓库 README.md。

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { JSDOM } from 'jsdom';

import { ReaderApp } from '../web/reader.mjs';
import * as core from '../web/search-core.mjs';
import * as dom from '../web/dom-search.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');

// 显式码位，避免源码书写时的 NFC/NFD 规范化歧义。
const E_ACUTE_PRECOMPOSED = '\u00E9'; // 预组合 é（U+00E9）
const E_ACUTE_COMBINING = 'e\u0301'; // e + U+0301，一个字素簇
const CAFE_DECOMPOSED = 'cafe\u0301'; // c a f e U+0301
const CAFE_PRECOMPOSED = 'caf\u00E9'; // c a f + 预组合 é(U+00E9)

const casesDoc = JSON.parse(
  fs.readFileSync(path.join(repoRoot, 'materials', 'cases.json'), 'utf8'),
);
const caseByName = Object.fromEntries(casesDoc.cases.map((item) => [item.name, item]));
const indexHtml = fs.readFileSync(path.join(repoRoot, 'web', 'index.html'), 'utf8');

function createHarness({ manuals = [], fetchImpl } = {}) {
  const domWindow = new JSDOM(indexHtml, { url: 'http://127.0.0.1:8080/' });
  const window = domWindow.window;
  const document = window.document;
  const $ = (id) => document.getElementById(id);

  const app = new ReaderApp({
    root: $('article'),
    input: $('search-input'),
    clearBtn: $('search-clear'),
    list: $('result-list'),
    count: $('result-count'),
    status: $('status-bar'),
    stats: $('scan-stats'),
    nav: $('doc-nav'),
    docTitle: $('doc-title'),
    toggleHiddenBtn: $('toggle-hidden'),
    editBtn: $('toggle-edit'),
    reloadBtn: $('reload-doc'),
    prevBtn: $('prev-result'),
    nextBtn: $('next-result'),
    manuals,
    fetchImpl: fetchImpl || (async () => ({ ok: false, status: 500, text: async () => '' })),
    debounceMs: 0,
  });

  return { window, document, $, app };
}

const tick = (ms = 0) => new Promise((resolve) => setTimeout(resolve, ms));

// 统计一个 Range 克隆内容里是否包含指定标签。
function rangeCrossesTag(range, tagName) {
  try {
    const fragment = range.cloneContents();
    return Boolean(fragment.querySelector(tagName));
  } catch {
    return false;
  }
}

export const checks = [
  // ---------------------------------------------------------------- normal
  {
    name: 'normal',
    async run(c) {
      const fixture = caseByName.normal.input; // { html: '<p>ca<strong>fé</strong></p>', query: 'CAFE' }
      // cases.json 中该样例的 é 是组合式 f e U+0301。
      c.ok(fixture.html.includes(E_ACUTE_COMBINING),
        'normal: 材料样例使用 e+组合重音 的原始写法');

      const harness = createHarness();
      const { window, document, $, app } = harness;
      const article = $('article');

      // --- 用 materials/cases.json 的 normal 样例驱动完整 ReaderApp 流水线 ---
      article.innerHTML = fixture.html;
      const searchResult = await app.search(fixture.query);
      c.equal(searchResult.count, 1, 'normal: 查询 CAFE 在 ca<strong>fé</strong> 上应有一个结果');
      c.equal(app.results.length, 1, 'normal: 结果视图模型数量为 1');

      const result = app.results[0];
      // 复制口径 = 真实 DOM Range.toString()，必须是未标准化的原文（保留组合重音）。
      c.equal(result.range.toString(), article.textContent,
        'normal: 真实 Range.toString() 等于原文文本（而非投影 cafe）');
      c.equal(result.original, article.textContent,
        'normal: 映回拼接的原文字符串与正文 textContent 完全一致');
      c.equal(result.original, CAFE_DECOMPOSED,
        'normal: 映回原文恰为 cafe+U+0301');

      // 最后一个参与的完整字素簇必须含重音（NFD 后有 M 属性标记）。
      const originalClusters = core.splitGraphemes(result.original);
      const lastCluster = originalClusters[originalClusters.length - 1].text;
      c.equal(lastCluster, E_ACUTE_COMBINING,
        'normal: 最后字素簇是 e+U+0301 整体，未被拆成 e 与重音');
      c.ok(/\p{M}/u.test(lastCluster.normalize('NFD')),
        'normal: 最后字素簇 NFD 后包含组合标记（重音随簇高亮）');

      // 跨 <p> 与 <strong> 两个文本节点：产生两个共享 rid 的 mark 片段。
      const marks = article.querySelectorAll('mark.search-hit');
      c.equal(marks.length, 2, 'normal: 跨节点命中被包装为两个同 rid 的 mark 片段');
      c.equal(marks[0].getAttribute('data-rid'), '0', 'normal: 第一个片段 rid=0');
      c.equal(marks[1].getAttribute('data-rid'), '0', 'normal: 第二个片段 rid=0');
      c.equal(marks[0].textContent + marks[1].textContent, article.textContent,
        'normal: mark 内文本拼回仍是完整原文');
      c.equal($('result-list').querySelectorAll('button.result-item').length, 1,
        'normal: 侧栏渲染一个结果条目');

      // --- 用户已有文本选区不能因更新高亮被清掉（真实 Selection + 偏移恢复） ---
      const firstText = marks[0].firstChild; // 'ca'
      const secondText = marks[1].firstChild; // 'fé'
      const selection = window.getSelection();
      const userRange = document.createRange();
      userRange.setStart(firstText, 1); // 从 'ca' 的 'a' 开始
      userRange.setEnd(secondText, 1); // 到 'f' 之后 => 选中 'af'
      selection.removeAllRanges();
      selection.addRange(userRange);
      c.equal(selection.toString(), 'af', 'normal: 测试前置：用户选区文本为 af');
      const offsets = dom.captureSelectionOffsets(article, window);
      c.ok(offsets && offsets.start === 1 && offsets.end === 3,
        'normal: 选区换算为正文纯文本偏移 [1,3)');

      await app.search('cafe'); // 触发一轮新高亮重绘
      c.equal(window.getSelection().toString(), 'af',
        'normal: 高亮更新后用户原有选区文本仍为 af，未被清除');

      // 点击结果会把真实 Range 设为选区，复制内容是原字（组合重音原样）。
      app.gotoResult(0);
      c.equal(window.getSelection().toString(), app.results[0].original,
        'normal: 点击结果后选区覆盖完整原文，可复制原字而非标准化内容');

      // --- 显式组合式重音：e + U+0301 必须作为一个完整字素簇一起高亮 ---
      article.innerHTML = `<p>${CAFE_DECOMPOSED}</p>`;
      const decSearch = await app.search('CAFE');
      c.equal(decSearch.count, 1, 'normal: 组合式 cafe+U+0301 被 CAFE 命中');
      const decResult = app.results[0];
      c.equal(decResult.original, CAFE_DECOMPOSED, 'normal: 映回原文保留组合重音码位');
      const decClusters = core.splitGraphemes(decResult.original);
      c.equal(decClusters.length, 4, 'normal: cafe+组合重音切为 4 个字素簇（é 是一个簇）');
      c.equal(decClusters[3].text, E_ACUTE_COMBINING, 'normal: 最后字素簇是 e+U+0301 整体');
      const decMark = article.querySelector('mark.search-hit');
      c.ok(decMark && decMark.textContent === CAFE_DECOMPOSED,
        'normal: 单个 mark 覆盖含组合重音的完整字素序列');

      // --- 预组合形式同样命中，且投影只折叠 ASCII ---
      article.innerHTML = `<p>${CAFE_PRECOMPOSED}</p>`;
      const preSearch = await app.search('CAFE');
      c.equal(preSearch.count, 1, 'normal: 预组合 é 的 café 也被 CAFE 命中');
      c.equal(app.results[0].original, CAFE_PRECOMPOSED, 'normal: 预组合原字保持不动');

      // --- 组合符落在 text 节点边界之外：先拼流再切簇，不拆开 e+U+0301 ---
      article.innerHTML = '<p>caf<strong>e</strong>' + '́</p>';
      const crossNodeMark = await app.search('CAFE');
      c.equal(crossNodeMark.count, 1, 'normal: 组合符跨 Text 节点时 CAFE 仍命中一个结果');
      c.equal(app.results[0].original, CAFE_DECOMPOSED,
        'normal: 跨节点字素簇映回原文仍是 cafe+U+0301');
      const crossMarks = article.querySelectorAll('mark.search-hit');
      c.equal(crossMarks.length, 3,
        'normal: 跨节点簇拆为 caf / e / 组合符 三个同 rid 片段');
      c.equal(crossMarks[crossMarks.length - 1].textContent, '́',
        'normal: 落在独立 Text 节点的组合重音自身也被高亮');
      c.equal(app.results[0].range.toString(), CAFE_DECOMPOSED,
        'normal: 合并三个片段的真实 Range 复制出完整带重音原文');

      // --- 真实交付手册：跨 span/strong/em 的演示短语 ---
      const quickstart = fs.readFileSync(
        path.join(repoRoot, 'web', 'manuals', '01-quickstart.html'), 'utf8');
      article.innerHTML = quickstart;
      const cross = await app.search('跨多个行内标签');
      c.ok(cross.count >= 2, 'normal: 真实快速入门手册中跨节点短语至少有引用+拆句两个结果');
      const splitParts = article.querySelectorAll('.split-part');
      c.equal(splitParts.length, 3, 'normal: 演示句确有 span/strong/em 三个行内片段');
      splitParts.forEach((part) => {
        c.ok(part.querySelector('mark.search-hit') !== null,
          'normal: 每个跨标签片段内部都被高亮');
      });
      const splitResult = app.results.find((r) => r.original === '跨多个行内标签'
        && r.range && rangeCrossesTag(r.range, 'strong'));
      c.ok(splitResult !== undefined, 'normal: 找到跨越 <strong> 的拆句结果');
      c.equal(splitResult.range.toString(), '跨多个行内标签',
        'normal: 跨节点 Range 的 toString 是完整原短语');

      // --- 真实重音表：实体形式 cafe&#769; 解析为 e+U+0301，整簇高亮 ---
      const accentSearch = await app.search('CAFE');
      c.ok(accentSearch.count >= 6, 'normal: 快速入门重音表中 CAFE 投影命中多个形式');
      const decomposedCell = Array.from(article.querySelectorAll('td span'))
        .find((el) => el.textContent === CAFE_DECOMPOSED);
      c.ok(decomposedCell !== undefined, 'normal: 手册中存在 e+组合重音 的演示单元格');
      const cellMark = decomposedCell.querySelector('mark.search-hit');
      c.ok(cellMark && cellMark.textContent === CAFE_DECOMPOSED,
        'normal: 手册组合重音单元格的高亮覆盖完整字素');
    },
  },

  // --------------------------------------------------------- counterexample
  {
    name: 'counterexample',
    async run(c) {
      const fixture = caseByName.counterexample.input; // { html: '<p>ab</p><p>cd</p>', query: 'abcd' }
      const harness = createHarness();
      const { document, $, app } = harness;
      const article = $('article');
      article.innerHTML = fixture.html;

      // 扫描真实 DOM，投影必须在块边界保留换行。
      const scan = dom.scanArticle(article, harness.window);
      const projection = scan.tokens
        .map((token) => (token.kind === 'nl' ? '\n' : token.proj))
        .join('');
      c.ok(projection.includes('ab\ncd'),
        'counterexample: 两个 <p> 之间的块边界换行进入投影（ab\\ncd）');
      c.ok(!projection.includes('abcd'),
        'counterexample: 投影中不存在跨块的 abcd 连续串');

      const result = await app.search(fixture.query);
      c.equal(result.count, 0, 'counterexample: 查询 abcd 跨块应无结果');
      c.equal(app.results.length, 0, 'counterexample: 结果模型为空');
      c.equal(article.querySelectorAll('mark.search-hit').length, 0,
        'counterexample: 无结果时不产生任何高亮 mark');
      c.ok($('result-count').textContent.includes('没有找到'),
        'counterexample: 侧栏显示未找到提示');

      // 查询投影为空（仅组合标记）：空结果且无零宽匹配/异常。
      const emptyProj = await app.search('\u0301');
      c.equal(emptyProj.count, 0, 'counterexample: 仅组合标记的查询投影为空 -> 0 结果');
      c.equal(article.querySelectorAll('mark.search-hit').length, 0,
        'counterexample: 空投影查询不产生 mark');

      // 不重叠、从左到右：aaa 查 aa 只取最左一个不重叠结果，覆盖前两个簇。
      article.innerHTML = '<p>aaa</p>';
      const nonOverlap = await app.search('aa');
      c.equal(nonOverlap.count, 1, 'counterexample: aaa 中 aa 的不重叠匹配只有 1 个');
      const onlyMark = article.querySelector('mark.search-hit');
      c.ok(onlyMark && onlyMark.textContent === 'aa',
        'counterexample: 最左匹配覆盖前两个完整字素，第三个 a 不被重复选中');

      // 隐藏子树不搜索：inline display:none 与 hidden 属性都跳过。
      article.innerHTML = [
        '<p>可见词 alpha</p>',
        '<p id="hidden-inline" style="display:none">隐藏词 beta</p>',
        '<p id="hidden-attr" hidden>属性隐藏 gamma</p>',
      ].join('');
      const hiddenScan = dom.scanArticle(article, harness.window);
      c.equal(hiddenScan.stats.hiddenSubtrees, 2,
        'counterexample: 两个隐藏子树被识别并跳过');
      c.equal(core.findTokenMatches(hiddenScan.tokens, 'beta').length, 0,
        'counterexample: display:none 子树中的 beta 不命中');
      c.equal(core.findTokenMatches(hiddenScan.tokens, 'gamma').length, 0,
        'counterexample: hidden 子树中的 gamma 不命中');
      c.equal(core.findTokenMatches(hiddenScan.tokens, 'alpha').length, 1,
        'counterexample: 可见正文 alpha 正常命中');
    },
  },

  // -------------------------------------------------------------- recovery
  {
    name: 'recovery',
    async run(c) {
      const scenario = caseByName.recovery.input; // { request_document:'v1', current_document:'v2' }
      c.equal(scenario.request_document, 'v1', 'recovery: 场景输入包含迟到请求文档 v1');
      c.equal(scenario.current_document, 'v2', 'recovery: 场景输入包含当前文档 v2');

      // 可控制的异步 fetch：v1 的响应迟到（由 deferred 控制），v2 立即返回。
      let resolveV1;
      const v1Arrived = new Promise((resolve) => { resolveV1 = resolve; });
      const manuals = [
        { id: 'v1', title: '文档 v1', file: 'manuals/v1.html', summary: '旧' },
        { id: 'v2', title: '文档 v2', file: 'manuals/v2.html', summary: '新' },
      ];
      const harness = createHarness({
        manuals,
        fetchImpl: async (url) => {
          if (url.includes('/v1.html')) {
            await v1Arrived; // 模拟迟到的 v1 响应
            return { ok: true, status: 200, text: async () => '<p>v1 迟到旧页 <strong>旧词</strong> 内容</p>' };
          }
          return { ok: true, status: 200, text: async () => '<p>v2 当前页 <strong>新词</strong> 内容</p>' };
        },
      });
      const { window, $, app } = harness;
      const article = $('article');

      // 世代守卫原语本身：旧 token 立即失效。
      const epoch = core.createEpoch(0);
      const token1 = epoch.bump();
      const token2 = epoch.bump();
      c.equal(epoch.isCurrent(token1), false, 'recovery: bump 后旧 token 不再 current');
      c.equal(epoch.isCurrent(token2), true, 'recovery: 最新 token current');

      // 发起 v1（挂起），随即切换到 v2 并完成。
      const loadV1 = app.loadManual('v1');
      await tick(5);
      const loadV2 = await app.loadManual('v2');
      c.equal(loadV2.stale, false, 'recovery: v2 加载成功');
      c.equal(app.currentId, 'v2', 'recovery: 当前文档是 v2');
      c.ok(article.textContent.includes('v2 当前页') && article.textContent.includes('新词'),
        'recovery: v2 内容已绘制');
      c.ok(!article.textContent.includes('v1 迟到旧页'),
        'recovery: v1 内容尚未绘制');

      // 迟到的 v1 响应此刻才返回。
      resolveV1();
      const lateV1 = await loadV1;
      c.equal(lateV1.stale, true, 'recovery: 迟到 v1 加载被世代守卫标记 stale');
      c.equal(app.currentId, 'v2', 'recovery: 迟到 v1 之后当前文档仍是 v2');
      c.ok(article.textContent.includes('新词') && !article.textContent.includes('旧词'),
        'recovery: 迟到 v1 结果没有画到 v2 页面');
      c.equal(article.querySelectorAll('mark.search-hit').length, 0,
        'recovery: 迟到切换未留下任何 v1 高亮');

      // 携带旧 epoch 的迟到搜索不得覆盖新页。
      const staleSearch = await app.search('旧词', 1); // epoch 1 属于 v1 世代
      c.equal(staleSearch.stale, true, 'recovery: 旧 epoch 搜索被拒绝');
      c.ok(article.textContent.includes('新词'), 'recovery: 被拒搜索后 v2 页面完好');
      c.equal(article.querySelectorAll('mark.search-hit').length, 0,
        'recovery: 旧搜索未在 v2 上绘制高亮');

      // 新页自己的搜索正常工作。
      const currentSearch = await app.search('新词');
      c.equal(currentSearch.count, 1, 'recovery: v2 当前页搜索新词有一个结果');
      c.equal(app.results[0].range.toString(), '新词',
        'recovery: 新页结果 Range 指向 v2 真实 DOM 原文');
      c.equal(article.querySelectorAll('mark.search-hit').length, 1,
        'recovery: v2 搜索在 strong 内产出一个高亮片段');

      // 正文编辑后旧结果失效：模拟编辑 contenteditable 正文并派发 input。
      app.setEditMode(true);
      c.equal(article.getAttribute('contenteditable'), 'true', 'recovery: 编辑模式开启');
      article.innerHTML = article.innerHTML + '<p>编辑后新增 <strong>编辑词</strong></p>';
      article.dispatchEvent(new window.Event('input', { bubbles: true }));
      c.equal(app.results.length, 0, 'recovery: 正文编辑后结果列表清空（旧结果失效）');
      c.equal(article.querySelectorAll('mark.search-hit').length, 0,
        'recovery: 正文编辑后旧高亮被清除');
      c.ok($('result-count').textContent.includes('失效'),
        'recovery: 侧栏提示旧结果已失效');

      // 编辑后的新正文可以重新搜索。
      const afterEdit = await app.search('编辑词');
      c.equal(afterEdit.count, 1, 'recovery: 编辑后的正文可被新搜索命中');
      c.equal(app.results[0].range.toString(), '编辑词',
        'recovery: 新搜索映回编辑后的真实原文');
    },
  },
];

export default checks;
