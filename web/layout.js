/* Layout window (target). Receives simulated drag events over BroadcastChannel
 * and delegates all decisions to TargetReceiver. */
(function () {
  "use strict";
  const { api, TargetReceiver } = window.DND;

  const dropZone = document.getElementById("drop-zone");
  const docEl = document.getElementById("document");
  const hint = document.getElementById("drop-hint");
  const logEl = document.getElementById("session-log");
  const undoBtn = document.getElementById("btn-undo");
  const undoLabel = document.getElementById("undo-label");

  const bus = new BroadcastChannel("dnd-window-bridge");
  const events = [];

  const receiver = new TargetReceiver({
    targetId: "layout",
    dropEl: dropZone,
    docEl,
    undoButton: undoBtn,
    undoLabel,
    onStatus(text) {
      hint.textContent = text;
    },
    onDrop(ev) {
      // Tell the source window that this drag was confirmed / imported so it
      // can end its gesture without cancelling.
      bus.postMessage(Object.assign({ type: ev.type === "accepted" ? "accepted" : "imported" }, ev));
    },
    onEvent(ev) {
      events.unshift(ev);
      if (events.length > 24) events.pop();
      logEl.classList.remove("muted");
      logEl.innerHTML = events
        .map((e) => `<div class="logline"><b>${e.type}</b> ${renderEvent(e)}</div>`)
        .join("");
    },
  });

  function renderEvent(e) {
    switch (e.type) {
      case "accepted": return `格式 ${e.format}`;
      case "imported": return `${e.bytes} 字节`;
      case "generation-cancelled": return `状态 ${e.state}`;
      case "error": return e.message;
      case "placement": return e.placement;
      default: return e.id || "";
    }
  }

  async function init() {
    try {
      await api("POST", `/api/target/layout/rotate`, {}).then((res) => {
        receiver.currentPlacement = res.target.placement;
        dropZone.dataset.placement = res.target.placement;
      });
      await receiver.setSupports();
    } catch (err) {
      hint.textContent = "无法连接本地服务：" + err.message;
    }
  }
  init();

  // Format support toggles update the target's advertised capabilities.
  const frag = document.getElementById("supports-fragment");
  const plain = document.getElementById("supports-plain");
  [frag, plain].forEach((cb) =>
    cb.addEventListener("change", async () => {
      if (!frag.checked && !plain.checked) {
        // A target with no formats cannot accept anything; keep at least one.
        cb.checked = true;
        receiver.onStatus("目标至少需要支持一种格式（已恢复勾选）");
        return;
      }
      await receiver.setSupports();
      receiver.onStatus("目标支持格式已更新，优先级仍为 application/x-fragment → text/plain");
    })
  );

  // Serialize cross-window messages: drag-begin must finish rotating the
  // placement before a later drop-end is evaluated against it.
  let chain = Promise.resolve();
  bus.onmessage = (ev) => {
    const m = ev.data || {};
    chain = chain.then(() => handleMessage(m)).catch((err) => {
      receiver.onEvent({ type: "error", message: err.message });
    });
  };

  async function handleMessage(m) {
    switch (m.type) {
      case "drag-begin":
        await receiver.newDrag(m.id);
        break;
      case "drag-move": {
        const inside = receiver.isInside(m.screenX, m.screenY);
        receiver.hover(inside);
        break;
      }
      case "drag-cancel":
        receiver.hover(false);
        dropZone.dataset.state = "idle";
        if (receiver.abortCurrent) {
          receiver.abortCurrent("drag-cancelled");
          receiver.abortCurrent = null;
        }
        receiver.onEvent({ type: "drag-cancelled", id: m.id });
        break;
      case "drag-drop-end": {
        const result = await receiver.release(m.id, m.screenX, m.screenY);
        if (result.imported) {
          receiver.onStatus("已导入，落点将更新以便下一次拖动");
        }
        break;
      }
      case "source-closed": {
        // Unconfirmed sessions became invalid on the server; confirmed ones
        // keep generating. Place each confirmed one that is (or becomes) ready,
        // exactly once, against the placement it accepted.
        receiver.onEvent({ type: "source-closed", count: (m.sessions || []).length });
        for (const sn of m.sessions || []) {
          if (!sn.accepted || sn.delivered || sn.state === "invalid") continue;
          if (sn.state === "ready") {
            await completeReady(sn);
          } else if (sn.state === "generating") {
            await finishWhenReady(sn.id);
          }
        }
        break;
      }
      case "reset":
        receiver.undoStack = [];
        receiver.syncUndoUI();
        docEl.innerHTML = '<p>文档正文。导入的片段会作为一个整体插入到落点。</p>';
        break;
    }
  }

  // If the source window closes after confirmation, the generation can still
  // finish; place it once. (The bridge demo uses the same path.)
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
      receiver.onEvent({ type: "imported", id: sn.id, bytes: comp.bytes });
    } catch (err) {
      receiver.onEvent({ type: "error", id: sn.id, message: err.message });
    }
  }

  // The pointer may also be released directly over this window (same-window
  // demo). This mirrors the cross-window path.
  dropZone.addEventListener("pointerup", async (ev) => {
    const dragId = window.DND.state.sessionId;
    if (!dragId || receiver.busy) return;
    // Only when a drag was actually started by the source in this same page
    // group. Cross-window drops are completed by the source's drag-drop-end.
    if (ev.pointerType === "mouse" && ev.button !== 0) return;
  });

  document.getElementById("btn-close-target").addEventListener("click", async () => {
    receiver.targetClosed = true;
    await api("POST", "/api/target/layout/close", {}).then((res) => {
      receiver.onEvent({ type: "target-closed", terminated: (res.sessions || []).length });
      receiver.onStatus("目标已关闭；已无目标的生成被终止。");
    });
    bus.postMessage({ type: "target-closed" });
  });

  document.getElementById("btn-clear-doc").addEventListener("click", () => {
    docEl.innerHTML = '<p>文档正文。导入的片段会作为一个整体插入到落点。</p>';
    receiver.undoStack = [];
    receiver.syncUndoUI();
  });

})();
