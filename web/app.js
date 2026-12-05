// Native-JS spreadsheet UI. Cell state and formulas live in the Go engine; this
// file only renders snapshots and turns mouse/keyboard gestures into API calls.
(() => {
  "use strict";

  // Grid dimensions come from the Go engine's state. The initial values only
  // apply before the first fetch completes.
  let ROWS = 18;
  let COLS = 26;
  const sheetEl = document.getElementById("sheet");
  const hintEl = document.getElementById("hint");
  const inputEl = document.getElementById("formulaInput");
  const boxNameEl = document.getElementById("boxName");
  const arraysEl = document.getElementById("arrays");

  let state = null;
  let selected = "A1";
  let editing = false;
  let dragging = false;

  const colName = (col) => {
    let out = "";
    for (let n = col; n > 0; n = Math.floor((n - 1) / 26)) {
      out = String.fromCharCode(65 + (n - 1) % 26) + out;
    }
    return out;
  };
  const addr = (row, col) => colName(col) + row;
  const parseAddr = (text) => {
    const m = /^([A-Za-z]+)(\d+)$/.exec(text || "");
    if (!m) return null;
    let col = 0;
    for (const ch of m[1].toUpperCase()) col = col * 26 + (ch.charCodeAt(0) - 64);
    const row = Number(m[2]);
    if (row < 1 || col < 1) return null;
    return { row, col };
  };

  async function call(path, body) {
    const res = await fetch(path, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body || {}),
    });
    const data = await res.json();
    if (data.error) throw new Error(data.error);
    if (data.state) applyState(data.state);
    return data;
  }

  async function getState() {
    const res = await fetch("/api/state");
    const data = await res.json();
    if (data.error) throw new Error(data.error);
    applyState(data.state);
  }

  function applyState(next) {
    state = next;
    if (next.rows) ROWS = next.rows;
    if (next.cols) COLS = next.cols;
    render();
  }

  function cellView(address) {
    if (!state) return { address, kind: "empty", text: "" };
    return state.cells[address] || { address, kind: "empty", text: "" };
  }

  function render() {
    const table = document.createElement("table");
    table.className = "grid";
    table.style.width = `${46 + COLS * 74}px`;
    const thead = document.createElement("thead");
    const hrow = document.createElement("tr");
    const corner = document.createElement("th");
    corner.className = "corner";
    hrow.appendChild(corner);
    for (let c = 1; c <= COLS; c++) {
      const th = document.createElement("th");
      th.className = "colhead";
      th.textContent = colName(c);
      hrow.appendChild(th);
    }
    thead.appendChild(hrow);
    table.appendChild(thead);

    const tbody = document.createElement("tbody");
    const sel = parseAddr(selected);
    const focusView = sel ? cellView(selected) : null;
    const anchor = focusView && focusView.source ? focusView.source : selected;
    const anchorView = cellView(anchor);
    const spillRows = anchorView.rows || 1;
    const spillCols = anchorView.cols || 1;
    const anchorPos = parseAddr(anchor);
    const isArraySource = (view) => view.kind === "array" || view.kind === "blocked";
    const inRect = (r, c) => isArraySource(anchorView) && anchorPos &&
      r >= anchorPos.row && r < anchorPos.row + spillRows &&
      c >= anchorPos.col && c < anchorPos.col + spillCols;

    for (let r = 1; r <= ROWS; r++) {
      const tr = document.createElement("tr");
      const rh = document.createElement("th");
      rh.className = "rowhead";
      rh.textContent = r;
      tr.appendChild(rh);
      for (let c = 1; c <= COLS; c++) {
        const address = addr(r, c);
        const view = state ? state.cells[address] : { address, kind: "empty", text: "" };
        const td = document.createElement("td");
        td.className = `cell ${view.kind}`;
        td.dataset.addr = address;
        td.dataset.kind = view.kind;
        if (view.kind === "array" || view.kind === "blocked") td.dataset.anchor = address;
        td.title = tooltipFor(view);
        let text = view.text || "";
        if (view.kind === "blocked") text = view.text;
        td.textContent = view.kind === "empty" ? "" : text;
        if (address === selected) td.classList.add("selected");
        if (inRect(r, c)) td.classList.add("inrange");
        if (address === anchor && isArraySource(anchorView)) td.classList.add("anchor");
        if (editing && address === selected) td.classList.add("editing");
        tr.appendChild(td);
      }
      tbody.appendChild(tr);
    }
    table.appendChild(tbody);
    sheetEl.textContent = "";
    sheetEl.appendChild(table);
    inputEl.value = editing ? inputEl.value : cellEditText(cellView(selected));
    boxNameEl.textContent = selected;
    renderArrays();
    if (!editing) inputEl.placeholder = "整数，或 =公式（如 =SEQ(2,3,1)）";
  }

  function cellEditText(view) {
    return view.input !== undefined || view.kind === "value" || view.kind === "formula" || view.kind === "array" || view.kind === "blocked"
      ? (view.input || "")
      : "";
  }

  function tooltipFor(view) {
    switch (view.kind) {
      case "array": return `数组源格 ${view.address}：${view.rows}×${view.cols}，显示 ${view.text}`;
      case "array-result": return `数组结果格，由 ${view.source} 溢出生成；不可直接编辑`;
      case "blocked": return `数组被阻挡：${(view.blockers || []).join(", ")}；删除阻挡物后自动恢复`;
      case "cycle": return "循环依赖";
      case "error": return view.error || "计算错误";
      case "formula": return view.formula || "";
      case "value": return "整数常量";
      default: return "";
    }
  }

  function renderArrays() {
    arraysEl.textContent = "";
    const arrays = state && state.arrays ? state.arrays : [];
    if (!arrays.length) {
      const empty = document.createElement("span");
      empty.textContent = "当前没有数组公式。";
      empty.style.color = "var(--muted)";
      arraysEl.appendChild(empty);
      return;
    }
    for (const a of arrays) {
      const div = document.createElement("div");
      div.className = "arrayrow" + (a.state === "blocked" ? " blocked" : "");
      const title = document.createElement("b");
      title.textContent = `源格 ${a.source} · ${a.rows}×${a.cols}`;
      div.appendChild(title);
      const sub = document.createElement("span");
      sub.textContent = a.state === "blocked"
        ? `已阻挡：${(a.blockers || []).join(", ")}`
        : `已发布：${a.rows * a.cols} 格`;
      div.appendChild(sub);
      div.addEventListener("click", () => selectCell(a.source, true));
      arraysEl.appendChild(div);
    }
  }

  function hint(message, klass) {
    hintEl.textContent = message || "";
    hintEl.className = "hint" + (klass ? " " + klass : "");
  }

  function selectCell(address, focus) {
    const view = cellView(address);
    selected = address;
    editing = false;
    if (view.kind === "array-result" && view.source) {
      selected = view.source;
      hint(`已定位到源格 ${view.source}；“${address}”是它的溢出结果格，不能直接编辑。`, "warn");
    } else if (view.kind === "blocked") {
      hint(`${address} 被阻挡：${(view.blockers || []).join(", ")}；删除阻挡物后自动恢复。`, "warn");
    } else if (view.kind === "array") {
      hint(`${address} 是 ${view.rows}×${view.cols} 数组源格，占用 ${view.rows * view.cols} 格。`, "");
    } else {
      hint("", "");
    }
    render();
    if (focus) scrollToCell(selected);
  }

  function scrollToCell(address) {
    const td = sheetEl.querySelector(`td[data-addr="${address}"]`);
    if (td) td.scrollIntoView({ block: "nearest", inline: "nearest" });
  }

  function startEdit(initial) {
    editing = true;
    inputEl.value = initial === undefined ? cellEditText(cellView(selected)) : initial;
    render();
    inputEl.focus();
    if (initial !== undefined) inputEl.select();
  }

  function stopEdit() {
    editing = false;
    inputEl.value = cellEditText(cellView(selected));
    render();
    sheetEl.focus();
  }

  async function commitEdit() {
    const address = selected;
    const text = inputEl.value;
    editing = false;
    try {
      const data = await call("/api/set", { addr: address, text });
      handleOutcome(data, `已输入 ${address}`);
      if (data.outcome && !data.outcome.ok) return;
      const view = cellView(address);
      if (view.kind === "blocked") {
        hint(`${address} 被阻挡：${(view.blockers || []).join(", ")}；删除阻挡物后自动恢复。`, "warn");
      } else if (view.kind === "array") {
        hint(`${address} 已发布 ${view.rows}×${view.cols} 数组。`, "");
      } else if (view.kind === "cycle") {
        hint(`${address} 检测到循环依赖，显示 #CYCLE；未发布部分结果。`, "err");
      } else if (view.kind === "error") {
        hint(`${address} 计算错误：${view.error || "#ERROR"}`, "err");
      } else {
        hint(`已输入 ${address}。`, "");
      }
    } catch (err) {
      hint(err.message, "err");
    }
  }

  function handleOutcome(data, okMessage) {
    const out = data.outcome;
    if (!out) { hint("", ""); return; }
    if (!out.ok) {
      if (out.code === "result-cell" && out.source) {
        const resultAddr = selected;
        selected = out.source;
        hint(`${resultAddr} 是 ${out.source} 的结果格；已定位到源格 ${out.source}。该结果格不可直接编辑，撤销栈未改变。`, "warn");
        render();
        return;
      }
      hint(out.message || "操作被拒绝", "err");
      return;
    }
    if (out.version !== undefined) {
      hint(`${okMessage}`, "");
    }
  }

  async function moveCell(from, to) {
    try {
      const data = await call("/api/move", { from, to });
      const out = data.outcome;
      if (!out.ok) {
        hint(out.message, "err");
        return;
      }
      selected = to;
      hint(`已移动 ${from} → ${to}；公式中的 A1 引用仍按原坐标解释。`, "");
      render();
    } catch (err) {
      hint(err.message, "err");
    }
  }

  function neighbor(address, dRow, dCol) {
    const pos = parseAddr(address) || { row: 1, col: 1 };
    const r = Math.min(ROWS, Math.max(1, pos.row + dRow));
    const c = Math.min(COLS, Math.max(1, pos.col + dCol));
    return addr(r, c);
  }

  function handleKey(ev) {
    if (editing) return;
    const key = ev.key;
    if ((ev.ctrlKey || ev.metaKey) && (key === "z" || key === "Z")) {
      ev.preventDefault();
      undo();
      return;
    }
    if ((ev.ctrlKey || ev.metaKey) && (key === "y" || key === "Y")) {
      ev.preventDefault();
      redo();
      return;
    }
    if (key === "ArrowUp") { ev.preventDefault(); selectCell(neighbor(selected, -1, 0)); return; }
    if (key === "ArrowDown") { ev.preventDefault(); selectCell(neighbor(selected, 1, 0)); return; }
    if (key === "ArrowLeft") { ev.preventDefault(); selectCell(neighbor(selected, 0, -1)); return; }
    if (key === "ArrowRight") { ev.preventDefault(); selectCell(neighbor(selected, 0, 1)); return; }
    if (key === "Tab") { ev.preventDefault(); selectCell(neighbor(selected, 0, ev.shiftKey ? -1 : 1)); return; }
    if (key === "Enter") {
      ev.preventDefault();
      const view = cellView(selected);
      if (view.kind === "array-result") { selectCell(selected); return; }
      startEdit();
      return;
    }
    if (key === "Delete" || key === "Backspace") {
      ev.preventDefault();
      clearCell(selected);
      return;
    }
    if (key === "F2") {
      ev.preventDefault();
      startEdit();
      return;
    }
    if (key.length === 1 && !ev.ctrlKey && !ev.metaKey && !ev.altKey) {
      ev.preventDefault();
      const view = cellView(selected);
      if (view.kind === "array-result") { selectCell(selected); return; }
      startEdit(key);
    }
  }

  async function clearCell(address) {
    try {
      const data = await call("/api/clear", { addr: address });
      handleOutcome(data, `已清空 ${address}`);
    } catch (err) {
      hint(err.message, "err");
    }
  }

  async function undo() {
    try {
      const data = await call("/api/undo");
      const out = data.outcome;
      if (!out.ok) { hint(out.message, "warn"); return; }
      hint("已撤销上一步。", "");
      render();
    } catch (err) {
      hint(err.message, "err");
    }
  }

  async function redo() {
    try {
      const data = await call("/api/redo");
      const out = data.outcome;
      if (!out.ok) { hint(out.message, "warn"); return; }
      hint("已重做。", "");
      render();
    } catch (err) {
      hint(err.message, "err");
    }
  }

  // Click selects; press-and-drag past a small threshold moves the source (or
  // value). Result cells refuse the move and are reported by the engine, and a
  // plain click on a result cell locates its source instead.
  let dragStart = null;
  let dragStartXY = null;
  let dragArmed = false;

  sheetEl.addEventListener("mousedown", (ev) => {
    if (ev.button !== 0) return;
    const td = ev.target.closest("td.cell");
    if (!td) return;
    if (editing) stopEdit();
    const view = cellView(td.dataset.addr);
    if (view.kind === "array-result" || view.kind === "blocked") {
      selectCell(td.dataset.addr);
      dragStart = null;
      dragArmed = false;
      return;
    }
    selectCell(td.dataset.addr, false);
    dragStart = td.dataset.addr;
    dragStartXY = {x: ev.clientX, y: ev.clientY};
    dragArmed = false;
    ev.preventDefault();
  });

  document.addEventListener("mousemove", (ev) => {
    if (!dragStart || !dragStartXY) return;
    if (!dragArmed) {
      const dx = ev.clientX - dragStartXY.x;
      const dy = ev.clientY - dragStartXY.y;
      if (Math.hypot(dx, dy) < 5) return;
      dragArmed = true;
      dragging = true;
      hint(`拖动 ${dragStart} 到目标格后松开即可移动`, "");
    }
    if (ev.target && ev.target.closest) {
      const cellEl = ev.target.closest("td.cell");
      if (cellEl) hint(`拖动 ${dragStart} → ${cellEl.dataset.addr}，松开即可移动`, "");
    }
  });

  document.addEventListener("mouseup", (ev) => {
    const start = dragStart;
    const armed = dragArmed;
    dragStart = null;
    dragStartXY = null;
    dragArmed = false;
    dragging = false;
    if (!armed || !start) return; // a click is a selection, not a move
    const td = ev.target.closest("td.cell");
    if (!td) return;
    const target = td.dataset.addr;
    if (target === start) return;
    moveCell(start, target);
  });

  inputEl.addEventListener("keydown", (ev) => {
    if (ev.isComposing || composing) return;
    if (ev.key === "Enter") { ev.preventDefault(); commitEdit(); }
    if (ev.key === "Escape") { ev.preventDefault(); stopEdit(); sheetEl.focus(); }
  });
  document.getElementById("commit").addEventListener("click", commitEdit);
  document.getElementById("cancel").addEventListener("click", () => { stopEdit(); sheetEl.focus(); });
  document.getElementById("undo").addEventListener("click", () => undo());
  document.getElementById("redo").addEventListener("click", redo);
  document.getElementById("reload").addEventListener("click", async () => {
    try {
      await call("/api/sample");
      selected = "A1";
      hint("已重新载入样例工作簿。", "");
      render();
    } catch (err) { hint(err.message, "err"); }
  });
  sheetEl.addEventListener("keydown", handleKey);

  async function demo(name) {
    try {
      if (name === "normal") {
        await call("/api/reset");
        await call("/api/set", { addr: "B2", text: "9" });
        await call("/api/set", { addr: "A1", text: "=SEQ(2,2,1)" });
        selectCell("A1");
        hint("阻挡演示：B2 有手写值 9，A1 的 2×2 数组整体失败并显示 阻挡B2；A2/B1 没有数组值。删除 B2 即可恢复。", "warn");
      } else if (name === "counterexample") {
        await call("/api/reset");
        await call("/api/set", { addr: "A1", text: "=SEQ(2,2,1)" });
        await call("/api/set", { addr: "A1", text: "=SEQ(1,1,7)" });
        selectCell("A1");
        hint("缩小数组：A1 变为 1×1 的 7，B1/A2/B2 已释放，可手工编辑；引用这些格的公式按 0 计算。", "");
      } else if (name === "recovery") {
        await call("/api/reset");
        await call("/api/set", { addr: "A1", text: "=SEQ(2,2,1)" });
        const data = await call("/api/set", { addr: "B2", text: "5" });
        if (!data.outcome.ok) {
          selected = data.outcome.source;
          hint(`拒绝编辑结果格 B2，已定位到源格 ${data.outcome.source}；撤销栈未添加伪修改。`, "warn");
          render();
        }
      }
    } catch (err) {
      hint(err.message, "err");
    }
  }

  for (const btn of document.querySelectorAll("[data-demo]")) {
    btn.addEventListener("click", () => demo(btn.dataset.demo));
  }

  document.addEventListener("keydown", (ev) => {
    if (ev.target === inputEl || ev.target === sheetEl) return;
    if (!editing) {
      sheetEl.focus();
      handleKey(ev);
    }
  });

  getState().then(() => { sheetEl.focus(); hint("点击单元格或用方向键开始；直接键入内容覆盖，或按 F2 编辑现有公式。", ""); })
    .catch((err) => hint(`无法连接 Go 引擎：${err.message}`, "err"));
})();
