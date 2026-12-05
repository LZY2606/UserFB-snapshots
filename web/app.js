// app.js — editable multi-monitor desktop for the workspace layout demo.
//
// Coordinates handed to/from the Go API are ALWAYS logical pixels (DIP).
// The zoom buttons only change how many CSS pixels one logical pixel occupies
// on the browser canvas; they never touch saved geometry. Monitor scale
// factors are shown as physical-pixel previews (logical * scale) but are
// never written into rects.

const $ = (sel) => document.querySelector(sel);
const state = {
  zoom: 1,               // canvas zoom: CSS px per logical px
  layout: null,          // server Restore() result
  doc: null,             // server workspace document
  topology: 'default',
  drag: null,            // {id, dx, dy, rect, pointerId}
  divider: null,         // {groupId, index, children, startX}
  notice: '',            // transient message shown while notices exist
};

const api = {
  async get(url) {
    const r = await fetch(url, {headers: {Accept: 'application/json'}});
    if (!r.ok) throw new Error((await r.json()).error || r.statusText);
    return r.json();
  },
  async send(url, body) {
    const r = await fetch(url, {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(body || {}),
    });
    if (!r.ok) throw new Error((await r.json()).error || r.statusText);
    return r.json();
  },
  async put(url, body) {
    const r = await fetch(url, {
      method: 'PUT',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(body),
    });
    if (!r.ok) throw new Error((await r.json()).error || r.statusText);
    return r.json();
  },
};

// --- geometry helpers -----------------------------------------------------

// monitor view -> {x, y, w, h} in logical px
function monitorRect(m) {
  return {x: m.origin.x, y: m.origin.y, w: m.logical_size.w, h: m.logical_size.h};
}

function boundsOfAll(monitors) {
  let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
  for (const m of monitors) {
    const r = monitorRect(m);
    minX = Math.min(minX, r.x);
    minY = Math.min(minY, r.y);
    maxX = Math.max(maxX, r.x + r.w);
    maxY = Math.max(maxY, r.y + r.h);
  }
  if (!Number.isFinite(minX)) return {x: 0, y: 0, w: 1, h: 1};
  return {x: minX, y: minY, w: maxX - minX, h: maxY - minY};
}

// Convert a logical rect into CSS px within the desktop surface.
function css(rect) {
  const b = state.origin;
  return {
    left: (rect.x - b.x) * state.zoom,
    top: (rect.y - b.y) * state.zoom,
    width: rect.w * state.zoom,
    height: rect.h * state.zoom,
  };
}

// Which monitor's logical area contains the point, falling back to the first
// monitor whose bounds are closest. Used to update a window's resting monitor
// when the user drags it across displays.
function monitorAt(x, y) {
  const all = state.layout?.monitors || [];
  for (const m of all) {
    const r = monitorRect(m);
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return m;
  }
  let best = all[0], bestDist = Infinity;
  for (const m of all) {
    const r = monitorRect(m);
    const dx = x < r.x ? r.x - x : x > r.x + r.w ? x - (r.x + r.w) : 0;
    const dy = y < r.y ? r.y - y : y > r.y + r.h ? y - (r.y + r.h) : 0;
    const d = dx * dx + dy * dy;
    if (d < bestDist) { bestDist = d; best = m; }
  }
  return best;
}

// Pointer position in logical workspace coordinates. The canvas's top-left
// corner is the logical origin, so only the canvas rect and the canvas zoom
// divide; monitor scale factors never appear here.
function logicalPoint(ev) {
  const canvas = $('#canvas');
  const cr = canvas.getBoundingClientRect();
  const b = state.origin;
  return {
    x: b.x + (ev.clientX - cr.left) / state.zoom,
    y: b.y + (ev.clientY - cr.top) / state.zoom,
  };
}

function fmt(n) {
  return Number.isInteger(n) ? String(n) : String(Math.round(n * 1000) / 1000);
}

function rectText(r) {
  return `${fmt(r.x)}, ${fmt(r.y)} · ${fmt(r.w)}×${fmt(r.h)}`;
}

// --- rendering ------------------------------------------------------------

function render() {
  const canvas = $('#canvas');
  const monitors = $('#monitors');
  const winLayer = $('#windows');
  const layout = state.layout;
  if (!layout) return;

  const all = layout.monitors;
  state.origin = boundsOfAll(all);
  state.desktopW = state.origin.w * state.zoom;
  state.desktopH = state.origin.h * state.zoom;
  monitors.style.width = state.desktopW + 'px';
  monitors.style.height = state.desktopH + 'px';
  winLayer.style.width = state.desktopW + 'px';
  winLayer.style.height = state.desktopH + 'px';
  canvas.style.width = state.desktopW + 'px';
  canvas.style.height = state.desktopH + 'px';
  monitors.innerHTML = '';
  winLayer.innerHTML = '';

  for (const m of all) {
    const r = monitorRect(m);
    const el = document.createElement('div');
    el.className = 'monitor' + (m.primary ? ' primary' : '');
    el.dataset.monitor = m.id;
    Object.assign(el.style, css(r));
    el.style.setProperty('--grid', (100 * state.zoom) + 'px');
    el.innerHTML = `
      <div class="badge">${m.primary ? '<span class="primary-dot"></span><span>主屏</span>' : '副屏'}
        <span>${m.id}</span><span>逻辑 ${fmt(r.w)}×${fmt(r.h)}</span></div>
      <div class="scale-note">倍率 ${m.scale_factor}x · 物理 ${fmt(r.w * m.scale_factor)}×${fmt(r.h * m.scale_factor)}（仅预览）</div>`;
    monitors.appendChild(el);
  }

  const doc = state.doc;
  const winById = new Map((doc?.windows || []).map(w => [w.id, w]));

  // Dock groups first (they own their children's placement).
  for (const g of layout.groups) {
    // The Go layout reports children in absolute workspace coordinates.
    // Render them inside the group-local box so scrolling and the splitter
    // work in one coordinate space.
    const box = document.createElement('div');
    box.className = 'dock-group' + (g.scroll_x ? ' scroll-x' : '') + (g.scroll_y ? ' scroll-y' : '');
    box.dataset.group = g.group.id;
    Object.assign(box.style, css({x: g.bounds.x, y: g.bounds.y, w: g.bounds.w, h: g.bounds.h}));
    box.style.alignItems = 'stretch';

    // Floating labels sit OUTSIDE the logical box so they never consume the
    // logical area the Go layout computed.
    const labels = document.createElement('div');
    labels.className = 'group-labels';
    const title = document.createElement('span');
    title.className = 'group-title';
    title.textContent = `组 ${g.group.id} · ${g.group.window_ids.length} 窗 · 比例 ${g.group.ratios.map(r => fmt(r * 100) + '%').join(' / ')}`;
    labels.appendChild(title);
    const flags = [g.scroll_x ? `↔ 内容 ${fmt(g.content_w)} > 视口 ${fmt(g.bounds.w)}，保留最小宽并滚动` : '',
                   g.scroll_y ? `↕ 内容 ${fmt(g.content_h)} > 视口 ${fmt(g.bounds.h)}，保留最小高并滚动` : ''].filter(Boolean);
    if (flags.length) {
      const hint = document.createElement('span');
      hint.className = 'group-flags scroll-hint';
      hint.textContent = flags.join(' · ');
      labels.appendChild(hint);
    }
    box.appendChild(labels);

    const viewport = document.createElement('div');
    viewport.className = 'group-viewport';
    viewport.dataset.groupViewport = g.group.id;
    const inner = document.createElement('div');
    inner.dataset.groupInner = g.group.id;
    inner.style.position = 'relative';
    inner.style.width = Math.max(1, g.content_w * state.zoom) + 'px';
    inner.style.height = Math.max(1, g.content_h * state.zoom) + 'px';
    viewport.appendChild(inner);
    box.appendChild(viewport);

    for (const id of g.group.window_ids) {
      const abs = g.children[id];
      if (!abs) continue;
      const w = winById.get(id);
      makeWindowInto(inner, id, w ? w.title : id, abs, {
        docked: true,
        left: (abs.x - g.bounds.x) * state.zoom,
        top: (abs.y - g.bounds.y) * state.zoom,
        width: Math.max(1, abs.w * state.zoom - 1),
        height: Math.max(1, abs.h * state.zoom - 1),
      });
    }

    // Splitter grips at each internal boundary (group-local CSS px).
    let acc = 0;
    for (let i = 0; i < g.group.window_ids.length - 1; i++) {
      acc += g.children[g.group.window_ids[i]].w;
      const d = document.createElement('div');
      d.className = 'divider';
      d.style.left = Math.round(acc * state.zoom) + 'px';
      d.dataset.group = g.group.id;
      d.dataset.index = String(i);
      inner.appendChild(d);
    }

    winLayer.appendChild(box);
  }

  // Independent windows.
  for (const f of layout.floats) {
    const w = winById.get(f.id);
    const rect = f.rect;
    makeWindowInto(winLayer, f.id, w ? w.title : f.id, rect, {
      left: css(rect).left, top: css(rect).top,
      width: Math.max(1, rect.w * state.zoom), height: Math.max(1, rect.h * state.zoom),
    });
  }

  updateInspector();
}

function makeWindowInto(parent, id, title, rect, position) {
  const el = document.createElement('div');
  el.className = 'window' + (position.docked ? ' docked' : '');
  el.dataset.window = id;
  Object.assign(el.style, {
    left: position.left + 'px',
    top: position.top + 'px',
    width: position.width + 'px',
    height: position.height + 'px',
  });
  const docWin = (state.doc?.windows || []).find(w => w.id === id);
  const docked = docWin?.group_id;
  el.innerHTML = `
    <div class="titlebar" data-drag="${id}" title="拖拽移动${docked ? '（拖离可拆组）' : ''}">
      <span class="name">${escapeHtml(title)}</span>
      <span class="id">${escapeHtml(id)}</span>
      <span class="grip">${docked ? '已停靠 · 双击拆组' : '独立'}</span>
    </div>
    <div class="body">
      <div>逻辑 x,y = <span class="coords">${fmt(rect.x)}, ${fmt(rect.y)}</span></div>
      <div>逻辑 w,h = <span class="coords">${fmt(rect.w)}, ${fmt(rect.h)}</span></div>
      <div>最小宽高 = <span class="coords">${fmt(docWin?.min_width ?? 0)}, ${fmt(docWin?.min_height ?? 0)}</span></div>
    </div>`;
  el.querySelector('.titlebar').addEventListener('pointerdown', onTitlePointerDown);
  el.querySelector('.titlebar').addEventListener('dblclick', onTitleDoubleClick);
  parent.appendChild(el);
  return el;
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'}[c]));
}

// --- inspector ------------------------------------------------------------

function updateInspector() {
  const layout = state.layout;
  const list = $('#monitor-list');
  list.innerHTML = '';
  for (const m of layout.monitors) {
    const li = document.createElement('li');
    li.innerHTML = `<span>${m.primary ? '★ ' : ''}${m.id}</span>
      <span class="pill">${fmt(m.logical_size.w)}×${fmt(m.logical_size.h)} 逻辑</span>
      <span class="pill">${m.scale_factor}x</span>`;
    list.appendChild(li);
  }
  $('#layout-json').textContent = JSON.stringify(layout, null, 2);
  $('#doc-json').textContent = JSON.stringify(state.doc, null, 2);
  const notices = (layout.notices || []).join(' · ');
  $('#status').textContent = notices ? notices : state.notice;
}

// --- data loading --------------------------------------------------------

async function relayout(opts = {}) {
  // Abort any in-flight drag/divider: their captured group/window may not
  // exist in the new topology.
  state.drag = null;
  state.divider = null;
  const url = `/api/layout?topology=${encodeURIComponent(state.topology)}&scale=${encodeURIComponent($('#scale').value)}`;
  state.layout = await api.get(url);
  state.doc = await api.get('/api/workspace');
  if (opts.fit) autoFit();
  render();
}

// Fit the logical desktop into the available canvas area. This is a VIEW
// zoom only: rects stay in logical pixels.
function autoFit() {
  if (!state.layout) return;
  const all = state.layout.monitors;
  const b = boundsOfAll(all);
  const desktop = $('#desktop');
  const availW = Math.max(1, desktop.clientWidth - 44);
  const availH = Math.max(1, desktop.clientHeight - 44);
  const z = Math.min(1, availW / Math.max(1, b.w), availH / Math.max(1, b.h));
  state.zoom = Math.max(0.3, Math.round(z * 20) / 20);
  document.querySelectorAll('[data-zoom]').forEach(x => x.classList.toggle('active', Number(x.dataset.zoom) === state.zoom));
}

// Replace the in-memory document with the server's canonical copy, then
// re-render. Used after every mutation that the server validated.
function adopt(res, message) {
  state.doc = res.doc;
  state.layout = res.layout;
  render();
  if (message) toast(message);
}

async function saveWorkspace() {
  // The server validates the whole document first (including Restore), then
  // writes the logical coordinates verbatim.
  const saved = await api.put('/api/workspace', state.doc);
  state.doc = saved;
  await relayout();
  toast('已保存：逻辑坐标原样写入，未乘以倍率');
}

// --- dragging -------------------------------------------------------------
//
// Independent windows are draggable by their title bar. The pointer position
// is converted to LOGICAL pixels (divided by canvas zoom, never by monitor
// scale). While the pointer is down a ghost <div> is moved; on release the
// document is updated and the server persists the logical rect.

function onTitlePointerDown(ev) {
  if (ev.button !== 0) return;
  const winEl = ev.currentTarget.closest('.window');
  if (!winEl) return;
  if (state.divider) return;
  const id = winEl.dataset.window;
  const docWin = (state.doc.windows || []).find(w => w.id === id);
  if (docWin?.group_id) {
    // Docked windows are moved by the group. A click selects; a double-click
    // undocks and the window becomes independent.
    winEl.classList.add('selected');
    return;
  }
  const rect = findFloat(id);
  if (!rect) return;
  const p = logicalPoint(ev);
  state.drag = {id, dx: p.x - rect.x, dy: p.y - rect.y, start: {...rect}, pointerId: ev.pointerId};
  const move = (e) => onDragMove(e);
  const up = () => {
    document.removeEventListener('pointermove', move);
    document.removeEventListener('pointerup', up);
    onDragEnd();
  };
  document.addEventListener('pointermove', move);
  document.addEventListener('pointerup', up);
  ev.preventDefault();
}

function findFloat(id) {
  const f = (state.layout?.floats || []).find(x => x.id === id);
  return f ? {...f.rect} : null;
}

function onDragMove(ev) {
  if (!state.drag) return;
  const p = logicalPoint(ev);
  const rect = {...state.drag.start};
  // Whole logical pixels; canvas zoom is a view transform and never touches
  // the persisted value.
  rect.x = Math.round(p.x - state.drag.dx);
  rect.y = Math.round(p.y - state.drag.dy);
  // Keep the 32x32 title strip on SOME monitor while dragging. The monitor
  // under the pointer becomes the window's new resting monitor on save.
  if (state.layout) {
    const m = monitorAt(rect.x + 16, rect.y + 16);
    const pb = monitorRect(m);
    rect.x = Math.min(Math.max(rect.x, pb.x), pb.x + pb.w - 32);
    rect.y = Math.min(Math.max(rect.y, pb.y), pb.y + pb.h - 32);
    state.drag.restingMonitor = m.id;
  }
  const el = document.querySelector(`[data-window="${state.drag.id}"]`);
  if (el) {
    el.style.left = (rect.x - state.origin.x) * state.zoom + 'px';
    el.style.top = (rect.y - state.origin.y) * state.zoom + 'px';
  }
  state.drag.rect = rect;
}

async function onDragEnd() {
  if (!state.drag) return;
  const {id, rect, restingMonitor} = state.drag;
  state.drag = null;
  const docWin = (state.doc.windows || []).find(w => w.id === id);
  if (docWin) {
    docWin.float = rect;
    if (restingMonitor) docWin.resting_monitor = restingMonitor;
  }
  for (const f of state.layout.floats) {
    if (f.id === id) f.rect = rect;
  }
  try {
    // Persist exactly what the user sees, then let the server clamp anything
    // that would leave the title strip unreachable.
    state.doc = await api.put('/api/workspace', state.doc);
    await relayout();
    toast(`已移动到逻辑 ${fmt(rect.x)}, ${fmt(rect.y)}`);
  } catch (e) {
    toast(e.message);
    await relayout();
  }
}

function onTitleDoubleClick(ev) {
  const winEl = ev.currentTarget.closest('.window');
  if (!winEl) return;
  const id = winEl.dataset.window;
  const docWin = (state.doc.windows || []).find(w => w.id === id);
  if (!docWin?.group_id) return;
  api.send('/api/windows/undock', {window: id})
    .then((res) => adopt(res, '已拆组，窗口可单独恢复'))
    .catch((e) => toast(e.message));
}

// --- dividers -------------------------------------------------------------

function onDividerDown(ev) {
  const d = ev.target.closest('.divider');
  if (!d) return;
  ev.preventDefault();
  ev.stopPropagation();
  const groupId = d.dataset.group;
  const index = Number(d.dataset.index);
  const g = state.layout.groups.find(x => x.group.id === groupId);
  if (!g) return;
  const ids = [...g.group.window_ids];
  const p = logicalPoint(ev);
  state.divider = {
    groupId, index, ids,
    children: ids.map(id => ({...g.children[id]})),
    startX: p.x,
    pointerId: ev.pointerId,
    pending: null,
  };
  const move = (e) => onDividerMove(e);
  const up = () => {
    document.removeEventListener('pointermove', move);
    document.removeEventListener('pointerup', up);
    onDividerEnd();
  };
  document.addEventListener('pointermove', move);
  document.addEventListener('pointerup', up);
}

function onDividerMove(ev) {
  const st = state.divider;
  if (!st) return;
  const p = logicalPoint(ev);
  const g = state.layout.groups.find(x => x.group.id === st.groupId);
  if (!g) return;
  const docWins = new Map(state.doc.windows.map(w => [w.id, w]));
  const delta = Math.round(p.x - st.startX);
  const i = st.index;
  const left = st.children[i];
  const right = st.children[i + 1];
  const minLeft = Math.max(32, docWins.get(st.ids[i])?.min_width ?? 32);
  const minRight = Math.max(32, docWins.get(st.ids[i + 1])?.min_width ?? 32);
  // Minima are not negotiable. Clamp the drag to the reachable band so the
  // pointer tracking the divider doesn't freeze once a neighbour bottoms out.
  const newLeftW = Math.max(minLeft, Math.min(left.w + right.w - minRight, left.w + delta));
  const newRightW = left.w + right.w - newLeftW;
  if (newLeftW === left.w) return;
  const widths = st.children.map(c => c.w);
  widths[i] = newLeftW;
  widths[i + 1] = newRightW;
  const total = widths.reduce((a, b) => a + b, 0);
  const ratios = widths.map(w => w / total);
  // Only the ratios are persisted; the group's authored box width is the
  // viewport and must not grow just because the user dragged a divider inside
  // an already-scrolling group.
  st.pending = {ratios, widths};

  // Live preview inside the group's local content box.
  const inner = document.querySelector(`[data-group-inner="${st.groupId}"]`);
  if (inner) {
    let acc = 0;
    for (let k = 0; k < st.ids.length; k++) {
      const el = inner.querySelector(`[data-window="${st.ids[k]}"]`);
      if (el) {
        el.style.left = acc * state.zoom + 'px';
        el.style.width = Math.max(1, widths[k] * state.zoom - 1) + 'px';
        acc += widths[k];
      }
    }
    const divs = inner.querySelectorAll('.divider');
    acc = 0;
    for (let k = 0; k < st.ids.length - 1; k++) {
      acc += widths[k];
      if (divs[k]) divs[k].style.left = acc * state.zoom + 'px';
    }
  }
}

async function onDividerEnd() {
  const st = state.divider;
  state.divider = null;
  if (!st?.pending) return;
  const grp = state.doc.groups.find(x => x.id === st.groupId);
  if (!grp) return;
  grp.ratios = st.pending.ratios;
  try {
    state.doc = await api.put('/api/workspace', state.doc);
    await relayout();
    toast('组比例已保存（逻辑像素，未乘倍率）');
  } catch (e) {
    toast(e.message);
    await relayout();
  }
}

// --- toolbar -------------------------------------------------------------

document.addEventListener('pointerdown', onDividerDown);

$('#topology').addEventListener('change', async (e) => {
  state.topology = e.target.value;
  await relayout({fit: true});
  if (state.layout.notices?.length) toast(state.layout.notices.join(' · '));
});

$('#scale').addEventListener('change', async () => {
  // Persist the scale as monitor METADATA only. Rects are copy-through: the
  // server never multiplies them by the scale.
  const scale = Number($('#scale').value);
  for (const m of state.doc.monitors || []) {
    if (m.primary) m.scale_factor = scale;
  }
  try {
    state.doc = await api.put('/api/workspace', state.doc);
  } catch (e) {
    toast(e.message);
  }
  await relayout({fit: true});
  toast(`主屏倍率切换为 ${scale}x，逻辑坐标保持不变`);
});

$('#btn-save').addEventListener('click', () => saveWorkspace().catch(e => toast(e.message)));

$('#btn-reset').addEventListener('click', async () => {
  try {
    const res = await api.send('/api/scenario?scenario=three-window', {});
    state.topology = $('#topology').value;
    adopt(res, '已重载工作区文件并恢复');
  } catch (e) { toast(e.message); }
});

$('#btn-triple').addEventListener('click', async () => {
  try {
    const res = await api.send('/api/scenario?scenario=three-window', {});
    state.topology = 'default';
    $('#topology').value = 'default';
    adopt(res);
    await runTripleDemo();
  } catch (e) { toast(e.message); }
});

document.querySelectorAll('[data-zoom]').forEach(btn => {
  btn.addEventListener('click', () => {
    document.querySelectorAll('[data-zoom]').forEach(b => b.classList.remove('active'));
    btn.classList.add('active');
    state.zoom = Number(btn.dataset.zoom);
    render();
  });
});

// --- triple dock demo -----------------------------------------------------
//
// Demonstrates: three windows docked left-to-right into one group; each has a
// 250 logical-px minimum; the group is then narrowed by the "small" topology
// so it must scroll instead of squeezing a window to zero.

async function runTripleDemo() {
  const steps = [];
  // Step 1: layout of the three-window group on the default dual monitor set.
  await relayout({fit: true});
  const g = state.layout.groups[0];
  const g1Widths = g.group.window_ids.map(id => g.children[id].w);
  steps.push(`三窗停靠：${g.group.window_ids.length} 窗，比例 ${g.group.ratios.map(r => fmt(r * 100) + '%').join(' / ')}，各窗宽 ${g1Widths.map(fmt).join(' / ')}`);
  // Step 2: unplug the secondary monitor; group must migrate whole.
  state.topology = 'unplug';
  $('#topology').value = 'unplug';
  await relayout();
  const g2 = state.layout.groups[0];
  steps.push(`拔掉副屏：整组仍在同一台显示器上，滚动=${g2.scroll_x || g2.scroll_y}`);
  // Step 3: shrink primary so three 250px minima do not fit; expect scroll.
  const res = await api.send('/api/scenario?scenario=three-window&topology=small', {});
  state.topology = 'small';
  $('#topology').value = 'small';
  adopt(res);
  const g3 = state.layout.groups[0];
  const g3Widths = g3.group.window_ids.map(id => g3.children[id].w);
  steps.push(`极小屏：各窗宽 ${g3Widths.map(fmt).join(' / ')}，均 ≥ 最小宽，组横向滚动=${g3.scroll_x}`);
  // Step 4: undock the middle window and verify its previous float rect
  // comes back exactly.
  const undock = await api.send('/api/windows/undock', {window: 'w-layers'});
  adopt(undock);
  const restoredFloat = state.doc.windows.find(w => w.id === 'w-layers')?.float;
  steps.push(`拆组：w-layers 按独立逻辑矩形 ${restoredFloat ? rectText(restoredFloat) : '（缺失）'} 恢复`);
  toast(steps.join(' · '));
  state.notice = steps.join(' · ');
}

// --- toast ----------------------------------------------------------------

function toast(msg) {
  state.notice = msg || '';
  const el = $('#status');
  el.textContent = state.notice;
}

// --- boot ----------------------------------------------------------------

(async function boot() {
  try {
    // If the workspace file is empty, seed it with the demo so the first
    // launch has something to draw.
    const doc = await api.get('/api/workspace');
    if (!doc.windows || doc.windows.length === 0 || !doc.monitors || doc.monitors.length === 0) {
      const res = await api.send('/api/scenario?scenario=three-window', {});
      adopt(res);
      toast('已初始化三窗演示工作区');
      return;
    }
    await relayout();
    autoFit();
    render();
  } catch (e) {
    $('#status').textContent = '启动失败: ' + e.message;
  }
})();

// Expose a tiny test hook for the browser demo/test pages.
window.__workspace = {state, api, render, relayout, saveWorkspace};
