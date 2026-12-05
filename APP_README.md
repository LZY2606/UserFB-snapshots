# 应用模型编辑器 · 安全级联删除

只用 Java 标准库（`com.sun.net.httpserver`）和浏览器原生 API 实现的模型编辑应用。
模型含页面（page）、控件（control）、共享样式（style）三类对象：拥有关系是一棵森林，
非拥有引用是带类型约束的图（page.defaultStyle→style、control.style→style、
control.navigateTo→page）。不使用图数据库，模型在内存中由单次锁保证提交原子性。

## 启动

```bash
javac -encoding utf-8 -d build/classes src/server/*.java
java -cp build/classes server.ModelServer     # 默认 8080 端口，PORT=xxxx 可改
# 浏览器打开 http://localhost:8080
```

## 检查

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 应用检查（编译并启动真实服务，走 HTTP API 断言）
```

沙箱内无法验证 socket 时，可跑纯内存核心冒烟测试（不绑定端口）：

```bash
javac -encoding utf-8 -d build/classes src/server/*.java test/SmokeTest.java
java -cp build/classes SmokeTest     # 输出 SMOKE_OK
```

## 浏览器演示步骤（真实界面操作）

1. 打开 `http://localhost:8080`，左侧为拥有森林：page-home 拥有 panel-main，
   panel-main 拥有 lbl-title、btn-save；style-primary / style-danger 是共享样式根。
   每个对象下方列出其引用（如 btn-save.style → style-primary）。
2. 点 **panel-main** 的「删除」：右侧出现删除预览——闭包为
   panel-main、lbl-title、btn-save（含全部拥有后代，不沿引用扩散）；
   无悬空引用时直接可提交。
3. 点 **style-primary** 的「删除」：闭包只有 style-primary（样式无拥有后代），
   但 page-home.defaultStyle、panel-main.style、btn-save.style 三条存活引用悬空，
   逐条列出。每条必须选「断开」或「重定向」——重定向下拉框只给出类型兼容的
   存活对象（style-danger）。全部解决后「提交删除」才可点击。
4. 提交后「提交结果」区展示：已删除闭包、每条存活引用的原目标与重定向结果，
   顶部版本号递增。
5. 版本失效演示：对某对象点「删除」生成预览后**不要提交**，先在左下表单新建一个
   对象（挂在被删子树下），再点「提交删除」——服务端返回 STALE_PLAN，
   界面提示后自动按当前版本重新计算闭包（新挂入的节点会出现在新闭包中），
   不会套用旧闭包。
6. 类型约束演示：删除 style-danger 时若尝试把引用重定向到 page 类型对象，
   下拉框根本不提供该选项；通过 API 强发也会被 409 INCOMPATIBLE_TYPE 拒绝，
   模型保持不变。
7. 撤销演示：提交一次删除后点顶部「撤销上次删除」，被删对象以原 ID、
   原拥有边、原引用恢复。若删除后先用表单新建了同 ID 对象，撤销会被
   409 UNDO_CONFLICT 拒绝，且不会覆盖已占用该 ID 的新对象。

## 设计要点

- **删除闭包**：沿拥有边（children）BFS，绝不沿非拥有引用扩散。
- **预览绑定版本**：preview 返回 planId + revision；commit 时 revision 不一致即
  409 STALE_PLAN，前端自动重新预览，旧闭包不会被复用。
- **原子提交**：先校验全部决议（每条悬空引用恰好一个决议、重定向目标存活、
  不在闭包内、类型兼容），全部通过后才一次性修改引用与拥有树；任一失败模型原样。
- **撤销**：恢复整棵被删子树的原身份与幸存者的原引用；恢复前检查所有 ID，
  任一被后续创建占用即整体拒绝（UNDO_CONFLICT），不覆盖、不部分恢复。

## API

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | /api/model | 完整模型快照（revision + objects） |
| POST | /api/create | 新建对象（id/type/name/parent/refs），ID 冲突 409 |
| POST | /api/delete/preview | 生成删除计划：闭包 + 悬空引用 + 兼容候选 |
| POST | /api/delete/commit | 提交计划 + 每条悬空引用的决议（disconnect/redirect） |
| POST | /api/undo | 撤销最近一次删除提交 |
