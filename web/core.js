// 笔压核心逻辑：曲线映射、接触阈值滞回、笔划会话、配置存储。
// 纯标准 JavaScript，浏览器页面与 Node 检查脚本 import 同一份实现，
// 不使用平滑滤波或图像处理库。

// 设备ID是显式样例字符串，不根据浏览器硬件指纹推断。
export const SAMPLE_DEVICES = ['pen-a', 'pen-b'];

// 与 Go 端 store.New() 种子保持一致，供离线（服务器不可达）时回退。
export const DEFAULT_PROFILES = {
  'pen-a': { version: 1, deviceId: 'pen-a', curve: [[0, 0], [0.5, 0.2], [1, 1]], press: 0.2, release: 0.1 },
  'pen-b': { version: 1, deviceId: 'pen-b', curve: [[0, 0], [0.3, 0.55], [0.7, 0.8], [1, 1]], press: 0.3, release: 0.15 },
};

// 校验曲线：控制点输入输出都在 0..1，输入严格递增、输出不减，
// 首点固定 (0,0)、末点固定 (1,1)。返回 {ok, errors}。
export function validateCurve(points) {
  const errors = [];
  if (!Array.isArray(points) || points.length < 2) {
    return { ok: false, errors: ['曲线至少需要2个控制点'] };
  }
  points.forEach((p, i) => {
    if (!Array.isArray(p) || p.length !== 2 || !Number.isFinite(p[0]) || !Number.isFinite(p[1])) {
      errors.push(`控制点${i}不是有效的[x,y]`);
      return;
    }
    if (p[0] < 0 || p[0] > 1 || p[1] < 0 || p[1] > 1) errors.push(`控制点${i}超出0..1范围`);
    if (i > 0) {
      const q = points[i - 1];
      if (Array.isArray(q) && q.length === 2) {
        if (!(p[0] > q[0])) errors.push(`控制点${i}输入未严格递增`);
        if (!(p[1] >= q[1])) errors.push(`控制点${i}输出下降`);
      }
    }
  });
  const first = points[0];
  const last = points[points.length - 1];
  if (Array.isArray(first) && (first[0] !== 0 || first[1] !== 0)) errors.push('首点必须固定为(0,0)');
  if (Array.isArray(last) && (last[0] !== 1 || last[1] !== 1)) errors.push('末点必须固定为(1,1)');
  return { ok: errors.length === 0, errors };
}

// 校验接触阈值：都在 0..1 且 press 必须大于 release。
export function validateThresholds(press, release) {
  const errors = [];
  if (!Number.isFinite(press) || !Number.isFinite(release)) errors.push('press/release必须是数值');
  else {
    if (press < 0 || press > 1 || release < 0 || release > 1) errors.push('press/release必须在0..1之间');
    if (!(press > release)) errors.push('press必须大于release');
  }
  return { ok: errors.length === 0, errors };
}

// 曲线映射：输入钳制到 0..1，控制点间线性插值。
export function mapCurve(points, input) {
  const x = Math.min(1, Math.max(0, input));
  if (x <= points[0][0]) return points[0][1];
  for (let i = 1; i < points.length; i++) {
    const [x1, y1] = points[i];
    if (x <= x1) {
      const [x0, y0] = points[i - 1];
      return y0 + ((x - x0) / (x1 - x0)) * (y1 - y0);
    }
  }
  return points[points.length - 1][1];
}

// 接触状态滞回：初始 false；原始压力 >= press 转 true；
// 已接触时原始压力 <= release 转 false；阈值之间保持原状态。
// 比较只用原始压力，曲线映射不参与。
export function createContactTracker(press, release) {
  const v = validateThresholds(press, release);
  if (!v.ok) throw new Error(v.errors.join('；'));
  let contact = false;
  return {
    update(raw) {
      if (!contact && raw >= press) contact = true;
      else if (contact && raw <= release) contact = false;
      return contact;
    },
    get contact() { return contact; },
  };
}

// 笔划引擎：一笔以 pointerDown/pointerUp 或 pointerCancel 界定。
// 按下时固定曲线与阈值版本；期间保存新版本或切换设备都不影响这一笔；
// 取消的笔不计入完整笔历史。
export class PenEngine {
  constructor({ getProfile, deviceId }) {
    if (typeof getProfile !== 'function') throw new Error('PenEngine 需要 getProfile(deviceId)');
    this.getProfile = getProfile;
    this.deviceId = deviceId ?? null;
    this.active = null;
    this.history = []; // 仅完整笔划
  }

  // 切换当前设备只影响下一笔；进行中的笔保持按下时固定的配置。
  setDevice(deviceId) {
    this.deviceId = deviceId;
  }

  pointerDown(rawPressure) {
    if (this.active) this.pointerCancel();
    const p = this.getProfile(this.deviceId);
    if (!p) throw new Error('没有可用配置: ' + this.deviceId);
    this.active = {
      deviceId: this.deviceId,
      version: p.version,
      curve: p.curve.map(pt => [pt[0], pt[1]]),
      press: p.press,
      release: p.release,
      tracker: createContactTracker(p.press, p.release),
      samples: [],
    };
    return this._sample(rawPressure);
  }

  _sample(raw) {
    const s = this.active;
    const rec = {
      raw,
      mapped: mapCurve(s.curve, raw),
      contact: s.tracker.update(raw),
      version: s.version,
    };
    s.samples.push(rec);
    return rec;
  }

  pointerMove(rawPressure) {
    return this.active ? this._sample(rawPressure) : null;
  }

  pointerUp(rawPressure) {
    if (!this.active) return null;
    if (rawPressure !== undefined) this._sample(rawPressure);
    const s = this.active;
    this.active = null;
    const stroke = {
      deviceId: s.deviceId, version: s.version,
      curve: s.curve, press: s.press, release: s.release,
      samples: s.samples, cancelled: false,
    };
    this.history.push(stroke);
    return stroke;
  }

  // 取消的笔被丢弃，不进入 history。
  pointerCancel() {
    if (!this.active) return null;
    const s = this.active;
    this.active = null;
    return { deviceId: s.deviceId, version: s.version, samples: s.samples, cancelled: true };
  }
}

// 配置存储客户端：设置页通过它加载/发布设备配置。
// 保存回复可能乱序到达：旧版本回复不得覆盖已发布的更新配置。
export class ConfigStore {
  constructor({ fetchImpl, baseUrl = '' } = {}) {
    this.fetchImpl = fetchImpl ?? fetch.bind(globalThis);
    this.baseUrl = baseUrl;
    this.published = new Map(); // deviceId -> 已发布配置（含version）
    this.drafts = new Map();    // deviceId -> 草稿（非法也保留）
  }

  async listDevices() {
    const res = await this.fetchImpl(this.baseUrl + '/api/devices');
    if (!res.ok) throw new Error('设备列表获取失败: HTTP ' + res.status);
    return res.json();
  }

  async load(deviceId) {
    const res = await this.fetchImpl(`${this.baseUrl}/api/devices/${encodeURIComponent(deviceId)}/config`);
    if (!res.ok) throw new Error('配置获取失败: HTTP ' + res.status);
    return this._applyPublished(deviceId, await res.json());
  }

  async publish(deviceId, config) {
    const res = await this.fetchImpl(`${this.baseUrl}/api/devices/${encodeURIComponent(deviceId)}/config`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(config),
    });
    const body = await res.json();
    if (!res.ok) throw new Error('保存被拒绝: ' + ((body.errors || []).join('；') || 'HTTP ' + res.status));
    this._applyPublished(deviceId, body);
    return body;
  }

  _applyPublished(deviceId, cfg) {
    const cur = this.published.get(deviceId);
    if (cur && cfg.version <= cur.version) return cur; // 旧回复不覆盖
    this.published.set(deviceId, cfg);
    return cfg;
  }

  publishedConfig(deviceId) {
    return this.published.get(deviceId) ?? null;
  }

  setDraft(deviceId, draft) { this.drafts.set(deviceId, draft); }
  draft(deviceId) { return this.drafts.get(deviceId) ?? null; }
}
