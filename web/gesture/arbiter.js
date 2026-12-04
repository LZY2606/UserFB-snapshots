// 手势仲裁组件（DOM 无关核心）
// ---------------------------------------------------------------------------
// 原生 JS 实现的 Pointer Events 竞争状态机：
//   * 首个触点开始一个竞争会话，位移不足 threshold（默认 6 逻辑像素 / CSS px）
//     时只观望，不触发任何手势；
//   * 侧栏内竖向位移先越阈 -> sidebar-scroll 获胜；
//   * 画布卡片上横向位移先越阈 -> card-drag 获胜；
//   * 同一步同时越阈时，触发位移更大者胜；位移相等时竖向（scroll）优先；
//   * 第二触点只在任何识别器胜出之前加入才允许 pinch-zoom；胜出后加入的
//     新触点被标记 rejected，不能抢走原手势；
//   * 每个落败识别器恰好收到一次 cancel；pointercancel / abort(blur) 结束
//     当前竞争，并对本次会话获取过的捕获各释放一次；
//   * 每个会话在 pointerdown 时快照配置，之后 setConfig（例如刷新配置）
//     不影响进行中的手势，只影响之后的新会话。
//
// 该模块不依赖 DOM：输入是归一化的事件普通对象，DOM 适配层（dom-bridge.js）
// 负责把原生 PointerEvent 转换成它；脚本重放（script.js）直接喂合成步骤。

export const DEFAULT_CONFIG = Object.freeze({
  threshold: 6, // 逻辑像素：轴位移 >= threshold 视为越阈（< 6 只观望）
  pinchThreshold: 6, // 双指间距变化阈值
  tieBreak: 'vertical', // 同距同时越阈时竖向优先
  pinchEnabled: true, // 胜出前的第二触点是否允许双指缩放
});

// 区域 -> 竞争分组。同一分组内的第二触点才可能加入双指手势。
export const ZONE_FAMILY = Object.freeze({
  sidebar: 'sidebar',
  'sidebar-card': 'sidebar',
  canvas: 'canvas',
  'canvas-card': 'canvas',
});

// 识别器定义：distance 给出该识别器的触发位移（逻辑像素，非负）。
// axis 用于同一步同时越阈时的等距裁决（y=竖向优先于 x=横向，dist 最后）。
export const RECOGNIZER_DEFS = Object.freeze([
  {
    id: 'sidebar-scroll',
    gesture: 'scroll',
    label: '侧栏竖向滚动',
    axis: 'y',
    axisRank: 2,
    zones: ['sidebar', 'sidebar-card'],
    distance: (p) => Math.abs(p.y - p.startY),
  },
  {
    id: 'card-drag',
    gesture: 'drag',
    label: '卡片拖动',
    axis: 'x',
    axisRank: 1,
    zones: ['sidebar-card', 'canvas-card'],
    distance: (p) => Math.abs(p.x - p.startX),
  },
  {
    id: 'pinch-zoom',
    gesture: 'pinch',
    label: '双指缩放',
    axis: 'dist',
    axisRank: 0,
    zones: ['canvas', 'canvas-card'],
    multi: true,
    distance: (_p, session) => {
      const pts = session ? [...session.pointers.values()] : [];
      if (pts.length < 2 || !session.pinchStartDist) return 0;
      const span = Math.hypot(pts[0].x - pts[1].x, pts[0].y - pts[1].y);
      return Math.abs(span - session.pinchStartDist);
    },
  },
]);

const round2 = (n) => Math.round(n * 100) / 100;

function normalizeEvent(raw, seq) {
  const e = raw && typeof raw === 'object' ? raw : {};
  const type = e.type || 'pointermove';
  const pointerId = Number.isFinite(e.pointerId) ? e.pointerId : 1;
  return {
    seq,
    type,
    pointerId,
    pointerType: e.pointerType || 'mouse',
    x: Number.isFinite(e.x) ? e.x : 0,
    y: Number.isFinite(e.y) ? e.y : 0,
    zone: e.zone || null,
    cardId: e.cardId || null,
    node: e.node || null,
    zoneNode: e.zoneNode || null,
    synthetic: !!e.synthetic,
    reason: e.reason || null,
    ts: Number.isFinite(e.ts) ? e.ts : seq * 16,
  };
}

export class GestureArbiter {
  /**
   * @param {object} [options]
   * @param {Partial<typeof DEFAULT_CONFIG>} [options.config] 基础配置（仅用于新会话快照）
   * @param {Record<string, GestureHandler>} [options.handlers] 按识别器 id 的效果处理器
   * @param {{acquire?:(pointerId:number,target:any)=>void, release?:(pointerId:number,target:any)=>void}} [options.capture]
   *        捕获适配器：浏览器里接 Element.setPointerCapture / releasePointerCapture；
   *        Node 测试里传记录调用的假适配器。
   * @param {Array<typeof RECOGNIZER_DEFS[number]>} [options.recognizers] 覆盖识别器定义（复用/扩展用）
   */
  constructor(options = {}) {
    this.baseConfig = { ...DEFAULT_CONFIG, ...(options.config || {}) };
    this.handlers = options.handlers || {};
    this.captureAdapter = options.capture || null;
    this.recognizerDefs = options.recognizers || RECOGNIZER_DEFS;

    this.session = null;
    this.records = []; // 每次 dispatch 的逐步轨迹（重放面板数据源）
    this.wins = []; // 每次裁决胜出记录（仅在胜出瞬间追加）
    this.cancelCount = 0; // 累计 cancel 投递次数（每个识别器每会话至多一次）
    this.capture = { acquired: 0, released: 0 };
    this._seq = 0;
    this._sessionSeq = 0;
    this._listeners = new Map();
  }

  // ---- 极简事件总线（app / 测试订阅 win、cancel、step、session-end） ----
  on(type, fn) {
    if (!this._listeners.has(type)) this._listeners.set(type, new Set());
    this._listeners.get(type).add(fn);
    return () => this.off(type, fn);
  }
  off(type, fn) {
    this._listeners.get(type)?.delete(fn);
  }
  emit(type, detail) {
    for (const fn of this._listeners.get(type) || []) {
      try {
        fn(detail);
      } catch (err) {
        // 监听者异常不能打断仲裁状态机
        console.error('[GestureArbiter] listener error', type, err);
      }
    }
  }

  /** 刷新配置：只更新基础值；进行中的会话使用创建时的快照，不受影响。 */
  setConfig(patch = {}) {
    const next = { ...this.baseConfig, ...patch };
    if (Number.isFinite(next.threshold) && next.threshold < 0) next.threshold = 0;
    if (Number.isFinite(next.pinchThreshold) && next.pinchThreshold < 0)
      next.pinchThreshold = 0;
    this.baseConfig = next;
    return { ...this.baseConfig };
  }

  getConfig() {
    return { ...this.baseConfig };
  }

  /** 清空轨迹与当前会话（重放台“重置”使用；计数归零）。 */
  reset() {
    this.session = null;
    this.records = [];
    this.wins = [];
    this.cancelCount = 0;
    this.capture = { acquired: 0, released: 0 };
    this._seq = 0;
  }

  /** 外部入口：分发一个归一化（或原始 PointerEvent 形状的）输入步骤。 */
  dispatch(raw) {
    const e = normalizeEvent(raw, this._seq++);
    const rec = {
      seq: e.seq,
      ts: e.ts,
      type: e.type,
      pointerId: e.pointerId,
      pointerType: e.pointerType,
      x: round2(e.x),
      y: round2(e.y),
      zone: e.zone,
      cardId: e.cardId,
      synthetic: e.synthetic,
      candidates: [],
      winner: this.session?.winnerId || null,
      cancels: [],
      cancelCount: this.cancelCount,
      captureReleased: [],
      note: '',
      rejected: false,
      aborted: false,
      endReason: null,
    };
    this.records.push(rec);
    try {
      switch (e.type) {
        case 'pointerdown':
          this._onDown(e, rec);
          break;
        case 'pointermove':
          this._onMove(e, rec);
          break;
        case 'pointerup':
          this._onUp(e, rec);
          break;
        case 'pointercancel':
          this._abortCurrent(e, 'pointercancel', rec);
          break;
        case 'abort':
          this._abortCurrent(e, e.reason || 'external-abort', rec);
          break;
        default:
          rec.note = `unknown-event:${e.type}`;
      }
    } catch (err) {
      rec.error = err && err.message ? String(err.message) : String(err);
      this.emit('error', err);
    }
    rec.cancelCount = this.cancelCount;
    rec.winner = this.session?.winnerId || rec.winner || null;
    this.emit('step', rec);
    return rec;
  }

  /** 窗口失焦等外部中断。 */
  abort(reason = 'window-blur') {
    return this.dispatch({ type: 'abort', reason });
  }

  // ---- 捕获（计数 + 适配器） ----
  _acquire(s, pointerId, target) {
    s.captured.set(pointerId, target || null);
    this.capture.acquired += 1;
    try {
      this.captureAdapter?.acquire?.(pointerId, target);
    } catch (err) {
      this.emit('error', err);
    }
  }

  _releaseOne(s, pointerId, rec) {
    if (!s.captured.has(pointerId)) return;
    const target = s.captured.get(pointerId);
    s.captured.delete(pointerId);
    this.capture.released += 1;
    rec.captureReleased.push(pointerId);
    try {
      this.captureAdapter?.release?.(pointerId, target);
    } catch (err) {
      this.emit('error', err);
    }
  }

  _releaseAll(s, rec) {
    for (const pointerId of [...s.captured.keys()]) this._releaseOne(s, pointerId, rec);
  }

  // ---- pointerdown ----
  _onDown(e, rec) {
    if (!this.session) {
      const config = { ...this.baseConfig }; // 规则快照：本会话全程使用
      const s = {
        id: ++this._sessionSeq,
        config,
        zone: e.zone,
        family: ZONE_FAMILY[e.zone] || null,
        phase: 'pending', // pending | resolved | ended
        primaryId: e.pointerId,
        pointers: new Map(), // 参与竞争的触点
        late: new Map(), // 胜出后才加入的触点（不能抢手势）
        captured: new Map(),
        candidates: new Map(), // id -> { def, crossed }
        canceled: new Set(),
        cancels: [],
        winnerId: null,
        pinchStartDist: 0,
      };
      this.session = s;
      s.pointers.set(e.pointerId, {
        id: e.pointerId,
        x: e.x,
        y: e.y,
        px: e.x,
        py: e.y,
        startX: e.x,
        startY: e.y,
        zone: e.zone,
        cardId: e.cardId,
        node: e.node,
      });
      this._acquire(s, e.pointerId, e.node || e.zoneNode);
      for (const def of this.recognizerDefs) {
        if (def.multi) continue; // 双指识别器在第二触点加入时注册
        if (def.zones.includes(e.zone)) s.candidates.set(def.id, { def, crossed: false });
      }
      rec.candidates = this._evaluate(s, e);
      rec.note = 'session-start';
      this.emit('session-start', { session: s, step: rec, config: { ...config } });
      return;
    }

    const s = this.session;
    if (s.phase === 'resolved') {
      // 胜出后加入的新触点：记录但绝不进入竞争。
      s.late.set(e.pointerId, { id: e.pointerId, x: e.x, y: e.y });
      this._acquire(s, e.pointerId, e.node || e.zoneNode);
      rec.rejected = true;
      rec.note = 'second-pointer-after-win';
      rec.candidates = this._evaluate(s, e);
      this.emit('pointer-rejected', { pointerId: e.pointerId, winner: s.winnerId, step: rec });
      return;
    }

    // 胜出前的第二（及更多）触点：仅同分组且配置允许时解锁 pinch。
    s.pointers.set(e.pointerId, {
      id: e.pointerId,
      x: e.x,
      y: e.y,
      px: e.x,
      py: e.y,
      startX: e.x,
      startY: e.y,
      zone: e.zone,
      cardId: e.cardId,
      node: e.node,
    });
    this._acquire(s, e.pointerId, e.node || e.zoneNode);
    const sameFamily = s.family && ZONE_FAMILY[e.zone] === s.family;
    if (
      s.pointers.size === 2 &&
      sameFamily &&
      s.config.pinchEnabled &&
      !s.candidates.has('pinch-zoom')
    ) {
      const pinchDef = this.recognizerDefs.find((d) => d.id === 'pinch-zoom');
      if (pinchDef) {
        s.candidates.set('pinch-zoom', { def: pinchDef, crossed: false });
        const pts = [...s.pointers.values()];
        s.pinchStartDist = Math.hypot(pts[0].x - pts[1].x, pts[0].y - pts[1].y);
      }
    }
    rec.candidates = this._evaluate(s, e);
    rec.note = s.pointers.size === 2 ? 'second-pointer-joined' : 'extra-pointer-joined';
    this.emit('pointer-join', { pointerId: e.pointerId, count: s.pointers.size, step: rec });
  }

  // ---- pointermove ----
  _onMove(e, rec) {
    const s = this.session;
    if (!s) {
      rec.note = 'ignored:no-session';
      return;
    }
    const p = s.pointers.get(e.pointerId);
    if (!p) {
      if (s.late.has(e.pointerId)) {
        const lp = s.late.get(e.pointerId);
        lp.x = e.x;
        lp.y = e.y;
        rec.note = 'late-pointer-move-ignored';
      } else {
        rec.note = 'ignored:unknown-pointer';
      }
      rec.candidates = this._evaluate(s, e);
      rec.winner = s.winnerId;
      return;
    }
    p.px = p.x;
    p.py = p.y;
    p.x = e.x;
    p.y = e.y;

    rec.candidates = this._evaluate(s, e);
    rec.winner = s.winnerId;

    if (s.phase === 'resolved') {
      const winner = s.candidates.get(s.winnerId)?.def;
      if (winner) this._invoke(winner.id, 'update', this._context(s, e), rec);
      return;
    }

    const crossed = rec.candidates.filter((c) => c.crossed);
    if (crossed.length === 0) {
      rec.note = 'observing-below-threshold';
      return;
    }
    const winnerTrace = this._chooseWinner(crossed, s.config);
    this._resolve(s, winnerTrace.id, crossed, e, rec);
  }

  // ---- pointerup ----
  _onUp(e, rec) {
    const s = this.session;
    if (!s) {
      rec.note = 'ignored:no-session';
      return;
    }
    if (s.late.has(e.pointerId)) {
      s.late.delete(e.pointerId);
      this._releaseOne(s, e.pointerId, rec);
      rec.note = 'late-pointer-up';
      return;
    }
    const p = s.pointers.get(e.pointerId);
    if (!p) {
      rec.note = 'ignored:unknown-pointer';
      return;
    }
    p.x = e.x;
    p.y = e.y;
    // 在移除触点前构建上下文（pinch 的比值等仍依赖两个触点）。
    const commitCtx = s.phase === 'resolved' && s.winnerId
      ? this._context(s, e)
      : null;
    s.pointers.delete(e.pointerId);
    this._releaseOne(s, e.pointerId, rec);

    if (s.phase === 'resolved' && s.winnerId) {
      const winnerDef = s.candidates.get(s.winnerId)?.def;
      if (winnerDef) {
        this._invoke(winnerDef.id, 'commit', commitCtx, rec);
        this.emit('commit', { winner: s.winnerId, step: rec });
      }
      this._endSession(s, 'pointerup', rec);
    } else {
      // 阈值内抬手（普通点击）：没有胜者，也没有取消。
      this._endSession(s, 'pointerup', rec);
    }
  }

  // ---- pointercancel / abort：结束当前竞争并释放捕获 ----
  _abortCurrent(e, reason, rec) {
    const s = this.session;
    if (!s) {
      rec.aborted = true;
      rec.endReason = reason;
      rec.note = 'abort-without-session';
      return;
    }
    rec.aborted = true;
    rec.endReason = reason;

    if (s.phase === 'resolved' && s.winnerId) {
      // 已胜出的手势被中断：向胜者投递一次 cancel（回滚已发布预览，不提交）。
      this._cancelCandidate(s, s.winnerId, { reason, winner: s.winnerId }, rec);
    } else {
      // 观望阶段被取消：每个已登记候选各收到一次取消（恢复各自的临时态）。
      for (const id of s.candidates.keys()) {
        this._cancelCandidate(s, id, { reason, winner: null }, rec);
      }
    }
    this._releaseAll(s, rec);
    this._endSession(s, reason, rec);
  }

  _endSession(s, reason, rec) {
    s.phase = 'ended';
    this.session = null;
    rec.endReason = reason;
    this.emit('session-end', {
      sessionId: s.id,
      reason,
      winner: s.winnerId,
      cancels: [...s.cancels],
      step: rec,
    });
  }

  // ---- 裁决 ----
  _chooseWinner(crossed, config) {
    const tieBreak = config.tieBreak || 'vertical';
    return [...crossed].sort((a, b) => {
      if (Math.abs(b.distance - a.distance) > 1e-9) return b.distance - a.distance;
      // 同距：按轴优先级（竖向 y > 横向 x > 间距 dist）；tieBreak 可扩展。
      if (tieBreak === 'vertical') return b.axisRank - a.axisRank;
      return a.id.localeCompare(b.id);
    })[0];
  }

  _resolve(s, winnerId, _crossed, e, rec) {
    s.phase = 'resolved';
    s.winnerId = winnerId;
    rec.winner = winnerId;
    rec.resolution = {
      rule: 'first-crossing',
      tieBreak: s.config.tieBreak || 'vertical',
      candidates: rec.candidates.map((c) => ({
        id: c.id,
        distance: c.distance,
        axis: c.axis,
        crossed: c.crossed,
      })),
    };
    this.wins.push({ winner: winnerId, seq: rec.seq, zone: s.zone, sessionId: s.id });
    this.emit('win', { winner: winnerId, step: rec, session: s });

    // 落败者：每个其他已登记识别器恰好一次 cancel。
    for (const id of s.candidates.keys()) {
      if (id === winnerId) continue;
      this._cancelCandidate(s, id, { reason: 'lost', winner: winnerId }, rec);
    }

    // 胜出步骤本身的位移立即送达胜者（累计坐标由 context 给出，
    // 处理器可一次性“追平”阈值前的位移）。
    const winnerDef = s.candidates.get(winnerId)?.def;
    if (winnerDef) this._invoke(winnerId, 'start', this._context(s, e), rec);
    if (winnerDef) this._invoke(winnerId, 'update', this._context(s, e), rec);
  }

  _cancelCandidate(s, id, info, rec) {
    if (s.canceled.has(id)) return null; // 每识别器每会话至多一次
    s.canceled.add(id);
    const record = {
      to: id,
      reason: info.reason,
      winner: info.winner || s.winnerId || null,
      seq: rec.seq,
    };
    s.cancels.push(record);
    rec.cancels.push(record);
    this.cancelCount += 1;
    this._invoke(id, 'cancel', { ...info, candidate: id, sessionId: s.id }, rec);
    this.emit('cancel', record);
    return record;
  }

  _invoke(id, method, ctx, rec) {
    const handler = this.handlers[id];
    if (!handler || typeof handler[method] !== 'function') return;
    try {
      handler[method](ctx);
    } catch (err) {
      rec.error = rec.error || `${id}.${method}: ${err && err.message ? err.message : err}`;
      this.emit('error', err);
    }
  }

  // ---- 候选评估（同时用于轨迹展示） ----
  _evaluate(s, e) {
    const out = [];
    for (const [id, entry] of s.candidates) {
      const def = entry.def;
      const primary = s.pointers.get(s.primaryId) || [...s.pointers.values()][0];
      let distance = 0;
      try {
        distance = Number(def.distance(primary, s, e)) || 0;
      } catch {
        distance = 0;
      }
      const threshold =
        id === 'pinch-zoom'
          ? Number(s.config.pinchThreshold ?? s.config.threshold)
          : Number(s.config.threshold);
      const crossed = distance >= threshold;
      entry.crossed = entry.crossed || crossed;
      out.push({
        id,
        gesture: def.gesture,
        label: def.label,
        axis: def.axis,
        distance: round2(distance),
        threshold: round2(threshold),
        crossed,
        eligible: true,
      });
    }
    return out;
  }

  _context(s, e) {
    const p = s.pointers.get(e.pointerId) || s.pointers.get(s.primaryId);
    const primary = s.pointers.get(s.primaryId) || p;
    const pointers = [...s.pointers.values()].map((q) => ({
      id: q.id,
      x: q.x,
      y: q.y,
      startX: q.startX,
      startY: q.startY,
      dx: round2(q.x - q.startX),
      dy: round2(q.y - q.startY),
      cardId: q.cardId,
    }));
    let pinch = null;
    if (s.pinchStartDist && s.pointers.size >= 2) {
      const pts = [...s.pointers.values()];
      const dist = Math.hypot(pts[0].x - pts[1].x, pts[0].y - pts[1].y);
      pinch = {
        startDist: round2(s.pinchStartDist),
        dist: round2(dist),
        delta: round2(dist - s.pinchStartDist),
        ratio: s.pinchStartDist > 0 ? dist / s.pinchStartDist : 1,
        midX: round2((pts[0].x + pts[1].x) / 2),
        midY: round2((pts[0].y + pts[1].y) / 2),
      };
    }
    return {
      arbiter: this,
      sessionId: s.id,
      config: { ...s.config },
      zone: s.zone,
      phase: s.phase,
      pointerId: e.pointerId,
      event: e,
      cardId: e.cardId || primary?.cardId || null,
      dx: primary ? round2(primary.x - primary.startX) : 0,
      dy: primary ? round2(primary.y - primary.startY) : 0,
      moveDx: p ? round2(p.x - p.px) : 0,
      moveDy: p ? round2(p.y - p.py) : 0,
      pointers,
      pinch,
    };
  }
}

export default GestureArbiter;
