// 可推进的虚拟时钟。服务端、存储与界面统一从这里取时间，
// 这样“有效期/过期/30 秒聚合窗口”都可以在控制面板里确定性地演示。
export class VirtualClock {
  constructor(startMs = Date.now()) {
    if (!Number.isFinite(startMs)) throw new TypeError('startMs must be a finite number');
    this.t = startMs;
  }

  now() {
    return this.t;
  }

  iso() {
    return new Date(this.t).toISOString();
  }

  advance(ms) {
    if (!Number.isFinite(ms) || ms < 0) throw new RangeError('advance ms must be a non-negative finite number');
    this.t += ms;
    return this.t;
  }
}
