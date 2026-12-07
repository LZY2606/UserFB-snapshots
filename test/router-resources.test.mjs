import { installDOM } from '../task_support/dom.mjs';

installDOM();

const { router, mount, unmount, el } = await import('../esm/index.js');

function deferred() {
  let resolve;
  let reject;

  const promise = new Promise((res, rej) => {
    resolve = res;
    reject = rej;
  });

  return { promise, resolve, reject };
}

function tick() {
  return new Promise((resolve) => setTimeout(resolve, 0));
}

function makeView(events, instances, name, opts = {}) {
  return class View {
    constructor(initData, data) {
      this.el = el('section.' + name);
      this.name = name;
      this.sub = 0;
      this.prepareCalls = 0;
      this.leaveCalls = 0;
      this.updateCalls = [];
      this.initData = initData;

      (instances[name] || (instances[name] = [])).push(this);
      events.push('new:' + name);
    }

    prepare(data, scope) {
      this.prepareCalls++;
      events.push('prepare:' + name + ':' + data);
      if (opts.prepare) return opts.prepare.call(this, data, scope);
    }

    leave() {
      this.leaveCalls++;
      events.push('leave:' + name);
      if (opts.leave) return opts.leave.call(this);
    }

    update(data, route) {
      this.updateCalls.push([data, route]);
      events.push('update:' + name + ':' + data);
      if (opts.update) return opts.update.call(this, data, route);
    }

    onmount() {
      this.sub++;
      events.push('mount:' + name);
    }

    onunmount() {
      this.sub--;
      events.push('unmount:' + name);
    }
  };
}

function setup(views) {
  const container = el('div');
  document.body.appendChild(container);

  const r = router('main', views);
  mount(container, r);

  return {
    container,
    r,
    teardown() {
      unmount(container, r);
      if (container.parentNode) container.parentNode.removeChild(container);
    },
  };
}

function count(events, name) {
  return events.filter((event) => event === name).length;
}

export const cases = {
  async queue(check) {
    const events = [];
    const instances = {};

    const prepareGate = deferred();
    const cleanupGate = deferred();

    const X = makeView(events, instances, 'x', {
      prepare(data, scope) {
        scope.defer(async () => {
          events.push('cleanup:x:start');
          await cleanupGate.promise;
          events.push('cleanup:x:done');
        });
      },
    });
    const A = makeView(events, instances, 'a', {
      prepare() {
        events.push('prepare:a:start');
        return prepareGate.promise.then(() => events.push('prepare:a:done'));
      },
    });
    const B = makeView(events, instances, 'b');
    const C = makeView(events, instances, 'c', {
      prepare(data, scope) {
        scope.defer(() => events.push('cleanup:c'));
      },
      leave() {
        events.push('leave:c');
      },
    });

    const { container, r, teardown } = setup({ x: X, a: A, b: B, c: C });

    try {
      await r.updateAsync('x', 0);
      const x = instances.x[0];

      check(x.sub, 1, 'initial view subscribed');
      check(r.route, 'x', 'initial route committed');

      // Neither A nor B can commit before X: A is gated in prepare and B is
      // queued behind it.
      const p1 = r.updateAsync('a', 1);
      const p2 = r.updateAsync('b', 2);

      check(instances.a.length, 1, 'candidate a was created for the running switch');
      check(instances.b, undefined, 'queued switch b waits for the running one');

      let busyError = null;
      try {
        r.update('x', 99);
      } catch (error) {
        busyError = error;
      }

      check(busyError && busyError.code, 'ROUTER_BUSY', 'sync update rejects while async queue is busy');
      check(r.route, 'x', 'busy sync update did not change route');
      check(r.view, x, 'busy sync update did not change view');
      check(r.el.firstChild, x.el, 'busy sync update did not change DOM');

      prepareGate.resolve();
      await tick();

      check(events.includes('cleanup:x:start'), true, 'old resources are drained before the next page mounts');
      check(count(events, 'mount:a'), 0, 'new page is not mounted before old cleanup finishes');
      check(instances.b, undefined, 'queued switch b waits for old resource cleanup too');
      check(r.route, 'x', 'route is not committed before old cleanup finishes');

      cleanupGate.resolve();
      await p1;

      const a = instances.a[0];

      check(r.route, 'a', 'route reflects the completed switch');
      check(r.view, a, 'view reflects the completed switch');
      check(r.el.firstChild, a.el, 'DOM reflects the completed switch');
      check(a.sub, 1, 'new view subscribed after mount');
      check(x.sub, 0, 'old view unsubscribed');

      // p1 resolution starts b, but b must not mount before a's page is done.
      await p2;

      const b = instances.b[0];

      check(r.route, 'b', 'second queued switch completed in order');
      check(b.sub, 1, 'second view subscribed');
      check(a.sub, 0, 'previous view unsubscribed');
      check(events.indexOf('update:a:1') < events.indexOf('new:b'), true, 'job b starts only after job a finished');
      check(events.indexOf('cleanup:x:done') < events.indexOf('mount:a'), true, 'old cleanup precedes new mount');

      // A route absent from the mapping is an empty page; it still exits and
      // drains the old page.
      const p4 = r.updateAsync('missing', 4);

      await p4;

      check(r.route, 'missing', 'empty route committed');
      check(r.view, undefined, 'empty route has no view');
      check(r.el.childNodes.length, 0, 'empty route leaves no active content');
      check(b.sub, 0, 'old view unsubscribed for the empty page');
      check(events.includes('leave:b'), true, 'old page exit hook ran before the empty page');
      check(count(events, 'cleanup:b'), 0, 'empty page has no resources of its own');

      teardown();
    } finally {
      prepareGate.resolve();
      cleanupGate.resolve();
    }
  },

  async prepare_failure(check) {
    const events = [];
    const instances = {};

    const prepareGate = deferred();
    const prepareError = new Error('prepare exploded');
    const cleanupError = new Error('prepare cleanup exploded');
    let candidateScope = null;

    const A = makeView(events, instances, 'a', {
      prepare(data, scope) {
        scope.defer(() => events.push('cleanup:a'));
      },
    });
    const B = makeView(events, instances, 'b', {
      prepare(data, scope) {
        candidateScope = scope;
        scope.defer(() => events.push('cleanup:b:first'));
        scope.defer(async () => {
          events.push('cleanup:b:middle');
          throw cleanupError;
        });
        scope.defer(() => events.push('cleanup:b:last'));
        return prepareGate.promise;
      },
    });
    const C = makeView(events, instances, 'c');

    const { r, teardown } = setup({ a: A, b: B, c: C });

    try {
      await r.updateAsync('a', 1);

      const a = instances.a[0];
      const pB = r.updateAsync('b', 2);
      const pC = r.updateAsync('c', 3);

      check(instances.b.length, 1, 'candidate b created before its prepare settles');
      check(instances.c, undefined, 'queued c waits behind the failing switch');

      prepareGate.reject(prepareError);

      let error = null;
      try {
        await pB;
      } catch (caught) {
        error = caught;
      }

      // Prepare failed while cleanup also failed: original error comes first,
      // then cleanup errors in execution order.
      check(error instanceof AggregateError, true, 'prepare + cleanup failure is aggregated');
      check(error.errors[0] === prepareError, true, 'original prepare error is first');
      check(error.errors[1] === cleanupError, true, 'cleanup error follows the original error');

      const b = instances.b[0];

      check(b.sub, 0, 'failed candidate never subscribed');
      check(events.includes('mount:b'), false, 'failed candidate never triggered onmount');
      check(b.el.parentNode, null, 'failed candidate never entered the DOM');
      check(a.sub, 1, 'old view stays subscribed after prepare failure');
      check(r.route, 'a', 'route stays on the old page after prepare failure');
      check(r.view, a, 'view stays on the old page after prepare failure');
      check(r.el.firstChild, a.el, 'old DOM stays mounted after prepare failure');
      check(events.includes('cleanup:b:last'), true, 'last registered cleanup ran');
      check(events.includes('cleanup:b:middle'), true, 'middle cleanup ran even though it failed');
      check(events.includes('cleanup:b:first'), true, 'first registered cleanup ran');
      check(events.indexOf('cleanup:b:last') < events.indexOf('cleanup:b:first'), true, 'candidate resources released in reverse registration order');
      check(events.includes('cleanup:a'), false, 'old scope was not drained on prepare failure');
      check(count(events, 'cleanup:b:middle'), 1, 'failing cleanup ran exactly once');

      let lateDeferError = null;
      try {
        candidateScope.defer(() => events.push('late'));
      } catch (caught) {
        lateDeferError = caught;
      }

      check(lateDeferError instanceof Error, true, 'defer after prepare has finished throws');
      check(events.includes('late'), false, 'late defer did not register a cleanup');

      // A queued switch still runs after a failed prepare, once cleanup is done.
      await pC;

      const c = instances.c[0];

      check(r.route, 'c', 'queued switch proceeds after a failed prepare');
      check(c.sub, 1, 'queued view subscribed');
      check(a.sub, 0, 'old view eventually unsubscribed');
      check(events.indexOf('cleanup:b:last') < events.indexOf('new:c'), true, 'next switch starts after failed candidate cleanup');

      teardown();
    } finally {
      prepareGate.resolve();
    }
  },

  async leave_failure(check) {
    // Scenario 1: leave fails, candidate cleanup succeeds -> raw leave error.
    {
      const events = [];
      const instances = {};
      const leaveError = new Error('leave exploded');

      const A = makeView(events, instances, 'a', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:a'));
        },
        leave() {
          throw leaveError;
        },
      });
      const B = makeView(events, instances, 'b', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:b:first'));
          scope.defer(() => events.push('cleanup:b:last'));
        },
      });

      const { r, teardown } = setup({ a: A, b: B });

      try {
        await r.updateAsync('a', 1);

        const a = instances.a[0];
        let error = null;

        try {
          await r.updateAsync('b', 2);
        } catch (caught) {
          error = caught;
        }

        const b = instances.b[0];

        check(error, leaveError, 'leave failure propagates the original error');
        check(a.sub, 1, 'old view stays subscribed after leave failure');
        check(r.route, 'a', 'route unchanged after leave failure');
        check(r.view, a, 'view unchanged after leave failure');
        check(r.el.firstChild, a.el, 'old DOM unchanged after leave failure');
        check(b.sub, 0, 'candidate never subscribed after leave failure');
        check(events.includes('mount:b'), false, 'candidate never triggered onmount after leave failure');
        check(b.el.parentNode, null, 'candidate never entered the DOM after leave failure');
        check(events.includes('cleanup:b:last'), true, 'candidate cleanup ran after leave failure');
        check(events.includes('cleanup:b:first'), true, 'all candidate cleanups ran after leave failure');
        check(events.indexOf('cleanup:b:last') < events.indexOf('cleanup:b:first'), true, 'candidate cleanup order is reversed');
        check(events.includes('cleanup:a'), false, 'old scope preserved after leave failure');
      } finally {
        teardown();
      }
    }

    // Scenario 2: leave and candidate cleanup both fail -> AggregateError.
    {
      const events = [];
      const instances = {};
      const leaveError = new Error('leave exploded again');
      const cleanupError = new Error('candidate cleanup exploded');

      const A = makeView(events, instances, 'a', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:a'));
        },
        leave() {
          throw leaveError;
        },
      });
      const B = makeView(events, instances, 'b', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:b:first'));
          scope.defer(async () => {
            events.push('cleanup:b:last');
            throw cleanupError;
          });
        },
      });

      const { r, teardown } = setup({ a: A, b: B });

      try {
        await r.updateAsync('a', 1);

        let error = null;

        try {
          await r.updateAsync('b', 2);
        } catch (caught) {
          error = caught;
        }

        check(error instanceof AggregateError, true, 'leave + cleanup failure is aggregated');
        check(error.errors[0] === leaveError, true, 'original leave error is first');
        check(error.errors[1] === cleanupError, true, 'cleanup error follows the original leave error');
        check(instances.a[0].sub, 1, 'old subscription intact when both phases fail');
        check(instances.b[0].sub, 0, 'candidate still not subscribed when both phases fail');
        check(r.route, 'a', 'route intact when both phases fail');
        check(r.view, instances.a[0], 'view intact when both phases fail');
        check(events.includes('cleanup:a'), false, 'old cleanup not run when leave fails');
        check(count(events, 'cleanup:b:last'), 1, 'failing cleanup ran once and did not stop others');
      } finally {
        teardown();
      }
    }
  },

  async cleanup_failure(check) {
    // Scenario 1: successful switch, but the old page's resources fail to
    // release. The new page stays, the call is rejected.
    {
      const events = [];
      const instances = {};
      const cleanupError = new Error('active cleanup exploded');

      const A = makeView(events, instances, 'a', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:a:first'));
          scope.defer(async () => {
            events.push('cleanup:a:middle');
            throw cleanupError;
          });
          scope.defer(() => events.push('cleanup:a:last'));
        },
      });
      const B = makeView(events, instances, 'b', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:b'));
        },
        update(data) {
          this.el.setAttribute('data-value', String(data));
        },
      });
      const C = makeView(events, instances, 'c');

      const { r, teardown } = setup({ a: A, b: B, c: C });

      try {
        await r.updateAsync('a', 1);

        const a = instances.a[0];
        let error = null;

        try {
          await r.updateAsync('b', 2);
        } catch (caught) {
          error = caught;
        }

        const b = instances.b[0];

        check(error instanceof AggregateError, true, 'cleanup-only failure is aggregated');
        check(error.errors.length, 1, 'aggregate contains one cleanup error');
        check(error.errors[0] === cleanupError, true, 'aggregate contains the cleanup error');
        check(events.includes('cleanup:a:last'), true, 'cleanup after the failure ran');
        check(events.includes('cleanup:a:middle'), true, 'failing cleanup ran');
        check(events.includes('cleanup:a:first'), true, 'cleanup before the failure ran');
        check(events.indexOf('cleanup:a:last') < events.indexOf('cleanup:a:middle'), true, 'reverse order: last before middle');
        check(events.indexOf('cleanup:a:middle') < events.indexOf('cleanup:a:first'), true, 'reverse order: middle before first');
        check(count(events, 'cleanup:a:middle'), 1, 'each old resource released exactly once');
        check(r.route, 'b', 'new route committed despite cleanup failure');
        check(r.view, b, 'new view committed despite cleanup failure');
        check(r.el.firstChild, b.el, 'new DOM mounted despite cleanup failure');
        check(b.el.getAttribute('data-value'), '2', 'new view update ran despite cleanup failure');
        check(b.sub, 1, 'new view subscribed despite cleanup failure');
        check(a.sub, 0, 'old view unsubscribed');
        check(events.includes('mount:b'), true, 'new page mounted');
        check(events.includes('update:b:2'), true, 'new page update ran');

        // The queue is not poisoned by a rejected call.
        await r.updateAsync('c', 3);

        check(r.route, 'c', 'next switch after cleanup failure completed');
        check(instances.c[0].sub, 1, 'next view subscribed');
        check(b.sub, 0, 'b unsubscribed when leaving it');
        check(count(events, 'cleanup:b'), 1, 'b resources released exactly once');
      } finally {
        teardown();
      }
    }

    // Scenario 2: old cleanup fails and the new view's update also fails ->
    // AggregateError with the update error first.
    {
      const events = [];
      const instances = {};
      const cleanupError = new Error('old cleanup exploded');
      const updateError = new Error('new update exploded');

      const A = makeView(events, instances, 'a', {
        prepare(data, scope) {
          scope.defer(async () => {
            events.push('cleanup:a');
            throw cleanupError;
          });
        },
      });
      const B = makeView(events, instances, 'b', {
        update() {
          throw updateError;
        },
      });

      const { r, teardown } = setup({ a: A, b: B });

      try {
        await r.updateAsync('a', 1);

        let error = null;

        try {
          await r.updateAsync('b', 2);
        } catch (caught) {
          error = caught;
        }

        const b = instances.b[0];

        check(error instanceof AggregateError, true, 'update + cleanup failure is aggregated');
        check(error.errors[0] === updateError, true, 'update error comes first');
        check(error.errors[1] === cleanupError, true, 'cleanup error comes second');
        check(r.route, 'b', 'route committed before failing update');
        check(r.view, b, 'view committed before failing update');
        check(r.el.firstChild, b.el, 'failed-update view stays mounted');
        check(b.sub, 1, 'failed-update view stays subscribed');
      } finally {
        teardown();
      }
    }
  },

  async same_route(check) {
    const events = [];
    const instances = {};
    const updateError = new Error('same-route update exploded');

    const A = makeView(events, instances, 'a', {
      prepare(data, scope) {
        scope.defer(() => events.push('cleanup:a'));
      },
      update(data) {
        if (data === 3) throw updateError;
        this.el.setAttribute('data-value', String(data));
      },
    });

    const { r, teardown } = setup({ a: A });

    try {
      await r.updateAsync('a', 1);

      const a = instances.a[0];

      check(r.view, a, 'initial async switch created the view');
      check(a.sub, 1, 'initial view subscribed once');

      await r.updateAsync('a', 2);

      check(r.view, a, 'same route reuses the active view instance');
      check(a === instances.a[0], true, 'same route did not construct another view');
      check(instances.a.length, 1, 'exactly one view instance exists');
      check(a.prepareCalls, 1, 'same route does not rerun prepare');
      check(a.leaveCalls, 0, 'same route does not run leave');
      check(a.sub, 1, 'same route keeps the subscription');
      check(r.route, 'a', 'same route keeps the route');
      check(r.el.firstChild, a.el, 'same route keeps the DOM root');
      check(a.el.getAttribute('data-value'), '2', 'same route update applied data');
      check(a.updateCalls.length, 2, 'same route called update once per switch');
      check(a.updateCalls[0], [1, 'a'], 'first update received data and route');
      check(a.updateCalls[1], [2, 'a'], 'second update received data and route');
      check(count(events, 'prepare:a:2'), 0, 'no prepare event for the reused view');
      check(count(events, 'leave:a'), 0, 'no leave event for the reused view');

      let error = null;
      try {
        await r.updateAsync('a', 3);
      } catch (caught) {
        error = caught;
      }

      check(error, updateError, 'same-route update failure propagates');
      check(r.view, a, 'view kept after same-route update failure');
      check(r.route, 'a', 'route kept after same-route update failure');
      check(r.el.firstChild, a.el, 'DOM kept after same-route update failure');
      check(a.sub, 1, 'subscription kept after same-route update failure');
      check(a.el.getAttribute('data-value'), '2', 'failed update did not corrupt data');

      teardown();
    } finally {
      // Nothing gated in this case.
    }
  },

  async dispose(check) {
    // Part 1: shared promise, queue closed, in-flight prepare converges.
    {
      const events = [];
      const instances = {};
      const prepareGate = deferred();

      const A = makeView(events, instances, 'a', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:a'));
        },
      });
      const B = makeView(events, instances, 'b', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:b'));
          return prepareGate.promise;
        },
      });
      const C = makeView(events, instances, 'c');

      const { container, r, teardown } = setup({ a: A, b: B, c: C });

      try {
        await r.updateAsync('a', 1);

        const a = instances.a[0];

        const pB = r.updateAsync('b', 2);
        const pC = r.updateAsync('c', 3);

        const d1 = r.dispose();
        const d2 = r.dispose();

        check(d1 === d2, true, 'dispose returns the same shared promise');
        check(d1 instanceof Promise, true, 'dispose returns a promise');

        let cError = null;
        try {
          await pC;
        } catch (caught) {
          cError = caught;
        }

        check(cError && cError.code, 'ROUTER_DISPOSED', 'queued update rejected with ROUTER_DISPOSED');
        check(instances.c, undefined, 'queued candidate never created');

        let disposeResolved = false;
        d1.then(() => {
          disposeResolved = true;
        });

        await tick();

        check(disposeResolved, false, 'dispose waits for the in-flight prepare');
        check(r.view, a, 'active view still present while prepare is in flight');
        check(a.sub, 1, 'active subscription still present while prepare is in flight');

        prepareGate.resolve();

        let bError = null;
        try {
          await pB;
        } catch (caught) {
          bError = caught;
        }

        check(bError && bError.code, 'ROUTER_DISPOSED', 'in-flight update stopped from committing rejects with ROUTER_DISPOSED');
        check(instances.b[0].sub, 0, 'prepared candidate never subscribed');
        check(events.includes('mount:b'), false, 'prepared candidate never mounted');

        await d1;

        check(disposeResolved, true, 'dispose resolved after the prepare hook ended');
        check(r.route, undefined, 'route cleared after dispose');
        check(r.view, undefined, 'view cleared after dispose');
        check(r.el.childNodes.length, 0, 'root has no active view after dispose');
        check(a.sub, 0, 'active view unsubscribed by dispose');
        check(count(events, 'cleanup:a'), 1, 'active resources released exactly once');
        check(count(events, 'cleanup:b'), 1, 'candidate resources released exactly once');

        // A later unmount converges on the same shutdown.
        unmount(container, r);
        await tick();

        check(count(events, 'cleanup:a'), 1, 'parent unmount does not release active resources twice');
        check(count(events, 'cleanup:b'), 1, 'parent unmount does not release candidate resources twice');
        check(r.dispose(), d1, 'dispose after unmount returns the same promise');
        check(r.route, undefined, 'route stays cleared after unmount');
        check(r.view, undefined, 'view stays cleared after unmount');

        let syncError = null;
        try {
          r.update('a', 1);
        } catch (caught) {
          syncError = caught;
        }

        check(syncError && syncError.code, 'ROUTER_DISPOSED', 'sync update rejected after dispose');

        let asyncError = null;
        try {
          await r.updateAsync('a', 1);
        } catch (caught) {
          asyncError = caught;
        }

        check(asyncError && asyncError.code, 'ROUTER_DISPOSED', 'async update rejected after dispose');

        teardown();
      } finally {
        prepareGate.resolve();
      }
    }

    // Part 2: dispose during an in-flight update of the active view. The
    // update keeps using its resources; cleanup runs only after it ends.
    {
      const events = [];
      const instances = {};
      const updateGate = deferred();

      const D = makeView(events, instances, 'd', {
        prepare(data, scope) {
          scope.defer(async () => {
            events.push('cleanup:d');
          });
        },
        update(data) {
          if (data === 2) {
            events.push('update:d:start');
            return updateGate.promise.then(() => events.push('update:d:done'));
          }
        },
      });

      const { container, r, teardown } = setup({ d: D });

      try {
        await r.updateAsync('d', 1);

        const d = instances.d[0];

        const pU = r.updateAsync('d', 2);

        check(events.includes('update:d:start'), true, 'in-flight update hook entered');
        check(events.includes('cleanup:d'), false, 'dispose did not release resources the update still uses');

        const disposal = r.dispose();

        let disposeResolved = false;
        disposal.then(() => {
          disposeResolved = true;
        });

        await tick();

        check(disposeResolved, false, 'dispose waits for the in-flight update');
        check(events.includes('cleanup:d'), false, 'cleanup still withheld while update waits');

        updateGate.resolve();

        let updateRejection = null;
        try {
          await pU;
        } catch (caught) {
          updateRejection = caught;
        }

        check(updateRejection && updateRejection.code, 'ROUTER_DISPOSED', 'in-flight same-route update rejects with ROUTER_DISPOSED when stopped');
        check(events.includes('update:d:done'), true, 'user update hook finished naturally');

        await disposal;

        check(events.indexOf('update:d:done') < events.indexOf('cleanup:d'), true, 'committed resources released after the update hook ended');
        check(count(events, 'cleanup:d'), 1, 'committed resources released exactly once');
        check(r.route, undefined, 'route cleared after update-time dispose');
        check(r.view, undefined, 'view cleared after update-time dispose');
        check(r.el.childNodes.length, 0, 'root empty after update-time dispose');
        check(d.sub, 0, 'update-time dispose unsubscribed the active view');

        unmount(container, r);
        await tick();

        check(count(events, 'cleanup:d'), 1, 'parent unmount after update-time dispose does not double-release');
        teardown();
      } finally {
        updateGate.resolve();
      }
    }

    // Part 3: dispose does not wait for an animated leave, but it still
    // releases both scopes and never mounts the candidate.
    {
      const events = [];
      const instances = {};
      const leaveGate = deferred();

      const E = makeView(events, instances, 'e', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:e'));
        },
        leave() {
          events.push('leave:e:start');
          return leaveGate.promise.then(() => events.push('leave:e:done'));
        },
      });
      const F = makeView(events, instances, 'f', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:f'));
        },
      });

      const { container, r, teardown } = setup({ e: E, f: F });

      try {
        await r.updateAsync('e', 1);

        const e = instances.e[0];
        const pF = r.updateAsync('f', 2);

        await tick();

        check(events.includes('leave:e:start'), true, 'animated leave started');

        const disposal = r.dispose();
        const pFSettled = pF.then(() => null, (caught) => caught);

        let disposeResolved = false;
        disposal.then(() => {
          disposeResolved = true;
        });

        await tick();

        check(disposeResolved, true, 'dispose resolves without waiting for animated leave');
        check(events.includes('leave:e:done'), false, 'leave animation was still pending when dispose resolved');
        check(events.includes('cleanup:e'), true, 'active scope released even with pending leave');
        check(events.includes('cleanup:f'), true, 'candidate scope released even with pending leave');
        check(count(events, 'cleanup:e'), 1, 'active resource released exactly once during leave-time dispose');
        check(count(events, 'cleanup:f'), 1, 'candidate resource released exactly once during leave-time dispose');
        check(r.el.childNodes.length, 0, 'active view removed by leave-time dispose');
        check(instances.f[0].sub, 0, 'candidate never subscribed');
        check(events.includes('mount:f'), false, 'candidate never mounted');

        leaveGate.resolve();

        const fError = await pFSettled;

        check(fError && fError.code, 'ROUTER_DISPOSED', 'switch interrupted by leave-time dispose rejects with ROUTER_DISPOSED');
        check(events.indexOf('cleanup:f') < events.indexOf('leave:e:done'), true, 'candidate cleanup already happened before leave finished');

        await disposal;

        check(r.route, undefined, 'route cleared after leave-time dispose');
        check(r.view, undefined, 'view cleared after leave-time dispose');

        unmount(container, r);
        await tick();

        check(count(events, 'cleanup:e'), 1, 'unmount after leave-time dispose does not release active resources twice');
        check(count(events, 'cleanup:f'), 1, 'unmount after leave-time dispose does not release candidate resources twice');
        check(r.dispose(), disposal, 'dispose after leave-time unmount is the same promise');
        teardown();
      } finally {
        leaveGate.resolve();
      }
    }

    // Part 4: parent unmount automatically starts the same shutdown and
    // leaves no unhandled rejection behind.
    {
      const events = [];
      const instances = {};
      let handler = null;

      const G = makeView(events, instances, 'g', {
        prepare(data, scope) {
          scope.defer(() => events.push('cleanup:g'));
        },
        update(data) {
          this.el.setAttribute('data-value', String(data));
        },
      });

      const { container, r, teardown } = setup({ g: G });

      try {
        await r.updateAsync('g', 1);

        const g = instances.g[0];

        const unhandled = [];
        handler = (reason) => unhandled.push(reason);
        process.on('unhandledRejection', handler);

        unmount(container, r);
        await tick();

        check(events.includes('cleanup:g'), true, 'parent unmount auto-triggered the shutdown');
        check(count(events, 'cleanup:g'), 1, 'parent unmount released resources exactly once');
        check(g.sub, 0, 'parent unmount unsubscribed the active view');
        check(r.route, undefined, 'parent unmount cleared the route');
        check(r.view, undefined, 'parent unmount cleared the view');
        check(r.el.childNodes.length, 0, 'parent unmount left no active content');
        check(unhandled.length, 0, 'parent-triggered shutdown left no unhandled rejection');

        const disposal = r.dispose();

        await disposal;
        await tick();

        check(count(events, 'cleanup:g'), 1, 'dispose after parent unmount does not release resources twice');
        check(r.dispose(), disposal, 'dispose after parent unmount is the shared promise');
        check(unhandled.length, 0, 'awaiting dispose after parent unmount leaves no rejection');

        teardown();
      } finally {
        if (handler) process.removeListener('unhandledRejection', handler);
      }
    }

    // Part 5: dispose aggregates only real cleanup failures.
    {
      const events = [];
      const instances = {};
      const cleanupError = new Error('dispose cleanup exploded');

      const H = makeView(events, instances, 'h', {
        prepare(data, scope) {
          scope.defer(async () => {
            events.push('cleanup:h');
            throw cleanupError;
          });
        },
      });

      const { container, r, teardown } = setup({ h: H });

      try {
        await r.updateAsync('h', 1);

        let error = null;
        try {
          await r.dispose();
        } catch (caught) {
          error = caught;
        }

        check(error instanceof AggregateError, true, 'dispose aggregates cleanup failures');
        check(error.errors.length, 1, 'dispose aggregate contains only cleanup failures');
        check(error.errors[0] === cleanupError, true, 'dispose aggregate contains the cleanup error');
        check(count(events, 'cleanup:h'), 1, 'dispose released the resource exactly once');
        check(r.route, undefined, 'route cleared even when cleanup failed');
        check(r.view, undefined, 'view cleared even when cleanup failed');
        check(r.el.childNodes.length, 0, 'root empty even when cleanup failed');
        check(instances.h[0].sub, 0, 'dispose unsubscribed the view even when cleanup failed');

        unmount(container, r);
        await tick();

        check(count(events, 'cleanup:h'), 1, 'unmount after failed dispose does not double-release');
        teardown();
      } finally {
        /* no gates */
      }
    }

    // Final mounted state after all disposal paths.
    const remaining = document.body.querySelectorAll('section').length;
    check(remaining, 0, 'no view elements left mounted after disposal scenarios');
    console.log('FINAL_MOUNT_STATE remaining_view_elements=' + remaining);
  },
};
