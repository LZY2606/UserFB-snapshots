做一个 Android 混合应用，Java 宿主里嵌原生 WebView 页面，让用户从系统文档选择器挑一个文本文件并插入当前草稿。只用 Android SDK API 35 和平台类，不加 AndroidX、网络库或 Python；随包提供可选择的本地文本样例。
点击选择前先保存请求身份和发起草稿版本，Activity 旋转重建、宿主进程被系统回收再恢复后，返回结果仍能找到发起者。WebView 重建后先握手，结果只交给同一草稿的新页面实例；切换到另一草稿时放入待领取区，不能插到当前文档。网页确认插入后持久化回执，刷新或重复结果回调不能再次插入。用户取消选择不清空草稿；拿不到读取权限或文件已失效时明确报错，不留下虚假的插入完成状态。提供 Activity 重建、网页重载和切换草稿时返回结果的验证步骤，说明哪些检查需模拟器或真机。

Android平台工具链是明确的构建前提，不使用第三方运行库。系统回收恢复测试与用户强制停止分开；强制停止不承诺继续收到旧系统结果。样例文本在materials/example.txt。参考平台生命周期：https://developer.android.com/guide/components/activities/activity-lifecycle 。
