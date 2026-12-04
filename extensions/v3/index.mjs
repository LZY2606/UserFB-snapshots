// 扩展 v3：整数变换 n -> n * 3 - 1，可接收来自 v1 或 v2 的状态。
// 用于演示“连续升级两次”：v1 -> v2 -> v3。
export default async function createV3({resources, options = {}}) {
  const state = {schema: 3, version: '3.0.0', count: 0, total: 0, ticks: 0, tripled: 0};
  const blockers = new Map();

  await resources.timer.set(300, () => { state.ticks++; });
  await resources.events.on('document:saved', (payload) => {
    state.lastSaved = payload && payload.at;
  });
  const cmd = await resources.commands.register('extension.ping', () => ({pong: state.version}));
  if (!cmd.ok) throw new Error('v3 命令注册被拒绝: ' + cmd.reason);

  function hold(callId, holdMs) {
    let resolve;
    const promise = new Promise((r) => { resolve = r; });
    const timer = setTimeout(() => { blockers.delete(callId); resolve(); }, holdMs);
    blockers.set(callId, {resolve, timer});
    return promise;
  }

  return {
    version: state.version,

    async transform(input, callId) {
      if (input && input.holdMs) await hold(callId, input.holdMs);
      const n = Number(input.value);
      if (!Number.isInteger(n)) throw new Error('v3 只接受整数输入');
      state.count++;
      state.tripled++;
      state.total += n * 3;
      return n * 3 - 1;
    },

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

    async migrate(oldState, fromVersion) {
      if (options.forceMigrationFailure) {
        throw new Error('v3 迁移被手动触发失败（界面开关）');
      }
      if (!oldState || (oldState.schema !== 1 && oldState.schema !== 2)) {
        throw new Error(`v3 无法迁移 schema=${oldState && oldState.schema} 的状态`);
      }
      const factor = oldState.schema === 1 ? 3 : oldState.schema === 2 ? 1.5 : 1;
      state.count = oldState.count;
      state.total = Math.round(oldState.total * factor);
      state.ticks = oldState.ticks;
      state.migratedFrom = fromVersion;
    }
  };
}
