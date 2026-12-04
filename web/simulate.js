// 随包模拟脚本：没有真实笔设备时，用 Pointer Events 注入合成笔输入，
// 走与真实笔完全相同的事件处理路径，不接厂商SDK。
const sleep = ms => new Promise(r => setTimeout(r, ms));

// 在手写板画布上模拟一笔。cancel=true 时以 pointercancel 结束（模拟取消笔）。
export async function runSimulatedStroke(canvas, { cancel = false, steps = 60 } = {}) {
  const rect = canvas.getBoundingClientRect();
  const pressureAt = i => {
    const t = i / (steps - 1);
    // 压力包络：整体起伏 + 高频波动，多次穿越 press/release 阈值
    const p = 0.5 * Math.sin(t * Math.PI) + 0.18 * Math.sin(t * Math.PI * 6);
    return Math.max(0, Math.min(1, p));
  };
  const fire = (type, i, buttons) => {
    const x = 40 + (canvas.width - 80) * (i / (steps - 1));
    const y = canvas.height / 2 + 60 * Math.sin(i / 6);
    canvas.dispatchEvent(new PointerEvent(type, {
      bubbles: true,
      pointerId: 77,
      pointerType: 'pen',
      isPrimary: true,
      clientX: rect.left + x,
      clientY: rect.top + y,
      pressure: type === 'pointerup' ? 0 : pressureAt(i),
      buttons,
    }));
  };
  fire('pointerdown', 0, 1);
  for (let i = 1; i < steps - 1; i++) {
    fire('pointermove', i, 1);
    await sleep(16);
  }
  fire(cancel ? 'pointercancel' : 'pointerup', steps - 1, 0);
}
