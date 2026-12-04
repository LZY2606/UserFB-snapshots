// Resource-lifecycle suite for RE:DOM Router updateAsync()/dispose().
// Run via: node task_support/run-target.mjs
//
// Every group uses real linkedom component roots mounted on document.body,
// controlled deferred promises for the async hooks, and per-view subscription
// counters driven by RE:DOM onmount/onunmount lifecycle triggers.

import { installDOM } from "../task_support/dom.mjs";
import { el, mount, unmount, router } from "../esm/index.js";

installDOM();

// ---------------------------------------------------------------------------
// Test utilities
// ---------------------------------------------------------------------------

const tick = () => new Promise((resolve) => setTimeout(resolve, 0));

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => {
    resolve = res;
    reject = rej;
  });
  return { promise, resolve, reject };
}

// Attaches a handler immediately so a gated rejection can never become an
// unhandled rejection, and yields the error (or null when the promise resolves).
async function errorOf(promise) {
  try {
    await promise;
    return null;
  } catch (error) {
    return error;
  }
}

function makeRouter(views) {
  const root = el("div.router-test-root");
  const r = router(root, views);
  mount(document.body, r);
  return r;
}

// Best-effort teardown for scenarios whose own assertions already drove
// dispose(); never throws and never leaves the router root in document.body.
async function removeRouter(r) {
  await r.dispose().catch(() => {});
  unmount(document.body, r);
}

// A configurable real view. Every hook is optional via `options`; the class
// itself always has prepare/leave/update/onmount/onunmount so the router's
// full lifecycle is exercised and recorded in `log`.
function makePage(name, log, options = {}) {
  const calls = { prepare: 0, leave: 0, mount: 0, unmount: 0, update: 0 };
  let instance = null;

  class Page {
    constructor() {
      this.el = el("section.page-" + name);
      this.sub = 0; // subscription count: +1 on mount, -1 on unmount
      instance = this;
      log.push(name + ":new");
    }

    prepare(data, scope) {
      calls.prepare++;
      log.push(name + ":prepare");
      if (options.prepare) {
        return options.prepare(this, data, scope, log);
      }
    }

    leave() {
      calls.leave++;
      log.push(name + ":leave");
      if (options.leave) {
        return options.leave(this);
      }
    }

    onmount() {
      calls.mount++;
      this.sub++;
      log.push(name + ":mount");
    }

    onunmount() {
      calls.unmount++;
      this.sub--;
      log.push(name + ":unmount");
    }

    update(data, route) {
      calls.update++;
      log.push(name + ":update:" + String(data));
      this.el.setAttribute("data-value", String(data));
      this.el.setAttribute("data-route", String(route));
      if (options.update) {
        return options.update(this, data, route);
      }
    }
  }

  return { Page, calls, get instance() { return instance; } };
}

// A view with none of the async hooks at all: proves ordinary views still
// switch through updateAsync.
class PlainView {
  constructor(label) {
    this.el = el("section.plain-view");
    this.label = label;
    this.sub = 0;
  }

  onmount() {
    this.sub++;
    this.el.setAttribute("data-mounted", "yes");
  }

  onunmount() {
    this.sub--;
  }

  update(data) {
    this.el.setAttribute("data-label", String(data));
  }
}

// ---------------------------------------------------------------------------
// cases.queue — strict call-order serialization, BUSY guard, DOM reality
// ---------------------------------------------------------------------------

async function queue(check) {
  const log = [];
  const gateA = deferred();
  const gateB = deferred();

  const A = makePage("A", log, {
    prepare(_view, _data, scope) {
      scope.defer(() => log.push("A:cleanup"));
      return gateA.promise;
    },
  });
  const B = makePage("B", log, {
    prepare(_view, _data, scope) {
      scope.defer(() => log.push("B:cleanup"));
      return gateB.promise;
    },
  });

  const r = makeRouter({ a: A.Page, b: B.Page });

  const pA = r.updateAsync("a", 1);
  await tick();

  check(log, ["A:new", "A:prepare"], "queue: first switch reached prepare while detached");
  check(r.el.childNodes.length, 0, "queue: preparing candidate is not in the root");
  check(r.route, undefined, "queue: route not committed before prepare finishes");
  check(r.view, undefined, "queue: view not committed before prepare finishes");

  // Second call is queued: B's constructor must not even run yet.
  const pB = r.updateAsync("b", 2);
  check(log, ["A:new", "A:prepare"], "queue: later call waits behind the active switch");

  // Synchronous update while async work is queued/running must fail before DOM.
  let busyError = null;
  try {
    r.update("a", 9);
  } catch (error) {
    busyError = error;
  }
  check(busyError && busyError.code, "ROUTER_BUSY", "queue: sync update during async switch throws ROUTER_BUSY");
  check(r.el.childNodes.length, 0, "queue: ROUTER_BUSY throw leaves DOM untouched");
  check(r.route, undefined, "queue: ROUTER_BUSY throw leaves route untouched");

  // Release A; it must fully mount/update before B starts.
  gateA.resolve();
  await pA;
  await tick();
  check(
    log.indexOf("A:update:1") !== -1 && log.indexOf("B:new") > log.indexOf("A:update:1"),
    true,
    "queue: B is constructed only after A completes its update"
  );
  check(log.indexOf("B:prepare") !== -1, true, "queue: B has entered prepare");
  check(B.instance !== null, true, "queue: B candidate instance constructed");
  check(B.calls.prepare, 1, "queue: B prepare invoked once");

  gateB.resolve();
  await pB;
  await tick();

  check(
    log,
    [
      "A:new", "A:prepare", "A:mount", "A:update:1",
      "B:new", "B:prepare",
      "A:leave", "A:unmount", "A:cleanup",
      "B:mount", "B:update:2",
    ],
    "queue: serial order is prepare-new-candidate, old leave/unmount/reverse-cleanup, then new mount/update"
  );

  check(A.instance.sub, 0, "queue: A subscription count returned to 0");
  check(B.instance.sub, 1, "queue: B subscription count is 1");
  check(r.route, "b", "queue: committed route is b");
  check(r.view === B.instance, true, "queue: committed view is B instance");
  check(r.el.firstChild === B.instance.el, true, "queue: root's real first child is B's element");
  check(B.instance.el.getAttribute("data-value"), "2", "queue: displayed content reflects the new page data");
  check(A.instance.el.parentNode, null, "queue: A element detached from DOM");

  // Legacy synchronous update keeps working once the queue is drained.
  r.update("b", 3);
  check(B.calls.update, 2, "queue: sync update ran after async drain (async + sync)");
  check(B.instance.el.getAttribute("data-value"), "3", "queue: sync update changed real attribute");

  await removeRouter(r);
  check(
    log.slice(log.length - 2),
    ["B:unmount", "B:cleanup"],
    "queue: dispose teardown unmounts B then releases its scope once"
  );
  check(B.instance.sub, 0, "queue: B subscription released after router removal");
  check(document.body.contains(r.el), false, "queue: router root removed from body");
}

// ---------------------------------------------------------------------------
// cases.prepare_failure — candidate failure leaves old page intact; candidate
// scope is released in reverse; cleanup failures aggregate in order
// ---------------------------------------------------------------------------

async function prepare_failure(check) {
  // Scenario 1: prepare rejects, candidate cleanups succeed -> original error.
  const log = [];
  const prepGate = deferred();
  let badScope = null;
  const bad = makePage("bad", log, {
    prepare(_view, _data, scope) {
      badScope = scope;
      scope.defer(() => log.push("bad:cleanup-registered-first"));
      scope.defer(() => log.push("bad:cleanup-registered-second"));
      return prepGate.promise;
    },
  });
  const r = makeRouter({ bad: bad.Page });

  const pBad = r.updateAsync("bad", 1);
  const badErrorPromise = errorOf(pBad);
  await tick();

  check(log, ["bad:new", "bad:prepare"], "prepare_failure: candidate preparing while detached");
  check(r.el.childNodes.length, 0, "prepare_failure: failed candidate never entered DOM");

  prepGate.reject(new Error("prepare boom"));
  const error = await badErrorPromise;

  check(error instanceof Error, true, "prepare_failure: rejection is an Error");
  check(error.name, "Error", "prepare_failure: successful cleanups do not aggregate");
  check(error.message, "prepare boom", "prepare_failure: original prepare error propagated unchanged");
  check(
    log,
    [
      "bad:new", "bad:prepare",
      "bad:cleanup-registered-second", "bad:cleanup-registered-first",
    ],
    "prepare_failure: candidate scope released in reverse registration order"
  );
  check(bad.calls.mount, 0, "prepare_failure: candidate onmount never triggered");
  check(bad.calls.unmount, 0, "prepare_failure: candidate onunmount never triggered");
  check(bad.instance.sub, 0, "prepare_failure: candidate subscription counter stays 0");
  check(r.route, undefined, "prepare_failure: route unchanged");
  check(r.view, undefined, "prepare_failure: view unchanged");
  check(r.el.childNodes.length, 0, "prepare_failure: root stays empty");

  let lateDeferError = null;
  try {
    badScope.defer(() => {});
  } catch (caught) {
    lateDeferError = caught;
  }
  check(lateDeferError instanceof Error, true, "prepare_failure: scope.defer after prepare settles throws");

  // Scenario 2: prepare fails AND two cleanups fail -> AggregateError order.
  const log2 = [];
  const gate2 = deferred();
  const bad2 = makePage("bad2", log2, {
    prepare(_view, _data, scope) {
      scope.defer(() => log2.push("c1-ok"));
      scope.defer(() => {
        log2.push("c2-fail");
        throw new Error("cleanup boom two");
      });
      scope.defer(async () => {
        log2.push("c3-fail");
        throw new Error("cleanup boom three");
      });
      return gate2.promise;
    },
  });
  const r2 = makeRouter({ bad2: bad2.Page });
  const p2 = r2.updateAsync("bad2", 1);
  const e2Promise = errorOf(p2);
  await tick();

  gate2.reject(new Error("prepare boom two"));
  const e2 = await e2Promise;

  check(e2 instanceof AggregateError, true, "prepare_failure: stage + cleanup failures form AggregateError");
  check(e2.errors.length, 3, "prepare_failure: aggregate has primary plus both cleanup errors");
  check(e2.errors[0].message, "prepare boom two", "prepare_failure: original stage error is first");
  check(e2.errors[1].message, "cleanup boom three", "prepare_failure: cleanup errors follow in execution order (first run)");
  check(e2.errors[2].message, "cleanup boom two", "prepare_failure: cleanup errors follow in execution order (second run)");
  check(
    log2,
    ["bad2:new", "bad2:prepare", "c3-fail", "c2-fail", "c1-ok"],
    "prepare_failure: remaining cleanups keep running after failures"
  );
  check(bad2.calls.mount, 0, "prepare_failure: aggregating candidate never mounted");

  // Scenario 3: a healthy old page stays fully intact after candidate failure.
  const log3 = [];
  const good = makePage("good", log3);
  const bad3 = makePage("bad3", log3, {
    prepare() {
      return Promise.reject(new Error("prepare retained boom"));
    },
  });
  const r3 = makeRouter({ good: good.Page, bad3: bad3.Page });

  await r3.updateAsync("good", 1);
  check(good.instance.sub, 1, "prepare_failure: old page is mounted before the bad switch");

  const p3 = r3.updateAsync("bad3", 2);
  const e3 = await errorOf(p3);
  check(e3.message, "prepare retained boom", "prepare_failure: failure call rejects with prepare error");
  check(r3.route, "good", "prepare_failure: route remains the old route");
  check(r3.view === good.instance, true, "prepare_failure: active view remains the old instance");
  check(r3.el.firstChild === good.instance.el, true, "prepare_failure: old real root node stays attached");
  check(good.instance.sub, 1, "prepare_failure: old subscription count preserved");
  check(good.calls.unmount, 0, "prepare_failure: old onunmount not fired");
  check(bad3.calls.mount, 0, "prepare_failure: failed candidate onmount not fired");

  await removeRouter(r);
  await removeRouter(r2);
  await removeRouter(r3);
  check(document.body.childNodes.length, 0, "prepare_failure: all scenario roots removed");
}

// ---------------------------------------------------------------------------
// cases.leave_failure — leave error aborts before unmount; candidate scope
// released; failure with cleanup error aggregates; queue recovers afterwards
// ---------------------------------------------------------------------------

async function leave_failure(check) {
  const log = [];
  const leaveGate = deferred();
  let oldLeaveAttempts = 0;

  const old = makePage("old", log, {
    leave() {
      oldLeaveAttempts++;
      if (oldLeaveAttempts === 1) {
        return leaveGate.promise;
      }
    },
  });
  const next = makePage("next", log, {
    prepare(_view, _data, scope) {
      scope.defer(() => log.push("next:candidate-cleanup"));
    },
  });
  const ok = makePage("ok", log);

  const r = makeRouter({ old: old.Page, next: next.Page, ok: ok.Page });
  await r.updateAsync("old", 1);

  const pNext = r.updateAsync("next", 2);
  const nextErrorPromise = errorOf(pNext);
  await tick();

  check(
    log,
    ["old:new", "old:prepare", "old:mount", "old:update:1", "next:new", "next:prepare", "old:leave"],
    "leave_failure: candidate prepared detached, then old leave entered while still mounted"
  );
  check(r.route, "old", "leave_failure: route not committed while leave pending");
  check(r.view === old.instance, true, "leave_failure: old view still active during leave");
  check(r.el.firstChild === old.instance.el, true, "leave_failure: old element still in root during leave");
  check(old.instance.sub, 1, "leave_failure: old subscription still counted during leave");
  check(next.calls.mount, 0, "leave_failure: candidate not mounted while leave pending");

  leaveGate.reject(new Error("leave boom"));
  const error = await nextErrorPromise;

  check(error.message, "leave boom", "leave_failure: original leave error propagated");
  check(error.name, "Error", "leave_failure: candidate cleanup succeeded -> no aggregate");
  check(log[log.length - 1], "next:candidate-cleanup", "leave_failure: candidate scope released after leave failure");
  check(log.includes("old:unmount"), false, "leave_failure: old view not unmounted when leave fails");
  check(r.route, "old", "leave_failure: route stays old after leave failure");
  check(r.view === old.instance, true, "leave_failure: old view retained");
  check(r.el.firstChild === old.instance.el, true, "leave_failure: old node remains attached");
  check(old.instance.sub, 1, "leave_failure: old subscription retained");
  check(old.calls.unmount, 0, "leave_failure: old onunmount not fired");
  check(next.calls.mount, 0, "leave_failure: candidate never mounted");
  check(next.instance.sub, 0, "leave_failure: candidate subscription never started");

  // The serial queue must keep processing: the second leave attempt succeeds
  // and the switch to `ok` completes normally.
  const pOk = r.updateAsync("ok", 3);
  await pOk;
  await tick();

  check(
    log,
    [
      "old:new", "old:prepare", "old:mount", "old:update:1",
      "next:new", "next:prepare", "old:leave", "next:candidate-cleanup",
      "ok:new", "ok:prepare", "old:leave", "old:unmount", "ok:mount", "ok:update:3",
    ],
    "leave_failure: queue recovers and a later switch performs the full exit/enter sequence"
  );
  check(oldLeaveAttempts, 2, "leave_failure: old leave retried by the next successful switch");
  check(r.route, "ok", "leave_failure: recovery commits the new route");
  check(r.view === ok.instance, true, "leave_failure: recovery view is ok");
  check(ok.instance.sub, 1, "leave_failure: ok subscription active");
  check(old.instance.sub, 0, "leave_failure: old subscription released after successful exit");
  check(next.calls.mount, 0, "leave_failure: failed candidate was never resurrected");

  // Scenario 2: leave failure combined with a candidate cleanup failure.
  const log2 = [];
  const leaveGate2 = deferred();
  const old2 = makePage("old2", log2, { leave: () => leaveGate2.promise });
  const next2 = makePage("next2", log2, {
    prepare(_view, _data, scope) {
      scope.defer(() => {
        throw new Error("candidate cleanup boom");
      });
    },
  });
  const r2 = makeRouter({ old2: old2.Page, next2: next2.Page });
  await r2.updateAsync("old2", 1);

  const p2 = r2.updateAsync("next2", 2);
  const e2Promise = errorOf(p2);
  await tick();
  leaveGate2.reject(new Error("leave boom two"));
  const e2 = await e2Promise;

  check(e2 instanceof AggregateError, true, "leave_failure: leave + candidate cleanup failures aggregate");
  check(e2.errors.length, 2, "leave_failure: aggregate has leave error then cleanup error");
  check(e2.errors[0].message, "leave boom two", "leave_failure: leave error first");
  check(e2.errors[1].message, "candidate cleanup boom", "leave_failure: candidate cleanup error second");
  check(r2.route, "old2", "leave_failure: aggregated failure still retains old page");
  check(old2.instance.sub, 1, "leave_failure: old subscription intact after aggregated leave failure");

  await removeRouter(r);
  await removeRouter(r2);
  check(document.body.childNodes.length, 0, "leave_failure: all scenario roots removed");
}

// ---------------------------------------------------------------------------
// cases.cleanup_failure — cleanups continue in reverse; post-exit cleanup
// errors still allow the new page to mount/update and reject as AggregateError;
// update failure + old cleanup error ordering; queue keeps going
// ---------------------------------------------------------------------------

async function cleanup_failure(check) {
  // Scenario A: old scope cleanups fail (two of three) but all run; the new
  // page still mounts and updates; the call rejects with cleanup errors only.
  const log = [];
  const old = makePage("old", log, {
    prepare(_view, _data, scope) {
      scope.defer(() => log.push("old-cleanup-1-ok")); // registered 1 -> runs last
      scope.defer(() => {
        log.push("old-cleanup-2-fail");
        throw new Error("cleanup two");
      }); // registered 2 -> runs second
      scope.defer(async () => {
        log.push("old-cleanup-3-fail");
        throw new Error("cleanup three");
      }); // registered 3 -> runs first
    },
  });
  const next = makePage("next", log);
  const third = makePage("third", log);

  const r = makeRouter({ old: old.Page, next: next.Page, third: third.Page });
  await r.updateAsync("old", 1);

  const pNext = r.updateAsync("next", 2);
  const eNext = await errorOf(pNext);

  check(eNext instanceof AggregateError, true, "cleanup_failure: post-exit cleanup failures reject AggregateError");
  check(eNext.errors.length, 2, "cleanup_failure: exactly two cleanup errors collected");
  check(eNext.errors[0].message, "cleanup three", "cleanup_failure: errors in cleanup execution order (reverse registration)");
  check(eNext.errors[1].message, "cleanup two", "cleanup_failure: second cleanup error in execution order");
  check(
    log,
    [
      "old:new", "old:prepare", "old:mount", "old:update:1",
      "next:new", "next:prepare", "old:leave", "old:unmount",
      "old-cleanup-3-fail", "old-cleanup-2-fail", "old-cleanup-1-ok",
      "next:mount", "next:update:2",
    ],
    "cleanup_failure: all cleanups run despite failures and new page mounts/updates afterwards"
  );
  check(old.instance.sub, 0, "cleanup_failure: old subscription released via onunmount");
  check(next.instance.sub, 1, "cleanup_failure: new page subscription active");
  check(r.route, "next", "cleanup_failure: route committed to new page despite rejection");
  check(r.view === next.instance, true, "cleanup_failure: view is the mounted new page");
  check(r.el.firstChild === next.instance.el, true, "cleanup_failure: root shows the new real node");
  check(next.instance.el.getAttribute("data-value"), "2", "cleanup_failure: new page update ran with data");

  // The next queued/serial switch still runs after the failed call.
  await r.updateAsync("third", 9);
  check(r.route, "third", "cleanup_failure: queue continues after AggregateError");
  check(r.view === third.instance, true, "cleanup_failure: third view committed");
  check(third.instance.sub, 1, "cleanup_failure: third subscription active");
  check(next.instance.sub, 0, "cleanup_failure: next subscription released on further switch");
  check(log[log.length - 1], "third:update:9", "cleanup_failure: third update observed last");

  // Scenario B: new view update fails after commit; old cleanup also failed:
  // order is [update error, ...cleanup errors]; the mounted new view is kept.
  const logB = [];
  const oldB = makePage("oldB", logB, {
    prepare(_view, _data, scope) {
      scope.defer(() => {
        throw new Error("old cleanup boom");
      });
    },
  });
  const flaky = makePage("flaky", logB, {
    update() {
      throw new Error("update boom");
    },
  });
  const rB = makeRouter({ oldB: oldB.Page, flaky: flaky.Page });
  await rB.updateAsync("oldB", 1);

  const pFlaky = rB.updateAsync("flaky", 2);
  const eFlaky = await errorOf(pFlaky);

  check(eFlaky instanceof AggregateError, true, "cleanup_failure: update + old cleanup failures aggregate");
  check(eFlaky.errors.length, 2, "cleanup_failure: aggregate has update and cleanup errors");
  check(eFlaky.errors[0].message, "update boom", "cleanup_failure: update error ordered before cleanup error");
  check(eFlaky.errors[1].message, "old cleanup boom", "cleanup_failure: old cleanup error follows update error");
  check(rB.route, "flaky", "cleanup_failure: route stays committed to the failed-update view");
  check(rB.view === flaky.instance, true, "cleanup_failure: failed-update view instance retained");
  check(rB.el.firstChild === flaky.instance.el, true, "cleanup_failure: failed-update view remains mounted in root");
  check(flaky.calls.mount, 1, "cleanup_failure: onmount fired before the failing update");
  check(flaky.calls.unmount, 0, "cleanup_failure: retained view is not unmounted");
  check(flaky.instance.sub, 1, "cleanup_failure: retained view subscription still counted");
  check(flaky.instance.el.getAttribute("data-value"), "2", "cleanup_failure: update hook was invoked with route data");
  check(oldB.instance.sub, 0, "cleanup_failure: old view exited and its subscription released");

  await removeRouter(r);
  await removeRouter(rB);
  check(document.body.childNodes.length, 0, "cleanup_failure: all scenario roots removed");
}

// ---------------------------------------------------------------------------
// cases.same_route — unchanged route reuses the active instance and only
// awaits update(); no prepare/leave/remount; gated updates serialize
// ---------------------------------------------------------------------------

async function same_route(check) {
  const log = [];
  const updateGate = deferred();
  const page = makePage("same", log, {
    update(_view, data) {
      if (data === 3) {
        return updateGate.promise;
      }
    },
  });

  const r = makeRouter({ page: page.Page });

  await r.updateAsync("page", 1);
  const first = page.instance;

  check(r.route, "page", "same_route: initial route committed");
  check(r.view === first, true, "same_route: active instance captured");
  check(first.sub, 1, "same_route: subscription active");
  check(r.el.firstChild === first.el, true, "same_route: real root child is the view element");
  check(page.calls.prepare, 1, "same_route: prepare ran exactly once on entry");
  check(page.calls.mount, 1, "same_route: mounted once");
  check(page.calls.update, 1, "same_route: first update ran");
  check(first.el.getAttribute("data-value"), "1", "same_route: content reflects data 1");

  // Same route again: reuse identity, only update.
  await r.updateAsync("page", 2);
  check(r.view === first, true, "same_route: same instance reused");
  check(page.calls.prepare, 1, "same_route: prepare not rerun for unchanged route");
  check(page.calls.leave, 0, "same_route: leave not run for unchanged route");
  check(page.calls.unmount, 0, "same_route: no unmount for unchanged route");
  check(page.calls.mount, 1, "same_route: no remount for unchanged route");
  check(page.calls.update, 2, "same_route: update invoked again");
  check(first.el.getAttribute("data-value"), "2", "same_route: content reflects data 2");

  // A gated update is awaited; a following same-route call queues behind it.
  const pGated = r.updateAsync("page", 3);
  const gatedErrorPromise = errorOf(pGated);
  await tick();
  check(page.calls.update, 3, "same_route: gated update entered");
  check(first.el.getAttribute("data-value"), "3", "same_route: data attribute set before gate settles");

  const pQueued = r.updateAsync("page", 4);
  await tick();
  check(page.calls.update, 3, "same_route: queued update waits for the gated one");
  check(r.view === first, true, "same_route: identity stable while updates serialize");

  updateGate.resolve();
  const gatedError = await gatedErrorPromise;
  check(gatedError, null, "same_route: gated update resolves");
  await pQueued;
  check(page.calls.update, 4, "same_route: queued same-route update ran in order");
  check(first.el.getAttribute("data-value"), "4", "same_route: content reflects queued data 4");
  check(first.sub, 1, "same_route: subscription never disturbed");

  // Synchronous update remains available on a settled same route.
  r.update("page", 5);
  check(page.calls.update, 5, "same_route: sync update still works after async same-route calls");
  check(first.el.getAttribute("data-value"), "5", "same_route: sync update wrote real attribute");

  // A hook-free plain view switches through the async path and replaces it.
  r.views.plain = PlainView;
  await r.updateAsync("plain", "hello");
  const plainView = r.view;

  check(r.route, "plain", "same_route: switched to hook-free view route");
  check(plainView instanceof PlainView, true, "same_route: hook-free view instantiated from mapping");
  check(plainView.sub, 1, "same_route: hook-free view onmount counted subscription");
  check(r.el.firstChild === plainView.el, true, "same_route: root shows plain view node");
  check(plainView.el.getAttribute("data-label"), "hello", "same_route: plain view update received data");
  check(plainView.el.getAttribute("data-mounted"), "yes", "same_route: plain view onmount lifecycle fired");
  check(first.sub, 0, "same_route: previous same-route page unmounted");
  check(first.el.parentNode, null, "same_route: previous element detached");

  await removeRouter(r);
  check(plainView.sub, 0, "same_route: plain subscription released on dispose");
  check(r.route, undefined, "same_route: route cleared after removal");
  check(document.body.childNodes.length, 0, "same_route: root removed from body");
}

// ---------------------------------------------------------------------------
// cases.dispose — shared promise, queue closure, in-flight convergence,
// cleanup-only AggregateError, parent-unmount auto shutdown, no leave wait,
// and the final mounted state of the whole suite
// ---------------------------------------------------------------------------

async function dispose(check) {
  // D1: direct dispose during a committed-but-still-updating switch.
  const d1Log = [];
  const updateGate = deferred();
  const d1 = makePage("d1", d1Log, {
    prepare(_view, _data, scope) {
      scope.defer(() => d1Log.push("d1:scope-cleanup"));
    },
    update() {
      return updateGate.promise;
    },
  });
  const r1 = makeRouter({ page: d1.Page });

  const pRun = r1.updateAsync("page", 1);
  const runErrorPromise = errorOf(pRun);
  await tick();

  check(r1.route, "page", "dispose/d1: route committed before update hook");
  check(r1.view === d1.instance, true, "dispose/d1: view committed");
  check(d1.instance.sub, 1, "dispose/d1: view mounted with subscription 1");

  // A call queued before dispose must be rejected as DISPOSED when its turn.
  const pQueued = r1.updateAsync("page", 2);
  const queuedErrorPromise = errorOf(pQueued);

  const dp1First = r1.dispose();
  const dp1Second = r1.dispose();
  check(dp1First === dp1Second, true, "dispose/d1: repeated dispose calls share one promise");

  let disposeSettled = false;
  dp1First.then(
    () => { disposeSettled = true; },
    () => { disposeSettled = true; }
  );
  await tick();
  check(disposeSettled, false, "dispose/d1: dispose waits for the entered update hook");
  check(d1Log.includes("d1:scope-cleanup"), false, "dispose/d1: scope resources not released while update runs");
  check(d1.instance.sub, 1, "dispose/d1: active view not unmounted while update runs");

  let syncError = null;
  try {
    r1.update("page", 9);
  } catch (error) {
    syncError = error;
  }
  check(syncError && syncError.code, "ROUTER_DISPOSED", "dispose/d1: sync update after dispose throws ROUTER_DISPOSED");

  const asyncAfterError = await errorOf(r1.updateAsync("page", 3));
  check(asyncAfterError && asyncAfterError.code, "ROUTER_DISPOSED", "dispose/d1: updateAsync after dispose rejects ROUTER_DISPOSED");

  updateGate.resolve();
  const runError = await runErrorPromise;
  check(runError, null, "dispose/d1: committed in-flight update resolves once its hook finishes");

  const queuedError = await queuedErrorPromise;
  check(queuedError && queuedError.code, "ROUTER_DISPOSED", "dispose/d1: previously queued update rejected ROUTER_DISPOSED");

  const disposeError = await errorOf(dp1First);
  check(disposeError, null, "dispose/d1: dispose resolves when all cleanups succeed");
  check(disposeSettled, true, "dispose/d1: shared dispose promise completed");
  check(
    d1Log,
    ["d1:new", "d1:prepare", "d1:mount", "d1:update:1", "d1:unmount", "d1:scope-cleanup"],
    "dispose/d1: dispose unmounts the active view first, then releases its scope after the update hook"
  );
  check(d1Log.filter((event) => event === "d1:scope-cleanup").length, 1, "dispose/d1: committed scope cleanup ran exactly once");
  check(d1.instance.sub, 0, "dispose/d1: active view unmounted exactly once (subscription 0)");
  check(r1.route, undefined, "dispose/d1: route reset to undefined");
  check(r1.view, undefined, "dispose/d1: view reset to undefined");
  check(r1.el.childNodes.length, 0, "dispose/d1: router root has no active view");
  check(r1.dispose() === dp1First, true, "dispose/d1: dispose after completion returns the same promise");

  unmount(document.body, r1);
  check(document.body.contains(r1.el), false, "dispose/d1: router root detached from body");

  // D2: dispose aggregates only actual resource cleanup failures (execution
  // order), never ROUTER_DISPOSED; the shared rejection is stable.
  const d2Log = [];
  const d2 = makePage("d2", d2Log, {
    prepare(_view, _data, scope) {
      scope.defer(() => {
        d2Log.push("cleanup-reg1");
        throw new Error("dispose cleanup one");
      });
      scope.defer(async () => {
        d2Log.push("cleanup-reg2");
        throw new Error("dispose cleanup two");
      });
    },
  });
  const r2 = makeRouter({ page: d2.Page });
  await r2.updateAsync("page", 1);
  check(d2.instance.sub, 1, "dispose/d2: page mounted before dispose");

  const dp2 = r2.dispose();
  check(r2.dispose() === dp2, true, "dispose/d2: shared rejection promise identity");
  const d2Error = await errorOf(dp2);

  check(d2Error instanceof AggregateError, true, "dispose/d2: cleanup failures aggregate");
  check(d2Error.errors.length, 2, "dispose/d2: both cleanup failures collected");
  check(d2Error.errors[0].message, "dispose cleanup two", "dispose/d2: cleanup errors in reverse execution order first");
  check(d2Error.errors[1].message, "dispose cleanup one", "dispose/d2: cleanup errors in reverse execution order second");
  check(d2Error.code, undefined, "dispose/d2: ROUTER_DISPOSED is not reported by dispose itself");
  check(
    d2Log.filter((event) => event.startsWith("cleanup-reg")),
    ["cleanup-reg2", "cleanup-reg1"],
    "dispose/d2: both cleanups ran in reverse despite failures"
  );
  check(d2.instance.sub, 0, "dispose/d2: active view unmounted even when cleanups fail");
  check(r2.route, undefined, "dispose/d2: route cleared after failed-cleanup dispose");
  check(r2.view, undefined, "dispose/d2: view cleared after failed-cleanup dispose");
  check(r2.el.childNodes.length, 0, "dispose/d2: root empty after dispose");
  const d2Again = await errorOf(r2.dispose());
  check(d2Again === d2Error, true, "dispose/d2: repeated dispose yields the same completion result");

  unmount(document.body, r2);

  // D3: Router mounted as a component inside a parent; parent unmount must
  // trigger the same shared dispose flow and await it cleanly.
  const d3Events = [];
  let d3Cleanups = 0;
  class D3Child {
    constructor() {
      this.el = el("section.d3-child");
      this.sub = 0;
    }
    prepare(_data, scope) {
      scope.defer(() => {
        d3Cleanups++;
        d3Events.push("child:cleanup");
      });
      d3Events.push("child:prepare");
    }
    onmount() {
      this.sub++;
      d3Events.push("child:mount");
    }
    onunmount() {
      this.sub--;
      d3Events.push("child:unmount");
    }
    update(data) {
      this.el.setAttribute("data-value", String(data));
      d3Events.push("child:update:" + data);
    }
  }
  class D3Parent {
    constructor() {
      this.el = el("div.d3-parent");
      this.router = router(el("div.d3-router-slot"), { page: D3Child });
      mount(this.el, this.router);
      d3Events.push("parent:new");
    }
    onmount() {
      d3Events.push("parent:mount");
    }
    onunmount() {
      d3Events.push("parent:unmount");
    }
  }

  const d3Parent = new D3Parent();
  mount(document.body, d3Parent);
  const r3 = d3Parent.router;
  await r3.updateAsync("page", 7);
  const d3ChildView = r3.view;

  check(d3ChildView.sub, 1, "dispose/d3: child subscription active");
  check(r3.el.parentNode === d3Parent.el, true, "dispose/d3: router root mounted inside parent");
  check(d3Parent.el.contains(r3.el), true, "dispose/d3: parent root contains router slot");
  check(d3ChildView.el.getAttribute("data-value"), "7", "dispose/d3: child rendered data");

  // Parent unmount synchronously triggers Router.onunmount -> dispose().
  unmount(document.body, d3Parent);
  const dp3 = r3.dispose(); // must be the same promise created inside onunmount
  check(r3.dispose() === dp3, true, "dispose/d3: parent-triggered dispose shares the promise");
  const d3Error = await errorOf(dp3);
  check(d3Error, null, "dispose/d3: parent-unmount shutdown completes without error");

  check(
    d3Events.indexOf("parent:unmount") < d3Events.indexOf("child:unmount") &&
      d3Events.indexOf("child:unmount") !== -1,
    true,
    "dispose/d3: parent onunmount recurses into router and child onunmount"
  );
  check(d3Events.filter((event) => event === "child:unmount").length, 1, "dispose/d3: child onunmount fires exactly once");
  check(d3Events.filter((event) => event === "child:cleanup").length, 1, "dispose/d3: child scope cleanup runs exactly once");
  check(d3Cleanups, 1, "dispose/d3: each registered resource released once");
  check(d3ChildView.sub, 0, "dispose/d3: child subscription reached 0 via lifecycle");
  check(r3.route, undefined, "dispose/d3: route cleared after parent unmount");
  check(r3.view, undefined, "dispose/d3: view cleared after parent unmount");
  check(r3.el.childNodes.length, 0, "dispose/d3: router slot has no active view");
  check(document.body.contains(d3Parent.el), false, "dispose/d3: parent subtree removed from body");

  // D4: parent unmount while a switch is blocked in prepare: the in-flight
  // candidate scope is released by the switch, shutdown converges, no double
  // cleanup and the in-flight call rejects ROUTER_DISPOSED (hooks did not fail).
  const d4Gate = deferred();
  let d4CandidateCleanups = 0;
  class D4Child {
    constructor() {
      this.el = el("section.d4-child");
      this.sub = 0;
    }
    prepare(_data, scope) {
      scope.defer(() => {
        d4CandidateCleanups++;
      });
      return d4Gate.promise;
    }
    onmount() {
      this.sub++;
    }
    onunmount() {
      this.sub--;
    }
    update() {}
  }
  class D4Parent {
    constructor() {
      this.el = el("div.d4-parent");
      this.router = router(el("div.d4-router-slot"), { page: D4Child });
      mount(this.el, this.router);
    }
  }

  const d4Parent = new D4Parent();
  mount(document.body, d4Parent);
  const r4 = d4Parent.router;
  const pD4 = r4.updateAsync("page", 1);
  const d4ErrorPromise = errorOf(pD4);
  await tick();
  check(r4.route, undefined, "dispose/d4: switch still preparing before parent unmount");
  check(d4CandidateCleanups, 0, "dispose/d4: candidate resources not released yet");

  unmount(document.body, d4Parent);
  const dp4 = r4.dispose();
  d4Gate.resolve();

  const d4Error = await d4ErrorPromise;
  check(d4Error && d4Error.code, "ROUTER_DISPOSED", "dispose/d4: in-flight prepare cancelled by parent unmount rejects ROUTER_DISPOSED");
  const d4DisposeError = await errorOf(dp4);
  check(d4DisposeError, null, "dispose/d4: converge shutdown promise resolves");
  check(d4CandidateCleanups, 1, "dispose/d4: candidate scope released exactly once");
  check(r4.route, undefined, "dispose/d4: route stays undefined after cancelled switch");
  check(r4.view, undefined, "dispose/d4: no view committed");
  check(r4.el.childNodes.length, 0, "dispose/d4: router slot empty");
  check(document.body.contains(d4Parent.el), false, "dispose/d4: parent removed from body");

  // D5: dispose never invokes the active view's animation-style leave().
  let d5LeaveCalls = 0;
  let d5View = null;
  class D5Page {
    constructor() {
      this.el = el("section.d5-page");
      this.sub = 0;
      d5View = this;
    }
    leave() {
      d5LeaveCalls++;
      return new Promise(() => {}); // a never-ending exit transition
    }
    onmount() {
      this.sub++;
    }
    onunmount() {
      this.sub--;
    }
    update() {}
  }
  const r5 = makeRouter({ page: D5Page });
  await r5.updateAsync("page", 1);
  check(d5View.sub, 1, "dispose/d5: page mounted");
  const dp5 = r5.dispose();
  const d5Error = await errorOf(dp5);
  check(d5Error, null, "dispose/d5: dispose completes without waiting for leave");
  check(d5LeaveCalls, 0, "dispose/d5: animated leave() is not called by dispose");
  check(d5View.sub, 0, "dispose/d5: view unmounted via onunmount");
  check(r5.el.childNodes.length, 0, "dispose/d5: root empty");
  unmount(document.body, r5);

  // Final mounted state of the whole suite: every root created above was
  // either unmounted directly or removed with its parent.
  await tick();
  const bodyChildren = document.body.childNodes.length;
  const bodySummary = document.body.childNodes.length === 0
    ? "empty"
    : Array.from(document.body.childNodes).map((node) => node.nodeName).join(",");
  console.log("FINAL_MOUNT_STATE bodyChildren=" + bodyChildren + " body=" + bodySummary);
  check(bodyChildren, 0, "dispose: final document.body has no leftover mounted roots");
}

export const cases = {
  queue,
  prepare_failure,
  leave_failure,
  cleanup_failure,
  same_route,
  dispose,
};
