JSON Schema 表单组件工作区。src/core.js 是生产入口。

运行环境：Node 22 或以上。运行依赖和 CSS 转换工具已在 node_modules 中提供，无需下载。
生成样式模块：node task_support/css.cjs（使用与上游 build/CssToJson.js 相同的转换）。
现有行为检查：node --loader ./task_support/loader.mjs task_support/baseline.mjs（其中 GAP_* 断言刻画 preserve_row_drafts 实现前的旧行为）。
测试入口：node task_support/target.cjs，运行 test/row-drafts.test.mjs（node:test + node:assert/strict，经真实 JSONEditor 与按钮事件执行）；缺少测试文件、无断言或断言失败均以非零退出。

## 数组选项 preserve_row_drafts

在 `type:"array"` 的 schema `options`（或全局 options）中设置 `preserve_row_drafts: true`，且 `items` 为同一个对象 schema 时启用：配合 `keep_oneof_values:false`，每行各 oneOf 分支填写到一半的草稿（含分支选择，以及对象内多层 object/array/oneOf；后代数组沿父链沿用该模式）会作为整行状态参与结构操作：

- 上移/下移按钮、拖放、行复制、行删除与新增使用同一套行编辑器身份变换：移动时整棵编辑器子树连同 DOM 迁移，路径、`data-schemapath`、控件 `name/id` 与 `jsoneditor.getEditor(path)` 按新索引重映射；相对依赖路径随行迁移，`root` 开头的绝对依赖仍按绝对路径解释。
- 复制通过纯数据快照重建独立编辑器树，两个副本互不影响；复制事件传最终位置的新副本编辑器。
- 删除为硬销毁并清理 row_cache 与全部依赖监听；删除后新增只得到 schema 默认值。deleteRow 事件仍携带被删行的原 getValue() 参数，回调中 getValue() 已是最终数组。
- 外部 `editor.setValue(value)` 视为整份数组替换：销毁旧行休眠草稿并从传入值重建分支，不按值相等或对象引用猜测行身份。
- 未激活 oneOf 分支的依赖回调挂起，不改写其状态/显示/草稿；重新激活时先保留草稿，再按当前索引重算依赖并在发布 change/校验前完成。重复切换、移动、复制与 destroy 后不残留旧路径监听。
- 未配置该选项的数组保持原有“按索引槽位 + 仅激活分支值”的行为；任何模式下 getValue() 都只输出激活分支的业务 JSON。

可直接操作的浏览器示例：examples/row-drafts.html（ES 模块需经 HTTP 访问，例如在仓库根目录运行 `python3 -m http.server 8000` 后打开 http://localhost:8000/examples/row-drafts.html ）。

loader 仅补全上游少数无扩展名的本地模块导入，不改源码。
DOM 环境见 task_support/dom.mjs，固定 Happy DOM 不提供真实浏览器布局和原生输入法。
依赖版本、来源和许可证见 task_support/dependencies.json。
