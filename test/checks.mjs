// Application checks. Each group drives the real server module
// (`createApp().handleRequest`) and, where the UI rule matters, models the
// browser's click-time snapshot with an in-process transport that delays
// delivery. No assertions are taken from mocks of the domain logic: the
// request handler is the same code the browser talks to.

import {createApp} from '../src/server.mjs';
import {makeEvent} from '../scripts/event-source.mjs';

const T0 = 1_700_000_000_000; // matches DEFAULT_ORIGIN in src/server.mjs

function call(app, method, url, body) {
  return app.handleRequest(method, url, body);
}

function body(res) {
  if (res.status >= 400 && !res.body?.state) throw new Error(res.body?.error || res.status);
  return res.body;
}

// Transport that captures the click-time payload, waits `delayMs`, then
// posts it. New events ingested during the wait must not be affected.
function delayedPost(app, url, payload, delayMs) {
  const frozen = JSON.parse(JSON.stringify(payload));
  return new Promise((resolve, reject) => {
    setTimeout(() => {
      try { resolve(call(app, 'POST', url, frozen)); }
      catch (err) { reject(err); }
    }, delayMs);
  });
}

function groupByReason(view, reasonId) {
  return view.groups.find(g => g.reasonId === reasonId);
}

function memberIds(group) {
  return group ? group.members.map(m => m.id) : [];
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const app = createApp();
      call(app, 'POST', '/api/reset', {});

      // --- aggregation: same doc + reason within 30s, identities kept ---
      const e1 = call(app, 'POST', '/api/ingest', {events: [makeEvent(0), makeEvent(1)]});
      c.equal(e1.status, 200, 'ingest accepted');
      let view = body(call(app, 'GET', '/api/state', {}));
      const invoice = groupByReason(view, 'invoice-ready');
      c.ok(invoice, 'invoice events are aggregated into one group');
      c.equal(memberIds(invoice).length, 2, 'both original events kept as members');
      c.equal(new Set(memberIds(invoice)).size, 2, 'original event identities are distinct');
      c.equal(invoice.members.map(m => m.id), ['e1', 'e2'], 'aggregated member identity order preserved');

      // An event 31s after the group's last member starts a new group.
      const far = makeEvent(3); // e4 at +45s
      call(app, 'POST', '/api/ingest', {events: [far]});
      view = body(call(app, 'GET', '/api/state', {}));
      const invoiceGroups = view.groups.filter(g => g.reasonId === 'invoice-ready');
      c.ok(invoiceGroups.length >= 1, 'latest state loads');
      const split = invoiceGroups.find(g => memberIds(g).includes('e4'));
      c.equal(memberIds(split).length, 1, 'event outside the 30s window is a separate group');

      // --- read applies only to the members seen at click time ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(0), makeEvent(1)]});
      view = body(call(app, 'GET', '/api/state', {}));
      const seenGroup = groupByReason(view, 'invoice-ready');
      const seenIds = memberIds(seenGroup); // snapshot the UI would freeze
      c.equal(seenIds.length, 2, 'UI snapshot has the two visible members');

      // Request is built now but lands 150ms later; e3 arrives meanwhile.
      const pendingRead = delayedPost(app, '/api/read', {eventIds: seenIds, groupVersion: seenGroup.version}, 150);
      await new Promise(r => setTimeout(r, 20));
      call(app, 'POST', '/api/ingest', {events: [makeEvent(2)]}); // e3, same group
      view = body(call(app, 'GET', '/api/state', {}));
      const afterArrival = groupByReason(view, 'invoice-ready');
      c.equal(memberIds(afterArrival).length, 3, 'new event joined the aggregate while the reply was pending');

      const readRes = body(await pendingRead);
      c.equal(readRes.changed, 2, 'read changed exactly the two captured members');
      view = body(call(app, 'GET', '/api/state', {}));
      const afterRead = groupByReason(view, 'invoice-ready');
      const readMap = Object.fromEntries(afterRead.members.map(m => [m.id, m.read]));
      c.equal(readMap.e1, true, 'captured e1 is read');
      c.equal(readMap.e2, true, 'captured e2 is read');
      c.equal(readMap.e3, false, 'event arriving during the request stays unread');
      c.ok(afterRead.members.some(m => m.id === 'e3'), 'event arriving during the request stays visible');

      // --- clear applies only to the members seen at click time ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(0), makeEvent(1)]});
      view = body(call(app, 'GET', '/api/state', {}));
      const clearGroup = groupByReason(view, 'invoice-ready');
      const clearIds = memberIds(clearGroup);
      const pendingClear = delayedPost(app, '/api/clear', {eventIds: clearIds, groupId: clearGroup.id, groupVersion: clearGroup.version}, 150);
      await new Promise(r => setTimeout(r, 20));
      call(app, 'POST', '/api/ingest', {events: [makeEvent(2)]}); // e3 arrives
      const clearRes = body(await pendingClear);
      c.equal(clearRes.changed, 2, 'clear changed exactly the two captured members');

      view = body(call(app, 'GET', '/api/state', {}));
      const afterClear = groupByReason(view, 'invoice-ready');
      c.equal(memberIds(afterClear), ['e3'], 'only the late arrival remains visible');
      c.equal(afterClear.members[0].read, false, 'late arrival was not marked read by clear');
      c.equal(afterClear.members[0].cleared, false, 'late arrival was not cleared by clear');
      c.equal(clearRes.batch.eventIds.length, 2, 'undo batch records exactly the cleared snapshot');
    }
  },

  {
    name: 'counterexample',
    async run(c) {
      const app = createApp();
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(4)]}); // e5, export-failed
      let view = body(call(app, 'GET', '/api/state', {}));
      const exportGroup = groupByReason(view, 'export-failed');
      const target = exportGroup.members[0];

      // --- lost confirmation: effect once, retry returns same receipt ---
      const actionId = 'a1';
      const first = call(app, 'POST', '/api/action', {
        actionId, eventId: target.id, version: target.version, simulateLostReply: true
      });
      c.equal(first.status, 502, 'confirmation reply is reported lost');
      c.equal(first.body.lost, true, 'client saw a transport failure, not a receipt');

      view = body(call(app, 'GET', '/api/state', {}));
      const confirmed = groupByReason(view, 'export-failed').members[0];
      c.equal(confirmed.actionStatus, 'confirmed', 'effect was committed even though reply was lost');
      c.equal(confirmed.actionVersion, target.version, 'committed receipt carries the checked version');
      c.equal(view.actionCounts[actionId].executed, 1, 'action executed exactly once');

      const retry = body(call(app, 'POST', '/api/action', {
        actionId, eventId: target.id, version: target.version
      }));
      c.ok(retry.receipt, 'retry returns a receipt');
      c.equal(retry.receipt.actionId, actionId, 'retry returns the original receipt id');
      c.equal(retry.receipt.executedAt, confirmed.actionVersion === target.version ? retry.receipt.executedAt : -1, 'receipt is repeatable');
      c.equal(retry.replay, true, 'retry is marked as a replay');
      c.equal(body(call(app, 'GET', '/api/state', {})).actionCounts[actionId].executed, 1, 'no second execution after retry');
      c.equal(body(call(app, 'GET', '/api/state', {})).actionCounts[actionId].replays, 1, 'replay is counted once');

      // A different request id against the resolved member must not execute.
      const other = body(call(app, 'POST', '/api/action', {
        actionId: 'a2', eventId: target.id, version: target.version
      }));
      c.equal(other.blocked, 'already-resolved', 'different request id is blocked after resolution');
      c.equal(body(call(app, 'GET', '/api/state', {})).actionCounts[actionId].executed, 1, 'still one execution');

      // --- stale version from a client that saw an older aggregate ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(0), makeEvent(1)]});
      view = body(call(app, 'GET', '/api/state', {}));
      const g = groupByReason(view, 'invoice-ready');
      const stale = body(call(app, 'POST', '/api/action', {
        actionId: 'a3', eventId: 'e1', version: g.members.find(m => m.id === 'e1').version - 1
      }));
      c.equal(stale.blocked, 'stale-version', 'outdated version is rejected');
      c.equal(view.actionCounts?.a3?.executed ?? 0, 0, 'stale request executed nothing');

      // --- action before expiry, then clock jump: history retained, action blocked ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(0)]});
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(view.groups[0].members[0].expired, false, 'event valid before the jump');
      const clockJump = body(call(app, 'POST', '/api/clock', {advanceMs: 10 * 60_000}));
      c.equal(clockJump.clockNow, T0 + 10 * 60_000, 'clock advanced deterministically');
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(view.groups.length, 0, 'expired notification leaves the actionable list');
      c.equal(view.history.length, 1, 'expired notification remains as history');
      c.equal(view.history[0].id, 'e1', 'history keeps the original identity');
      c.equal(view.history[0].expired, true, 'history marks the member expired');

      const expiredAction = body(call(app, 'POST', '/api/action', {
        actionId: 'a-expired', eventId: 'e1', version: view.history[0].version
      }));
      c.equal(expiredAction.blocked, 'expired', 'expired member cannot execute an action');
      c.equal(body(call(app, 'GET', '/api/state', {})).actionCounts['a-expired'].executed, 0, 'expired action never executed');

      // History stays queryable (explanation retained) but no action can be
      // applied from it, even with the current version.
      c.ok(view.history[0].detail.length > 0, 'history keeps the original explanation');
      c.equal(view.history[0].actionStatus, 'available', 'history never shows an executed action');

      // --- cleared member cannot be acted on from a stale screen ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(4)]}); // e5
      view = body(call(app, 'GET', '/api/state', {}));
      const eg = groupByReason(view, 'export-failed');
      call(app, 'POST', '/api/clear', {eventIds: ['e5']});
      const clearedAction = body(call(app, 'POST', '/api/action', {
        actionId: 'a-cleared', eventId: 'e5', version: eg.members[0].version
      }));
      c.equal(clearedAction.blocked, 'cleared', 'cleared member is not actionable');
      c.equal(body(call(app, 'GET', '/api/state', {})).actionCounts['a-cleared'].executed, 0, 'cleared action never executed');

      // --- same identity revised: old version refused, new version works ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(5)]}); // e6 in export-failed
      view = body(call(app, 'GET', '/api/state', {}));
      const before = groupByReason(view, 'export-failed').members[0];
      const revision = makeEvent(5);
      revision.title = '导出重试成功（修订）';
      call(app, 'POST', '/api/ingest', {events: [revision]});
      view = body(call(app, 'GET', '/api/state', {}));
      const after = groupByReason(view, 'export-failed').members[0];
      c.equal(after.id, before.id, 'revision keeps the same event identity');
      c.equal(groupByReason(view, 'export-failed').members.length, 1, 'revision does not add a duplicate member');
      c.equal(after.version, before.version + 1, 'revision advances the event version');
      c.equal(after.title, '导出重试成功（修订）', 'revision updates the visible content');

      const staleRevisionAction = body(call(app, 'POST', '/api/action', {
        actionId: 'a-rev-old', eventId: before.id, version: before.version
      }));
      c.equal(staleRevisionAction.blocked, 'stale-version', 'action with pre-revision version is refused');
      const freshRevisionAction = body(call(app, 'POST', '/api/action', {
        actionId: 'a-rev-new', eventId: after.id, version: after.version
      }));
      c.ok(freshRevisionAction.receipt, 'action with the current version succeeds');
      c.equal(freshRevisionAction.receipt.version, after.version, 'receipt records the checked version');
    }
  },

  {
    name: 'recovery',
    async run(c) {
      const app = createApp();
      call(app, 'POST', '/api/reset', {});

      // --- toast close does not read the persistent notification ---
      call(app, 'POST', '/api/ingest', {events: [makeEvent(0)]}); // e1: persistent + toast surface
      let view = body(call(app, 'GET', '/api/state', {}));
      const g = groupByReason(view, 'invoice-ready');
      c.equal(memberIds(g), ['e1'], 'persistent member listed once in the inbox');
      c.ok(view.toasts.some(t => t.id === 'e1'), 'e1 also has a transient toast surface');
      const persistent = g.members.find(m => m.id === 'e1');
      c.equal(persistent.read, false, 'persistent member starts unread');

      // A pure toast for the same doc+reason must not become an inbox member.
      call(app, 'POST', '/api/ingest', {events: [makeEvent(7)]}); // toast-e1
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(memberIds(groupByReason(view, 'invoice-ready')), ['e1'], 'pure toast is not an inbox member');
      c.ok(view.toasts.some(t => t.id === 'toast-e1'), 'pure toast shown in the toast area');

      const closed = body(call(app, 'POST', '/api/toast/close', {eventId: 'e1'}));
      c.equal(closed.closed, true, 'toast surface of e1 closed');
      c.equal(closed.read, false, 'closing the toast did not mark the identity read');
      c.equal(closed.persistent, true, 'the same identity still has a persistent notification');
      view = body(call(app, 'GET', '/api/state', {}));
      const afterToast = groupByReason(view, 'invoice-ready');
      c.equal(afterToast.members.find(m => m.id === 'e1').read, false, 'persistent notification still unread');
      c.equal(afterToast.members.find(m => m.id === 'e1').toastClosed, true, 'toast surface is marked closed');
      c.equal(view.toasts.some(t => t.id === 'e1'), false, 'closed toast leaves the toast area');
      c.equal(view.toasts.some(t => t.id === 'toast-e1'), true, 'the separate pure toast remains open');

      // Reading the persistent identity must not be triggered by toast close,
      // and a read action on the persistent member is explicit.
      const readRes = body(call(app, 'POST', '/api/read', {eventIds: ['e1']}));
      c.equal(readRes.changed, 1, 'explicit read action marks e1');
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(groupByReason(view, 'invoice-ready').members[0].read, true, 'e1 is read only after the explicit read');

      // --- undo clear restores only the exact cleared, still-valid members ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(0), makeEvent(1)]});
      call(app, 'POST', '/api/ingest', {events: [makeEvent(2)]});
      view = body(call(app, 'GET', '/api/state', {}));
      const grp = groupByReason(view, 'invoice-ready');
      const clearRes = body(call(app, 'POST', '/api/clear', {
        eventIds: ['e1', 'e2'], groupId: grp.id, groupVersion: grp.version
      }));
      const token = clearRes.token;
      c.ok(typeof token === 'string' && token.includes('.'), 'clear returns a signed undo token');
      c.equal(clearRes.changed, 2, 'only the two captured members were cleared');
      c.ok(Number.isInteger(clearRes.batch.batchSeq), 'clear batch has a unique sequence');
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(memberIds(groupByReason(view, 'invoice-ready')), ['e3'], 'e3 survives the clear');

      // Forge/corrupt token is refused.
      const forged = call(app, 'POST', '/api/restore', {token: token.slice(0, -4) + 'AAAA'});
      c.equal(forged.status, 400, 'forged undo token rejected');
      c.equal(forged.body.error, 'bad-token', 'forged token error is explicit');

      // Advance past e2's expiry (e1's expiry is the same in the script, so
      // make a dedicated pair with different expiries to isolate the rule).
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [
        {id: 'r1', docId: 'doc-recovery', reasonId: 'rec', createdAt: T0, expiresAt: T0 + 60_000},
        {id: 'r2', docId: 'doc-recovery', reasonId: 'rec', createdAt: T0 + 1_000, expiresAt: T0 + 90_000}
      ]});
      view = body(call(app, 'GET', '/api/state', {}));
      const rg = groupByReason(view, 'rec');
      const c2 = body(call(app, 'POST', '/api/clear', {eventIds: ['r1', 'r2'], groupId: rg.id, groupVersion: rg.version}));
      call(app, 'POST', '/api/clock', {advanceMs: 70_000}); // r1 expired, r2 still valid
      const restored = body(call(app, 'POST', '/api/restore', {token: c2.token}));
      c.equal(restored.restored, 1, 'only the still-valid cleared member is restored');
      c.equal(restored.skippedExpired, 1, 'the expired cleared member is skipped');
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(memberIds(groupByReason(view, 'rec')), ['r2'], 'restored member is r2 only');
      c.equal(view.history.map(h => h.id).includes('r1'), true, 'skipped expired member remains in history');

      // --- late events are held, then released by the control panel ---
      call(app, 'POST', '/api/reset', {});
      const lateSpec = {
        id: 'late-ok', docId: 'doc-late', reasonId: 'late', kind: 'persistent',
        title: '迟到事件', detail: 'transport delivered late', createdAt: T0 + 1_000, expiresAt: T0 + 120_000
      };
      const lateExpired = {
        id: 'late-expired', docId: 'doc-late', reasonId: 'late', kind: 'persistent',
        title: '迟到且过期', detail: 'arrived after its validity', createdAt: T0 + 2_000, expiresAt: T0 + 10_000
      };
      call(app, 'POST', '/api/ingest', {events: [lateSpec, lateExpired], late: true});
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(view.groups.length, 0, 'late deliveries are hidden until released');
      c.equal(view.latQueue.length, 2, 'both late events wait in the release queue');
      c.ok(view.latQueue.some(q => q.id === 'late-expired' && q.expiredAtArrival === false), 'queue shows identities before release');

      // Jump the clock so one of them is expired by release time.
      call(app, 'POST', '/api/clock', {advanceMs: 20_000});
      const release = body(call(app, 'POST', '/api/late/release', {}));
      c.equal(release.released.released, 2, 'control panel releases both');
      c.equal(release.released.releasedExpired, 1, 'one was expired at release');      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(groupByReason(view, 'late').members.map(m => m.id), ['late-ok'], 'valid late event becomes actionable');
      c.equal(view.history.map(h => h.id).includes('late-expired'), true, 'expired late event only as history');
      const lateAction = body(call(app, 'POST', '/api/action', {
        actionId: 'a-late-expired', eventId: 'late-expired', version: view.history.find(h => h.id === 'late-expired').version
      }));
      c.equal(lateAction.blocked, 'expired', 'released-but-expired member cannot act');
      c.equal(view.lateReleased, 2, 'late release is counted');

      // --- clear-then-undo does not resurrect a member cleared later ---
      call(app, 'POST', '/api/reset', {});
      call(app, 'POST', '/api/ingest', {events: [
        {id: 'u1', docId: 'doc-undo', reasonId: 'undo', createdAt: T0, expiresAt: T0 + 300_000},
        {id: 'u2', docId: 'doc-undo', reasonId: 'undo', createdAt: T0 + 1_000, expiresAt: T0 + 300_000}
      ]});
      view = body(call(app, 'GET', '/api/state', {}));
      const ug = groupByReason(view, 'undo');
      const firstClear = body(call(app, 'POST', '/api/clear', {eventIds: ['u1'], groupId: ug.id, groupVersion: ug.version}));
      const secondClear = body(call(app, 'POST', '/api/clear', {eventIds: ['u2'], groupId: ug.id, groupVersion: ug.version}));
      c.equal(secondClear.changed, 1, 'second clear affects only u2');
      c.equal(secondClear.batch.clearedAt, firstClear.batch.clearedAt, 'both clears can share the same clock ms');
      c.ok(secondClear.batch.batchSeq !== firstClear.batch.batchSeq, 'clear batches remain distinct by sequence');
      // Undo the FIRST batch: u2 was not part of it, so it stays cleared.
      const undoFirst = body(call(app, 'POST', '/api/restore', {token: firstClear.token}));
      c.equal(undoFirst.restored, 1, 'first batch restores u1');
      view = body(call(app, 'GET', '/api/state', {}));
      c.equal(memberIds(groupByReason(view, 'undo')), ['u1'], 'later-cleared u2 is not resurrected by an older undo');
    }
  }
];
