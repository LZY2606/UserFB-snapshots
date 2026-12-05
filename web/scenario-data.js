// Browser-side scenario sample data mirroring internal/scenario. Used by any
// headless/browser harness that wants to preview the demo document without a
// server. Coordinates are logical pixels.

export const threeWindowDoc = {
  schema: 1,
  monitors: [
    {id: 'm1', logical_size: {w: 1440, h: 900}, scale_factor: 1, primary: true},
    {id: 'm2', logical_size: {w: 1280, h: 800}, scale_factor: 2, primary: false},
  ],
  origins: [
    {id: 'm1', x: 0, y: 0},
    {id: 'm2', x: 1440, y: 0},
  ],
  groups: [{
    id: 'g-main',
    resting_monitor: 'm2',
    box: {x: 1460, y: 72, w: 600, h: 520},
    window_ids: ['w-inspector', 'w-layers', 'w-canvas'],
    ratios: [1 / 3, 1 / 3, 1 / 3],
  }],
  windows: [
    {id: 'w-inspector', title: 'Inspector', resting_monitor: 'm2', group_id: 'g-main', float: {x: 1460, y: 120, w: 420, h: 300}, min_width: 250, min_height: 120},
    {id: 'w-layers', title: 'Layers', resting_monitor: 'm2', group_id: 'g-main', float: {x: 1560, y: 200, w: 380, h: 280}, min_width: 250, min_height: 120},
    {id: 'w-canvas', title: 'Canvas', resting_monitor: 'm2', group_id: 'g-main', float: {x: 1660, y: 280, w: 420, h: 320}, min_width: 250, min_height: 120},
    {id: 'w-palette', title: 'Palette', resting_monitor: 'm1', float: {x: 120, y: 90, w: 360, h: 260}, min_width: 220, min_height: 140},
  ],
};

// Pure geometry oracle matching internal/layout. Insufficient width -> minima
// exactly, scroll enabled. Sufficient width -> proportional split with minima
// as hard floors.
export function groupWidths(available, ratios, minima) {
  const n = ratios.length;
  const sumMin = minima.reduce((a, b) => a + b, 0);
  if (available < sumMin) {
    return {widths: [...minima], scroll: true, content: sumMin};
  }
  const sumRatio = ratios.reduce((a, b) => a + b, 0) || n;
  const widths = ratios.map((r, i) => Math.max(minima[i], available * r / sumRatio));
  let total = widths.reduce((a, b) => a + b, 0);
  let excess = total - available;
  if (excess > 1e-9) {
    for (let iter = 0; iter < 32 && excess > 1e-9; iter++) {
      const slack = widths.reduce((s, w, i) => s + Math.max(0, w - minima[i]), 0);
      if (slack <= 1e-9) break;
      for (let i = 0; i < n; i++) {
        const room = Math.max(0, widths[i] - minima[i]);
        if (room > 0) widths[i] -= (room / slack) * excess;
      }
      total = widths.reduce((a, b) => a + b, 0);
      excess = total - available;
    }
  }
  return {widths, scroll: false, content: available};
}
