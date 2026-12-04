// 合成输入脚本：格式校验、同步重放与带节奏的播放。
// 脚本是纯 JSON（Go 服务负责持久化与服务端重放，见 internal/gesture），
// 每一步是一个归一化 Pointer Events 形状的输入。

export const SCRIPT_SCHEMA = 1;
export const STEP_TYPES = new Set([
  'pointerdown',
  'pointermove',
  'pointerup',
  'pointercancel',
  'abort',
]);

/** 校验脚本结构，返回 { ok, errors }。 */
export function validateScript(script) {
  const errors = [];
  if (!script || typeof script !== 'object') {
    return { ok: false, errors: ['script 必须是对象'] };
  }
  if (!Array.isArray(script.steps) || script.steps.length === 0) {
    errors.push('steps 必须是非空数组');
  }
  if (script.steps) {
    script.steps.forEach((step, i) => {
      const where = `steps[${i}]`;
      if (!step || typeof step !== 'object') {
        errors.push(`${where} 不是对象`);
        return;
      }
      if (!STEP_TYPES.has(step.type)) {
        errors.push(`${where}.type 非法: ${String(step.type)}`);
      }
      if (!Number.isFinite(step.pointerId)) {
        errors.push(`${where}.pointerId 必须是数字`);
      }
      for (const key of ['x', 'y']) {
        if (step[key] !== undefined && !Number.isFinite(step[key])) {
          errors.push(`${where}.${key} 必须是数字`);
        }
      }
    });
    // 触点生命周期粗检：第一个事件应为 down（abort 除外的宽松处理）。
    const first = script.steps[0];
    if (first && first.type !== 'pointerdown' && first.type !== 'abort') {
      errors.push('第一个步骤应为 pointerdown');
    }
  }
  if (script.config !== undefined && script.config !== null) {
    const cfg = script.config;
    if (typeof cfg !== 'object') errors.push('config 必须是对象');
    else if (cfg.threshold !== undefined && !(cfg.threshold > 0)) {
      errors.push('config.threshold 必须是正数');
    }
  }
  return { ok: errors.length === 0, errors };
}

/**
 * 同步重放整个脚本（测试与“轨迹重放”面板使用）。
 * 注意：脚本自带 config 时会用于新建会话的快照（arbiter 的 baseConfig
 * 不变也可以——这里临时 setConfig 后恢复，保证重放规则确定）。
 */
export function runScript(arbiter, script) {
  const check = validateScript(script);
  if (!check.ok) throw new Error('非法脚本: ' + check.errors.join('; '));

  const savedConfig = { ...arbiter.baseConfig };
  if (script.config) arbiter.setConfig(script.config);
  try {
    for (const step of script.steps) arbiter.dispatch(step);
  } finally {
    arbiter.setConfig(savedConfig);
  }
  return summarize(arbiter);
}

/**
 * 带节奏播放：每步之间等待 stepDelay 毫秒（可被 AbortSignal 取消）。
 * onStep(rec, step, index) 在每步分发后调用，UI 据此逐行渲染。
 */
export async function playScript(arbiter, script, options = {}) {
  const { onStep, stepDelay = 160, signal } = options;
  const check = validateScript(script);
  if (!check.ok) throw new Error('非法脚本: ' + check.errors.join('; '));

  const savedConfig = { ...arbiter.baseConfig };
  if (script.config) arbiter.setConfig(script.config);
  try {
    for (let i = 0; i < script.steps.length; i += 1) {
      if (signal?.aborted) break;
      const step = script.steps[i];
      const rec = arbiter.dispatch(step);
      onStep?.(rec, step, i);
      if (i < script.steps.length - 1 && stepDelay > 0) {
        await wait(stepDelay, signal);
      }
    }
  } finally {
    arbiter.setConfig(savedConfig);
  }
  return summarize(arbiter);
}

function wait(ms, signal) {
  return new Promise((resolve) => {
    if (signal?.aborted) return resolve();
    const timer = setTimeout(resolve, ms);
    signal?.addEventListener?.('abort', () => {
      clearTimeout(timer);
      resolve();
    }, { once: true });
  });
}

/** 从 arbiter 状态提取重放结论（与 Go 端 Replay 的 JSON 形状对齐）。 */
export function summarize(arbiter) {
  const wins = arbiter.wins.map((w) => w.winner);
  const lastWin = arbiter.wins[arbiter.wins.length - 1];
  return {
    winner: lastWin?.winner || null,
    winners: [...wins],
    cancelCount: arbiter.cancelCount,
    captureAcquired: arbiter.capture.acquired,
    captureReleased: arbiter.capture.released,
    steps: arbiter.records.length,
  };
}

const TYPE_LABEL = {
  pointerdown: '按下',
  pointermove: '移动',
  pointerup: '抬起',
  pointercancel: '取消',
  abort: '中断',
};

/** 给轨迹表用的中文事件描述。 */
export function describeStep(stepOrRec) {
  const s = stepOrRec;
  const type = TYPE_LABEL[s.type] || s.type;
  const pid = s.pointerId !== undefined ? `#${s.pointerId}` : '';
  const where = s.zone ? `@${s.zone}` : '';
  const coord = Number.isFinite(s.x) && Number.isFinite(s.y) ? `(${Math.round(s.x)},${Math.round(s.y)})` : '';
  const tag = s.synthetic ? ' [合成]' : '';
  return `${type}${pid} ${where} ${coord}${tag}`.replace(/\s+/g, ' ').trim();
}

/** 候选状态的短文本，如 `scroll y=6/6 ✓`。 */
export function describeCandidate(c) {
  const name = c.label || c.id;
  const mark = c.crossed ? '✓越阈' : `距${c.distance}/${c.threshold}`;
  return `${name}·${c.axis} ${mark}`;
}
