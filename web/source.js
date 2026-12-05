/* Source window: owns the fragment and publishes lightweight metadata.
 *
 * Nothing is generated while the user drags. The source only:
 *   - calls POST /api/sessions with metadata (title, formats, byte estimate),
 *   - relays enter/leave/drop/cancel events to the target window,
 *   - on cancel, tells the server to abort (no generation if none accepted).
 * It never produces the fragment bytes itself. Content is produced by the
 * server only after the target posts /accept.
 */
(function () {
  "use strict";
  const { api, state } = window.DND;

  const card = document.getElementById("drag-card");
  const cardTitle = document.getElementById("card-title");
  const cardMeta = document.getElementById("card-meta");
  const titleInput = document.getElementById("fragment-title");
  const formatSelect = document.getElementById("fragment-formats");
  const panel = document.getElementById("session-panel");
  const orderControls = document.getElementById("order-controls");
  const closeBtn = document.getElementById("btn-close-source");
  const resetBtn = document.getElementById("btn-reset");
  const hint = document.getElementById("drop-hint") || null;

  // Simulated cross-window channel. Both windows are same-origin, so
  // BroadcastChannel stands in for the user moving a pointer between windows.
  // Messages deliberately carry no export content: only ids and intent.
  const bus = new BroadcastChannel("dnd-window-bridge");

  let drag = null;
  let starting = false;
  let closed = false;

  function formatsFromSelect() {
    switch (formatSelect.value) {
      case "plain":
        return ["text/plain"];
      case "fragment":
        return ["application/x-fragment"];
      case "both-reversed":
        return ["text/plain", "application/x-fragment"];
      default:
        return ["application/x-fragment", "text/plain"];
    }
  }

  async function publishMetadata(title, formats) {
    const res = await api("POST", "/api/sessions", {
      title,
      source: "source",
      formats,
      bytes: 4096,
    });
    return res.session;
  }

  function setMeta(text, live) {
    cardMeta.textContent = text;
    cardMeta.dataset.live = live ? "1" : "0";
  }

  async function beginDrag(ev) {
    if (closed) return;
    ev.preventDefault();
    if (drag || starting) return;
    starting = true;
    const title = titleInput.value.trim() || "大型片段";
    const formats = formatsFromSelect();
    card.classList.add("dragging");
    setMeta("正在公布元数据…", true);
    try {
      // Release the pointer capture target now if the pointer leaves the
      // card; capture is taken after metadata arrives so callbacks line up.
      try {
        card.setPointerCapture(ev.pointerId);
      } catch (_) {}
      const session = await publishMetadata(title, formats);
      state.sessionId = session.id;
      state.session = session;
      cardTitle.textContent = session.metadata.title;
      setMeta(
        `已公布元数据 · ${session.metadata.formats.join(" / ")} · 预计 ${session.metadata.bytes} 字节`,
        true
      );
      drag = {
        id: session.id,
        title: session.metadata.title,
        formats: session.metadata.formats,
        pointerId: ev.pointerId,
        startX: ev.clientX,
        startY: ev.clientY,
        moved: false,
        accepted: false,
        cancelled: false,
      };
      bus.postMessage({ type: "drag-begin", id: session.id, title: session.metadata.title, formats: session.metadata.formats });
      renderSession(session);
    } catch (err) {
      setMeta("元数据公布失败：" + err.message, false);
      card.classList.remove("dragging");
    } finally {
      starting = false;
    }
  }

  function moveDrag(ev) {
    if (!drag || ev.pointerId !== drag.pointerId) return;
    const dx = ev.clientX - drag.startX;
    const dy = ev.clientY - drag.startY;
    if (Math.abs(dx) + Math.abs(dy) > 4) drag.moved = true;
    // Screen coordinates are forwarded so the target window can decide
    // whether the pointer is over its drop zone.
    bus.postMessage({
      type: "drag-move",
      id: drag.id,
      screenX: ev.screenX,
      screenY: ev.screenY,
      clientX: ev.clientX,
      clientY: ev.clientY,
      moved: drag.moved,
    });
  }

  async function endDrag(ev) {
    if (!drag || ev.pointerId !== drag.pointerId) return;
    const current = drag;
    drag = null;
    card.classList.remove("dragging");
    doc_capture_release(ev.pointerId);
    if (!current.moved) {
      // A click, not a drag: cancel the trial session.
      await cancelSession(current.id, "click-not-drag");
      bus.postMessage({ type: "drag-cancel", id: current.id, reason: "click-not-drag" });
      setMeta("未拖动，已取消本次会话", false);
      return;
    }
    // Send the release point. The target decides whether the drop landed
    // inside its zone: if not it cancels without generating, if yes it
    // accepts (starting generation), waits, and completes the import.
    bus.postMessage({
      type: "drag-drop-end",
      id: current.id,
      screenX: ev.screenX,
      screenY: ev.screenY,
    });
  }

  function doc_capture_release(pointerId) {
    try {
      if (card.hasPointerCapture(pointerId)) card.releasePointerCapture(pointerId);
    } catch (_) {}
  }

  async function cancelSession(id, reason, targetGone) {
    try {
      const res = await api("POST", `/api/sessions/${id}/cancel`, { reason, targetGone: !!targetGone });
      renderSession(res.session);
      return res.session;
    } catch (err) {
      if (err.status !== 404) console.warn("cancel failed", err);
      return null;
    }
  }

  // Target reports that it accepted this drag.
  bus.onmessage = (ev) => {
    const m = ev.data || {};
    if (m.type === "accepted" && drag && m.id === drag.id) {
      drag.accepted = true;
      setMeta("排版窗已确认接收，正在请求生成…", true);
      if (m.session) renderSession(m.session);
    }
    if (m.type === "target-closed" && drag) {
      // The only target is gone: terminate the generation.
      cancelSession(drag.id, "target-closed", true);
      drag = null;
      card.classList.remove("dragging");
      setMeta("目标窗口已关闭，生成终止", false);
    }
    if (m.type === "imported" && drag && m.id === drag.id) {
      drag = null;
      card.classList.remove("dragging");
      setMeta("导入完成：本次会话已结束", false);
    }
  };

  function renderSession(sn) {
    if (!sn) return;
    state.session = sn;
    const events = (sn.events || [])
      .slice(-8)
      .map((e) => `<li><b>${e.type}</b> <span class="muted">${e.state}</span></li>`)
      .join("");
    panel.classList.remove("muted");
    panel.innerHTML = `
      <div class="kv"><span>会话</span><b>${sn.id}</b></div>
      <div class="kv"><span>状态</span><b class="state state-${sn.state}">${stateName(sn.state)}</b></div>
      <div class="kv"><span>格式</span><b>${sn.format || "未选择"}</b></div>
      <div class="kv"><span>生成内容</span><b>${sn.hasContent ? sn.contentBytes + " 字节" : "尚未生成"}</b></div>
      <div class="kv"><span>导入</span><b>${sn.delivered ? "已完成一次" : "未导入"}</b></div>
      <ol class="events">${events}</ol>`;
    renderOrderControls();
  }

  function renderOrderControls() {
    orderControls.classList.remove("muted");
    orderControls.innerHTML = `<div class="kv"><span>会话 ${state.session?.id || ""}</span>
      <b>${state.session ? stateName(state.session.state) : ""}</b></div>`;
  }

  const stateNames = {
    advertising: "已公布元数据",
    generating: "生成中",
    ready: "已生成，待导入",
    delivered: "已导入",
    cancelled: "已取消",
    invalid: "已失效（源窗口关闭）",
    unknown: "未知",
  };
  function stateName(s) {
    return stateNames[s] || s;
  }

  card.addEventListener("pointerdown", beginDrag);
  card.addEventListener("pointermove", moveDrag);
  card.addEventListener("pointerup", endDrag);
  card.addEventListener("pointercancel", (ev) => {
    if (!drag || ev.pointerId !== drag.pointerId) return;
    const id = drag.id;
    drag = null;
    card.classList.remove("dragging");
    cancelSession(id, "pointercancel");
    bus.postMessage({ type: "drag-cancel", id, reason: "pointercancel" });
  });
  titleInput.addEventListener("input", () => {
    cardTitle.textContent = titleInput.value.trim() || "大型片段";
  });

  closeBtn.addEventListener("click", async () => {
    closed = true;
    const active = drag ? [{ id: drag.id }] : [];
    // Mark the source window closed for every non-terminal session it owns;
    // unconfirmed ones become invalid immediately, confirmed generation may
    // still finish and import once.
    const res = await api("POST", "/api/source/source/close", {});
    bus.postMessage({ type: "source-closed", sessions: res.sessions });
    closed = true;
    card.classList.add("closed");
    setMeta("源窗口已关闭。未确认会话已失效；已确认的生成可继续完成。", false);
    closeBtn.disabled = true;
    (res.sessions || []).forEach(renderSession);
  });

  resetBtn.addEventListener("click", async () => {
    await api("POST", "/api/reset", {});
    bus.postMessage({ type: "reset" });
    state.session = null;
    state.sessionId = null;
    panel.className = "session-panel muted";
    panel.textContent = "还没有拖动会话。按住上面卡片拖向排版窗。";
    setMeta("元数据尚未公布", false);
  });

  // Poll the active session so this window reflects generation progress even
  // though the target owns the accept/complete calls.
  setInterval(async () => {
    if (!state.sessionId || closed) return;
    try {
      const res = await api("GET", `/api/sessions/${state.sessionId}`);
      renderSession(res.session);
    } catch (_) {}
  }, 700);

  setMeta("元数据尚未公布", false);
})();
