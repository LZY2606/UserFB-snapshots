/* global Node */

import { ensureEl } from "./util.js";
import { setChildren } from "./setchildren.js";
import { mount } from "./mount.js";
import { unmount } from "./unmount.js";

export const ROUTER_BUSY = "ROUTER_BUSY";
export const ROUTER_DISPOSED = "ROUTER_DISPOSED";

function routerError(code, message) {
  const error = new Error(message);
  error.code = code;
  return error;
}

function noop() {}

// A transition-local resource scope. Cleanup functions are registered with
// defer() while prepare() is running and are released in reverse registration
// order. Every cleanup is awaited independently: a failure is collected and
// the remaining cleanups still run.
function createScope() {
  const cleanups = [];
  let closed = false;

  return {
    defer(fn) {
      if (closed) {
        throw new Error(
          "Router scope is closed: defer() can only be called while prepare(data, scope) is running"
        );
      }
      if (typeof fn !== "function") {
        throw new TypeError("scope.defer() expects a cleanup function");
      }
      cleanups.push(fn);
    },
    close() {
      closed = true;
    },
    async release() {
      const errors = [];
      for (let i = cleanups.length - 1; i >= 0; i--) {
        try {
          await cleanups[i]();
        } catch (error) {
          errors.push(error);
        }
      }
      cleanups.length = 0;
      return errors;
    },
  };
}

// Combine a primary stage error with cleanup errors. Cleanup errors keep their
// execution order (reverse registration order). When there is no primary
// error the cleanup errors are returned as-is (the caller decides how to
// aggregate a cleanup-only failure).
function aggregateWith(primary, cleanupErrors) {
  if (cleanupErrors.length === 0) {
    return primary;
  }
  return new AggregateError(
    [primary, ...cleanupErrors],
    primary && primary.message ? primary.message : "Router transition failed"
  );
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

    this.route = undefined;
    this.view = undefined;

    // Serial async queue: every updateAsync call is chained onto _tail so
    // calls are processed in invocation order and never cancel each other.
    this._tail = Promise.resolve();
    this._asyncJobs = 0;

    // Shutdown state. dispose() flips _disposed immediately and shares one
    // _disposePromise for every caller.
    this._disposed = false;
    this._disposePromise = null;

    // Scope owning the resources of the currently committed page. A
    // candidate scope is transferred here only after the new view is committed;
    // every other exit path releases the candidate scope itself.
    this._activeScope = null;
  }

  update(route, data) {
    if (this._disposed) {
      throw routerError(
        ROUTER_DISPOSED,
        "Router has been disposed; update() is no longer available"
      );
    }

    if (this._asyncJobs > 0) {
      throw routerError(
        ROUTER_BUSY,
        "Router has an asynchronous transition queued or in progress"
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
        routerError(
          ROUTER_DISPOSED,
          "Router has been disposed; updateAsync() is no longer available"
        )
      );
    }

    this._asyncJobs++;

    const job = this._tail.then(() => this._switchAsync(route, data));
    // Keep the serial chain alive regardless of an individual job's outcome;
    // the job's own promise is what the caller observes.
    this._tail = job.then(noop, noop);
    job.then(
      () => {
        this._asyncJobs--;
      },
      () => {
        this._asyncJobs--;
      }
    );

    return job;
  }

  dispose() {
    if (this._disposePromise) {
      return this._disposePromise;
    }

    // Close the entry immediately: not-yet-started queue jobs are rejected with
    // ROUTER_DISPOSED at the top of _switchAsync, while the job currently in
    // flight runs its entered hooks to completion and cooperates at boundaries.
    this._disposed = true;

    // The final teardown is the last link of the same serial chain, so it can
    // never race an in-flight switch or release a scope twice.
    this._disposePromise = this._tail.then(
      () => this._disposeNow(),
      () => this._disposeNow()
    );

    // Never leave the shared shutdown promise without a handler when the
    // router is closed through a parent's onunmount rather than an awaited
    // dispose() call. The original promise still rejects for awaited callers.
    this._disposePromise.catch(noop);

    return this._disposePromise;
  }

  // RE:DOM lifecycle entry: mounting the Router as a component and unmounting
  // its parent reaches this hook through the lifecycle trigger recursion. It
  // converges on the exact same shared shutdown flow as explicit dispose().
  onunmount() {
    this.dispose();
  }

  async _switchAsync(route, data) {
    // A queued job whose turn arrives after dispose closed the queue never
    // runs any user hook and is rejected as disposed.
    if (this._disposed) {
      throw routerError(
        ROUTER_DISPOSED,
        "Router was disposed before this transition started"
      );
    }

    // Same route: reuse the committed activity instance. Only wait for its
    // update(); prepare() and the exit/teardown sequence do not run again.
    if (route === this.route) {
      await this.view?.update?.(data, route);
      return;
    }

    // Route changed (or the router still has no committed route). Create or
    // obtain the candidate through the original Views mapping.
    const View = this.views[route];
    let candidate;
    if (View && (View instanceof Node || View.el instanceof Node)) {
      candidate = View;
    } else {
      candidate = View ? new View(this.initData, data) : undefined;
    }

    const candidateScope = createScope();

    // Prepare runs while the candidate is still detached from the DOM.
    let prepareError;
    try {
      if (candidate?.prepare) {
        await candidate.prepare(data, candidateScope);
      }
    } catch (error) {
      prepareError = error;
    } finally {
      // Registration window closes once prepare has settled.
      candidateScope.close();
    }

    if (prepareError) {
      // Candidate was never mounted: release every registered resource in
      // reverse order, then propagate the prepare failure (aggregated with
      // any cleanup failures in execution order).
      const cleanupErrors = await candidateScope.release();
      throw aggregateWith(prepareError, cleanupErrors);
    }

    // Dispose may have closed the entry while prepare was in flight. The
    // candidate never commits; its scope is released here and the final
    // dispose step owns the still-active old page.
    if (this._disposed) {
      const cleanupErrors = await candidateScope.release();
      throw aggregateWith(
        routerError(
          ROUTER_DISPOSED,
          "Router was disposed before the new page could be committed"
        ),
        cleanupErrors
      );
    }

    const oldView = this.view;
    const oldScope = this._activeScope;

    // Let the old page run its (possibly animated) exit hook while it is
    // still mounted. Dispose itself never calls leave(); only a real route
    // switch waits for it here.
    let leaveError;
    if (oldView?.leave) {
      try {
        await oldView.leave();
      } catch (error) {
        leaveError = error;
      }
    }

    if (leaveError) {
      // The old page and its scope stay intact; the candidate is discarded
      // after releasing its own registered resources.
      const cleanupErrors = await candidateScope.release();
      throw aggregateWith(leaveError, cleanupErrors);
    }

    if (this._disposed) {
      // Leave finished naturally but shutdown closed the commit entry before
      // the old page was unmounted. Release the candidate scope; the dispose
      // finalizer unmounts and releases the active old page.
      const cleanupErrors = await candidateScope.release();
      throw aggregateWith(
        routerError(
          ROUTER_DISPOSED,
          "Router was disposed during the old page exit"
        ),
        cleanupErrors
      );
    }

    // Exit the old page: unmount through RE:DOM so onunmount lifecycle and
    // subscription accounting fire exactly as in the synchronous router.
    if (oldView) {
      unmount(this.el, oldView);
    }

    // Release the old page's scope in reverse registration order. Cleanup
    // failures do not restore the old resources; they are collected and the
    // switch still proceeds to the new page.
    let oldCleanupErrors = [];
    if (oldScope) {
      oldCleanupErrors = await oldScope.release();
      this._activeScope = null;
    }

    if (this._disposed) {
      // Shutdown raced the old scope teardown. The old page is already
      // unmounted and its scope released; do not mount the candidate.
      // Cleanup errors from both scopes are chronological (old scope first,
      // candidate scope second). With no cleanup failures the rejection is
      // the plain ROUTER_DISPOSED error.
      const candidateCleanupErrors = await candidateScope.release();
      const cancellation = routerError(
        ROUTER_DISPOSED,
        "Router was disposed while releasing the old page scope"
      );
      const cleanupErrors = [...oldCleanupErrors, ...candidateCleanupErrors];
      throw aggregateWith(cancellation, cleanupErrors);
    }

    // Mount the candidate (fires onmount) and commit route/view before the
    // new view's update starts, so a failing update leaves the mounted new
    // page in place and route/view reflect it.
    if (candidate) {
      mount(this.el, candidate);
    }
    this.route = route;
    this.view = candidate;
    this._activeScope = candidateScope;

    let updateError;
    try {
      if (candidate?.update) {
        await candidate.update(data, route);
      }
    } catch (error) {
      updateError = error;
    }

    if (updateError) {
      // Update failure keeps the committed/mounted new view; any old scope
      // cleanup errors follow the update error in the aggregate.
      throw aggregateWith(updateError, oldCleanupErrors);
    }

    if (oldCleanupErrors.length > 0) {
      // Old page exited successfully but its cleanups failed: the new page is
      // mounted and updated; reject this call with the cleanup errors in
      // execution order.
      throw new AggregateError(
        oldCleanupErrors,
        "Router old-page resource cleanup failed"
      );
    }
  }

  // Final shutdown step running inside the serial queue. Unmounts the active
  // view (without invoking leave()) and releases the active scope exactly
  // once. Only actual cleanup failures are aggregated into dispose's result;
  // ROUTER_DISPOSED is never reported by dispose itself.
  async _disposeNow() {
    const errors = [];
    const activeView = this.view;

    if (activeView) {
      try {
        unmount(this.el, activeView);
      } catch (error) {
        errors.push(error);
      }
    }

    const activeScope = this._activeScope;
    this._activeScope = null;
    if (activeScope) {
      const cleanupErrors = await activeScope.release();
      errors.push(...cleanupErrors);
    }

    this.view = undefined;
    this.route = undefined;

    if (errors.length > 0) {
      throw new AggregateError(errors, "Router dispose cleanup failed");
    }
  }
}
