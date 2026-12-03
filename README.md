# Inspector source workspace

这里是 Web Inspector 的映射、断点模型、管理器与源码编辑器相关源码导出；保留上游路径及许可头，不包含完整 WebKit 引擎或可启动的浏览器工具窗口。基线使用 Node.js 26.0.0，不需要安装 npm 包。

运行 `node task_support/run.mjs baseline` 可调用真实 SourceMap.fromJSON、SourceMapResource、JavaScriptBreakpoint 和 DebuggerManager，观察上游的单位置逆查询与协议绑定。`task_support/host.mjs` 导出异步 `createInspector()`：返回 WI、manager、target，以及 script(options)、map(script,payload)、respond(index,id,locations,error=null)。target.calls 记录 set/url/remove；target.callbacks 保存可手动完成的安装响应。宿主提供事件外部服务、设置与协议运输，位置和断点管理不在宿主重写。

View/TextEditor/SourceCodeTextEditor 类可以加载，但未构造完整 CodeMirror 页面，离线基线不能证明真实 gutter 绘制、鼠标输入或浏览器后端暂停行为。需在完成实现后人工复核这些交互。例外/微任务等特殊断点不在离线宿主支持范围。

`node task_support/run.mjs target` 会加载新增的 `test/mapped-breakpoints.mjs`，顺序调用 inverse、sections、install、resolved、lifecycle、legacy 六个导出函数，传入 `{check(condition,message)}`。每组至少一次实际内容断言，可以使用上述可控协议响应来核对乱序行为。缺文件、漏组、空函数、断言失败或提前退出均失败。当前源码没有新增多位置断点实现或目标测试。

请在完成后补充 addSourceMapBreakpoint 的使用方式和普通 v3/indexed map 支持范围，保留原单位置导航行为。LICENSE 汇集所选文件的原始许可正文，每个文件自身的声明保持原样。
