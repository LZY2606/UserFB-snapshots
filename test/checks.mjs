// Real application checks required by task_support/run-checks.mjs.
// Three groups: normal, counterexample, recovery.  Each drives the actual
// engine/simulator (and, for one group, the real HTTP service) and asserts on
// observable outcomes rather than internal fields wherever possible.

import assert from 'node:assert/strict';
import os from 'node:os';
import path from 'node:path';
import {mkdtempSync} from 'node:fs';
import {PrintSession} from '../src/engine.js';
import {PrinterSimulator} from '../src/simulator.js';
import {OfficePrintApp} from '../src/app.js';

function tmpDataDir() {
  return mkdtempSync(path.join(os.tmpdir(), 'print-session-'));
}

// The simulator schedules its auto-ack through the event loop.  Tests that
// deliberately hold receipts (pause/disconnect) must not depend on timer order,
// so they run with autoAck off and deliver explicitly.
function noAutoAckApp() {
  const app = new OfficePrintApp({dataDir: tmpDataDir(), latencyMs: 0});
  const original = app.createSession.bind(app);
  app.createSession = (sheets, options = {}) => original(sheets, {...options, autoAck: false});
  return app;
}

// A deterministic harness: no wall-clock timing, receipts delivered explicitly.
function harness({sheets = ['s1', 's2', 's3'], latencyMs = 0} = {}) {
  const receipts = [];
  let session;
  const printer = new PrinterSimulator({
    latencyMs,
    autoAck: false, // tests deliver receipts explicitly, never by timer
    onReceipt: (receipt) => {
      receipts.push(receipt);
      if (session) session.receiveAck(receipt);
    },
  });
  session = new PrintSession({
    sheets,
    onAttemptSent: (attempt) => {
      printer.accept({
        attemptSeq: attempt.seq,
        sideKey: attempt.sideKey,
        pageId: attempt.pageId,
      });
    },
  });
  printer.sessionId = session.id;

  const deliver = () => {
    const result = printer.flushAll();
    return result;
  };
  return {session, printer, receipts, deliver};
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // -- 1. Paper order: fronts s1..sN, then flip, then backs in reverse.
      const {session, printer, receipts, deliver} = harness({sheets: ['s1', 's2', 's3']});
      const start = session.start();
      c.equal(start.sent, true, 'start sends the first front');
      c.equal(session.phase, 'printing-fronts', 'stays in front phase');
      c.equal(session.getAllSides().find((s) => s.state === 'sent').key, 's1/front',
        'first dispatched side is the first sheet front');
      deliver();
      c.equal(session.getSide('s1/front').state, 'confirmed', 'receipt confirms s1 front');
      c.equal(session.getSide('s2/front').state, 'sent', 'next front auto-sent');
      deliver();
      deliver(); // s2, s3 fronts
      c.equal(session.getSide('s3/front').state, 'confirmed', 'all fronts confirmed');
      c.equal(session.phase, 'await-flip', 'stops at the manual flip phase');
      c.equal(session.getSide('s3/back').state, 'pending', 'no back sent before flip');
      c.equal(printer.getPaperCounts().backs, 0, 'not a single back physically printed');
      c.equal(printer.getPaperCounts().fronts, 3, 'three fronts physically printed');

      // Attempting to send a back while awaiting flip is refused.
      const early = session.sendNext();
      c.equal(early.sent, false, 'cannot push a back before the operator flips');
      c.equal(early.reason, 'await-flip', 'refusal names the flip stage');

      // -- 2. Flip confirmation is required; backs follow reverse paper order.
      const flipped = session.confirmFlip();
      c.equal(flipped.flipped, true, 'flip confirmation accepted');
      c.equal(session.phase, 'printing-backs', 'enters back phase only after flip');
      const firstBack = session.getAllSides().find((s) => s.state === 'sent');
      c.equal(firstBack.key, 's3/back', 'backs start with the LAST sheet');
      c.equal(firstBack.pageId, 's3-back', 's3 back page id, not front');
      deliver();
      c.equal(session.getAllSides().find((s) => s.state === 'sent').key, 's2/back', 'then s2 back');
      deliver();
      c.equal(session.getAllSides().find((s) => s.state === 'sent').key, 's1/back', 'then s1 back');
      deliver();
      c.equal(session.phase, 'completed', 'session completes after all backs');
      c.equal(printer.getPaperCounts().backs, 3, 'three backs physically printed');

      const backOrder = session.attempts.filter((a) => a.side === 'back').map((a) => a.sheetId);
      c.equal(backOrder.join(','), 's3,s2,s1', 'physical back send order is reverse paper order');

      // -- 3. Sending and receipt are separate ledgers.
      c.equal(session.attempts.length, 6, 'six send attempts recorded');
      c.equal(session.getSummary().acknowledgedAttempts, 6, 'six receipts recorded');
      c.equal(receipts.length, 6, 'printer emitted one receipt per physical page');

      // -- 4. Duplicate replayed receipt must be rejected (does not advance).
      const dupBefore = session.getSummary().duplicateReceipts;
      printer.replayLastPage(); // extra physical page + duplicate receipt
      deliver();
      c.ok(session.getSummary().duplicateReceipts > dupBefore, 'duplicate receipt recorded as rejected');
      c.equal(session.phase, 'completed', 'duplicate does not restart or advance anything');
      c.equal(printer.getPaperCounts().duplicates, 1, 'printer counts the duplicate physical page');
      c.equal(session.getSummary().confirmedSides, 6, 'confirmed count unchanged by duplicate');

      // -- 5. The real HTTP service produces the same shape of ledger.
      const dir = tmpDataDir();
      const app = new OfficePrintApp({dataDir: dir, latencyMs: 0});
      try {
        const s = app.createSession(['p1', 'p2']);
        app.start(s.id);
        app.printerAction(s.id, 'flush');
        c.equal(s.getSide('p2/front').state, 'sent', 'http app sends p2 front after ack');
        app.printerAction(s.id, 'flush');
        c.equal(s.phase, 'await-flip', 'http app reaches flip stage');
        c.equal(app.getSessionBundle(s.id).printer.paper.backs, 0, 'http app: no backs pre-flip');
      } finally {
        app.store.enabled = false;
      }
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      // -- 1. Lost receipt at disconnect => uncertain, never auto-resent/success.
      const {session, printer} = harness({sheets: ['s1', 's2']});
      session.start();
      c.equal(session.getSide('s1/front').state, 'sent', 's1 front sent');
      c.equal(printer.getPaperCounts().total, 1, 'it physically printed');

      const lost = printer.linkDown();
      c.equal(lost.lostReceipts, 1, 'the pending receipt is lost with the link');

      const disc = session.disconnect();
      c.equal(disc.marked, 1, 'one sent-unacked side becomes uncertain');
      c.equal(session.getSide('s1/front').state, 'uncertain', 's1 front is uncertain, not confirmed');
      c.equal(session.getSummary().uncertainSides, 1, 'uncertainty is visible');

      // Reconnect must NOT resend or convert to success.
      const attemptsBefore = session.attempts.length;
      session.reconnect();
      printer.linkUp();
      c.equal(session.transport, 'connected', 'link is back');
      c.equal(session.getSide('s1/front').state, 'uncertain', 'still uncertain after reconnect');
      c.equal(session.attempts.length, attemptsBefore, 'reconnect did not create a new attempt');
      const resend = session.sendNext();
      c.equal(resend.sent, false, 'still refuses to send while uncertainty is unresolved');
      c.equal(resend.reason, 'uncertain-pending', 'refusal is explicit');
      c.equal(printer.getPaperCounts().total, 1, 'no extra paper was wasted');

      // -- 2. Duplicate receipt for an already acknowledged attempt is rejected.
      // Bring the session forward deterministically: operator says "printed".
      const print27 = session.resolveUncertain('s1/front', 'printed');
      c.equal(print27.resolved, true, 'operator resolves the uncertain side');
      c.equal(session.getSide('s1/front').state, 'confirmed', 'manual printed resolution confirms it');
      c.equal(session.attempts.find((a) => a.seq === 1).state, 'confirmed-manual',
        'attempt records operator resolution, distinct from a real receipt');
      // Now the lost receipt turns up late.
      const late = printer.lateReceipt(1);
      c.equal(late.issued, true, 'late receipt generated');
      c.equal(session.getSummary().rejectedReceipts > 0, true, 'late receipt is rejected');
      c.equal(session.getSide('s1/front').state, 'confirmed', 'late receipt cannot un-confirm the side');

      // The reprint of the next front already auto-dispatched when s1 was
      // resolved; its real receipt then finishes the fronts.
      const nextKey = session.getAllSides().find((s) => s.state === 'sent');
      c.ok(nextKey, 'a new front is dispatched');
      const seq2 = nextKey.attemptSeq;
      printer.flushAll();
      c.equal(session.getSide(nextKey.key).state, 'confirmed', 'its real receipt confirms it');
      c.equal(session.phase, 'await-flip', 'and fronts finish');
      const confirmedBeforeDup = session.getSummary().confirmedSides;
      printer.replayLastPage(); // duplicate receipt for attempt seq2, plus extra paper
      printer.flushAll();
      c.equal(session.getSummary().confirmedSides, confirmedBeforeDup,
        'duplicate receipt never skips or double-counts a side');
      c.equal(session.getSummary().rejectedReceipts >= 2, true, 'both rejected receipts are logged');

      // -- 3. Reconnect with a genuinely new attempt after "reprint".
      const s2 = harness({sheets: ['x1']});
      s2.session.start();
      s2.printer.linkDown();
      s2.session.disconnect();
      c.equal(s2.session.getSide('x1/front').state, 'uncertain', 'reprint scenario starts uncertain');
      s2.session.reconnect();
      s2.printer.linkUp();
      const reprint = s2.session.resolveUncertain('x1/front', 'reprint');
      c.equal(reprint.resolved, true, 'operator chose reprint');
      c.equal(s2.session.attempts.length, 2, 'reprint creates a NEW attempt');
      c.equal(s2.session.attempts[0].state, 'uncertain', 'old attempt stays uncertain history');
      c.equal(s2.session.getSide('x1/front').state, 'sent', 'new attempt is outstanding');
      c.equal(s2.printer.getPaperCounts().total, 2, 'printer physically printed twice');

      // Old attempt's receipt arriving now must not confirm the new attempt.
      const lateOld = s2.session.receiveAck({sessionId: s2.session.id, sideKey: 'x1/front', attemptSeq: 1});
      c.equal(lateOld.accepted, false, 'old attempt receipt rejected');
      c.equal(lateOld.reason, 'stale-attempt', 'rejection names staleness');
      c.equal(s2.session.getSide('x1/front').state, 'sent', 'new attempt still awaiting its own receipt');
      c.equal(s2.session.attempts.length, 2, 'stale receipt does not advance the queue');

      // Only the new attempt's receipt confirms.
      s2.printer.flushAll();
      c.equal(s2.session.getSide('x1/front').state, 'confirmed', 'new attempt receipt confirms');
      c.equal(s2.session.attempts[1].state, 'acked', 'new attempt acknowledged');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      // -- 1. Old receipt from attempt 1 must not confirm the current attempt 2.
      const {session, printer} = harness({sheets: ['s1', 's2']});
      session.start();
      c.equal(session.getSide('s1/front').attemptSeq, 1, 's1 front is attempt 1');
      // Lose it before any ack arrives.
      printer.linkDown();
      session.disconnect();
      c.equal(session.getSide('s1/front').state, 'uncertain', 'attempt 1 uncertain');
      session.reconnect();
      printer.linkUp();
      session.resolveUncertain('s1/front', 'reprint');
      c.equal(session.getSide('s1/front').attemptSeq, 2, 'current attempt is now 2');
      c.equal(session.getSide('s1/front').state, 'sent', 'attempt 2 outstanding');

      // Deliberately replay attempt 1's receipt.  It must be rejected, and the
      // queue must not advance to s2.
      const oldAck = session.receiveAck({sessionId: session.id, sideKey: 's1/front', attemptSeq: 1});
      c.equal(oldAck.accepted, false, 'old receipt cannot confirm attempt 2');
      c.equal(oldAck.reason, 'stale-attempt', 'rejection reason is stale-attempt');
      c.equal(session.getSide('s1/front').state, 'sent', 'attempt 2 still outstanding');
      c.equal(session.getSide('s2/front').state, 'pending', 'queue did not advance to s2');
      c.equal(printer.getPaperCounts().total, 2, 'two physical pages so far (attempt1 + reprint)');

      // Duplicate receipt for attempt 2 then real one: duplicate must not skip.
      const dup2a = session.receiveAck({sessionId: session.id, sideKey: 's1/front', attemptSeq: 2});
      c.equal(dup2a.accepted, true, 'first attempt-2 receipt accepted');
      c.equal(session.getSide('s1/front').state, 'confirmed', 's1 front confirmed');
      c.equal(session.getSide('s2/front').attemptSeq, 3, 'next front dispatched as attempt 3');
      const dup2b = session.receiveAck({sessionId: session.id, sideKey: 's1/front', attemptSeq: 2});
      c.equal(dup2b.accepted, false, 'second attempt-2 receipt is a duplicate');
      c.equal(dup2b.reason, 'duplicate', 'duplicate named');
      c.equal(session.getSide('s2/front').state, 'sent', 'duplicate did not confirm the next side');
      c.equal(session.getSide('s2/front').attemptSeq, 3, 'next side still its own attempt 3');

      // -- 2. Receipts are bound to the session and the side, not just a seq.
      const wrongSession = session.receiveAck({sessionId: 'other-session', sideKey: 's2/front', attemptSeq: 3});
      c.equal(wrongSession.accepted, false, 'receipt from another session rejected');
      c.equal(wrongSession.reason, 'session-mismatch', 'session binding enforced');
      c.equal(session.getSide('s2/front').state, 'sent', 'no advance from foreign receipt');
      const wrongSide = session.receiveAck({sessionId: session.id, sideKey: 's2/front', attemptSeq: 2});
      c.equal(wrongSide.accepted, false, 'receipt bound to another side rejected');
      c.equal(wrongSide.reason, 'side-mismatch', 'side binding enforced');
      c.equal(session.getSide('s2/front').state, 'sent', 'wrong-side receipt does not confirm s2');

      // -- 3. Cancel keeps confirmed and uncertain, drops only unsent.
      const s3 = harness({sheets: ['a', 'b', 'c']});
      s3.session.start(); // a/front sent
      s3.printer.linkDown();
      s3.session.disconnect(); // a/front -> uncertain
      const cancelResult = s3.session.cancel();
      c.equal(cancelResult.cancelled, true, 'cancel accepted');
      c.equal(s3.session.getSide('a/front').state, 'uncertain', 'uncertain record retained');
      c.equal(s3.session.getSide('b/front').state, 'dropped', 'unsent b front dropped');
      c.equal(s3.session.getSide('c/front').state, 'dropped', 'unsent c front dropped');
      c.equal(s3.session.getSide('a/back').state, 'dropped', 'unsent backs dropped too');
      c.equal(s3.session.getSide('b/back').state, 'dropped', 'unsent b back dropped');
      c.equal(s3.session.phase, 'cancelled', 'session cancelled');
      c.equal(s3.session.attempts.length, 1, 'no new attempts from cancel');
      c.equal(s3.session.getSide('a/front').confirmedAttemptSeq, null, 'uncertain not promoted to success');

      // A cancelled session refuses further sends.
      const afterCancel = s3.session.sendNext();
      c.equal(afterCancel.sent, false, 'cancelled session sends nothing');
      c.equal(afterCancel.reason, 'cancelled', 'reason is cancelled');

      // Cancelling while a send is outstanding must not delete it: it becomes
      // uncertain and remains visible.  (The harness delivers receipts only
      // explicitly, so the sent side is still waiting.)
      const s4 = harness({sheets: ['q1', 'q2']});
      s4.session.start();
      const cancel4 = s4.session.cancel();
      c.equal(cancel4.cancelled, true, 'cancel with an outstanding send accepted');
      c.equal(cancel4.uncertain.length, 1, 'outstanding side becomes uncertain');
      c.equal(cancel4.dropped.length, 3, 'the three never-sent sides are dropped');
      c.equal(s4.session.getSide('q1/front').state, 'uncertain', 'outstanding send is retained, not erased');
      c.equal(s4.session.attempts[0].state, 'uncertain', 'its attempt is retained as uncertain');
      c.equal(s4.printer.getPaperCounts().total, 1, 'the physical page is still counted');

      // -- 4. Reopening the page / restarting the server continues the session:
      //        persisted JSON round-trip keeps the ledger and marks in-flight
      //        sends uncertain instead of silently "acking" them.
      const dir = tmpDataDir();
      const app = new OfficePrintApp({dataDir: dir, latencyMs: 0});
      const created = app.createSession(['r1', 'r2']);
      app.start(created.id);
      app.printerAction(created.id, 'flush');
      c.equal(app.getSession(created.id).getSide('r2/front').state, 'sent',
        'second front is in flight before restart');
      c.equal(app.getSession(created.id).phase, 'printing-fronts', 'still printing fronts');

      // Simulate process restart: new app instance reading the same directory.
      app.store.enabled = false; // release the first writer; second instance re-enables on load
      const restarted = new OfficePrintApp({dataDir: dir, latencyMs: 0});
      const resumed = restarted.getSession(created.id);
      c.ok(resumed, 'session survives restart (page can be reopened)');
      c.equal(resumed.phase, 'printing-fronts', 'phase preserved');
      c.equal(resumed.transport, 'disconnected', 'restart begins disconnected');
      c.equal(resumed.getSide('r1/front').state, 'confirmed', 'confirmed side preserved');
      c.equal(resumed.getSide('r2/front').state, 'uncertain', 'in-flight side became uncertain, not success');
      c.equal(resumed.getSide('r2/front').confirmedAttemptSeq, null, 'uncertain side not marked confirmed');
      // Reconnect must not resend; operator decides.
      restarted.reconnect(created.id);
      c.equal(restarted.getSession(created.id).getSide('r2/front').state, 'uncertain',
        'reconnect alone does not resend or confirm');
      const refused = restarted.sendNext(created.id);
      c.equal(refused.sent, false, 'service refuses send while uncertainty remains');
      c.equal(refused.reason, 'uncertain-pending', 'explicit uncertainty block');
      restarted.store.enabled = false;
    },
  },
];

// Small guard so a missing assertion in any group is caught by the runner too.
export default checks;
