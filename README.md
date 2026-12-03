# Inspector source workspace

这里是 Web Inspector 的映射、断点模型、管理器与源码编辑器相关源码导出；保留上游路径及许可头，不包含完整 WebKit 引擎或可启动的浏览器工具窗口。基线使用 Node.js 26.0.0，不需要安装 npm 包。

运行 `node task_support/run.mjs baseline` 可调用真实 SourceMap.fromJSON、SourceMapResource、JavaScriptBreakpoint 和 DebuggerManager，观察上游的单位置逆查询与协议绑定。`task_support/host.mjs` 导出异步 `createInspector()`：返回 WI、manager、target，以及 script(options)、map(script,payload)、respond(index,id,locations,error=null)。target.calls 记录 set/url/remove；target.callbacks 保存可手动完成的安装响应。宿主提供事件外部服务、设置与协议运输，位置和断点管理不在宿主重写。

View/TextEditor/SourceCodeTextEditor 类可以加载，但未构造完整 CodeMirror 页面，离线基线不能证明真实 gutter 绘制、鼠标输入或浏览器后端暂停行为。需在完成实现后人工复核这些交互。例外/微任务等特殊断点不在离线宿主支持范围。

`node task_support/run.mjs target` 会加载 `test/mapped-breakpoints.mjs`，顺序调用 inverse、sections、install、resolved、lifecycle、legacy 六个导出函数，传入 `{check(condition,message)}`。每组都有实际内容断言（共 113 项 check），使用上述可控协议响应核对选择结果、调用坐标、ID 归属、乱序 resolved、部分失败、禁用/删除/改选项的新旧回调交错以及旧路径回归。缺文件、漏组、空函数、断言失败或提前退出均失败。

## 多生成位置映射断点

同一原始语句在生成脚本中可能出现多份副本（同一原始列对应不同生成行，或同一生成行的不同列）。现在从 source map 找回生成位置与断点绑定管理按两层贯通：

- `WI.SourceMap.prototype.findGeneratedPositions(sourceURL, line, column = 0)`：坐标均从 0 开始，同时支持普通 v3 mappings 与内嵌 `sections` indexed map（section 的行列偏移在 `SourceMap.fromJSON` 展平 mappings 时已按既有规则折入 `[generatedLine, generatedColumn]`）。只在指定原始行、指定 `SourceMapResource.url` 的解析后身份（即解码时使用的绝对 URL 键）内，选取 `originalColumn >= column` 的最小列，返回该列对应的全部 `[generatedLine, generatedColumn]`；结果去重并按生成行、列排序。该行无候选时返回 `[]`，不会跳到下一行，也不会回退到上一列；只有生成坐标、没有原始位置的无源片段不产生候选，也不依赖最近前驱。新增多位置模式不处理 range mapping 扩展；既有 `findGeneratedPosition`（单位置）、`findOriginalPosition`（正向显示映射）与 range mapping 行为保持不变。
- `WI.DebuggerManager.prototype.addSourceMapBreakpoint(resource, line, column, options = {})`：`resource` 为 `WI.SourceMapResource`，`line/column` 为原始源码坐标，`options` 与 `WI.JavaScriptBreakpoint` 构造参数一致（`condition`、`actions`、`ignoreCount`、`autoContinue`、`disabled` 等）。它返回**一个** `WI.JavaScriptBreakpoint` 用户断点，断点对象保留 `sourceMapResource`、`originalLineNumber`、`originalColumnNumber`，不会因存在多个生成位置而拆成多个用户断点；断点列表、原始源码标记与持久化仍只有一条记录，条件/动作/ignoreCount/autoContinue 随每次重新设置作用于全部绑定。源码编辑器 `WI.SourceCodeTextEditor.prototype.textEditorBreakpointAdded` 在 `this._sourceCode instanceof WI.SourceMapResource` 时改走该入口，其余源码（Script/Resource）仍走原来的 `new WI.JavaScriptBreakpoint` + `addBreakpoint` 流程。

绑定规则：每个候选通过该 resource 的 `sourceMap.originalSourceCode`（`WI.Script`）所属 target 调用 `DebuggerAgent.setBreakpoint`，`location.scriptId` 为该脚本 id。脚本带内联起始位置 `range.startLine/startColumn` 时，行偏移对每个生成行相加（`lineNumber = generatedLine + startLine`），列偏移仅在生成第 0 行相加（`columnNumber = generatedColumn + (generatedLine === 0 ? startColumn : 0)`），与 `SourceMapResource.createSourceCodeLocation` 的既有规则一致。例如原始 4:2 对应 map 坐标 0:5、0:15、2:1，脚本起点 10:7 时实际提交 10:12、10:22、12:1；请求 4:1/4:2 绑定这三处，4:3 只绑定 3:0（提交 13:0），4:9 不产生协议调用但仍保留一个未解析的用户断点。

并发与归属：每个成功返回的协议 ID 都登记进 `DebuggerManager._breakpointIdMap`，`manager.breakpointForIdentifier(id)` 对任意乱序 ID 都返回同一用户断点；每个 `setBreakpoint` 回调只把自己响应里的位置经 `breakpointResolved` 加入该断点的 `resolvedLocations`，不会用最后返回的 ID 覆盖归属。单个候选失败只保留其他成功绑定，失败位置不伪造 resolved；原始标记在任一位置成功时即解析。禁用、删除以及修改条件/动作触发的重新设置会处理该断点记录的全部成功 ID：删除或禁用发生在某个 set 回调之前时，迟到的成功 ID 会立即调用 `removeBreakpoint` 回收，不重新进入列表、不恢复标记；改选项后旧一代回调晚于新一代回调到达时，只回收旧 ID，绝不删除新绑定。所有回收/重设都经由同一组 generation 令牌与绑定注册表完成；普通生成源码断点的 `setBreakpoint`/`setBreakpointByUrl` 单绑定路径、未加载脚本的 URL 断点和现有单位置导航均保持原行为。

支持范围：普通 v3 map 与内嵌 indexed sections（含跨 section 同一源 URL 的多副本聚合）；离线宿主下的调用、ID 归属与状态机由 `test/mapped-breakpoints.mjs` 六组测试覆盖（`node task_support/run.mjs target`），`node task_support/run.mjs baseline` 仍验证上游单位置路径且全部通过。本次不扩展跨 source map 合并、页面重载后的断点恢复，以及多个 target 的同源文件归并；真实 CodeMirror gutter 绘制、鼠标点击/拖拽与浏览器后端暂停行为仍需在完整 Web Inspector 中人工复核。LICENSE 汇集所选文件的原始许可正文，每个文件自身的声明保持原样。
