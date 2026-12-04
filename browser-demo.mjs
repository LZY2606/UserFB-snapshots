/**
 * Browser demo launcher. Starts the local server and prints the URL plus the
 * exact click-by-click browser steps. Run: `node browser-demo.mjs`.
 *
 * This script does not drive the browser itself (no bundled automation); it
 * opens the same page the UI is served on. If your environment supports
 * opening a browser, it tries to launch one read-only; failure to launch is
 * reported and the URL remains usable manually.
 */

import {spawn} from 'node:child_process';
import {startServer} from './server.mjs';

const port = Number(process.argv[2] ?? process.env.PORT ?? 4180);
let app;
try {
  app = await startServer({port});
} catch (error) {
  console.error(
    error.code === 'EPERM' || error.code === 'EACCES'
      ? `无法绑定本地端口 ${port}（${error.code}）：此环境禁止本地监听。\n` +
        '请在允许本地端口的终端直接运行：node browser-demo.mjs 4180'
      : `启动失败：${error.message}`,
  );
  process.exit(1);
}
const url = app.baseUrl;

console.log(`HOST_DIALOG_BROKER_READY ${url}`);
console.log(`
浏览器演示（两个应用窗口、队列与等待关系同页显示）：

  1. 打开 ${url} 。顶部状态应为“已连接本地服务”。
  2. 右侧“演示”点【嵌套正常返回】：
     - 窗口 A 出现父框 p 与紫色子框 c（子框立即打开，越过父框串行）。
     - 先点父框“确认”：出现提示“父框暂不能继续（子框 c 仍打开）”。
     - 点子框“确认”：父框出现“子框：c 确认”，随后父框可“确认”，草稿保留。
  3. 点【跨窗等待环】：等待图先出现 a→b（琥珀色跨窗）、b→c；
     再尝试 c→a 被拒绝，红色横幅显示 a→b→c→a，三个对话框与输入原样保留。
  4. 点【关闭窗口】：窗口 A 关闭并只取消 x、z；窗口 B 的 y 收到
     “窗口关闭取消”（confirmed=false），y、q 仍打开且草稿保留；可点“重新打开”。
  5. 点【迟到点击】：r 先以 timeout（seq 较早）完成；随后“确认”记为迟到
     （事件日志黄色 late 行），r 只有一次终态。
  6. 补充：点【子框取消交回父框】看父框收到取消而非确认；点【同窗 FIFO】
     看同窗口无关请求串行出队。

手工操作：窗口底部表单新建请求（可填超时毫秒）；对话框内输入会自动持久化；
点“帮助 / 子请求”创建显式子请求；“登记等待边”表单可手工建边并观察环路拒绝。
`);

// Optionally open the page; ignore failures (sandboxed / headless hosts).
const opener = process.platform === 'darwin' ? 'open' : process.platform === 'win32' ? 'start' : 'xdg-open';
try {
  spawn(opener, [url], {stdio: 'ignore', detached: true}).unref();
} catch {
  /* manual open is fine */
}

const shutdown = async () => {
  await app.close();
  process.exit(0);
};
process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);
