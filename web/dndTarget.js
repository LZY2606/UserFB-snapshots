/* Target-side logic shared by layout.html (two real browser windows) and
 * bridge.html (one window with a simulated cross-window panel).
 *
 * The receiver never computes content. It only:
 *   - mints a fresh placement token whenever a new drag begins (so an old
 *     confirmed result cannot be placed at the new drop point),
 *   - decides whether the pointer released over its drop zone,
 *   - picks one format by fixed priority and posts /accept (this is the
 *     moment generation is requested),
 *   - waits for the server's generation (cancellable), then posts /complete,
 *   - inserts the returned fragment as one undoable operation.
 */
(function () {
  "use strict";
  const { api } = window.DND;

  class TargetReceiver {
    constructor(opts) {
      this.targetId = opts.targetId || "layout";
      this.dropEl = opts.dropEl;
      this.docEl = opts.docEl;
      this.onEvent = opts.onEvent || function () {};
      this.undoStack = (window.DND.createUndoModel ? window.DND.createUndoModel() : null);
      this.currentPlacement = null;
      this.lastDrop = null;
      this.busy = false;
      this.abortCurrent = null;
      this.onStatus = opts.onStatus || function () {};
      this.coords = opts.coords || "screen"; // "screen" across windows, "client" in-page
      this.onDrop = opts.onDrop || function () {};
      this.targetClosed = false;
      this.bindUndo(opts.undoButton, opts.undoLabel);
    }

    async ensurePlacement() {
      if (!this.currentPlacement) {
        const res = await api("POST", `/api/target/${this.targetId}/rotate`, {});
        this.currentPlacement = res.target.placement;
      }
      return this.currentPlacement;
    }

    supportedFormats() {
      const fs = [];
      const frag = document.getElementById("supports-fragment");
      const plain = document.getElementById("supports-plain");
      if (frag && frag.checked) fs.push("application/x-fragment");
      if (plain && plain.checked) fs.push("text/plain");
      return fs;
    }

    setSupports() {
      const fs = this.supportedFormats();
      return api("POST", `/api/target/${this.targetId}/support`, { supports: fs });
    }

    // Called by the source when a new drag starts. Rotating now means any
    // session confirmed for an older drag references a stale placement.
    async newDrag(id) {
      if (this.abortCurrent) {
        this.abortCurrent("superseded");
        this.abortCurrent = null;
      }
      const res = await api("POST", `/api/target/${this.targetId}/rotate`, {});
      this.currentPlacement = res.target.placement;
      this.lastDrop = null;
      this.dropEl.dataset.state = "idle";
      this.dropEl.dataset.placement = this.currentPlacement;
      this.onEvent({ type: "placement", placement: this.currentPlacement });
      this.onStatus("新一轮拖动，落点已更新为 " + this.currentPlacement);
      return this.currentPlacement;
    }

    hover(inside) {
      if (this.busy) return;
      this.dropEl.dataset.state = inside ? "hover" : "idle";
    }

    isInside(x, y) {
      const r = this.dropEl.getBoundingClientRect();
      // Across windows the simulated drag carries screen coordinates; inside
      // one page (bridge panel) it carries client coordinates. Only the
      // coordinate frame changes, the hit test is identical. For screen coords
      // shift by the title bar / window chrome so the viewport rect maps onto
      // the screen.
      let left = r.left;
      let top = r.top;
      if (this.coords === "screen") {
        left += window.screenX + (window.outerWidth - window.innerWidth) / 2;
        top += window.screenY + (window.outerHeight - window.innerHeight);
      }
      return x >= left && x <= left + r.width && y >= top && y <= top + r.height;
    }

    // The release happened at (screenX, screenY). If it is over this target,
    // confirm and import; if not, abort with no generation.
    async release(id, screenX, screenY) {
      // A drop that lands nowhere starts no generation. The target is the
      // one that resolved the geometry, so its own refusal is "target gone".
      if (this.targetClosed) {
        await api("POST", `/api/sessions/${id}/cancel`, { reason: "target-closed", targetGone: true }).catch(() => {});
        this.onEvent({ type: "dropped-on-closed-target", id });
        return { imported: false, reason: "target-closed" };
      }
      const inside = this.isInside(screenX, screenY);
      if (!inside) {
        this.dropEl.dataset.state = "idle";
        await api("POST", `/api/sessions/${id}/cancel`, { reason: "dropped-outside" }).catch(() => {});
        this.onStatus("未落在目标区域，已取消，未生成内容");
        this.onEvent({ type: "dropped-outside", id });
        return { imported: false, reason: "outside" };
      }
      return this.acceptAndImport(id, this.supportedFormats());
    }

    // Accept = explicit target confirmation; generation starts only now.
    async acceptAndImport(id, supported) {
      if (this.busy) {
        this.onEvent({ type: "busy-ignore", id });
        await api("POST", `/api/sessions/${id}/cancel`, { reason: "target-busy" }).catch(() => {});
        return { imported: false, reason: "busy" };
      }
      this.busy = true;
      const placement = this.currentPlacement;
      this.dropEl.dataset.state = "accepting";
      let cancelled = false;
      const abort = (why) => {
        cancelled = true;
        api("POST", `/api/sessions/${id}/cancel`, { reason: why || "target-abort", targetGone: true }).catch(() => {});
      };
      this.abortCurrent = abort;
      try {
        const accepted = await api("POST", `/api/sessions/${id}/accept`, {
          targetId: this.targetId,
          placement,
          supported,
        });
        this.onDrop({ type: "accepted", id, format: accepted.format, session: accepted.session });
        this.onEvent({ type: "accepted", id, format: accepted.format });
        this.onStatus(`已确认接收，选择格式 ${accepted.format}，请求生成…`);
        if (cancelled) return { imported: false, reason: "cancelled" };

        const wait = await api("POST", `/api/sessions/${id}/wait`, { timeoutMs: 8000 });
        const sn = wait.session;
        if (cancelled || sn.state === "cancelled" || sn.state === "invalid") {
          this.onStatus("生成已取消/失效，未导入");
          this.onEvent({ type: "generation-cancelled", id, state: sn.state });
          return { imported: false, reason: "cancelled" };
        }
        if (sn.state !== "ready") {
          this.onStatus("等待生成超时，仍在生成；稍后可再完成。");
          this.onEvent({ type: "generation-pending", id });
          return { imported: false, reason: "pending" };
        }

        // Complete binds the result to the placement that accepted it. If the
        // user has started a newer drag, this placement is stale and the
        // server rejects it: old results never land on the new drop point.
        const comp = await api("POST", `/api/sessions/${id}/complete`, {
          targetId: this.targetId,
          placement,
        });
        this.insertFragment(comp.content, comp.format, id, placement);
        this.onDrop({ type: "imported", id, bytes: comp.bytes, session: comp.session });
        this.onEvent({ type: "imported", id, bytes: comp.bytes });
        this.onStatus(`已导入 ${comp.bytes} 字节（${comp.format}），作为一次撤销操作`);
        this.dropEl.dataset.state = "ready";
        // The drop point advances only when a NEW drag begins, never on
        // import. That lets several sessions confirmed for the same drag
        // complete in any order while a later drag still invalidates them.
        return { imported: true, session: comp.session, content: comp.content };
      } catch (err) {
        this.onEvent({ type: "error", id, message: err.message });
        this.onStatus("导入失败：" + err.message);
        this.dropEl.dataset.state = "reject";
        return { imported: false, reason: err.message };
      } finally {
        this.busy = false;
        this.abortCurrent = null;
        setTimeout(() => {
          if (this.dropEl.dataset.state !== "ready") this.dropEl.dataset.state = "idle";
        }, 500);
      }
    }

    // Insert one fragment as a single undo step, restoring prior content and
    // caret on undo. Every import pushes exactly one undo entry.
    insertFragment(content, format, sessionId, placement) {
      const selection = window.getSelection();
      let range = null;
      if (selection && selection.rangeCount > 0 && this.docEl.contains(selection.anchorNode)) {
        range = selection.getRangeAt(0).cloneRange();
      }
      const snapshot = {
        html: this.docEl.innerHTML,
        format,
        sessionId,
        placement,
      };
      const node = document.createElement("div");
      node.className = "imported-fragment";
      node.dataset.format = format;
      node.dataset.sessionId = sessionId;
      if (placement) node.dataset.placement = placement;
      node.textContent = content;

      if (range) {
        range.deleteContents();
        range.insertNode(node);
      } else {
        this.docEl.appendChild(node);
      }
      // Adopt the caret after the inserted block so the next drop appends
      // rather than jumping back to the document start.
      try {
        const after = document.createRange();
        after.setStartAfter(node);
        after.collapse(true);
        selection.removeAllRanges();
        selection.addRange(after);
      } catch (_) {}
      if (this.undoStack) this.undoStack.push(snapshot.html, snapshot);
      this.syncUndoUI();
      this.onEvent({ type: "undo-entry", sessionId });
    }

    undo() {
      const entry = this.undoStack ? this.undoStack.undo() : null;
      if (!entry) return false;
      this.docEl.innerHTML = entry.html;
      this.syncUndoUI();
      this.onEvent({ type: "undo-import", sessionId: entry.meta.sessionId });
      this.onStatus("已撤销上一次导入（一次导入 = 一项操作）");
      return true;
    }

    bindUndo(button, label) {
      this.undoButton = button || null;
      this.undoLabel = label || null;
      const handler = (ev) => {
        if (!this.undoStack || this.undoStack.size === 0) return;
        if (ev && !(ev.ctrlKey || ev.metaKey)) return;
        ev.preventDefault();
        this.undo();
      };
      document.addEventListener("keydown", (ev) => {
        if ((ev.ctrlKey || ev.metaKey) && ev.key.toLowerCase() === "z") handler(ev);
      });
      if (this.undoButton) {
        this.undoButton.addEventListener("click", () => this.undo());
      }
      this.syncUndoUI();
    }

    syncUndoUI() {
      const n = this.undoStack ? this.undoStack.size : 0;
      if (this.undoButton) this.undoButton.disabled = n === 0;
      if (this.undoLabel) {
        this.undoLabel.textContent = n ? `可撤销 ${n} 次导入` : "无导入记录";
      }
    }
  }

  window.DND.TargetReceiver = TargetReceiver;
})();
