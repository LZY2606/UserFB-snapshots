// settings-demo.js — wiring for the engineering settings demo page.
// The reusable QuantityInput component owns all editing/state behavior; this module only
// mounts instances, connects the Java API client, renders the server log/constraints and the
// save payload.
import { QuantityInput } from '../js/quantity-input.js';
import { createQuantityApi } from '../js/quantity-api.mjs';

const logEl = document.getElementById('server-log');
const lastResponseEl = document.getElementById('last-response');
const constraintsEl = document.getElementById('constraints');
const saveJsonEl = document.getElementById('save-json');
const lagChk = document.getElementById('chk-lag');

const api = createQuantityApi('');
let offlineAnnounced = false;

function logLine(text, cls = 'info') {
  const line = document.createElement('span');
  line.className = `log-line ${cls}`;
  const time = new Date().toLocaleTimeString('zh-CN', { hour12: false });
  line.textContent = `[${time}] ${text}`;
  logEl.appendChild(line);
  while (logEl.childElementCount > 120) logEl.firstElementChild.remove();
  logEl.scrollTop = logEl.scrollHeight;
}

function showResponse(state) {
  lastResponseEl.textContent = JSON.stringify(state, null, 2);
}

/** Validator injected into every component: calls the Java service, optionally with lag. */
function serverValidator(payload) {
  return new Promise((resolve, reject) => {
    const delay = lagChk.checked ? 1200 : 0;
    setTimeout(() => {
      api.validate(payload).then(resolve, reject);
    }, delay);
  });
}

function serverCallbacks(name) {
  return {
    onServerResult(state) {
      const mm = state.mm ? `${state.mm.num}/${state.mm.den} mm` : '—';
      logLine(`「${name}」v${state.version} 已应用：status=${state.status} code=${state.code} mm=${mm} display=${state.displayText ?? '—'}`,
        state.status === 'complete' ? 'ok' : 'info');
      showResponse(state);
    },
    onServerStale(info) {
      logLine(`「${name}」旧版本 v${info.version} 的响应迟到，已丢弃（当前最新请求 v${info.latestVersion}，新值不被覆盖）`, 'stale');
    },
    onServerError(err) {
      if (!offlineAnnounced) {
        offlineAnnounced = true;
        logLine('无法连接 Java 服务（请运行 bash scripts/run-server.sh）；组件本地精确逻辑与交互仍可完整使用。', 'err');
      }
      logLine(`「${name}」校验请求失败：${err?.message || err}`, 'err');
    },
  };
}

const common = { validator: serverValidator };

const rail = new QuantityInput('#mount-rail', {
  ...common,
  label: '导轨有效长度',
  name: 'railLength',
  unit: 'mm',
  decimals: 3,
  initialMm: { num: '1250', den: '1' },
  placeholder: '例如 1250、25.4、1.2e3',
  ...serverCallbacks('导轨长度'),
});

const hole = new QuantityInput('#mount-hole', {
  ...common,
  label: '安装孔距',
  name: 'holeDistance',
  unit: 'mm',
  decimals: 2,
  placeholder: '例如 12.5、1/3 不可直接输入；请输入小数或科学记数',
  ...serverCallbacks('安装孔距'),
});

const caseNormal = new QuantityInput('#mount-case-normal', {
  ...common,
  label: '用例 normal：text="1", unit=inch → 切换 mm',
  unit: 'inch',
  decimals: 4,
  initialText: '1',
  commitLabel: '确认',
  ...serverCallbacks('case:normal'),
});

const caseCounter = new QuantityInput('#mount-case-counter', {
  ...common,
  label: '用例 counterexample：text="1e-" → 尝试切换 cm（应被拒绝并解释）',
  unit: 'mm',
  decimals: 2,
  initialText: '1e-',
  ...serverCallbacks('case:counterexample'),
});

const caseRecovery = new QuantityInput('#mount-case-recovery', {
  ...common,
  label: '用例 recovery：标准值 1/3 mm，依次切换 cm → inch → mm',
  unit: 'mm',
  decimals: 2,
  initialMm: { num: '1', den: '3' },
  ...serverCallbacks('case:recovery'),
});

window.__quantityDemo = { rail, hole, caseNormal, caseCounter, caseRecovery };

async function loadConfig() {
  try {
    const cfg = await api.config();
    constraintsEl.innerHTML = '';
    const chips = [
      `maxTextLength=${cfg.maxTextLength}`,
      `minMm=${cfg.minMm.num}/${cfg.minMm.den}`,
      `maxMm=${cfg.maxMm.num}/${cfg.maxMm.den}`,
      `units=${(cfg.unitCodes || []).join(', ')}`,
      cfg.inchDefinition,
      `significantDigits<=${cfg.maxSignificantDigits}`,
      `exponent in [${cfg.exponentRange[0]}, ${cfg.exponentRange[1]}]`,
      cfg.rounding,
    ];
    for (const text of chips) {
      const chip = document.createElement('span');
      chip.className = 'chip';
      chip.textContent = text;
      constraintsEl.appendChild(chip);
    }
    for (const qi of [rail, hole, caseNormal, caseCounter, caseRecovery]) {
      qi.applyServerConstraints({ maxTextLength: cfg.maxTextLength });
    }
    logLine('已读取 /api/config，服务端约束已应用到组件。', 'info');
  } catch (err) {
    constraintsEl.innerHTML = '';
    const chip = document.createElement('span');
    chip.className = 'chip offline';
    chip.textContent = '服务离线：组件使用内置默认约束（文本长度不硬限制）；启动 scripts/run-server.sh 后点击“重新读取约束”。';
    constraintsEl.appendChild(chip);
    logLine(`/api/config 不可用：${err?.message || err}（离线模式）`, 'err');
  }
}

document.getElementById('btn-reconfig').addEventListener('click', loadConfig);
document.getElementById('btn-clear-log').addEventListener('click', () => { logEl.innerHTML = ''; });

document.getElementById('btn-save').addEventListener('click', async () => {
  // Commit both fields locally (and let the server validate when reachable), then collect the
  // exact canonical mm rationals — never the formatted text.
  await Promise.allSettled([rail.submit('save'), hole.submit('save')]);
  const payload = {
    railLengthMm: mmPayload(rail),
    holeDistanceMm: mmPayload(hole),
    note: 'Values are exact millimetre numerator/denominator; display rounding never feeds back.',
  };
  saveJsonEl.textContent = JSON.stringify(payload, null, 2);
  logLine('已收集保存载荷（精确 mm 有理数）。', 'ok');
});

function mmPayload(qi) {
  const mm = qi.field.committedMm;
  if (!mm) return null;
  return { num: mm.num.toString(), den: mm.den.toString(), decimalApprox: mm.toApproxDecimal(10) };
}

loadConfig();
logLine('页面就绪。可按材料用例操作三个演练组件；真实浏览器操作步骤见 README.md。', 'info');
