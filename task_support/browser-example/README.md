# Blockly `variables_let` 浏览器人工检查示例

本目录是一个可直接在浏览器中打开的静态示例，用来人工检查局部临时量块的
下拉选项、同名区分和越界警告。

## 构建与运行

在仓库根目录执行（Node 18+，无需安装依赖，TypeScript 由 task_support/vendor 提供）：

```sh
node task_support/build-browser.cjs
```

然后用任意静态服务器以**仓库根目录**为根启动，例如：

```sh
python3 -m http.server 8080
```

浏览器打开：

```
http://localhost:8080/task_support/browser-example/index.html
```

> 沙箱环境可能禁止监听本地端口或打开浏览器；在你自己的机器上执行上面的命令即可。
> 示例通过 ESM 导入 `.task-build/core/blockly.js`、`.task-build/blocks/*.js`、
> `.task-build/en.js` 与 `.task-build/generators/javascript.js`。
> `build-browser.cjs` 会额外清理逐文件转译无法消除的跨模块类型导出，
> 使原生 ESM 链接能够成功。

## 页面内容

- 左侧工具箱的「局部变量 variables_let」分类提供标准 `variables_let` 块以及原有
  `variables_get` / `variables_set` / `math_change` 块；「数学」分类提供 `math_number`。
- 打开页面会自动载入「嵌套同名示例」：全局 `x=3`，外层 `let x=1`，内层
  `let x=2` 且内层 DO 中有 `change x by 1` 与对内层 `x` 的读取，外层 DO
  链上还有对外层 `x` 的读取，`let` 的 NEXT 链上读取全局 `x`。
- 「载入悬空引用（看警告）」按钮载入一个声明块与一个不在其 DO 中的 set 引用，
  引用块上应出现黄色警告图标；`Blockly.Variables.getScopeErrors(workspace)`
  与警告内容一致。
- 「生成并运行 JavaScript」按钮显示生成代码并在页面内执行，展示
  `pInner=3, pOuter=1, pGlobal=3`；对悬空工作区生成代码会抛出
  `code = BLOCKLY_LOCAL_OUT_OF_SCOPE` 且带 `blockId` / `variableId` 的错误。

## 人工检查点

1. 把引用块接进 `variables_let` 的 `do` 槽后打开 VAR 下拉：同名 `x` 选项按变量
   ID 全部保留，标签带 `(global)` / `(local <声明块ID前8位>)` 出处后缀。
2. 把引用拖出 DO：引用块保留、显示名不变、出现警告；重新接回后警告消失。
3. 删除 `variables_let` 声明（或删除整个声明栈后 Ctrl/Cmd+Z）：引用身份与
   声明块/变量 ID 按当前结构恢复。
