import {
  createSandbox,
  waitForDragDelay,
  waitForPromisesToResolve,
  waitForRequestAnimationFrame,
} from 'helper';

import Sortable from '../Sortable';

const sampleMarkup = `
  <ul class="Container">
    <li class="draggable-source" id="i1">one</li>
    <li class="draggable-source" id="i2">two</li>
    <li class="draggable-source" id="i3">three</li>
    <li class="draggable-source" id="i4">four</li>
    <li class="draggable-source" id="i5">five</li>
  </ul>
`;

const firstPointer = {identifier: 1, pageX: 0, pageY: 0};
const secondPointer = {identifier: 2, pageX: 0, pageY: 0};

describe('Sortable concurrent touch', () => {
  let sandbox;
  let sortable;
  let container;
  let items;

  function dispatchTouch(element, type, data) {
    const event = document.createEvent('Event');
    event.initEvent(type, true, true);

    Object.entries(data).forEach(([key, value]) => {
      Object.defineProperty(event, key, {value});
    });

    element.dispatchEvent(event);

    return event;
  }

  function touchStart(element, identifier, activeTouches = []) {
    const touch = {identifier, pageX: 0, pageY: 0};

    return dispatchTouch(element, 'touchstart', {
      touches: [touch, ...activeTouches],
      changedTouches: [touch],
    });
  }

  function touchMove(
    element,
    identifier,
    {pageX = 0, pageY = 0, activeTouches = []} = {},
  ) {
    const touch = {identifier, pageX, pageY};

    return dispatchTouch(element, 'touchmove', {
      touches: [touch, ...activeTouches],
      changedTouches: [touch],
    });
  }

  function touchEnd(element, identifier, activeTouches = []) {
    const touch = {identifier, pageX: 0, pageY: 0};

    return dispatchTouch(element, 'touchend', {
      touches: activeTouches,
      changedTouches: [touch],
    });
  }

  function visibleOrder() {
    return [...container.querySelectorAll('.draggable-source')]
      .filter((element) => element.style.display !== 'none')
      .map((element) => element.id);
  }

  beforeEach(() => {
    sandbox = createSandbox(sampleMarkup);
    container = sandbox.querySelector('.Container');
    items = [...sandbox.querySelectorAll('.draggable-source')];
    Object.defineProperty(document, 'elementFromPoint', {
      value: jest.fn(() => null),
      configurable: true,
      writable: true,
    });
    sortable = new Sortable(container, {
      draggable: '.draggable-source',
      delay: 0,
      distance: 0,
      concurrentTouch: true,
    });
  });

  afterEach(() => {
    sortable.destroy();
    sandbox.remove();
    delete document.elementFromPoint;
  });

  async function startConcurrentDrags() {
    touchStart(items[0], 1);
    waitForDragDelay();
    waitForRequestAnimationFrame();
    await waitForPromisesToResolve();

    touchStart(items[2], 2, [firstPointer]);
    waitForDragDelay();
    waitForRequestAnimationFrame();
    await waitForPromisesToResolve();

    return [...sortable.dragSessions.keys()];
  }

  it('computes independent drop positions while both sessions share a container', async () => {
    const sortedEvents = [];
    sortable.on('sortable:sorted', (event) => sortedEvents.push(event));

    const sessionIds = await startConcurrentDrags();

    // First finger sorts its source toward the end of the list
    jest.spyOn(document, 'elementFromPoint').mockImplementation(() => items[4]);
    touchMove(items[0], 1, {activeTouches: [secondPointer]});

    // Second finger sorts its source toward the start
    jest.spyOn(document, 'elementFromPoint').mockImplementation(() => items[0]);
    touchMove(items[2], 2);

    const firstSessionEvents = sortedEvents.filter(
      (event) => event.dragEvent.sessionId === sessionIds[0],
    );
    const secondSessionEvents = sortedEvents.filter(
      (event) => event.dragEvent.sessionId === sessionIds[1],
    );

    expect(firstSessionEvents.length).toBeGreaterThan(0);
    expect(secondSessionEvents.length).toBeGreaterThan(0);
    expect(sortable.dragSessions.size).toBe(2);

    // Each session kept its own source and original source
    const sessions = [...sortable.dragSessions.values()];
    expect(sessions[0].originalSource).toBe(items[0]);
    expect(sessions[1].originalSource).toBe(items[2]);
    expect(sessions[0].source).not.toBe(sessions[1].source);

    touchEnd(items[0], 1, [secondPointer]);
    touchEnd(items[2], 2);
  });

  it('commits DOM updates in the actual finger release order', async () => {
    const stopOrder = [];
    sortable.on('drag:stop', (event) => stopOrder.push(event.sessionId));
    sortable.on('drag:stopped', (event) =>
      stopOrder.push(`stopped:${event.sessionId}`),
    );

    const sessionIds = await startConcurrentDrags();

    // Release the second session first
    touchEnd(items[2], 2, [firstPointer]);

    // Only one session remains and its source is still being dragged
    expect(sortable.dragSessions.size).toBe(1);
    expect(sortable.dragSessions.has(sessionIds[1])).toBe(false);
    expect(sortable.dragSessions.has(sessionIds[0])).toBe(true);

    touchEnd(items[0], 1);

    expect(stopOrder).toStrictEqual([
      sessionIds[1],
      `stopped:${sessionIds[1]}`,
      sessionIds[0],
      `stopped:${sessionIds[0]}`,
    ]);

    // Every original source is restored and visible, no clones remain
    expect(sortable.dragSessions.size).toBe(0);
    items.forEach((item) => {
      expect(item.style.display).toBe('');
      expect(item.parentNode).toBe(container);
    });
    expect(visibleOrder()).toStrictEqual(['i1', 'i2', 'i3', 'i4', 'i5']);
  });

  it('survives the reverse release order', async () => {
    const sessionIds = await startConcurrentDrags();

    touchEnd(items[0], 1, [secondPointer]);
    expect(sortable.dragSessions.has(sessionIds[0])).toBe(false);
    expect(sortable.dragSessions.has(sessionIds[1])).toBe(true);

    touchEnd(items[2], 2);

    expect(sortable.dragSessions.size).toBe(0);
    expect(visibleOrder()).toStrictEqual(['i1', 'i2', 'i3', 'i4', 'i5']);
  });
});
