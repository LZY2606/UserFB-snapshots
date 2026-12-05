// Native-browser client. No frameworks, no build step. It talks only to the
// local Go server and renders the JSON image as the single source of truth.
"use strict";

const $ = (id) => document.getElementById(id);
const fmtData = (v) => Number(v).toString(16).toUpperCase().padStart(4, "0");
const fmtParity = (v) => Number(v).toString(16).toUpperCase();
const fmtDigest = (d) => (d ? d.slice(0, 12) + "…" : "—");

let state = null;
let currentPlan = null;

async function api(path, opts = {}) {
  const res = await fetch(path, {
    headers: { "Content-Type": "application/json" },
    ...opts,
  });
  const body = await res.json().catch(() => ({ error: "响应不是 JSON" }));
  if (!res.ok) throw new Error(body.error || `HTTP ${res.status}`);
  return body;
}

async function loadState() {
  state = await api("/api/state");
  render();
}

/* ---------- rendering ---------- */

function render() {
  if (!state) return;
  $("image-path").textContent = state.imagePath;
  $("digest").textContent = fmtDigest(state.digest);
  $("digest").title = state.digest;
  $("write-actions").textContent = String(state.writeActions ?? 0);
  renderBanks();
  renderActive();
  renderSession();
}

function bankStatusClass(b) {
  let cls = "bank";
  if (b.active) cls += " active";
  if (b.committed) cls += " committed";
  if (currentPlan) {
    if (currentPlan.selectedBank === b.index) cls += " selected";
    if (currentPlan.skipped && currentPlan.skipped.some((s) => s.index === b.index)) cls += " skipped";
  }
  return cls;
}

function renderBanks() {
  const host = $("banks");
  host.innerHTML = "";
  for (const b of state.banks) {
    const row = document.createElement("div");
    row.className = bankStatusClass(b);
    row.dataset.bank = String(b.index);

    const label = document.createElement("div");
    label.className = "bank-label";
    label.innerHTML = `<strong>bank ${b.index}</strong><br>${b.committed ? "已提交" : "未提交"}`;

    const bits = document.createElement("div");
    bits.className = "bits";
    // Data bits first, then 4 parity bits, then the commit bit.
    const all = [];
    for (let bit = 15; bit >= 0; bit--) all.push({ v: (b.data >> bit) & 1, kind: "data", bit });
    for (let bit = 3; bit >= 0; bit--) all.push({ v: (b.parity >> bit) & 1, kind: "parity", bit });
    all.push({ v: b.commit, kind: "commit", bit: 0 });

    const planStep = currentPlan && currentPlan.selectedBank === b.index ? currentPlan.steps : null;
    for (const x of all) {
      const cell = document.createElement("span");
      cell.className = "bit " + (x.v ? "one" : "zero");
      cell.textContent = String(x.v);
      cell.title = `${x.kind === "commit" ? "commit 提交位" : x.kind + " 位 " + x.bit} = ${x.v}`;
      if (planStep) {
        if (x.kind === "commit" && x.v === 1) {
          cell.classList.add("burn");
        } else if (x.kind === "data") {
          const s = planStep.find((p) => p.kind === "write-data");
          if (s && s.burns.some((c) => c.bit === x.bit)) cell.classList.add("burn");
        } else if (x.kind === "parity") {
          const s = planStep.find((p) => p.kind === "write-parity");
          if (s && s.burns.some((c) => c.bit === x.bit)) cell.classList.add("burn");
        }
      }
      const sk = currentPlan && currentPlan.skipped && currentPlan.skipped.find((s) => s.index === b.index);
      if (sk) {
        const conflict = sk.conflicts.some((c) => {
          if (x.kind === "data" && c.field === "data") return c.conflictBits.includes(x.bit);
          if (x.kind === "parity" && c.field === "parity") return c.conflictBits.includes(x.bit);
          return false;
        });
        if (conflict) cell.classList.add("conflict");
      }
      bits.appendChild(cell);
    }

    const meta = document.createElement("div");
    meta.className = "bank-meta";
    const parityFlag = b.parityOk ? "" : ` <span style="color:var(--danger)">奇偶损坏!</span>`;
    meta.innerHTML =
      `<span class="mono-strong">data ${b.dataHex}</span> · mode ${b.mode} · cal ${b.calibration}<br>` +
      `parity ${b.parityHex}（应 ${b.expectedHex}）${parityFlag}<br>` +
      `commit ${b.commit}`;

    row.append(label, bits, meta);
    host.appendChild(row);
  }
}

function renderActive() {
  const host = $("active-config");
  host.innerHTML = "";
  if (state.activeBank < 0) {
    host.innerHTML = `<p class="empty">没有已提交的 bank，无法确定当前配置。</p>`;
    $("parity-table").innerHTML = "";
    return;
  }
  const b = state.banks[state.activeBank];
  const items = [
    ["当前 bank", `bank ${b.index}`],
    ["data", b.dataHex],
    ["mode", String(b.mode)],
    ["calibration", String(b.calibration)],
    ["parity", `${b.parityHex}（计算值 ${b.expectedHex}）`],
    ["奇偶状态", b.parityOk ? "正确" : "损坏"],
  ];
  for (const [k, v] of items) {
    const cell = document.createElement("div");
    cell.className = "kv" + (k === "奇偶状态" && !b.parityOk ? " bad" : "");
    cell.innerHTML = `<div class="k">${k}</div><div class="v">${v}</div>`;
    host.appendChild(cell);
  }
  const table = $("parity-table");
  table.innerHTML = "";
  for (const row of state.parityTables) {
    const cell = document.createElement("div");
    cell.className = "parity-cell";
    cell.innerHTML = `<div class="g">group ${row.group}（bits ${4 * row.group}..${4 * row.group + 3}）</div>` +
      `<div>${row.nibbleHex}₂ = ${row.nibble.toString(2).padStart(4, "0")}₂</div>` +
      `<div>XOR = ${row.xor}</div>`;
    table.appendChild(cell);
  }
}

function renderSession() {
  const panel = $("session-panel");
  const s = state.session;
  if (!s) {
    panel.hidden = true;
    $("actual-panel").hidden = true;
    return;
  }
  panel.hidden = false;
  const pill = $("session-status");
  pill.textContent = statusText(s.status);
  pill.className = "status-pill status-" + s.status;

  const summary = $("session-summary");
  summary.innerHTML = "";
  const facts = [
    ["目标 data", fmtData(s.target.data)],
    ["目标 parity", fmtParity(s.target.parity)],
    ["选中 bank", String(s.selectedBank)],
    ["进度", `${s.nextStep}/${s.steps.length}`],
    ["已校验", s.verified ? "是" : "否"],
    ["写动作", String(s.writeActions)],
  ];
  for (const [k, v] of facts) {
    const cell = document.createElement("div");
    cell.className = "kv";
    cell.innerHTML = `<div class="k">${k}</div><div class="v">${v}</div>`;
    summary.appendChild(cell);
  }

  // Step list with done/pending highlighting.
  const stepHost = document.createElement("div");
  stepHost.className = "steps";
  s.steps.forEach((st, i) => {
    const row = document.createElement("div");
    const done = i < s.nextStep;
    row.className = "step-row " + (st.writes ? "write " : "") + (done ? "done" : "");
    const burns = st.burns && st.burns.length ? `烧 ${st.burns.length} 位 → 0` : "不改变位";
    row.innerHTML = `<span class="idx">${i + 1}</span>` +
      `<span>${st.label}<br><span class="kind">${st.kind}</span></span>` +
      `<span class="burns">${burns}</span>`;
    stepHost.appendChild(row);
  });

  const next = $("next-step");
  next.innerHTML = "";
  next.appendChild(stepHost);
  const nextInfo = document.createElement("p");
  nextInfo.className = "note";
  if (s.status === "ready" || s.status === "running") {
    const st = s.steps[s.nextStep];
    nextInfo.textContent = st
      ? `下一步：${st.label}（${st.writes ? "会写入" : "只读校验"}）。每次只执行一步并暂停。`
      : "没有剩余步骤。";
  } else if (s.status === "completed") {
    nextInfo.textContent = "提交位已烧写；该 bank 现在是当前配置。旧 bank 保留为历史记录。";
  } else if (s.status === "faulted") {
    nextInfo.textContent = `会话中断（${s.faultAt || "未知"}）。已烧的零位永久保留；请查看实际图像后重新规划。`;
  } else if (s.status === "stale") {
    nextInfo.textContent = "进程重启后会话暂停。旧计划的兼容性判断已过期，必须基于当前图像重新规划。";
  } else {
    nextInfo.textContent = `会话状态：${statusText(s.status)}。`;
  }
  next.appendChild(nextInfo);

  $("step").disabled = !(s.status === "ready" || s.status === "running");
  $("abort").disabled = s.status === "completed" || s.status === "aborted";
  $("recover").disabled = !(s.status === "faulted" || s.status === "stale");
  $("arm-fault").disabled = !(s.status === "ready" || s.status === "running");

  // Fault step selector.
  const sel = $("fault-step");
  sel.innerHTML = "";
  s.steps.forEach((st, i) => {
    if (i < s.nextStep) return;
    const o = document.createElement("option");
    o.value = String(i);
    o.textContent = `${i + 1}. ${st.kind}（bank ${st.bank}）`;
    sel.appendChild(o);
  });
  $("fault-armed").textContent = s.fault
    ? `已设故障点：步骤 ${s.fault.stepIndex + 1} / ${s.fault.mode}`
    : "";

  renderLog(s.logs || []);

  if (s.status === "faulted" || s.status === "completed" || s.status === "running" ||
      s.status === "stale" || s.status === "aborted") {
    renderActual();
  } else {
    $("actual-panel").hidden = true;
  }
}

function statusText(st) {
  return {
    ready: "已确认，待执行",
    running: "逐步执行中",
    faulted: "已中断",
    completed: "已完成",
    aborted: "已终止",
    stale: "重启后待重新规划",
  }[st] || st;
}

function renderLog(logs) {
  const host = $("session-log");
  host.innerHTML = "";
  for (const e of logs) {
    const li = document.createElement("li");
    const tag = e.kind === "fault" || e.kind === "verify-failed" || e.kind === "corruption" ? "fault" : e.kind;
    li.innerHTML = `<span class="at">${e.at}</span> <span class="tag ${tag}">${e.kind}</span>${e.message}`;
    host.appendChild(li);
  }
}

/* ---------- actual image after failure ---------- */

async function renderActual() {
  const panel = $("actual-panel");
  panel.hidden = false;
  const host = $("actual-summary");
  host.innerHTML = "";
  // Re-read from the server so this reflects the file, not cached UI state.
  let fresh;
  try {
    fresh = await api("/api/state");
  } catch (e) {
    host.innerHTML = `<div class="notice bad">重新读取设备图像失败：${e.message}</div>`;
    return;
  }
  if (!fresh.session) {
    host.innerHTML = `<div class="notice">没有写入会话；左栏显示的就是当前实际图像。</div>`;
    return;
  }
  const b = fresh.banks[fresh.session.selectedBank];
  const active = fresh.activeBank >= 0 ? fresh.banks[fresh.activeBank] : null;

  const intro = document.createElement("div");
  intro.className = "notice warn";
  intro.innerHTML =
    `<strong>磁盘上的实际图像（重新读取）</strong><br>` +
    `bank ${b.index}：data <span class="mono">${b.dataHex}</span>，parity <span class="mono">${b.parityHex}</span>，commit ${b.commit}。` +
    `已烧的 0 位是物理事实，不会被任何界面操作改回 1。`;
  host.appendChild(intro);

  if (active) {
    const old = document.createElement("div");
    old.className = "notice";
    old.innerHTML =
      `当前配置（最高已提交）仍是 bank ${active.index}：data <span class="mono">${active.dataHex}</span>，` +
      `mode ${active.mode}，cal ${active.calibration}，奇偶 ${active.parityOk ? "正确" : "<strong>损坏</strong>"}。`;
    host.appendChild(old);
  }

  const bits = document.createElement("div");
  bits.className = "bits";
  for (let bit = 15; bit >= 0; bit--) {
    const cell = document.createElement("span");
    const v = (b.data >> bit) & 1;
    cell.className = "bit " + (v ? "one" : "zero");
    cell.textContent = String(v);
    cell.title = `data bit ${bit}`;
    bits.appendChild(cell);
  }
  host.appendChild(bits);
}

/* ---------- plan preview ---------- */

async function previewPlan(ev) {
  ev?.preventDefault?.();
  const mode = Number($("mode").value);
  const calibration = Number($("calibration").value);
  if (!Number.isInteger(mode) || mode < 0 || mode > 255) return showPlanError("mode 必须在 0..255");
  if (!Number.isInteger(calibration) || calibration < 0 || calibration > 255) return showPlanError("calibration 必须在 0..255");

  try {
    currentPlan = await api("/api/plan", {
      method: "POST",
      body: JSON.stringify({ mode, calibration }),
    });
    renderPlan(currentPlan);
    render();
  } catch (e) {
    showPlanError(e.message);
  }
}

function showPlanError(msg) {
  currentPlan = null;
  const host = $("plan-result");
  host.innerHTML = "";
  const n = document.createElement("div");
  n.className = "notice bad";
  n.textContent = msg;
  host.appendChild(n);
  render();
}

function renderPlan(p) {
  const host = $("plan-result");
  host.innerHTML = "";

  const cls = { ready: "ok", noop: "", exhausted: "bad", corrupted: "bad", "invalid-target": "bad", "no-active": "bad" }[p.status] || "";
  const head = document.createElement("div");
  head.className = "notice " + cls;
  head.innerHTML = `<strong>状态：${p.status}</strong><br>${p.message}<br>` +
    `目标 data <span class="mono">${fmtData(p.target.data)}</span>，parity <span class="mono">${fmtParity(p.target.parity)}</span>。`;
  host.appendChild(head);

  // The audit is always shown: it is the proof that previewing issued no writes.
  const audit = document.createElement("div");
  audit.className = "notice audit";
  audit.innerHTML =
    `<strong>零写动作证明</strong><br>` +
    `计划前后图像摘要：<span class="mono">${fmtDigest(p.audit.imageDigestBefore)}</span> → ` +
    `<span class="mono">${fmtDigest(p.audit.imageDigestAfter)}</span>（${p.audit.imageDigestBefore === p.audit.imageDigestAfter ? "一致" : "不一致！"}）<br>` +
    `本次预览发出的写动作：<strong>${p.audit.writesIssued}</strong>；计划步骤中写动作：${p.plannedWrites} 次（尚未执行）。`;
  host.appendChild(audit);

  if (p.skipped && p.skipped.length) {
    const box = document.createElement("div");
    box.className = "skipped-list";
    const title = document.createElement("p");
    title.className = "note";
    title.textContent = "被跳过的 bank 与不可逆位冲突：";
    box.appendChild(title);
    for (const sk of p.skipped) {
      const row = document.createElement("div");
      row.className = "skipped-row";
      const bits = sk.conflicts.map((c) => `<li><span class="mono">${c.field}</span>：${c.explanation}` +
        `（旧值 ${c.field === "data" ? fmtData(c.old) : fmtParity(c.old)}，目标 ${c.field === "data" ? fmtData(c.desired) : fmtParity(c.desired)}，冲突位 ${c.conflictBits.join(", ")}）</li>`).join("");
      row.innerHTML = `<strong>bank ${sk.index}</strong>：${sk.reason}` + (bits ? `<ul>${bits}</ul>` : "");
      box.appendChild(row);
    }
    host.appendChild(box);
  }

  if (p.steps && p.steps.length) {
    const box = document.createElement("div");
    box.className = "steps";
    for (const st of p.steps) {
      const row = document.createElement("div");
      row.className = "step-row " + (st.writes ? "write" : "");
      const burns = st.burns && st.burns.length ? `烧 ${st.burns.length} 位：${st.burns.map((x) => x.bit).join(",")}` : "不改变位";
      row.innerHTML = `<span class="idx">${st.index + 1}</span>` +
        `<span>${st.label}<br><span class="kind">${st.kind}</span></span>` +
        `<span class="burns">${burns}</span>`;
      box.appendChild(row);
    }
    host.appendChild(box);
  }

  if (p.status === "ready") {
    const btn = document.createElement("button");
    btn.className = "primary";
    btn.textContent = "确认执行该计划（创建写入会话）";
    btn.onclick = () => confirmPlan(p);
    host.appendChild(btn);
  }
}

async function confirmPlan(p) {
  try {
    await api("/api/confirm", {
      method: "POST",
      body: JSON.stringify({ planId: p.planId, digest: p.digest }),
    });
    await loadState();
  } catch (e) {
    showPlanError(e.message);
  }
}

/* ---------- session actions ---------- */

async function stepOnce() {
  try {
    await api("/api/step", { method: "POST", body: "{}" });
    // Refresh the plan preview data so burned bits highlight correctly.
    if (currentPlan) currentPlan = null;
    await loadState();
  } catch (e) {
    alert(e.message);
    await loadState();
  }
}

async function armFault() {
  const stepIndex = Number($("fault-step").value);
  const mode = $("fault-mode").value;
  try {
    await api("/api/fault", { method: "POST", body: JSON.stringify({ stepIndex, mode }) });
    await loadState();
  } catch (e) {
    alert(e.message);
  }
}

async function recover() {
  const mode = Number($("mode").value);
  const calibration = Number($("calibration").value);
  try {
    const out = await api("/api/recover", {
      method: "POST",
      body: JSON.stringify({ mode, calibration }),
    });
    currentPlan = out.plan;
    renderPlan(out.plan);
    await loadState();
  } catch (e) {
    alert(e.message);
  }
}

async function abortSession() {
  if (!confirm("终止会话？已烧写的零位不会撤销。")) return;
  try {
    await api("/api/abort", { method: "POST", body: "{}" });
    await loadState();
  } catch (e) {
    alert(e.message);
  }
}

/* ---------- wiring ---------- */

$("target-form").addEventListener("submit", previewPlan);
$("refresh").addEventListener("click", () => { currentPlan = null; loadState(); });
$("step").addEventListener("click", stepOnce);
$("arm-fault").addEventListener("click", armFault);
$("recover").addEventListener("click", recover);
$("abort").addEventListener("click", abortSession);

// Seed the calibration field from the current active bank once state arrives.
loadState().then(() => {
  if (state && state.activeBank >= 0) {
    const b = state.banks[state.activeBank];
    $("calibration").value = String(b.calibration);
    $("mode").value = String(b.mode);
  }
}).catch((e) => showPlanError(e.message));
