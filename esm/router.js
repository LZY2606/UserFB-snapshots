/* global Node */

import { ensureEl } from "./util.js";
import { setChildren } from "./setchildren.js";

const ROUTER_BUSY = "ROUTER_BUSY";
const ROUTER_DISPOSED = "ROUTER_DISPOSED";

function routerError(code, message) {
  const error = new Error(message || code);

  error.code = code;

  return error;
}

function createScope() {
  const scope = {
    _open: true,
    _deferred: [],
    _drain: null,
    defer(fn) {
      if (!scope._open) {
        throw new Error("Cannot defer after prepare() has finished");
      }
      if (typeof fn !== "function") {
        throw new TypeError("scope.defer() expects a function");
      }
      scope._deferred.push(fn);
    },
  };

  return scope;
}

function closeScope(scope) {
  scope._open = false;
}

// Runs every deferred cleanup exactly once, in reverse registration order. A
// failing cleanup does not stop the remaining ones; the returned promise
// resolves with the errors in the order the cleanups were executed.
function drainScope(scope) {
  if (!scope) {
    return Promise.resolve([]);
  }

  scope._open = false;

  if (scope._drain) {
    return scope._drain;
  }

  scope._drain = (async () => {
    const errors = [];

    for (let i = scope._deferred.length - 1; i >= 0; i--) {
      try {
        await scope._deferred[i]();
      } catch (error) {
        errors.push(error);
      }
    }

    return errors;
  })();

  return scope._drain;
}

function invoke(fn) {
  try {
    return Promise.resolve(fn());
  } catch (error) {
    return Promise.reject(error);
  }
}

function combineError(original, cleanupErrors) {
  if (!cleanupErrors.length) {
    return original;
  }

  return new AggregateError(
    [original, ...cleanupErrors],
    original?.message || "Router update failed"
  );
}

function cleanupAggregate(cleanupErrors) {
  return new AggregateError(cleanupErrors, "Router resource cleanup failed");
}

export function router(parent, views, initData) {
  return new Router(parent, views, initData);
}

export class Router {
  constructor(parent, views, initData) {
    this.el = ensureEl(parent);
    this.views = views;
    this.Views = views; // backwards compatibility
    this.initData = initData;

    this._jobs = [];
    this._running = false;
    this._disposed = false;
    this._disposePromise = null;

    // Scope owned by the currently active (committed) view.
    this._scope = null;

    // Pending candidate of the switch which is currently being processed.
    this._candidate = null;

    // The user hook the serial queue is currently awaiting. dispose() waits
    // for prepare/update/cleanup hooks, but not for an animated leave().
    this._stepKind = null;
    this._stepPromise = null;

    this._disposedCandidate = null;
    this._disposedScope = null;
  }

  update(route, data) {
    if (this._disposed) {
      throw routerError(ROUTER_DISPOSED, "Router has been disposed");
    }

    if (this._running || this._jobs.length) {
      throw routerError(
        ROUTER_BUSY,
        "Router is processing or waiting for an async update"
      );
    }

    if (route !== this.route) {
      const views = this.views;
      const View = views[route];

      this.route = route;

      if (View && (View instanceof Node || View.el instanceof Node)) {
        this.view = View;
      } else {
        this.view = View && new View(this.initData, data);
      }

      setChildren(this.el, [this.view]);
    }
    this.view?.update?.(data, route);
  }

  updateAsync(route, data) {
    if (this._disposed) {
      return Promise.reject(
        routerError(ROUTER_DISPOSED, "Router has been disposed")
      );
    }

    return new Promise((resolve, reject) => {
      this._jobs.push({ route, data, resolve, reject });
      this._pump();
    });
  }

  dispose() {
    if (this._disposePromise) {
      // Keep the queue closed even for additional, late callers.
      this._disposed = true;
      this._rejectQueued();
      return this._disposePromise;
    }

    this._disposed = true;
    this._rejectQueued();

    // Snapshot the resources that this shutdown owns. During shutdown the
    // running job is not allowed to commit a new page, so these are stable
    // identities even though the job may still drain the same promises.
    this._disposedCandidate = this._candidate;
    this._disposedScope = this._scope;

    this._disposePromise = this._disposeNow();
    return this._disposePromise;
  }

  // Router is a RE:DOM component: when a mounted parent is unmounted, the
  // same shutdown path runs automatically.
  onunmount() {
    this.dispose().catch(() => {});
  }

  _rejectQueued() {
    const jobs = this._jobs.splice(0);

    for (const job of jobs) {
      job.reject(routerError(ROUTER_DISPOSED, "Router has been disposed"));
    }
  }

  _pump() {
    if (this._running || this._disposed || !this._jobs.length) {
      return;
    }

    const job = this._jobs.shift();

    this._running = true;

    const settle = (callback, value) => {
      this._running = false;

      if (!this._disposed) {
        this._pump();
      }

      callback(value);
    };

    this._runJob(job).then(
      (value) => settle(job.resolve, value),
      (error) => settle(job.reject, error)
    );
  }

  async _runJob(job) {
    if (job.route === this.route) {
      return this._sameRoute(job);
    }

    return this._switchRoute(job);
  }

  async _sameRoute(job) {
    const view = this.view;

    let updateError = null;

    this._stepKind = "update";
    this._stepPromise = invoke(() => view?.update?.(job.data, job.route));

    try {
      await this._stepPromise;
    } catch (error) {
      updateError = error;
    }

    this._stepKind = null;
    this._stepPromise = null;

    if (updateError) {
      throw updateError;
    }

    if (this._disposed) {
      throw routerError(ROUTER_DISPOSED, "Router has been disposed");
    }
  }

  async _switchRoute(job) {
    const route = job.route;
    const data = job.data;

    if (this._disposed) {
      throw routerError(ROUTER_DISPOSED, "Router has been disposed");
    }

    const View = this.views[route];
    let candidate;

    if (View && (View instanceof Node || View.el instanceof Node)) {
      candidate = View;
    } else {
      candidate = View ? new View(this.initData, data) : null;
    }

    const scope = createScope();
    const state = {
      candidate,
      scope,
      oldView: this.view,
      oldScope: this._scope,
    };

    this._candidate = state;

    if (candidate) {
      let prepareError = null;

      this._stepKind = "prepare";
      this._stepPromise = invoke(() =>
        candidate.prepare?.(data, scope)
      );

      try {
        await this._stepPromise;
      } catch (error) {
        prepareError = error;
      }

      this._stepKind = null;
      this._stepPromise = null;
      closeScope(scope);

      if (prepareError) {
        // The candidate never touched the DOM. Release only the resources it
        // registered and leave the old page fully intact.
        const cleanupErrors = await drainScope(scope);

        this._clearCandidate(state);

        throw combineError(prepareError, cleanupErrors);
      }
    } else {
      closeScope(scope);
    }

    if (this._disposed) {
      const cleanupErrors = await drainScope(scope);

      this._clearCandidate(state);

      throw combineError(
        routerError(ROUTER_DISPOSED, "Router has been disposed"),
        cleanupErrors
      );
    }

    // leave() is the old page's animated exit. It is awaited here so that the
    // serial queue is deterministic; dispose() deliberately does not wait for
    // it when it is already in flight.
    let leaveError = null;

    this._stepKind = "leave";
    this._stepPromise = invoke(() => state.oldView?.leave?.());

    try {
      await this._stepPromise;
    } catch (error) {
      leaveError = error;
    }

    this._stepKind = null;
    this._stepPromise = null;

    if (leaveError) {
      const cleanupErrors = await drainScope(scope);

      this._clearCandidate(state);

      throw combineError(leaveError, cleanupErrors);
    }

    if (this._disposed) {
      const cleanupErrors = await drainScope(scope);

      this._clearCandidate(state);

      throw combineError(
        routerError(ROUTER_DISPOSED, "Router has been disposed"),
        cleanupErrors
      );
    }

    // The old page has left successfully: unmount it, then release its
    // resources in reverse registration order.
    this._stepKind = "cleanup";

    if (state.oldView) {
      setChildren(this.el, []);
    }

    const oldCleanupPromise = drainScope(state.oldScope);

    this._stepPromise = oldCleanupPromise;

    const oldCleanupErrors = await oldCleanupPromise;

    this._stepKind = null;
    this._stepPromise = null;

    if (this._disposed) {
      const cleanupErrors = await drainScope(scope);

      this._clearCandidate(state);

      throw combineError(
        routerError(ROUTER_DISPOSED, "Router has been disposed"),
        [...oldCleanupErrors, ...cleanupErrors]
      );
    }

    // Commit the new page before calling update(): the route, the view and
    // the DOM content describe the same page from this point on.
    this.route = route;
    this.view = candidate ?? undefined;
    this._scope = scope;
    this._candidate = null;

    setChildren(this.el, candidate ? [candidate] : []);

    let updateError = null;

    if (candidate) {
      this._stepKind = "update";
      this._stepPromise = invoke(() => candidate.update?.(data, route));

      try {
        await this._stepPromise;
      } catch (error) {
        updateError = error;
      }

      this._stepKind = null;
      this._stepPromise = null;
    }

    if (this._disposed) {
      // The committed page is torn down by dispose(). Do not touch its scope
      // here; dispose() waits for this update hook and then releases it.
      if (updateError) {
        throw combineError(updateError, oldCleanupErrors);
      }
      throw combineError(
        routerError(ROUTER_DISPOSED, "Router has been disposed"),
        oldCleanupErrors
      );
    }

    if (updateError) {
      // The new view stays mounted and committed; only this call fails.
      throw combineError(updateError, oldCleanupErrors);
    }

    if (oldCleanupErrors.length) {
      // The old page is gone and cannot be restored. The next page is fully
      // live, but the cleanup failures are reported to this caller.
      throw cleanupAggregate(oldCleanupErrors);
    }
  }

  _clearCandidate(state) {
    if (this._candidate === state) {
      this._candidate = null;
    }
  }

  // Wait only for a prepare/update/cleanup hook that was already entered when
  // dispose() was called. An animated leave() is intentionally not awaited.
  async _waitForStep() {
    const kind = this._stepKind;
    const step = this._stepPromise;

    if (
      (kind === "prepare" || kind === "update" || kind === "cleanup") &&
      step
    ) {
      try {
        await step;
      } catch (error) {
        // The owning job reports hook errors itself.
      }
    }
  }

  async _disposeNow() {
    const errors = [];

    await this._waitForStep();

    const candidate = this._disposedCandidate;


    if (candidate) {
      errors.push(...(await drainScope(candidate.scope)));
    }

    if (this.view) {
      setChildren(this.el, []);
    }

    errors.push(...(await drainScope(this._disposedScope)));

    this.route = undefined;
    this.view = undefined;
    this._scope = null;
    this._candidate = null;

    if (errors.length) {
      throw cleanupAggregate(errors);
    }
  }
}
