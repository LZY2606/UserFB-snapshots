// web/js/viewport-model.mjs
//
// 显式视口模型：用纯状态机重放键盘弹出、工具栏收缩、屏幕旋转、安全区变化。
// 它产出的观测一律标记 source='sim'（模拟），与 window.visualViewport 的
// source='real'（真实）严格区分，绝不能用模拟数据冒称真实设备结果。

import { buildObservation, SOURCE, r3 } from './viewport-engine.mjs';

export const DEVICE_PRESETS = {
  // iPhone 12/13/14 竖屏量级的 CSS 逻辑像素
  phonePortrait: {
    layoutWidth: 390, layoutHeight: 844, scale: 1,
    safe: { top: 47, right: 0, bottom: 34, left: 0 },
    toolbarHeight: 52, barHeight: 56,
  },
  phoneLandscape: {
    layoutWidth: 844, layoutHeight: 390, scale: 1,
    safe: { top: 0, right: 21, bottom: 21, left: 21 },
    toolbarHeight: 44, barHeight: 48,
  },
};

export class ViewportModel {
  constructor(preset = DEVICE_PRESETS.phonePortrait) {
    this.reset(preset);
  }

  reset(preset = DEVICE_PRESETS.phonePortrait) {
    const p = typeof preset === 'string' ? DEVICE_PRESETS[preset] : preset;
    this.base = {
      layoutWidth: p.layoutWidth,
      layoutHeight: p.layoutHeight,
      safe: { ...p.safe },
      toolbarHeight: p.toolbarHeight,
      barHeight: p.barHeight,
    };
    // 可视视口初始铺满布局视口
    this.visual = {
      offsetLeft: 0, offsetTop: 0,
      width: p.layoutWidth, height: p.layoutHeight,
      scale: p.scale || 1,
    };
    this.keyboardHeight = 0;
    this.orientation = p.layoutWidth <= p.layoutHeight ? 'portrait' : 'landscape';
    this.events = [];
    this.seq = 0;
    return this.snapshot();
  }

  snapshot() {
    return {
      orientation: this.orientation,
      keyboardHeight: this.keyboardHeight,
      layout: { width: this.base.layoutWidth, height: this.base.layoutHeight },
      visual: { ...this.visual },
      safe: { ...this.base.safe },
      toolbarHeight: this.base.toolbarHeight,
      barHeight: this.base.barHeight,
    };
  }

  /** 施加一个事件，返回事件记录（含前后状态与增量），观测本身通过 observe() 取。 */
  apply(event) {
    const before = this.snapshot();
    const id = ++this.seq;
    switch (event.type) {
      case 'keyboard': {
        // 软键盘从底部顶起：可视视口高度减少键盘高度，offsetTop 不变
        const h = Math.max(0, event.height);
        const fullH = this.base.layoutHeight - this.visual.offsetTop;
        this.keyboardHeight = h;
        this.visual.height = Math.max(120, fullH - h);
        break;
      }
      case 'toolbar': {
        // 顶部地址栏/工具栏收缩：工具栏自身变矮；grow 为有符号的布局视口高度增量
        // （收起地址栏时为正，布局视口变高；展开时为负）
        const next = Math.max(0, event.toolbarHeight);
        this.base.layoutHeight = Math.max(200, this.base.layoutHeight + (event.grow || 0));
        this.base.toolbarHeight = next;
        this.visual.height = Math.max(120, this.base.layoutHeight - this.visual.offsetTop - this.keyboardHeight);
        break;
      }
      case 'rotate': {
        // 旋转：布局与可视视口宽高互换，安全区切换为另一朝向的预设
        const lw = this.base.layoutWidth;
        this.base.layoutWidth = this.base.layoutHeight;
        this.base.layoutHeight = lw;
        const vw = this.visual.width;
        this.visual.width = this.visual.height;
        this.visual.height = vw;
        this.orientation = this.orientation === 'portrait' ? 'landscape' : 'portrait';
        if (event.safe) this.base.safe = { ...event.safe };
        this.visual.offsetLeft = 0;
        this.visual.offsetTop = 0;
        this.visual.height = Math.max(120, this.base.layoutHeight - this.keyboardHeight);
        break;
      }
      case 'safe': {
        this.base.safe = { ...this.base.safe, ...event.safe };
        break;
      }
      case 'visual-offset': {
        // 缩放/拖动造成的可视视口偏移
        this.visual.offsetLeft = event.offsetLeft ?? this.visual.offsetLeft;
        this.visual.offsetTop = event.offsetTop ?? this.visual.offsetTop;
        this.visual.height = Math.max(120,
          this.base.layoutHeight - this.visual.offsetTop - this.keyboardHeight);
        this.visual.width = Math.max(120, this.base.layoutWidth - this.visual.offsetLeft);
        break;
      }
      default:
        throw new Error('unknown viewport event: ' + event.type);
    }
    const after = this.snapshot();
    const record = {
      id, type: event.type, source: SOURCE.SIM, event: { ...event },
      before, after,
      delta: {
        layoutHeight: r3(after.layout.height - before.layout.height),
        visualHeight: r3(after.visual.height - before.visual.height),
        visualTop: r3(after.visual.offsetTop - before.visual.offsetTop),
        toolbarHeight: r3(after.toolbarHeight - before.toolbarHeight),
      },
    };
    this.events.push(record);
    return record;
  }

  /** 按序重放一组事件，返回全部事件记录。 */
  replay(events) {
    return events.map((e) => this.apply(e));
  }

  /** 由当前模型状态构造一次模拟观测（布局坐标）。 */
  observe(time) {
    return buildObservation({
      source: SOURCE.SIM,
      time: time ?? Date.now(),
      layoutWidth: this.base.layoutWidth,
      layoutHeight: this.base.layoutHeight,
      visual: { ...this.visual },
      safe: { ...this.base.safe },
      toolbarHeight: this.base.toolbarHeight,
      barHeight: this.base.barHeight,
    });
  }
}
