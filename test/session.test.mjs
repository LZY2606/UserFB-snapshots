import {Browser} from '../task_support/browser.mjs';
import {scenario} from '../task_support/check.mjs';

const HOST = 'https://host.example';
const CHILD = 'https://child.example';

const countPackets = (browser, predicate) => browser.sent.filter(predicate);
const handshakesTo = (browser, frame) => countPackets(browser,
  p => p.frame === frame && p.direction === 'child' && p.event.data
    && p.event.data.postmate === 'handshake');
const repliesToParent = (browser, frame) => countPackets(browser,
  p => p.frame === frame && p.direction === 'parent' && p.event.data
    && p.event.data.postmate === 'handshake-reply');

const pendingValue = async (api, browser, property) => {
  const promise = api.get(property);
  await browser.flush();
  return promise;
};

const startParent = (browser, url, model) => new browser.parentModule.Postmate({
  container: browser.container,
  url,
  model,
});

const notReady = (error) => {
  if (error && error.code === 'POSTMATE_NOT_READY') return true;
  throw error;
};

scenario('ordinary', async (check) => {
  const browser = await new Browser().init();
  const ready = startParent(browser, CHILD + '/view', {greeting: 'parent', tag: 'from-parent'});
  const frame = browser.frames[0];

  // Before the first load there is no session, so a forged reply cannot make
  // the connection ready.
  browser.blank(frame, CHILD);
  browser.enqueue(frame, 'parent', {
    postmate: 'handshake-reply',
    type: browser.parentModule.messageType,
    session: 1,
  }, HOST);
  let settled = false;
  ready.then(() => { settled = true; });
  await browser.flush();
  await new Promise(resolve => setImmediate(resolve));
  check.equal(settled, false);

  let value = 42;
  const childModel = {
    value: () => value,
    set: (next) => { value = next; },
    greeting: 'child',
  };
  const child = await browser.child(frame, childModel);
  browser.load(frame);
  await browser.flush();

  const api = await ready;
  await child.ready;
  check.equal(typeof api.get, 'function');
  check.equal(typeof api.call, 'function');
  check.equal(typeof api.on, 'function');

  check.equal(await pendingValue(api, browser, 'value'), 42);
  // Parent defaults overwrite the child's own model keys, as before.
  check.equal(await pendingValue(api, browser, 'greeting'), 'parent');
  check.equal(await pendingValue(api, browser, 'tag'), 'from-parent');

  api.call('set', 7);
  check.equal(await pendingValue(api, browser, 'value'), 7);

  let observed = 0;
  let payload;
  api.on('changed', (data) => { observed += 1; payload = data; });
  const childApi = await child.ready;
  childApi.emit('changed', 11);
  await browser.flush();
  check.equal(observed, 1);
  check.equal(payload, 11);
  childApi.emit('changed', 12);
  await browser.flush();
  check.equal(observed, 2);

  // Public surface of the existing Postmate export stays intact.
  check.equal(browser.parentModule.messageType, 'application/x-postmate-v1+json');
  check.equal(browser.parentModule.maxHandshakeRequests, 5);
  check.equal(typeof browser.parentModule.Postmate, 'function');
  check.equal(typeof browser.parentModule.Postmate.Model, 'function');
  check.equal(typeof browser.parentModule.Postmate.Promise, 'function');
});

scenario('sibling', async (check) => {
  const browser = await new Browser().init();
  const ready = startParent(browser, CHILD + '/view', {greeting: 'parent'});
  const frame = browser.frames[0];
  browser.blank(frame, CHILD);

  // A same-origin sibling iframe that never completed a handshake.
  const sibling = browser.document.createElement('iframe');
  browser.container.appendChild(sibling);
  browser.blank(sibling, CHILD);

  // First load starts session 1 but no child model is installed yet.
  browser.load(frame);
  await browser.flush();

  // A forged reply from the sibling carrying the live session number must not
  // complete the parent's handshake.
  browser.enqueue(sibling, 'parent', {
    postmate: 'handshake-reply',
    type: browser.parentModule.messageType,
    session: 1,
  }, HOST);
  let settled = false;
  ready.then(() => { settled = true; });
  await browser.flush();
  await new Promise(resolve => setImmediate(resolve));
  check.equal(settled, false);

  // Now install a genuine child document and complete session 2.
  let release;
  const shared = new Promise((resolve) => { release = resolve; });
  const childModel = {value: () => 'real', deferred: () => shared};
  const child = await browser.child(frame, childModel);
  browser.load(frame);
  await browser.flush();
  const api = await ready;
  await child.ready;
  check.equal(await pendingValue(api, browser, 'value'), 'real');

  // A sibling reply with the correct uid and session still cannot satisfy a
  // get: it is not the bound child window.
  const pending = api.get('value');
  const request = countPackets(browser, p => p.direction === 'child' && p.event.data
    && p.event.data.postmate === 'request' && p.event.data.property === 'value').pop();
  browser.enqueue(sibling, 'parent', {
    postmate: 'reply',
    type: browser.parentModule.messageType,
    session: request.event.data.session,
    uid: request.event.data.uid,
    value: 'fake',
  }, HOST);
  await browser.flush();
  check.equal(await pending, 'real');

  // A sibling emit with the live session cannot trigger callbacks.
  const observed = [];
  api.on('changed', (data) => observed.push(data));
  browser.enqueue(sibling, 'parent', {
    postmate: 'emit',
    type: browser.parentModule.messageType,
    session: request.event.data.session,
    value: {name: 'changed', data: 'fake'},
  }, HOST);
  await browser.flush();
  check.equal(observed.length, 0);
  const childApi = await child.ready;
  childApi.emit('changed', 'real-event');
  await browser.flush();
  check.equal(observed.length, 1);
  check.equal(observed[0], 'real-event');

  // A handshake from a window that is not this document's parent is ignored,
  // even with matching origin/session/model.
  const repliesBefore = repliesToParent(browser, frame).length;
  browser.deliver({
    target: frame.documentWindow,
    event: {
      data: {
        postmate: 'handshake',
        type: browser.parentModule.messageType,
        session: request.event.data.session,
        model: {injected: 'sibling'},
      },
      origin: HOST,
      source: sibling.parentProxy,
    },
  });
  await browser.flush();
  check.equal(childModel.injected, undefined);
  check.equal(repliesToParent(browser, frame).length, repliesBefore);

  // A request from a non-parent window is ignored, so no reply is produced.
  browser.deliver({
    target: frame.documentWindow,
    event: {
      data: {
        postmate: 'request',
        type: browser.parentModule.messageType,
        session: request.event.data.session,
        property: 'value',
        uid: 4242,
      },
      origin: HOST,
      source: sibling.parentProxy,
    },
  });
  await browser.flush();
  check.equal(countPackets(browser, p => p.event.data && p.event.data.uid === 4242).length, 0);
});

scenario('navigation', async (check) => {
  const browser = await new Browser().init();
  const ready = startParent(browser, CHILD + '/view', {greeting: 'parent', tag: 'from-parent'});
  const frame = browser.frames[0];

  const stalled = new Promise(() => {});
  const childA = await browser.child(frame, {value: () => 42, stalled: () => stalled, greeting: 'child-a'});
  browser.load(frame);
  await browser.flush();
  const api = await ready;
  await childA.ready;
  const originalApi = api;
  check.equal(await pendingValue(api, browser, 'value'), 42);
  // Parent defaults still overwrite the child's own model keys.
  check.equal(await pendingValue(api, browser, 'greeting'), 'parent');

  // A get outstanding when the document navigates is rejected synchronously.
  const pending = api.get('stalled');
  const pendingRejected = check.rejects(pending, (error) => {
    check.ok(error instanceof Error);
    check.equal(error.code, 'POSTMATE_SESSION_REPLACED');
    return true;
  });

  // The child page navigates itself to another path on the same origin. The
  // WindowProxy stays the same object; only the document session changes.
  const childB = await browser.child(frame, {value: () => 7, path: () => '/other', greeting: 'child-b'});
  browser.load(frame);
  await pendingRejected;
  await browser.flush();

  check.equal(api, originalApi);
  check.equal(await pendingValue(api, browser, 'value'), 7);
  check.equal(await pendingValue(api, browser, 'path'), '/other');
  // The new document inherits the same parent defaults.
  check.equal(await pendingValue(api, browser, 'greeting'), 'parent');
  check.equal(await pendingValue(api, browser, 'tag'), 'from-parent');
  api.call('set', 1);
  check.equal(await pendingValue(api, browser, 'value'), 7);

  // Emits from the previous document's API do not reach the new session.
  const events = [];
  api.on('changed', (data) => events.push(data));
  const oldChildApi = await childA.ready;
  oldChildApi.emit('changed', 'old');
  await browser.flush();
  check.equal(events.length, 0);
  const newChildApi = await childB.ready;
  newChildApi.emit('changed', 'new');
  await browser.flush();
  check.equal(events.length, 1);
  check.equal(events[0], 'new');

  // Navigating to a different origin leaves the connection unready and never
  // forwards operations to the new document.
  const childC = await browser.child(frame, {value: () => 99}, 'https://other.example');
  browser.load(frame);
  await browser.flush();
  check.equal(await api.get('value').then(() => 'unexpected', (error) => error.code),
    'POSTMATE_NOT_READY');
  check.throws(() => api.call('value', 'x'), notReady);
  check.equal(countPackets(browser, p => p.direction === 'child' && p.event.data
    && (p.event.data.postmate === 'request' || p.event.data.postmate === 'call')
    && p.event.data.session === 3).length, 0);

  // Even a reply from the foreign origin carrying the live generation is
  // rejected: the connection is bound to the original URL origin.
  browser.enqueue(frame, 'parent', {
    postmate: 'handshake-reply',
    type: browser.parentModule.messageType,
    session: 3,
  }, HOST);
  await browser.flush();
  await check.rejects(api.get('value'), notReady);

  // Returning to the original origin recovers using the same ParentAPI.
  const childD = await browser.child(frame, {value: () => 21});
  browser.load(frame);
  await browser.flush();
  check.equal(await pendingValue(api, browser, 'value'), 21);
  const childDApi = await childD.ready;
  const recovered = [];
  api.on('recovered', (data) => recovered.push(data));
  childDApi.emit('recovered', 'ok');
  await browser.flush();
  check.equal(recovered.length, 1);
});

scenario('async-result', async (check) => {
  const browser = await new Browser().init();
  const ready = startParent(browser, CHILD + '/view', {greeting: 'parent'});
  const frame = browser.frames[0];

  const resolvers = [];
  const model = {
    value: () => 1,
    deferred: () => new Promise((resolve) => { resolvers.push(resolve); }),
    record: (data) => { model.calls.push(data); },
    calls: [],
  };
  const child = await browser.child(frame, model);
  browser.load(frame);
  await browser.flush();
  const api = await ready;
  const oldChildApi = await child.ready;

  const oldGet = api.get('deferred');
  const oldRejected = check.rejects(oldGet, (error) => {
    check.equal(error.code, 'POSTMATE_SESSION_REPLACED');
    return true;
  });

  // A second load on the same document starts session 2 and replaces session 1.
  browser.load(frame);
  await oldRejected;
  await browser.flush();

  const newGet = api.get('deferred');
  await browser.flush();
  check.equal(resolvers.length, 2);

  // The old model function keeps running; resolving it must not feed the new
  // session's pending get.
  resolvers[0]('stale');
  await browser.flush();
  let newSettled = false;
  newGet.then(() => { newSettled = true; }).catch(() => {});
  await new Promise(resolve => setImmediate(resolve));
  check.equal(newSettled, false);

  resolvers[1]('fresh');
  await browser.flush();
  check.equal(await newGet, 'fresh');

  // The stale result was neither re-stamped with the new session nor sent
  // back as an old-session reply; it was simply discarded.
  const staleReplies = countPackets(browser, p => p.direction === 'parent' && p.event.data
    && p.event.data.postmate === 'reply'
    && (p.event.data.value === 'stale' || p.event.data.session === 1));
  check.equal(staleReplies.length, 0);

  // A delayed call from the old session cannot run in the new one.
  browser.deliver({
    target: frame.documentWindow,
    event: {
      data: {
        postmate: 'call',
        type: browser.parentModule.messageType,
        session: 1,
        property: 'record',
        data: 'stale-call',
      },
      origin: HOST,
      source: frame.parentProxy,
    },
  });
  await browser.flush();
  check.equal(model.calls.length, 0);
  api.call('record', 'fresh-call');
  await browser.flush();
  check.equal(model.calls.length, 1);
  check.equal(model.calls[0], 'fresh-call');

  // An emit produced by the old session's ChildAPI is suppressed; an emit
  // stamped with the new session is delivered once.
  const events = [];
  api.on('changed', (data) => events.push(data));
  oldChildApi.emit('changed', 'stale-emit');
  await browser.flush();
  check.equal(events.length, 0);
  const newChildApi = new browser.parentModule.ChildAPI({
    model,
    parent: frame.parentProxy,
    parentOrigin: HOST,
    child: frame.documentWindow,
    sessionId: 2,
    state: {established: true, sessionId: 2, destroyed: false},
  });
  newChildApi.emit('changed', 'fresh-emit');
  await browser.flush();
  check.equal(events.length, 1);
  check.equal(events[0], 'fresh-emit');
});

scenario('handshake-repeat', async (check) => {
  const browser = await new Browser().init();
  const ready = startParent(browser, CHILD + '/view', {greeting: 'parent'});
  const frame = browser.frames[0];
  const childModel = {value: () => 5, greeting: 'child'};
  const childA = await browser.child(frame, childModel);

  // Retries before the first reply all reuse the same generation.
  browser.load(frame);
  browser.retry();
  browser.retry();
  browser.retry();
  await browser.flush();
  const api = await ready;
  await childA.ready;
  const firstRound = handshakesTo(browser, frame);
  check.ok(firstRound.length >= 2);
  const generations = new Set(firstRound.map(p => p.event.data.session));
  check.equal(generations.size, 1);
  check.equal([...generations][0], 1);
  check.equal(await pendingValue(api, browser, 'value'), 5);
  check.equal(await pendingValue(api, browser, 'greeting'), 'parent');

  // Re-sending the same round's handshake: the child replies only. It must not
  // merge the parent model again nor install another request listener.
  childModel.greeting = 'locally-changed';
  const listenersBefore = frame.documentWindow.listenerCount('message');
  const repliesBefore = repliesToParent(browser, frame).length;
  const saved = firstRound[0];
  browser.deliver({
    target: frame.documentWindow,
    event: {
      data: {...saved.event.data},
      origin: HOST,
      source: frame.parentProxy,
    },
  });
  await browser.flush();
  check.equal(childModel.greeting, 'locally-changed');
  check.equal(frame.documentWindow.listenerCount('message'), listenersBefore);
  check.equal(repliesToParent(browser, frame).length, repliesBefore + 1);

  // A new load starts generation 2. While it handshakes, operations fail
  // immediately and are never queued for the new page.
  const modelB = {value: () => 9, marker: () => 'second'};
  const childB = await browser.child(frame, modelB);
  browser.load(frame);
  await check.rejects(api.get('value'), notReady);
  check.throws(() => api.call('value', 1), notReady);
  check.equal(countPackets(browser, p => p.direction === 'child' && p.event.data
    && (p.event.data.postmate === 'request' || p.event.data.postmate === 'call')
    && p.event.data.session === 2).length, 0);

  // A late reply from the previous generation cannot revive the connection.
  browser.deliver({
    target: browser.host,
    event: {
      data: {
        postmate: 'handshake-reply',
        type: browser.parentModule.messageType,
        session: 1,
      },
      origin: CHILD,
      source: frame.contentWindow,
    },
  });
  await check.rejects(api.get('value'), notReady);

  await browser.flush();
  check.equal(await pendingValue(api, browser, 'value'), 9);
  const secondRound = handshakesTo(browser, frame).filter(p => p.event.data.session === 2);
  check.ok(secondRound.length >= 1);

  // A delayed handshake from generation 1 arriving at the child after
  // generation 2 is active must not downgrade the established session.
  const repliesBeforeStale = repliesToParent(browser, frame).length;
  browser.deliver({
    target: frame.documentWindow,
    event: {
      data: {
        postmate: 'handshake',
        type: browser.parentModule.messageType,
        session: 1,
        model: {greeting: 'stale'},
      },
      origin: HOST,
      source: frame.parentProxy,
    },
  });
  await browser.flush();
  check.equal(modelB.greeting, 'parent');
  check.equal(repliesToParent(browser, frame).length, repliesBeforeStale);
  check.equal(await pendingValue(api, browser, 'marker'), 'second');
});

scenario('destroy', async (check) => {
  const browser = await new Browser().init();

  // Two live connections; only the destroyed one may stop working.
  const readyA = startParent(browser, 'https://one.example/view', {});
  const frameA = browser.frames[0];
  const stalled = new Promise(() => {});
  const childA = await browser.child(frameA, {value: () => 111, stalled: () => stalled}, 'https://one.example');
  browser.load(frameA);
  await browser.flush();
  const apiA = await readyA;
  await childA.ready;

  const readyB = startParent(browser, 'https://two.example/view', {});
  const frameB = browser.frames[1];
  const childB = await browser.child(frameB, {value: () => 222}, 'https://two.example');
  browser.load(frameB);
  await browser.flush();
  const apiB = await readyB;
  await childB.ready;

  check.equal(await pendingValue(apiA, browser, 'value'), 111);
  check.equal(await pendingValue(apiB, browser, 'value'), 222);

  const pending = apiA.get('stalled');
  const pendingRejected = check.rejects(pending, (error) => {
    check.ok(error instanceof Error);
    check.equal(error.code, 'POSTMATE_DESTROYED');
    return true;
  });
  const hostListenersBefore = browser.host.listenerCount('message');
  const loadListenersBefore = frameA.listenerCount('load');

  apiA.destroy();
  await pendingRejected;
  check.equal(frameA.removed, true);
  check.equal(browser.host.listenerCount('message'), hostListenersBefore - 2);
  check.equal(frameA.listenerCount('load'), loadListenersBefore - 1);

  await check.rejects(apiA.get('value'), (error) => {
    check.equal(error.code, 'POSTMATE_DESTROYED');
    return true;
  });
  check.throws(() => apiA.call('value', 1), (error) => {
    check.equal(error.code, 'POSTMATE_DESTROYED');
    return true;
  });

  // Idempotent: a second destroy is a no-op.
  check.doesNotThrow(() => apiA.destroy());
  check.equal(frameA.removed, true);
  check.equal(browser.host.listenerCount('message'), hostListenersBefore - 2);

  // Load events are no longer observed by the destroyed instance.
  const handshakesBefore = handshakesTo(browser, frameA).length;
  browser.load(frameA);
  await browser.flush();
  check.equal(handshakesTo(browser, frameA).length, handshakesBefore);
  check.equal(frameA.listenerCount('load'), 0);

  // The other connection still works.
  check.equal(await pendingValue(apiB, browser, 'value'), 222);
  const eventsB = [];
  apiB.on('still-alive', (data) => eventsB.push(data));
  const childApiB = await childB.ready;
  childApiB.emit('still-alive', 'yes');
  await browser.flush();
  check.equal(eventsB.length, 1);

  // A destroyed instance also drops an active retry timer and reply listener.
  const readyC = startParent(browser, 'https://three.example/view', {});
  const frameC = browser.frames[2];
  const childC = await browser.child(frameC, {value: () => 333}, 'https://three.example');
  browser.load(frameC);
  await browser.flush();
  const apiC = await readyC;
  await childC.ready;
  browser.load(frameC);
  check.equal(handshakesTo(browser, frameC).length, 2);
  apiC.destroy();
  const afterDestroy = handshakesTo(browser, frameC).length;
  browser.retry();
  browser.retry();
  await browser.flush();
  check.equal(handshakesTo(browser, frameC).length, afterDestroy);
  browser.load(frameC);
  await browser.flush();
  check.equal(handshakesTo(browser, frameC).length, afterDestroy);
  await check.rejects(apiC.get('value'), (error) => {
    check.equal(error.code, 'POSTMATE_DESTROYED');
    return true;
  });

  // Destroying C did not disturb B.
  check.equal(await pendingValue(apiB, browser, 'value'), 222);
});
