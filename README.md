# Console source workspace

这里保留 Eruda v2.4.1 的 Logger、Log、模板和它们实际使用的工具源码。运行依赖已经在 node_modules 中，无需 npm install；package-lock.json 记录固定版本和公开下载源。已用 Node.js 26.0.0 执行基线。

`node task_support/run.mjs baseline` 调用原 Logger 和 Log，验证格式化、重复日志合并、组开合、实际视口挂卸、对象引用和控制台辅助函数。`task_support/host.mjs` 导出 `createConsole()`，返回 dom、logger、element、util 和 close，供扩展测试使用。这里的 jsdom 提供真实 DOM 与事件，但不做布局；host 明确固定尺寸和 offsetParent，SCSS 不编译，不能据此判断浏览器视觉效果。Node 的 eval 全局与浏览器 window 也不完全等价。

开发完成后运行 `node task_support/run.mjs target`。它加载新增的 `test/path-watch.mjs`，依次调用 registration、rewire、alias_cycle、notifications、ownership、legacy 六个导出函数，传入 `{check(condition,message)}`；函数可异步，每组至少一次实际断言。缺文件、漏组、空函数、断言失败或提前退出均失败。

上游许可证为 MIT，见 LICENSE。node_modules 中各运行包保留自身许可；saxes 与 luna-object-viewer npm 包未附的正文按其公开固定源码补齐，其余代码未裁改。

## watchPath：固定看住一条对象路径

`Logger#watchPath(root, path)` 在不要求业务代码改用代理对象、不轮询的前提下，用属性描述符临时拦截直接赋值，让一条路径在中间对象被替换后仍跟随新对象。实现位于 `src/Console/pathWatch.js`（`PathWatchManager`），由 `Logger` 持有并接入日志生命周期与控制台全局辅助。

### 操作方式

```js
const watcher = logger.watchPath(state, ['current', 'value'])

watcher.id        // 观察 id（Logger 内单调递增的数字）
watcher.getState()// 独立状态快照：{status:'value', value} 或 {status:'unavailable', at}
watcher.refresh() // 重新检查整条路径、撤旧接新并按相同规则通知
watcher.stop()    // 幂等停止，只释放自己的订阅
```

- `root` 必须是非 null 对象：普通对象、数组、`Object.create(null)` 对象均可；`null`、`undefined`、原始值、函数等抛 `TypeError`。
- `path` 必须是非空数组，每一段是**原始** `string` 或 `symbol`，直接作为属性键，不按点号拆分（`['a.b']` 是一个名为 `"a.b"` 的键）；路径本身可以是冻结数组。
- 控制台表达式中可直接调用 `watchPath(root, ['a','b'])`：它和 `clear`、`dir`、`keys` 一样注册在 `Logger._global`，由 `_evalJs` 的 `_injectGlobal` 注入到 `window`。离线 jsdom host 的 eval 运行在 Node realm，测试里通过 `logger._evalJs('window.watchPath(window.__root, [...])')` 验证这条链路（与基线测试用 `window.inspectValue()` 相同的桥接方式）。
- 每条观察在控制台生成**一条** `type: 'watchPath'` 的 Log 行：行内有路径标题、状态徽标、当前值摘要，以及「历史」展开开关、刷新（↻）和停止（■）三个控件。变化只在该行的历史区追加一条 `时间 previous → current` 记录，不每次插入新日志行；历史条目与 `watchChange` 事件一一对应。

### 状态与事件

- 成功：`getState()` 返回 `{status:'value', value}`，`value` 保留原对象身份；叶子本身是 `undefined` 时仍是 `{status:'value', value:undefined}`，与不可达的 `unavailable` 严格区分。每次调用都返回新的状态对象，改动快照不会影响观察内部状态。
- 走不下去：返回 `{status:'unavailable', at}`，`at` 是第一个无法继续的段下标（从 0 开始）。
- `Logger` 事件 `watchChange` 的数据为 `{id, previous, current}`，`previous/current` 即上述状态快照。只有以下变化才发布并追加历史：`status` 变化、`unavailable` 的 `at` 变化、`value` 用 `Object.is` 比较变化。因此 `NaN→NaN` 不发布，`0→-0` 发布；换了分支但叶子值 `Object.is` 相同（例如 `a={value:7}`、`b={value:7}` 时 `root.current` 从 a 换成 b）不发布，但订阅依赖已经同步切到新分支，此后旧分支写入不再被观察、新分支写入正常上报（`a.value=8` 无事件，`b.value=9` 得到 `7→9`）。
- `watchChange` 按观察登记顺序**同步**发布。某个监听器里再次赋值时，该赋值产生的后续变化进入队列：先把当前赋值对所有受影响观察的通知发完，再按赋值发生顺序逐批发布，不会合并成最终一条；回调途中 `stop()` 的观察不再收到排队通知。
- 单个 `watchChange` 监听器抛错不会中断其他观察的通知，也不会让业务赋值回滚；错误通过 `Logger` 的 `watchError` 事件给出 `{id, error}`。`watchError` 的监听器再抛错也会被吞掉，既不会逃出业务赋值，也不会递归发布 `watchError`。

### 临时描述符变化（实现原理）

- 登记前先做两遍只读校验：参数形状（`TypeError`）与整条路径的描述符条件（`RangeError`）。校验阶段不调用 `defineProperty`，所以非法输入不会留下半条观察或被改写的属性；安装阶段若发生意外失败会回滚已建立的订阅。
- 对每个可达段，在其父对象上用 `Object.defineProperty` 把原**自有数据属性**临时替换为访问器：`get` 返回共享单元保存的当前值，`set` 把调用方赋的值存入单元并触发同步重算。读取仍返回当前值；直接赋值仍保存调用方给的值。安装的访问器 `enumerable` 与原属性一致，`configurable` 为 `true`（登记前提就是原属性自有、可配置、可写，因此与原 `configurable:true` 一致）。
- 每个「对象身份 + 属性键」在一个 Logger 内只有一个共享拦截单元：`WeakMap<Object, Map<PropertyKey, Unit>>`。多个观察、同一条循环路径里重复出现的属性（如 `['a','b','a','b']` 命中同一个 `(x,'b')`）都复用同一单元；每个观察在单元的订阅集合中只占一个成员（路径内重复命中不去重计数）。
- 一次直接赋值只触发一个单元的 setter；重算时每个受影响观察只对账一次，所以同一真实赋值即使命中多个路径段（别名、循环），每个观察对该次赋值至多记录一次；两个观察从别名指向同一叶子时各自收到一次。
- 中间段被赋成另一对象时，在同一次 setter 调用内同步完成：沿当前描述符/单元槽位重走整条路径 → 为新前缀建立或复用单元 → 把观察的订阅集合从旧单元切换到新单元（旧分支最后一个订阅者退出时立即恢复其原数据描述符）→ 得到最终叶子状态并决定是否通知。
- 新分支缺属性、中间值是原始值、出现外部访问器或不可配置/不可写描述符时，赋值本身仍然成功，观察进入 `{status:'unavailable', at}`；此前仍有效的前缀继续监听，前缀之后换回合法分支（再次直接赋值或调用 `refresh()`）即自动恢复。
- 一个属性的最后订阅者退出时（`stop()`、所属日志被 `maxNum` 淘汰或被 `silentClear/clear` 清掉），仅当当前描述符仍是本单元安装的包装器（get/set 身份匹配）时，才恢复原数据属性的 `writable/enumerable/configurable` 标志，并把单元槽位中记录的**最新业务值**写回，而不是首次登记时的旧值。其他观察仍在用该单元时不会提前复原。
- 外部用 `Object.defineProperty` 替换了包装器后，`stop()` 发现当前描述符不属于本单元，不会覆盖这个新描述符。`refresh()` 会用 `Object.getOwnPropertyDescriptor` 与单元槽位重新检查整条路径（**不执行任何 getter**），撤掉失去所有权的旧订阅、按当前属性重新接线，并按相同的变化规则通知与追加历史。

### 生命周期与 UI 行为

- 观察日志是普通 `Log` 实例（`type:'watchPath'`），因此沿用 Log 的 `offsetHeight/offsetWidth` 测量、`updateSize` 事件和 Logger 的二进制插入排序与 `_renderViewport` 虚拟视口；历史增减或展开会触发尺寸更新与视口重渲染。展开/收起历史、日志行滚出视口再回来都不会重新订阅（订阅只在登记、赋值重连、`refresh`、`stop` 时变化）。
- 行内控件：历史开关（带条数徽标与 ▸/▾）、刷新（↻，等价于 `watcher.refresh()`）、停止（■，等价于 `watcher.stop()`）。控件点击会阻止冒泡，避免触发 Logger 行点击/分组折叠委托。
- `stop()` 幂等，只移除自己的订阅；停止后日志行与最后状态、完整历史保留在控制台供查看，停止/刷新按钮置灰。
- 日志被 `maxNum` 淘汰（插入溢出或 `logger.maxNum(n)` 裁剪）、`silentClear()` 或 `clear()` 时，会停止被移除日志所属的观察；仍在日志列表中的其他观察不受影响。`clear()` 先 `silentClear()` 再插入 “Console was cleared”，因此同样会清理全部观察。
- 不拦截 `delete`、`Object.defineProperty` 本身、原型链写入或非直接赋值（如 `Object.assign`、下标以外的内部操作）；这些操作后用 `refresh()` 显式对账。

### 支持范围与限制

- 支持：普通对象与数组（含数字下标键）、`string`/`symbol` 键、自有且可配置可写的数据属性、别名共享叶子、循环路径、同一 Logger 内任意数量观察共享拦截单元。
- 不支持或不保证：Proxy（无法可靠识别且其陷阱可能使描述符操作异常）、继承属性、访问器属性（get/set）、`configurable:false` 或 `writable:false` 的属性——登记时分别以 `TypeError`（参数非法）或 `RangeError`（段条件不满足）拒绝，且不留残留；运行期重连遇到这些情况则降级为 `unavailable` 并在恢复后自动继续。跨多个 Logger 实例观察同一对象不在设计范围内（每个 Logger 维护自己的共享单元表）。
- 离线测试 host 不编译 SCSS、jsdom 无布局，视觉与真实滚动高度需在浏览器中确认；`Logger.scss` 末尾新增了 `.eruda-watch*` 样式块。

### 测试分组

`test/path-watch.mjs` 导出六个异步函数，全部通过任务运行器执行（`node task_support/run.mjs target`，每组断言经 `c.check` 计数）：

- `registration`：非法 root/path 的 `TypeError`；缺属性/继承/访问器/不可写/不可配置/深层失败的 `RangeError` 与无日志、无单元、描述符不变；句柄形状；数值/Symbol/数组路径；包装器标志与读写；叶子 `undefined`；`getState()` 独立性与身份保留；登记不发事件；控制台表达式调用；`stop` 恢复最新值。
- `rewire`：`a={value:7}`、`b={value:7}`、`root={current:a}` 的经典换分支（无事件、依赖迁移、旧分支写无效、新分支 `7→9` 一次事件）；原始值/缺属性/访问器新分支的 `unavailable@at` 与恢复；rewire 不执行 getter；单行历史。
- `alias_cycle`：两别名观察同一叶子各收一次且顺序正确、共享单元引用计数；`NaN→NaN` 不变、`0→-0` 变化；循环路径重复命中同一单元只记录一次、单元复用、断链 `at=2` 与恢复。
- `notifications`：载荷形状与登记顺序；回调内赋值的队列顺序（整批完成后按发生顺序逐批发布、不合并）；回调中 `stop` 后无排队通知；监听器抛错隔离、`watchError` 载荷、watchError 监听器再抛不逃逸不递归；三段路径 `at` 推进与状态规则。
- `ownership`：共享单元逐个退出时描述符保持、最后退出恢复 `writable/enumerable/configurable`（含 `enumerable:false`）与最新值；`stop` 幂等；外部 `defineProperty` 替换包装后 `stop` 不覆盖；`refresh` 撤旧接新、不执行 getter、按规则通知，之后直接赋值仍可观察；等叶子换分支 refresh 不发事件但迁移依赖。
- `legacy`：原有多行格式化、重复合并、组折叠/展开、视口挂卸仍正常；观察行控件渲染与历史展开/收起；视口滚走滚回后行重新挂载且订阅/引用计数不变；行内刷新按钮可用；`maxNum` 插入溢出与 `maxNum(n)` 裁剪只停止被淘汰日志的观察、存活观察继续通知；`silentClear`/`clear` 停止所属观察。

说明：`task_support/baseline.mjs` 末尾的 `watch feature absent witness` 是任务初始状态的快照断言；实现 `watchPath` 后该见证断言按预期不再成立，基线中其余原有行为检查（12 项）均通过。验收以 `node task_support/run.mjs target` 的六个分组为准。
