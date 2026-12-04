// 扩展 v1（本地包，非插件商店）：整数变换 n -> n + 1。
// 启动时申请三类受控资源；持有可阻塞的调用，便于界面演示“活动调用未完成”。
export default async function createV1({resources}) {
  const state = {schema: 1, version: '1.0.0', count: 0, total: 0, ticks: 0};
  const blockers = new Map();

  // —— 申请受控资源（每个请求都带 v1 的代次）——
  await resources.timer.set(500, () => { state.ticks++; });
  await resources.events.on('document:saved', (payload) => {
    state.lastSaved = payload && payload.at;
  });
  const cmd = await resources.commands.register('extension.ping', () => ({pong: state.version}));
  if (!cmd.ok) throw new Error('v1 命令注册被拒绝: ' + cmd.reason);

  function hold(callId, holdMs) {
    let resolve;
    const promise = new Promise((r) => { resolve = r; });
    // 兜底超时：即使界面忘记手动释放，调用也不会永久挂住宿主。
    const timer = setTimeout(() => { blockers.delete(callId); resolve(); }, holdMs);
    blockers.set(callId, {resolve, timer});
    return promise;
  }

  return {
    version: state.version,

    async transform(input, callId) {
      if (input && input.holdMs) await hold(callId, input.holdMs);
      const n = Number(input.value);
      if (!Number.isInteger(n)) throw new Error('v1 只接受整数输入');
      state.count++;
      state.total += n;
      return n + 1;
    },

    // 界面“手动释放调用”按钮走这个入口。
    release(callId) {
      const b = blockers.get(callId);
      if (!b) return false;
      clearTimeout(b.timer);
      blockers.delete(callId);
      b.resolve();
      return true;
    },

    async exportState() {
      return {...state};
    },

    async migrate() {
      throw new Error('v1 是最旧版本，不承担迁移目标');
    }
  };
}
