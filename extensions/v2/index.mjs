// 扩展 v2：整数变换 n -> n * 2 + 1，并迁移 v1 导出的状态。
// options.forceMigrationFailure 为真时 migrate 抛错，供界面/检查演示“迁移失败回滚”。
export default async function createV2({resources, options = {}}) {
  const state = {schema: 2, version: '2.0.0', count: 0, total: 0, ticks: 0, doubled: 0};
  const blockers = new Map();

  await resources.timer.set(400, () => { state.ticks++; });
  await resources.events.on('document:saved', (payload) => {
    state.lastSaved = payload && payload.at;
  });
  const cmd = await resources.commands.register('extension.ping', () => ({pong: state.version}));
  if (!cmd.ok) throw new Error('v2 命令注册被拒绝: ' + cmd.reason);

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
      if (!Number.isInteger(n)) throw new Error('v2 只接受整数输入');
      state.count++;
      state.doubled++;
      state.total += n * 2;
      return n * 2 + 1;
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
        throw new Error('v2 迁移被手动触发失败（界面开关）');
      }
      if (!oldState || oldState.schema !== 1) {
        throw new Error(`v2 无法迁移 schema=${oldState && oldState.schema} 的状态（期望来自 v1）`);
      }
      state.count = oldState.count;
      state.total = oldState.total * 2;
      state.ticks = oldState.ticks;
      state.migratedFrom = fromVersion;
    }
  };
}
