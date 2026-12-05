/* Simulated cross-window drag panel: one page, two roles.
 *
 * The pointer can travel from the source card to the drop zone using plain
 * pointer events captured on the document. There is no dragstart/dataTransfer
 * and no OS drag API anywhere in this app.
 */
(function () {
  "use strict";
  const { api, state, TargetReceiver } = window.DND;

  const card = document.getElementById("drag-card");
  const metaEl = document.getElementById("card-meta");
  const liveSession = document.getElementById("live-session");
  const wireDot = document.getElementById("wire-dot");
  const dropZone = document.getElementById("drop-zone");
  const hint = document.getElementById("drop-hint");
  const sourceAck = document.getElementById("source-ack");
  const targetAck = document.getElementById("target-ack");
  const orderControls = document.getElementById("order-controls");
  const docEl = document.getElementById("document");
  const undoBtn = document.getElementById("btn-undo");
  const undoLabel = document.getElementById("undo-label");

  const receiver = new TargetReceiver({
    targetId: "layout",
    coords: "client",
    dropEl: dropZone,
    docEl,
    undoButton: undoBtn,
    undoLabel,
    onStatus(text) {
      hint.textContent = text;
    },
    onEvent(ev) {
      targetAck.dataset.kind = ev.type === "imported" ? "ok" : ev.type === "error" ? "bad" : "warn";
      targetAck.textContent =
        "目标事件 " + ev.type + (ev.format ? " · " + ev.format : "") + (ev.bytes ? " · " + ev.bytes + " 字节" : "");
      refreshOrders();
    },
  });

  let drag = null;
  let ghost = null;
  let starting = false;
  let held = new Set();

  function setSourceAck(text, kind) {
    sourceAck.dataset.kind = kind || "";
    sourceAck.textContent = text;
  }

  async function init() {
    try {
      const res = await api("POST", "/api/target/layout/rotate", {});
      receiver.currentPlacement = res.target.placement;
      dropZone.dataset.placement = res.target.placement;
      await receiver.setSupports();
      await refreshOrders();
    } catch (err) {
      hint.textContent = "服务不可用：" + err.message;
    }
  }
  init();

  async function startDrag(ev) {
    if (starting || drag) return;
    ev.preventDefault();
    starting = true;
    setSourceAck("正在公布轻量元数据…", "warn");
    metaEl.textContent = "正在公布元数据…";
    try {
      // Publish metadata first. This is cheap: no fragment bytes exist yet.
      const res = await api("POST", "/api/sessions", {
        title: "大型片段 · 封面图组",
        source: "source",
        formats: ["application/x-fragment", "text/plain"],
        bytes: 4096,
      });
      const session = res.session;
      state.sessionId = session.id;
      state.session = session;
      drag = {
        id: session.id,
        pointerId: ev.pointerId,
        startX: ev.clientX,
        startY: ev.clientY,
        moved: false,
        confirmed: false,
        cancelRequested: false,
      };
      metaEl.textContent = `已公布元数据 · ${session.metadata.formats.join(" / ")} · 预计 ${session.metadata.bytes} 字节`;
      metaEl.dataset.live = "1";
      liveSession.textContent = session.id + " · advertising";
      card.classList.add("dragging");
      wireDot.classList.add("live");
      setSourceAck("只发了元数据，尚未生成任何格式", "warn");
      // A new drag invalidates the previous drop point before any content
      // can be requested. This is what keeps old results off a new drop.
      await receiver.newDrag(session.id);
      ghost = document.createElement("div");
      ghost.className = "bridge-ghost";
      ghost.textContent = session.metadata.title + " · " + session.id;
      document.body.appendChild(ghost);
      placeGhost(ev.clientX, ev.clientY);
    } catch (err) {
      setSourceAck("元数据公布失败：" + err.message, "bad");
    } finally {
      starting = false;
    }
  }

  function placeGhost(x, y) {
    if (!ghost) return;
    ghost.style.left = x + "px";
    ghost.style.top = y + "px";
  }

  function moveDrag(ev) {
    if (!drag || ev.pointerId !== drag.pointerId) return;
    if (!drag.moved && Math.abs(ev.clientX - drag.startX) + Math.abs(ev.clientY - drag.startY) > 4) {
      drag.moved = true;
    }
    placeGhost(ev.clientX, ev.clientY);
    receiver.hover(receiver.isInside(ev.clientX, ev.clientY));
  }

  async function endDrag(ev) {
    if (!drag || ev.pointerId !== drag.pointerId) return;
    const cur = drag;
    drag = null;
    removeGhost();
    card.classList.remove("dragging");
    wireDot.classList.remove("live");
    receiver.hover(false);
    if (cur.cancelRequested) {
      setSourceAck("拖动已取消：未生成、未导入", "warn");
      return;
    }
    if (!cur.moved) {
      await api("POST", `/api/sessions/${cur.id}/cancel`, { reason: "click-not-drag" }).catch(() => {});
      setSourceAck("未拖动，已取消", "warn");
      return;
    }
    // Decide purely by geometry: inside the drop zone => confirm and generate;
    // elsewhere => cancel before generation.
    const result = await receiver.release(cur.id, ev.clientX, ev.clientY);
    if (result.imported) {
      setSourceAck(`导入完成 ${result.session?.contentBytes || ""} 字节；本次会话只导入一次`, "ok");
      liveSession.textContent = cur.id + " · delivered";
    } else if (result.reason === "outside") {
      setSourceAck("落点在目标之外：已取消，未生成内容", "warn");
    } else {
      setSourceAck("本次拖动未导入（" + result.reason + "）", "bad");
    }
    refreshOrders();
  }

  function removeGhost() {
    if (ghost) ghost.remove();
    ghost = null;
  }

  card.addEventListener("pointerdown", startDrag);
  document.addEventListener("pointermove", moveDrag);
  document.addEventListener("pointerup", endDrag);
  document.addEventListener("pointercancel", async (ev) => {
    if (!drag || ev.pointerId !== drag.pointerId) return;
    const id = drag.id;
    drag = null;
    removeGhost();
    card.classList.remove("dragging");
    wireDot.classList.remove("live");
    await api("POST", `/api/sessions/${id}/cancel`, { reason: "pointercancel" }).catch(() => {});
    setSourceAck("指针取消：生成未继续", "warn");
  });

  document.getElementById("btn-cancel-drag").addEventListener("click", async () => {
    if (!drag) {
      setSourceAck("当前没有进行中的拖动", "warn");
      return;
    }
    drag.cancelRequested = true;
    await api("POST", `/api/sessions/${drag.id}/cancel`, { reason: "user-cancel-drag" }).catch(() => {});
    setSourceAck("已请求取消；松开指针后无效", "warn");
  });

  // Deliberate completion-order controls: "hold" keeps a generator parked
  // after its simulated work, "release" lets it commit. The add/remove of a
  // hold is a server-side gate, not a client-side delay.
  async function refreshOrders() {
    const res = await api("GET", "/api/sessions").catch(() => ({ sessions: [] }));
    const sessions = res.sessions || [];
    if (!sessions.length) {
      orderControls.className = "order-controls muted";
      orderControls.textContent = "还没有会话。";
      return;
    }
    orderControls.classList.remove("muted");
    orderControls.innerHTML = sessions
      .slice(-6)
      .map((sn) => {
        const waiting = sn.state === "generating";
        const heldHere = held.has(sn.id);
        const badge = heldHere ? "已按住完成" : waiting ? "完成中" : "";
        const actions = waiting
          ? `<button data-hold="${sn.id}" ${heldHere ? "disabled" : ""}>按住完成</button>
             <button data-release="${sn.id}" ${heldHere ? "" : "disabled"}>放行完成</button>`
          : "";
        return `<div class="kv" style="align-items:center">
          <span>${sn.id} · ${sn.metadata.title}</span>
          <span>${stateLabel(sn.state)} ${badge}</span>
          <span>${actions}</span>
        </div>`;
      })
      .join("");
  }

  function stateLabel(s) {
    return {
      advertising: "已公布元数据",
      generating: "生成中",
      ready: "已生成待导入",
      delivered: "已导入",
      cancelled: "已取消",
      invalid: "已失效",
    }[s] || s;
  }

  orderControls.addEventListener("click", async (ev) => {
    const hold = ev.target.getAttribute("data-hold");
    const release = ev.target.getAttribute("data-release");
    if (hold) {
      held.add(hold);
      await api("POST", `/api/sessions/${hold}/hold`, {});
    }
    if (release) {
      held.delete(release);
      await api("POST", `/api/sessions/${release}/release`, {});
    }
    refreshOrders();
  });

  document.getElementById("btn-close-source").addEventListener("click", async () => {
    const res = await api("POST", "/api/source/source/close", {});
    const sessions = res.sessions || [];
    const confirmed = sessions.filter((s) => s.accepted && !s.delivered && s.state !== "invalid");
    setSourceAck(
      `源窗已关闭：未确认会话立即失效；${confirmed.length} 个已确认生成继续完成`,
      "warn"
    );
    for (const sn of confirmed) {
      if (sn.state === "ready") await completeReady(sn);
      else if (sn.state === "generating") await finishWhenReady(sn.id);
    }
    refreshOrders();
  });

  async function finishWhenReady(id) {
    const wait = await api("POST", `/api/sessions/${id}/wait`, { timeoutMs: 8000 }).catch(() => null);
    if (wait && wait.session && wait.session.state === "ready") await completeReady(wait.session);
  }

  async function completeReady(sn) {
    try {
      const comp = await api("POST", `/api/sessions/${sn.id}/complete`, {
        targetId: "layout",
        placement: sn.placement,
      });
      receiver.insertFragment(comp.content, comp.format, sn.id);
      targetAck.dataset.kind = "ok";
      targetAck.textContent = `源窗关闭后仍完成导入 ${sn.id} · ${comp.bytes} 字节（只一次）`;
    } catch (err) {
      targetAck.dataset.kind = "bad";
      targetAck.textContent = `源窗关闭后的导入失败：${err.message}`;
    }
  }

  document.getElementById("btn-close-source-later").addEventListener("click", () => {
    document.getElementById("btn-close-source").click();
  });

  document.getElementById("btn-close-target").addEventListener("click", async () => {
    receiver.targetClosed = true;
    // Closing the target window terminates every in-flight generation it had
    // accepted: with no receiver left there is nothing to deliver to.
    const res = await api("POST", "/api/target/layout/close", {});
    targetAck.dataset.kind = "warn";
    targetAck.textContent = `目标已关闭；无目标的生成被终止（${(res.sessions || []).length} 个）`;
    receiver.onStatus("目标已关闭，之后的拖动没有接收方");
    if (drag) {
      await api("POST", `/api/sessions/${drag.id}/cancel`, { reason: "target-closed", targetGone: true }).catch(() => {});
    }
    refreshOrders();
  });

  document.getElementById("btn-clear-doc").addEventListener("click", () => {
    docEl.innerHTML = "<p>目标编辑文档。导入的片段作为整体插入。</p>";
    receiver.undoStack = [];
    receiver.syncUndoUI();
  });


  document.getElementById("btn-refresh-orders").addEventListener("click", refreshOrders);
  document.getElementById("btn-reset").addEventListener("click", async () => {
    await api("POST", "/api/reset", {});
    held.clear();
    receiver.undoStack = [];
    receiver.syncUndoUI();
    receiver.currentPlacement = null;
    docEl.innerHTML = "<p>目标编辑文档。导入的片段作为整体插入。</p>";
    const res = await api("POST", "/api/target/layout/rotate", {});
    receiver.currentPlacement = res.target.placement;
    setSourceAck("会话已清空", "");
    targetAck.textContent = "";
    await refreshOrders();
  });

  setInterval(refreshOrders, 900);
  setInterval(async () => {
    if (!drag) return;
    try {
      const res = await api("GET", `/api/sessions/${drag.id}`);
      liveSession.textContent = `${drag.id} · ${res.session.state}`;
    } catch (_) {}
  }, 600);

  // Keyboard accessibility: space/enter on the card starts a keyboard-driven
  // demo drag? Not required; pointer simulation is the public panel.
  card.addEventListener("keydown", (ev) => {
    if (ev.key === "Enter" || ev.key === " ") {
      setSourceAck("请用鼠标/触控按住卡片拖到右侧落点", "warn");
      ev.preventDefault();
    }
  });
})();
