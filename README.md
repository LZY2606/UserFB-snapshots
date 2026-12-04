# 移动应用选择结果的重建接续（Android 混合应用）

Java 原生宿主（`android.app.Activity` + `WebView`，**无 AndroidX、无网络库、无第三方运行库**）
内嵌一个本地网页。用户通过系统文档选择器（SAF `ACTION_OPEN_DOCUMENT`）挑选文本文件，
经网页确认后插入当前草稿。随包提供两个本地文本样例，不经过任何网络。

- 目标/编译 SDK：API 35；minSdk 26；manifest **不声明任何权限**（SAF 不需要存储/网络权限）。
- 业务规则只有一份实现：`app/src/main/assets/web/bridge-core.js`，
  WebView 与 Node 测试加载的是同一个文件。
- Java 侧只负责生命周期、选择器、URI 读取与文件持久化，不含任何路由/去重业务逻辑。

## 目录

```
app/src/main/
  AndroidManifest.xml                 无 INTERNET、无存储权限
  java/com/example/draftpicker/
    MainActivity.java                 WebView 宿主 + SAF 选择器 + 结果回投
    pick/PickLedger.java              requestCode→requestId 台账（落盘，进程回收可恢复）
    pick/DocumentTextReader.java      ContentResolver 读文本，错误码显式化
    pick/PickEvent.java               result/cancel/error 事件
    sample/SampleStore.java           随包 assets 文本样例
    store/JsonFileStore.java          原子 JSON 文件存储（tmp+rename）
    web/AndroidBridge.java            @JavascriptInterface 存储/选择器/样例桥
  assets/web/
    bridge-core.js                    唯一状态机：请求、握手、待领取区、回执
    app.js                            页面控制器（设备/浏览器双适配器）
    index.html styles.css
    samples/                          随包本地文本样例（含 materials/example.txt 副本）
tools/
    build-apk.sh                      仅用 SDK 构建工具的命令行打包（无需 Gradle）
    jvm-lint.sh                       无 SDK 时的 Java 平台桩类型检查
    static-server.mjs                 桌面浏览器演示服务器（Node 标准库）
test/checks.mjs                       三组真实实现检查（normal/counterexample/recovery）
test/server-smoke.mjs                 演示服务器无端口冒烟测试
```

## 一、构建与启动（需要 Android SDK，模拟器或真机）

前置：安装 JDK 17 与 Android SDK 组件（一次性）：

```bash
sdkmanager "platforms;android-35" "build-tools;35.0.0" "platform-tools"
```

打包、安装、启动（全程不联网拉依赖，classpath 只有 `android.jar`）：

```bash
export ANDROID_HOME=~/Library/Android/sdk      # 按实际 SDK 路径
./tools/build-apk.sh
"$ANDROID_HOME/platform-tools/adb" install -r build/draftpicker.apk
"$ANDROID_HOME/platform-tools/adb" shell am start -n com.example.draftpicker/.MainActivity
```

## 二、桌面浏览器演示（无需模拟器/真机）

同一份网页在浏览器里自动切换为 `localStorage` + `<input type="file">` 适配器，
状态机代码与设备上完全一致：

```bash
node tools/static-server.mjs        # 打开 http://localhost:8765/
```

页面操作：

1. 顶部切换**草稿 A / B**；在文本框编辑内容（每次编辑版本号 +1 并持久化）。
2. 点 **从系统文档选择器插入文本文件**：浏览器弹出本地文件选择；
   或点 **随包本地样例** 按钮，样例走与 SAF 完全相同的结果路由。
3. 结果到达后出现**待确认插入**卡片：点「确认插入」才写入草稿并落盘回执；
   点「暂不插入」则退回待领取区，草稿不动。
4. 底部演示工具（仅浏览器模式）：**模拟重复结果回调**、**模拟宿主读取错误**。
5. 「重载页面」按钮等价于 WebView 重建：新实例先握手，再决定结果去向。

## 三、自动化检查（本机 Node 即可，无需设备）

```bash
node task_support/check-inputs.mjs  # 输入材料完整性（随任务提供）
node task_support/run-checks.mjs    # 三组检查，53 条断言，驱动真实 bridge-core.js
node test/server-smoke.mjs          # 演示服务器路由/越界拦截
bash tools/jvm-lint.sh              # 全部 Java 源码平台桩类型检查
```

`test/checks.mjs` 导出 `checks` 数组（normal / counterexample / recovery），
每项 `{name, run(c)}`，用 `c.equal` / `c.ok` 断言：

| 分组 | 覆盖的 cases.json 场景 | 关键断言 |
| --- | --- | --- |
| normal | 结果归属发起草稿，切到另一草稿不插入当前文档 | 先落盘请求身份与草稿版本；结果进入 A 的待领取区、B 内容不变；回 A 握手领取后才插入；回执重建后仍在 |
| counterexample | deliver→ack→reload→redeliver，草稿只插入一次 | 首次确认写回执；重复确认/重载后重放/再确认全部被回执拦截，文本只出现一次；重建后无活实例 |
| recovery | 取消草稿仍为 old；权限/失效显式报错 | 取消无回执、草稿不变；`PERMISSION_DENIED`/`DOCUMENT_UNAVAILABLE` 不产生结果与假完成态；模拟进程死亡后请求可定位发起者、未握手结果入待领取区；旋转后同草稿新实例握手可直接交付；未确认结果在重建握手时收入待领取区 |

## 四、关键设计如何对应需求

1. **点击选择前先保存请求身份与发起草稿版本**
   `CoreState.beginPick()` 生成 `requestId`（含 `draftId`、`draftVersion`、`awaiting`）
   并立即 `persist()`；网页随后才调 `AndroidBridge.pickFile()`。
   Java 侧 `PickLedger.allocate()` 先把 `requestCode→requestId` 写入
   `pick-ledger.json`（tmp+rename 原子落盘），再 `startActivityForResult`。
   进程被回收后，`onActivityResult` 凭 requestCode 找回 requestId，
   网页侧再凭 requestId 找回发起草稿与版本。

2. **WebView 重建后先握手，结果只交给同一草稿的新页面实例**
   每次页面加载生成新 `instanceId` 并调用 `handshake()`。
   握手实例**只存内存、不持久化**：进程恢复后、新页面握手前 `instance=null`，
   期间到达的结果只能进待领取区，不可能绕过握手直接插入。
   `routeResult` 仅在「当前草稿 == 结果归属草稿 && 已握手」时 `deliver`，否则 `inbox`。

3. **切换草稿 → 待领取区，不能插到当前文档**
   `switchDraft` 清空活实例；属于其他草稿的结果登记在该草稿自己的 inbox，
   握手只返回本草稿的待领取项。normal 组有专门断言。

4. **确认插入后持久化回执，刷新/重复回调不能再次插入**
   `confirmInsert` 先把 `resultId` 写入 `receipts[draftId]` 并落盘，再追加文本；
   同一 resultId 的任何后续确认/重放都返回 `duplicate` / `already-applied`。

5. **取消不清草稿；权限/失效明确报错且无虚假完成态**
   `routeCancel` 只把请求置 `cancelled`；`routeError` 置 `error` 并保留
   `PERMISSION_DENIED`、`DOCUMENT_UNAVAILABLE`、`FILE_TOO_LARGE` 等错误码，
   两条路径都不创建 result、不写回执、不改草稿。`DocumentTextReader`
   把 `SecurityException`/`IOException` 分别翻译成上述错误码回投网页。

## 五、手工验证步骤（注明设备要求）

### A. Activity 旋转重建 —— 需要模拟器或真机

1. 草稿 A 输入 `before`，点选择按钮，在系统选择器界面**直接旋转屏幕**
   （模拟器 `Ctrl+Left/Right` 或快捷工具栏旋转）。
2. 选择一个 `.txt` 文件返回。预期：页面重新加载并出现握手日志；
   若返回时页面仍在草稿 A，结果进入确认卡片；确认后文本追加在 `before` 之后，
   事件日志可见新实例 ID 与持久化回执数 +1。
3. 再次旋转，文本与回执仍然存在（状态来自 `state.json`，不依赖内存）。

### B. 宿主进程被系统回收后恢复 —— 需要模拟器或真机（开发者选项）

> 这是「系统回收」路径；**用户在设置里强制停止**会清掉任务栈且不承诺旧选择器结果，
> 不在承诺范围内（见 materials/requirements.md）。

1. 草稿 A 点选择按钮，等系统文件选择器出现。
2. `adb shell am kill com.example.draftpicker`
   （或开发者选项 →「后台进程限制」设为「不允许后台进程」后按 Home 触发回收；
   可用 `adb shell dumpsys activity processes | grep draftpicker` 确认进程已死）。
3. 回到选择器选文件返回。预期：Activity/进程重建，`PickLedger` 从磁盘恢复，
   结果凭 requestCode 找到原 requestId；因新页面尚未/刚刚握手，结果先入 A 的待领取区，
   顶部出现「恢复出 N 条……已放入待领取区」横幅，**不会自动插入**。
4. 在待领取区点「领取并确认」→「确认插入」，文本才进入草稿 A；杀掉应用重进，回执仍在。

### C. 网页重载 —— 浏览器即可演示，设备行为等价

1. 发起选择并让结果到达（出现确认卡片），**先不要确认**，点「重载页面」。
2. 预期：新实例握手后，未确认结果出现在**待领取区**而非自动插入。
3. 确认插入后再点「重载页面」，并使用「模拟重复结果回调」：
   预期横幅提示回执拦截，草稿中文本只出现一次（counterexample 组自动化覆盖）。

### D. 切换草稿时返回结果 —— 浏览器即可完整演示（设备同理）

1. 草稿 A 点选择按钮；在选择器/文件弹窗出现期间切到草稿 B（浏览器演示可直接切换）。
2. 完成选择。预期：横幅说明结果归属草稿 A，已入 A 的待领取区，
   草稿 B 内容一字未动；切回 A 握手后才能领取（normal 组自动化覆盖）。

### E. 取消与失败路径 —— 浏览器可演示取消与模拟错误；真实权限/失效需设备

- 浏览器：发起选择后在文件弹窗按 Esc 取消 → 草稿不变、无回执；
  点「模拟宿主读取错误」→ 红色错误横幅，无插入完成状态（recovery 组自动化覆盖）。
- **仅设备可验证真实失效**：选一个位于可移动存储/云盘提供方的文件，
  在返回前断网或移除介质，观察 `DOCUMENT_UNAVAILABLE`；
  或用 `adb shell appops set com.example.draftpicker READ_EXTERNAL_STORAGE ignore`
  后重试，观察显式权限错误而非假成功。

## 六、本机环境说明

当前交付环境没有可访问的 Android SDK，且沙箱禁止绑定本地端口，
因此 APK 实际编译与服务器实跑需在你本机执行；仓库内已用
平台桩类型检查（`jvm-lint.sh`）、无端口冒烟测试与 53 条状态机断言
保证 Java/JS 两侧代码可编译、行为可验证。
