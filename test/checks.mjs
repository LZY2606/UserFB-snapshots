// test/checks.mjs
//
// 三组检查对应 materials/cases.json 的 normal / counterexample / recovery：
//   - 服务端断言通过子进程驱动真实 Go 二进制（-cli），与浏览器共用 Service；
//   - 前端断言直接 import 浏览器实际加载的纯逻辑 ES 模块（intents.mjs、
//     virtual-list.mjs），并用最小 DOM 桩验证虚拟化；
//   - 另跑一遍 go test 覆盖 Go 包级单元测试。
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { CliSession, buildBinary, goTest, REPO_ROOT } from './lib/cli.mjs';
import { installDom } from './dom-stub.mjs';
import { runUiFlow } from './lib/ui-harness.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const web = (f) => path.resolve(here, '../internal/webassets/web', f);

// 所有检查共用一次构建，保证二进制与当前源码一致。
buildBinary();

function stateOf(views, id) {
  const v = views.find((x) => x.node.id === id);
  if (!v) throw new Error(`node not in view: ${id}`);
  return v;
}

export const checks = [
  // ---------- normal：选中父组件、暂停回复、加载前后的未知/全选 ----------
  {
    name: 'normal',
    async run(c) {
      const t = goTest();
      c.ok(t.ok, 'go test ./... 全部通过： ' + t.output);

      const s = new CliSession();
      try {
        const root = await s.call({ op: 'tree', parentId: '' });
        c.equal(root.parentId, '', '根层级 tree 返回虚拟根');
        c.ok(root.loaded === true, '根层级启动即已加载');
        c.equal(root.children.map((v) => v.node.id), ['app'], '稳定节点 ID：app');

        // 选中 home：子孙尚未加载，必须是未知范围，不能算全选。
        await s.call({ op: 'intent', nodeId: 'home', intent: 'include' });
        let home = await s.call({ op: 'view', nodeId: 'home' });
        c.equal(home.state, 'unknown', '加载前：选中的未加载父组件显示未知范围');
        c.equal(home.effective, 'include', 'home 自身有效意图为 include');

        // 暂停子节点回复，用于验证尚未加载子孙的选择状态。
        const paused = await s.call({ op: 'pause' });
        c.equal(paused.paused, true, '暂停器进入暂停状态');
        const pend = await s.call({ op: 'load', parentId: 'home' });
        c.equal(pend.pending, true, '暂停时 load 只登记挂起，不返回成员快照');
        c.ok(!('reply' in pend), '挂起确认中不包含任何子节点数据');
        home = await s.call({ op: 'view', nodeId: 'home' });
        c.equal(home.state, 'unknown', '回复挂起期间仍是未知范围，绝不折算全选');
        c.ok(home.hasPending === true, '视图暴露挂起标记供界面显示');

        // 放行：子孙到达后继承选择，home 转为全选。
        const resumed = await s.call({ op: 'resume' });
        const reply = resumed.replies[0];
        c.equal(reply.stale, false, '无关系变化时回复为新鲜回复');
        c.equal(reply.children.map((n) => n.id).sort(), ['menu', 'nav', 'search'], '懒加载揭示三个子组件');
        home = await s.call({ op: 'view', nodeId: 'home' });
        c.equal(home.state, 'checked', '子孙加载完成且全部继承选中 => 全选');
        const kids = (await s.call({ op: 'tree', parentId: 'home' })).children;
        c.ok(kids.every((v) => v.effective === 'include'), '当前子孙全部继承 include');
        c.ok(kids.every((v) => v.state === 'checked'), '叶子子孙状态为 checked');

        const doc = await s.call({ op: 'export' });
        c.equal(doc.enumeratedUnknown, false, '导出不声称枚举未知子孙');
        c.equal(doc.unloadedScopes, [], 'home 已加载完，无剩余未知范围');
        c.ok(doc.knownIncluded.includes('nav') && doc.knownIncluded.includes('search'),
          '导出的已知成员包含已加载子孙');
        c.equal(doc.intents.home, 'include', '导出显式意图');
      } finally {
        s.close();
      }

      // 前端纯逻辑：与服务端同规则的四态计算。
      const { IntentStore, Include, STATE, computeState, flattenVisible } =
        await import(web('intents.mjs'));
      const intents = new IntentStore();
      intents.set('home', Include);
      const nodes = new Map([
        ['home', { id: 'home', parentId: 'app', hasChild: true }],
        ['nav', { id: 'nav', parentId: 'home', hasChild: false }],
      ]);
      const ctx0 = { nodes, children: new Map([['home', []]]), loaded: new Set(), intents: intents.snapshot() };
      c.equal(computeState('home', ctx0), STATE.UNKNOWN, '前端规则：未加载的选中节点=unknown');
      const ctx1 = {
        nodes,
        children: new Map([['home', ['nav']]]),
        loaded: new Set(['home']),
        intents: intents.snapshot(),
      };
      c.equal(computeState('home', ctx1), STATE.CHECKED, '前端规则：加载后继承选中=checked');
      c.equal(computeState('nav', ctx1), STATE.CHECKED, '前端规则：子孙继承祖先 include');

      // 虚拟化：1000 行数据只渲染视口附近的 DOM。
      const doc = installDom();
      const { VirtualList } = await import(web('virtual-list.mjs'));
      const container = doc.createElement('div');
      container.clientHeight = 360; // 视口 10 行
      const vl = new VirtualList(container, 36, (item) => {
        const el = doc.createElement('div');
        el.textContent = item;
        return el;
      });
      const items = Array.from({ length: 1000 }, (_, i) => 'row' + i);
      vl.setItems(items);
      const viewport = container.children[1];
      c.ok(viewport.children.length < 100, '虚拟化：初始只渲染视口+overscan 行，而非 1000 行');
      const bottom = container.children[2];
      c.equal(bottom.style.height, `${(1000 - viewport.children.length) * 36}px`, '底部占位撑起完整滚动高度');
      container.scrollTop = 500 * 36;
      vl.render();
      c.ok(viewport.children.every((el) => Number(el.dataset.index) > 400), '滚动后渲染窗口跟随视口移动');
      vl.ensureVisible(900);
      c.ok(container.scrollTop >= 890 * 36, 'ensureVisible 把键盘焦点行滚入视口');

      // 展开位置：flattenVisible 按展开集合拍平，折叠后顺序稳定。
      const children = new Map([['', ['a']], ['a', ['b', 'c']]]);
      const flat1 = flattenVisible(['a'], children, new Set(['a']));
      c.equal(flat1.map((r) => r.id), ['a', 'b', 'c'], '展开时可见行含子孙');
      const flat0 = flattenVisible(['a'], children, new Set());
      c.equal(flat0.map((r) => r.id), ['a'], '折叠后回到单行，位置锚点稳定');

      // 真实浏览器控制器的无头端到端流程（mock fetch 转发到真实 Go 进程）。
      await runUiFlow(c);
    },
  },

  // ---------- counterexample：父选+后代排除+未来子孙 ----------
  {
    name: 'counterexample',
    async run(c) {
      const s = new CliSession();
      try {
        await s.call({ op: 'load', parentId: 'settings' });
        await s.call({ op: 'intent', nodeId: 'settings', intent: 'include' });
        await s.call({ op: 'intent', nodeId: 'toggle', intent: 'exclude' });

        const settings = await s.call({ op: 'view', nodeId: 'settings' });
        const toggle = await s.call({ op: 'view', nodeId: 'toggle' });
        const profile = await s.call({ op: 'view', nodeId: 'profile' });
        c.equal(toggle.state, 'unchecked', '被明确排除的后代 a 不选');
        c.equal(toggle.effective, 'exclude', '排除是显式意图，不被祖先 include 覆盖');
        c.equal(profile.effective, 'include', '未显式表态的子孙继承父组件 include');
        c.equal(settings.state, 'partial', '选中与排除并存 => 父组件为部分选');
        c.ok(settings.state !== 'checked', '部分选绝不显示为全选');

        // 未来新增子孙：自动落入父组件的包含意图。
        await s.call({ op: 'add-node', nodeId: 'new-switch', parentId: 'settings', name: '未来组件' });
        const future = await s.call({ op: 'view', nodeId: 'new-switch' });
        c.equal(future.effective, 'include', '未来新增子孙 b 自动继承父组件包含意图');
        c.equal(future.state, 'checked', '未来子孙 b 选中');
        const settings2 = await s.call({ op: 'view', nodeId: 'settings' });
        c.equal(settings2.state, 'partial', '新增选中者不改变“存在排除”的部分选事实');

        const doc = await s.call({ op: 'export' });
        c.equal(doc.intents.settings, 'include', '导出保留父组件包含意图');
        c.equal(doc.intents.toggle, 'exclude', '导出保留后代排除意图');
        c.ok(doc.knownExcluded.includes('toggle'), '已知排除成员中含 toggle');
        c.ok(doc.knownIncluded.includes('new-switch'), '已知包含成员中含未来新增节点');
        c.ok(doc.unloadedScopes.includes('profile'), '未加载的 profile 子树列为未知范围');
        c.equal(doc.enumeratedUnknown, false, '未知范围不被枚举或声称全选');

        // 前端同构规则复算同一组事实。
        const { IntentStore, STATE, computeState } = await import(web('intents.mjs'));
        const intents = new IntentStore();
        intents.set('settings', 1);
        intents.set('toggle', -1);
        const nodes = new Map([
          ['settings', { id: 'settings', parentId: 'app', hasChild: true }],
          ['toggle', { id: 'toggle', parentId: 'settings', hasChild: false }],
          ['profile', { id: 'profile', parentId: 'settings', hasChild: true }],
          ['new-switch', { id: 'new-switch', parentId: 'settings', hasChild: false }],
        ]);
        const ctx = {
          nodes,
          children: new Map([['settings', ['profile', 'toggle', 'new-switch']]]),
          loaded: new Set(['settings']),
          intents: intents.snapshot(),
        };
        c.equal(computeState('settings', ctx), STATE.PARTIAL, '前端复算：父=partial');
        c.equal(computeState('toggle', ctx), STATE.UNCHECKED, '前端复算：排除后代=unchecked');
        c.equal(computeState('new-switch', ctx), STATE.CHECKED, '前端复算：未来子孙=checked');
        c.equal(computeState('profile', ctx), STATE.UNKNOWN, '前端复算：未加载的包含子孙=unknown');
      } finally {
        s.close();
      }
    },
  },

  // ---------- recovery：移动、旧回复失效、重开恢复 ----------
  {
    name: 'recovery',
    async run(c) {
      const s = new CliSession();
      try {
        await s.call({ op: 'load', parentId: 'shared' });
        await s.call({ op: 'intent', nodeId: 'shared', intent: 'include' });
        // nav 自身有显式排除，移动后该记录必须保留。
        await s.call({ op: 'intent', nodeId: 'nav', intent: 'exclude' });

        await s.call({ op: 'pause' });
        const pend = await s.call({ op: 'load', parentId: 'home' });
        const reqVer = pend.parentVer;
        c.ok(Number.isInteger(reqVer), '挂起请求记录了父节点关系版本');

        // 在回复挂起期间把 nav 从 home 移到 shared。
        const moved = await s.call({ op: 'move', nodeId: 'nav', newParentId: 'shared' });
        c.equal(moved.moved, 'nav', '移动响应确认稳定 ID 不变');
        const navAfterMove = await s.call({ op: 'view', nodeId: 'nav' });
        c.equal(navAfterMove.node.parentId, 'shared', 'nav 的父边已指向新祖先');
        c.equal(navAfterMove.effective, 'exclude', '节点自身显式排除在移动后保留（压过新祖先 include）');

        // 放行旧回复：关系版本已变化 => stale，且不挂载任何成员。
        const resumed = await s.call({ op: 'resume' });
        const stale = resumed.replies[0];
        c.equal(stale.parentId, 'home', '旧回复仍指向原父节点');
        c.ok(stale.stale === true, '旧回复被绑定的关系版本判定为过期');
        c.equal(stale.loaded, false, '过期回复不把旧父节点标记为已加载');
        const homeTree = await s.call({ op: 'tree', parentId: 'home' });
        c.equal(homeTree.loaded, false, '旧父节点保持未加载');
        c.equal(homeTree.children, [], '旧回复中的成员没有被挂回 home');

        // 前端版本守卫同构验证。
        const { isFreshReply } = await import(web('intents.mjs'));
        c.equal(isFreshReply({ parentId: 'home', parentVer: reqVer }, stale), false,
          '前端守卫拒绝过期回复');
        c.equal(isFreshReply({ parentId: 'home', parentVer: reqVer + 1 },
          { parentId: 'home', parentVer: reqVer + 1, currentVer: reqVer + 1, stale: false }),
          true, '前端守卫接受版本匹配的新鲜回复');

        // 重新请求：新鲜回复不含已移动的 nav。
        const fresh = await s.call({ op: 'load', parentId: 'home' });
        c.equal(fresh.reply.stale, false, '重新发起的加载为新鲜回复');
        const freshIds = fresh.reply.children.map((n) => n.id).sort();
        c.equal(freshIds, ['menu', 'search'], '新回复只含当前真实子孙，nav 未被重挂');
        const sharedTree = await s.call({ op: 'tree', parentId: 'shared' });
        c.ok(sharedTree.children.some((v) => v.node.id === 'nav'), 'nav 正确挂在新父组件 shared 下');
        c.ok(!sharedTree.children.some((v) => v.node.id === 'menu'), '其他节点未被错误迁移');

        // 导出意图后在全新进程里“重新打开”，展开仍按原意图计算。
        const doc = await s.call({ op: 'export' });
        c.ok(!doc.knownIncluded.includes('nav'), '显式排除的 nav 不在已知包含成员中');
        c.ok(doc.knownExcluded.includes('nav'), 'nav 出现在已知排除成员中');
        c.equal(doc.enumeratedUnknown, false, '导出仍不枚举未知子孙');

        const reopened = new CliSession();
        try {
          // 完整重开：同时恢复已知层级（含 nav 的移动结果）与显式意图。
          await reopened.call({
            op: 'restore-snapshot',
            intents: doc.intents,
            nodes: doc.knownNodes,
          });
          await reopened.call({ op: 'load', parentId: 'shared' });
          const nav2 = await reopened.call({ op: 'view', nodeId: 'nav' });
          c.equal(nav2.node.parentId, 'shared', '重新打开后 nav 仍挂在移动后的新父组件下');
          c.equal(nav2.effective, 'exclude', '重新打开后 nav 的显式排除仍生效');
          const shared2 = await reopened.call({ op: 'view', nodeId: 'shared' });
          c.equal(shared2.state, 'partial', '重新打开后 shared 仍为部分选（含排除洞）');
          const home2 = await reopened.call({ op: 'view', nodeId: 'home' });
          c.equal(home2.state, 'unchecked', '重开后已加载且无意图的 home 如实显示未选');
          // 重开后对未加载父节点施加包含意图：仍是未知范围，不冒成全选；
          // 加载后再按同一套继承规则求值，证明意图规则不依赖旧进程内存。
          await reopened.call({ op: 'intent', nodeId: 'settings', intent: 'include' });
          const settingsUnknown = await reopened.call({ op: 'view', nodeId: 'settings' });
          c.equal(settingsUnknown.state, 'unknown', '重开后未展开的选中节点仍为未知范围');
          const reload = await reopened.call({ op: 'load', parentId: 'settings' });
          c.equal(reload.reply.stale, false, '重开后的加载回复关系版本匹配');
          const settingsHalf = await reopened.call({ op: 'view', nodeId: 'settings' });
          c.equal(settingsHalf.state, 'unknown', '加载一层后仍有未加载的 profile 子树，保持未知而非全选');
          await reopened.call({ op: 'load', parentId: 'profile' });
          const settingsLoaded = await reopened.call({ op: 'view', nodeId: 'settings' });
          c.equal(settingsLoaded.state, 'checked', '整条已知子树加载完成后按原意图规则算得全选');
          // 未加载子孙绝不因重开而被枚举：profile 的子节点未出现在快照中。
          const ids = doc.knownNodes.map((n) => n.id);
          c.ok(!ids.includes('input-name'), '导出快照不含未加载子孙 input-name');
          c.ok(ids.includes('nav'), '导出快照含已揭示且被移动的 nav');
        } finally {
          reopened.close();
        }
      } finally {
        s.close();
      }
    },
  },
];
