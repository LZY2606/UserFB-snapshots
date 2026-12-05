// arbitrator.mjs — 双窗格滚动主导权仲裁（DOM 无关，可在 Node 中直接测试）。
//
// 关键约定（materials/requirements.md）：
//  - 只有真实用户输入（wheel/touch/keyboard/指针）或显式重放控制调用
//    userInput() 才取得主导权，并分配应用接收序号 seq；
//  - 普通 scroll 通知（handleScroll）永不取得主导权；
//  - 程序主动产生的滚动通过 applyProjection() 下发，会登记 echo 期望值；
//    随后到达的 scroll 事件若与期望值吻合，判定为回声并抑制，绝不反向同步；
//  - 两窗格几乎同时输入时，rAF 合并后只执行最新 driver（序号后者为准）；
//  - 投影下发时校验输入序号与布局代次，迟到的旧输入/旧布局直接丢弃，
//    不能把刚刚接管的用户拉回。

const defaultFrame = (cb) => {
  if (typeof requestAnimationFrame === 'function') return requestAnimationFrame(cb);
  if (typeof setTimeout === 'function') return setTimeout(() => cb(Date.now()), 0);
  cb(Date.now());
  return 0;
};

export class SyncArbitrator {
  /**
   * @param {object} [opts]
   * @param {() => number} [opts.now]
   * @param {(cb:()=>void)=>number} [opts.scheduleFrame]
   * @param {(pane:string, value:number)=>void} [opts.scrollTo] 实际写入 scrollTop
   * @param {string} [opts.initialPane='left']
   * @param {boolean} [opts.linkEnabled=true]
   * @param {number} [opts.maxTrace=400]
   */
  constructor(opts = {}) {
    this.now = opts.now || (() => (typeof performance !== 'undefined' && performance.now
      ? performance.now() : Date.now()));
    this.scheduleFrame = opts.scheduleFrame || defaultFrame;
    this.scrollTo = opts.scrollTo || null;
    this.maxTrace = opts.maxTrace || 400;

    this.seq = 0;                 // 应用接收到的输入序号（单调递增）
    this.driver = null;           // 当前主导 { pane, seq, kind, at }
    this.selectedPane = opts.initialPane || 'left'; // 关闭联动后用于恢复的选定窗格
    this.linkEnabled = opts.linkEnabled !== false;
    this.layoutRev = 0;           // 布局/对应表代次：折叠、栏宽、换表都会 +1

    /** @type {Map<string,{value:number,seq:number,at:number,token:number}>} */
    this.echoes = new Map();
    this.trace = [];
    this.listeners = new Set();
    this._frameQueued = false;
    this._flushImpl = null;
    this._progToken = 0;
  }

  onEvent(fn) {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }

  _emit(ev) {
    const record = { ...ev, at: this.now() };
    this.trace.push(record);
    if (this.trace.length > this.maxTrace) this.trace.splice(0, this.trace.length - this.maxTrace);
    for (const fn of this.listeners) {
      try { fn(record); } catch { /* 监听方异常不影响仲裁 */ }
    }
    return record;
  }

  setFlush(fn) { this._flushImpl = fn; }

  /** 真实用户输入 / 显式重放输入取得主导权。返回分配的序号。 */
  userInput(pane, kind = 'input', meta = {}) {
    const seq = ++this.seq;
    this.driver = { pane, seq, kind, at: this.now(), ...meta };
    this.selectedPane = pane;
    this._emit({ type: 'user-input', seq, pane, kind });
    this._schedule();
    return seq;
  }

  /** 仅改变“当前选定窗格”；lead=true 时（点击窗格标题/源选择按钮）同时取得主导。 */
  selectPane(pane, lead = false) {
    this.selectedPane = pane;
    this._emit({ type: 'select-pane', pane, lead });
    if (lead) return this.userInput(pane, 'select-header');
    return this.seq;
  }

  setLink(enabled) {
    this.linkEnabled = !!enabled;
    this._emit({ type: 'link', enabled: this.linkEnabled });
    if (this.linkEnabled) {
      // 恢复联动：以当前选定窗格为主导立即投影一次（不新占输入序号）。
      this.driver = { pane: this.selectedPane, seq: this.seq, kind: 'link-resume', at: this.now() };
      this._emit({ type: 'resume-from-selected', pane: this.selectedPane, seq: this.seq });
      this._schedule();
    }
  }

  /** 折叠 / 栏宽变化 / 对应表更新：布局代次 +1，请求按最新状态重算。 */
  invalidateLayout(reason = 'layout') {
    this.layoutRev += 1;
    this._emit({ type: 'layout-invalidate', rev: this.layoutRev, reason });
    this._schedule();
  }

  /** 普通 scroll 通知（例如惯性滚动）也可请求一次合并刷新，但不取得主导。 */
  requestFlush() { this._schedule(); }

  _schedule() {
    if (this._frameQueued) return;
    this._frameQueued = true;
    this.scheduleFrame(() => {
      this._frameQueued = false;
      this.flush();
    });
  }

  /** 执行一帧同步；app 注入的 flush 回调负责测量 DOM、调 engine 并 applyProjection。 */
  flush() {
    if (!this.linkEnabled) return { skipped: 'link-off' };
    const d = this.driver;
    if (!d) return { skipped: 'no-driver' };
    if (!this._flushImpl) return { skipped: 'no-flush' };
    let result;
    try {
      result = this._flushImpl({ driver: d, layoutRev: this.layoutRev }) ?? null;
    } catch (err) {
      this._emit({ type: 'flush-error', error: String(err && err.message || err) });
      throw err;
    }
    this._emit({
      type: 'flush',
      seq: d.seq, pane: d.pane, rev: this.layoutRev,
      action: result && result.action ? result.action : (result && result.skipped) || 'done',
      groupId: result && result.groupId ? result.groupId : null,
    });
    return result;
  }

  /** 登记一次程序滚动的回声期望值（由 applyProjection 内部调用）。 */
  armProgrammatic(pane, value, sourceSeq) {
    const token = (this._progToken += 1);
    this.echoes.set(pane, { value, seq: sourceSeq ?? this.seq, at: this.now(), token });
    if (typeof setTimeout === 'function') {
      setTimeout(() => {
        const e = this.echoes.get(pane);
        if (e && e.token === token) {
          this.echoes.delete(pane);
          this._emit({ type: 'echo-timeout', pane, token });
        }
      }, 500);
    }
    return token;
  }

  /**
   * 分类一个 scroll 事件：
   *  'echo' —— 我们自己的程序滚动，必须吞掉；
   *  'user' —— 非程序来源（用户滚动条/惯性/未登记移动）。
   */
  classifyScroll(pane, value) {
    const e = this.echoes.get(pane);
    if (!e) return 'user';
    const v = Number.isFinite(value) ? value : 0;
    if (Math.abs(v - e.value) <= 2) {
      this.echoes.delete(pane);
      this._emit({ type: 'echo-suppressed', pane, value: v, expected: e.value, seq: e.seq });
      return 'echo';
    }
    // 回声登记后，该窗格又收到更新的用户输入并把位置带走：旧回声作废。
    if (this.driver && this.driver.seq > e.seq && this.driver.pane === pane) {
      this.echoes.delete(pane);
      this._emit({
        type: 'echo-superseded', pane, value: v, expected: e.value,
        echoSeq: e.seq, driverSeq: this.driver.seq,
      });
      return 'user';
    }
    if (this.now() - e.at < 150 && Math.abs(v - e.value) <= 10) {
      this.echoes.delete(pane);
      this._emit({ type: 'echo-suppressed-window', pane, value: v, expected: e.value });
      return 'echo';
    }
    this.echoes.delete(pane);
    this._emit({ type: 'echo-unmatched', pane, value: v, expected: e.value });
    return 'user';
  }

  /** 窗格 scroll 事件入口：回声吞掉；普通通知不取得主导，仅在主导窗格上请求刷新。 */
  handleScroll(pane, value) {
    const kind = this.classifyScroll(pane, value);
    if (kind === 'echo') return { kind: 'echo', lead: false };
    const followDriver = !!this.driver && this.driver.pane === pane;
    this._emit({ type: 'scroll-notice', pane, value, followDriver });
    if (followDriver) this._schedule();
    return { kind: 'scroll', lead: false, followDriver };
  }

  /**
   * 下发一次投影滚动。带代次守卫：
   *  - sourceSeq 必须等于当前主导序号（旧输入的迟到投影被丢弃）；
   *  - layoutRev 必须等于当前布局代次（旧布局测量结果被丢弃）。
   * 校验通过才登记回声并写入 scrollTop。
   */
  applyProjection({ targetPane, value, sourceSeq, layoutRev }) {
    if (!this.linkEnabled) return { applied: false, reason: 'link-off' };
    if (sourceSeq != null && this.driver && sourceSeq !== this.driver.seq) {
      this._emit({
        type: 'stale-discarded', why: 'input-seq', targetPane,
        sourceSeq, driverSeq: this.driver.seq,
      });
      return { applied: false, reason: 'stale-input', sourceSeq, driverSeq: this.driver.seq };
    }
    if (layoutRev != null && layoutRev !== this.layoutRev) {
      this._emit({
        type: 'stale-discarded', why: 'layout-rev', targetPane,
        layoutRev, currentRev: this.layoutRev,
      });
      return { applied: false, reason: 'stale-layout', layoutRev, currentRev: this.layoutRev };
    }
    const seq = sourceSeq ?? this.driver?.seq ?? 0;
    const token = this.armProgrammatic(targetPane, value, seq);
    if (this.scrollTo) this.scrollTo(targetPane, value);
    this._emit({ type: 'programmatic-scroll', pane: targetPane, value, seq, token });
    return { applied: true, token };
  }

  /** 测试 / 演示重置。 */
  reset() {
    this.seq = 0;
    this.driver = null;
    this.layoutRev = 0;
    this.echoes.clear();
    this.trace.length = 0;
    this._frameQueued = false;
  }
}
