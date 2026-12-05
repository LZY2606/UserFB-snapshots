// getter 调用计数。教学演示用它证明"展开属性不会运行 getter"。
//
// 计数只记录被包装过的 getter；比较计数前后差即可区分
// "展开（0 次）"与"用户点了求值（恰好 1 次）"。

const COUNTS = new WeakMap();
const NAMES = new WeakMap();

export class CallMetrics {
  constructor() {
    this.counts = COUNTS;
    this.names = NAMES;
    this.total = 0;
    this.byName = new Map();
  }

  /** 包装 getter：每次真正被调用时计数，再执行原函数。 */
  wrap(name, getter) {
    if (typeof getter !== 'function') return getter;
    const metrics = this;
    const wrapped = function measuredGetter(...args) {
      metrics.counts.set(wrapped, (metrics.counts.get(wrapped) || 0) + 1);
      metrics.record(name, 1);
      return getter.apply(this, args);
    };
    // 保持可辨识的名字，便于面板显示；不设置任何会触发用户代码的属性。
    try {
      Object.defineProperty(wrapped, 'name', {value: name, configurable: true});
    } catch {
      /* 严格环境或不可配置时不强求 */
    }
    this.counts.set(wrapped, 0);
    this.names.set(wrapped, name);
    return wrapped;
  }

  record(name, amount) {
    this.total += amount;
    this.byName.set(name, (this.byName.get(name) || 0) + amount);
  }

  /** 查询某个（可能是包装后的）getter 的累计调用次数。 */
  callsFor(getter) {
    return this.counts.get(getter) ?? 0;
  }

  /** 该 getter 是否被本计数器包装过。未包装时调用次数只能由调用方自证。 */
  isTracked(getter) {
    return this.counts.has(getter);
  }

  nameOf(getter) {
    return this.names.get(getter) ?? (typeof getter === 'function' ? getter.name : null);
  }

  totalCalls() {
    return this.total;
  }

  list() {
    return [...this.byName.entries()].map(([name, calls]) => ({name, calls}));
  }

  /** 导出快照，用于断言某段操作没有新增调用。 */
  snapshot() {
    return {total: this.total, byName: new Map(this.byName)};
  }

  differenceSince(snapshot) {
    const perGetter = [];
    for (const [name, calls] of this.byName) {
      const before = snapshot.byName.get(name) || 0;
      if (calls !== before) perGetter.push({name, calls, before, delta: calls - before});
    }
    return {total: this.total - snapshot.total, getters: perGetter};
  }
}

/** 全局计数：属性访问绝不应改变它。 */
export const globalMetrics = new CallMetrics();
