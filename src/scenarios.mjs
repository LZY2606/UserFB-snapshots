// Built-in synthetic scenarios. They are pure data describing steps; no
// downloaded code is ever executed. Each scenario exercises a distinct piece
// of fixture lifetime or cleanup behaviour.

export const SCENARIOS = [
  {
    id: 'normal',
    title: 'normal — b fails init, its dependent test is blocked, a is still torn down',
    defaults: { timeout_ms: 8000, max_attempts: 1 },
    fixtures: [
      {
        id: 'a',
        suite: 'S',
        deps: [],
        lifecycle: {
          init_steps: [{ sleep_ms: 40, note: 'a init' }],
          teardown_steps: [{ sleep_ms: 40, note: 'a teardown' }],
        },
      },
      {
        id: 'b',
        suite: 'S',
        deps: ['a'],
        lifecycle: {
          init_steps: [{ sleep_ms: 40 }, { fail: true, reason: 'b init exploded' }],
          teardown_steps: [{ sleep_ms: 40, note: 'b teardown must not run' }],
        },
      },
    ],
    tests: [
      {
        id: 't',
        suite: 'S',
        needs: ['a', 'b'],
        test_fixture: { lifecycle: { init_steps: [], teardown_steps: [] } },
        body_steps: [],
      },
    ],
  },
  {
    id: 'blocked-scope',
    title: 'blocked-scope — only tests that depend on the failed fixture are blocked',
    defaults: { timeout_ms: 8000, max_attempts: 1 },
    fixtures: [
      {
        id: 'ok',
        suite: 'A',
        deps: [],
        lifecycle: { init_steps: [{ sleep_ms: 25 }], teardown_steps: [{ sleep_ms: 25 }] },
      },
      {
        id: 'bad',
        suite: 'B',
        deps: [],
        lifecycle: { init_steps: [{ fail: true, reason: 'bad init failed' }], teardown_steps: [] },
      },
      {
        id: 'needs-bad',
        suite: 'B',
        deps: ['bad'],
        lifecycle: { init_steps: [{ sleep_ms: 25 }], teardown_steps: [{ sleep_ms: 25 }] },
      },
    ],
    tests: [
      {
        id: 't-ok',
        suite: 'A',
        needs: ['ok'],
        test_fixture: { lifecycle: { init_steps: [{ sleep_ms: 10 }], teardown_steps: [{ sleep_ms: 10 }] } },
        body_steps: [],
      },
      {
        id: 't-bad',
        suite: 'B',
        needs: ['needs-bad'],
        test_fixture: { lifecycle: { init_steps: [], teardown_steps: [] } },
        body_steps: [],
      },
      {
        id: 't-ok2',
        suite: 'A',
        needs: ['ok'],
        test_fixture: { lifecycle: { init_steps: [{ sleep_ms: 10 }], teardown_steps: [{ sleep_ms: 10 }] } },
        body_steps: [],
      },
    ],
  },
  {
    id: 'counterexample',
    title: 'counterexample — late success from t@1 must not change t@2',
    defaults: { timeout_ms: 5000, max_attempts: 3 },
    fixtures: [],
    tests: [
      {
        id: 't',
        suite: null,
        needs: [],
        // Attempt 1 times out mid-body. Its fixture init genuinely happened,
        // so it is torn down by the attempt's own child before it dies; the
        // late "pass" it emits after the deadline is history only. Attempt 2
        // gets a brand-new child and a brand-new test fixture, and passes.
        test_fixture: {
          lifecycle: {
            init_steps: [{ sleep_ms: 20, note: 'fresh test fixture init' }],
            teardown_steps: [{ sleep_ms: 20, note: 'attempt fixture cleanup' }],
          },
        },
        body_steps: [{ sleep_ms: 999999 }],
        timeout_ms: 1500,
        retry_plan: {
          1: { kind: 'timeout_with_late_success' },
          2: { kind: 'pass' },
        },
      },
    ],
  },
  {
    id: 'upstream-chain',
    title: 'upstream-chain — a chain whose tail fails still tears successful upstreams down in reverse',
    defaults: { timeout_ms: 8000, max_attempts: 1 },
    fixtures: [
      {
        id: 'a',
        suite: 'S',
        deps: [],
        lifecycle: { init_steps: [{ sleep_ms: 20, note: 'a init' }], teardown_steps: [{ sleep_ms: 20, note: 'a teardown' }] },
      },
      {
        id: 'b',
        suite: 'S',
        deps: ['a'],
        lifecycle: { init_steps: [{ sleep_ms: 20, note: 'b init' }], teardown_steps: [{ sleep_ms: 20, note: 'b teardown' }] },
      },
      {
        id: 'c',
        suite: 'S',
        deps: ['b'],
        lifecycle: { init_steps: [{ sleep_ms: 20 }, { fail: true, reason: 'c init failed' }], teardown_steps: [{ sleep_ms: 20, note: 'c teardown must not run' }] },
      },
      {
        id: 'd',
        suite: 'S',
        deps: ['c'],
        lifecycle: { init_steps: [{ sleep_ms: 20 }], teardown_steps: [{ sleep_ms: 20 }] },
      },
    ],
    tests: [
      {
        id: 't',
        suite: 'S',
        needs: ['d'],
        test_fixture: { lifecycle: { init_steps: [], teardown_steps: [] } },
        body_steps: [],
      },
    ],
  },
  {
    id: 'recovery',
    title: 'recovery — suite fixture survives until its last user ends',
    defaults: { timeout_ms: 8000, max_attempts: 1 },
    fixtures: [
      {
        id: 'a',
        suite: 'S',
        deps: [],
        lifecycle: { init_steps: [{ sleep_ms: 30 }], teardown_steps: [{ sleep_ms: 30 }] },
      },
      {
        id: 'b',
        suite: 'S',
        deps: ['a'],
        lifecycle: { init_steps: [{ sleep_ms: 30 }], teardown_steps: [{ sleep_ms: 30 }] },
      },
    ],
    tests: [
      {
        id: 't1',
        suite: 'S',
        needs: ['a'],
        test_fixture: { lifecycle: { init_steps: [], teardown_steps: [] } },
        body_steps: [{ sleep_ms: 20 }],
      },
      {
        id: 't2',
        suite: 'S',
        needs: ['a', 'b'],
        test_fixture: { lifecycle: { init_steps: [], teardown_steps: [] } },
        body_steps: [{ sleep_ms: 20 }],
      },
    ],
  },
  {
    id: 'crash',
    title: 'crash — a crashed attempt is finalized and retried in a fresh process',
    defaults: { timeout_ms: 8000, max_attempts: 2 },
    fixtures: [
      {
        id: 's',
        suite: 'S',
        deps: [],
        lifecycle: { init_steps: [{ sleep_ms: 20, note: 'suite fixture init' }], teardown_steps: [{ sleep_ms: 20, note: 'suite fixture teardown' }] },
      },
    ],
    tests: [
      {
        id: 't',
        suite: 'S',
        needs: ['s'],
        test_fixture: {
          lifecycle: { init_steps: [{ sleep_ms: 15, note: 'attempt fixture init' }], teardown_steps: [{ sleep_ms: 15 }] },
        },
        body_steps: [],
        retry_plan: {
          1: { kind: 'crash', exit_code: 9 },
          2: { kind: 'pass' },
        },
      },
    ],
  },
  {
    id: 'pause-point',
    title: 'pause-point — a real pause point in the middle of a body step',
    defaults: { timeout_ms: 8000, max_attempts: 1 },
    fixtures: [],
    tests: [
      {
        id: 't',
        suite: null,
        needs: [],
        test_fixture: { lifecycle: { init_steps: [], teardown_steps: [] } },
        // The second body step declares a pause point the child honours.
        body_steps: [{ sleep_ms: 20 }, { pause: true, note: 'paused at checkpoint' }, { sleep_ms: 20 }],
      },
    ],
  },
  {
    id: 'cancel-flow',
    title: 'cancel-flow — cancellation tears down everything it created',
    defaults: { timeout_ms: 8000, max_attempts: 2 },
    fixtures: [
      {
        id: 's',
        suite: 'S',
        deps: [],
        lifecycle: { init_steps: [{ sleep_ms: 25 }], teardown_steps: [{ sleep_ms: 25, note: 'suite cleanup after cancel' }] },
      },
    ],
    tests: [
      {
        id: 't',
        suite: 'S',
        needs: ['s'],
        test_fixture: {
          lifecycle: { init_steps: [{ sleep_ms: 20 }], teardown_steps: [{ sleep_ms: 20, note: 'test fixture cleanup after cancel' }] },
        },
        body_steps: [{ sleep_ms: 999999 }],
      },
    ],
  },
];

export function getScenario(id) {
  return SCENARIOS.find((s) => s.id === id) || null;
}
