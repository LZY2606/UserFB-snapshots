import {
  createSandbox,
  clickMouse,
  waitForDragDelay,
  waitForPromisesToResolve,
  waitForRequestAnimationFrame,
} from 'helper';

import Draggable from '../Draggable';

const sampleMarkup = `
  <ul class="Container" id="ContainerA">
    <li class="draggable-source" id="A1">A1</li>
    <li class="draggable-source" id="A2">A2</li>
  </ul>
  <ul class="Container" id="ContainerB">
    <li class="draggable-source" id="B1">B1</li>
    <li class="draggable-source" id="B2">B2</li>
  </ul>
`;

const firstPointer = {identifier: 1, pageX: 0, pageY: 0};
const secondPointer = {identifier: 2, pageX: 0, pageY: 0};

describe('Draggable concurrent touch', () => {
  let sandbox;
  let containers;
  let draggable;
  let itemA1;
  let itemB1;
  let containerA;
  let containerB;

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

  function recordEvents(instance) {
    const events = [];
    const types = [
      'drag:start',
      'drag:move',
      'drag:over:container',
      'drag:stop',
      'drag:stopped',
      'mirror:created',
    ];

    types.forEach((type) => {
      instance.on(type, (event) => {
        events.push({type, event});
      });
    });

    return events;
  }

  beforeEach(() => {
    sandbox = createSandbox(sampleMarkup);
    containers = sandbox.querySelectorAll('.Container');
    containerA = sandbox.querySelector('#ContainerA');
    containerB = sandbox.querySelector('#ContainerB');
    itemA1 = sandbox.querySelector('#A1');
    itemB1 = sandbox.querySelector('#B1');
    Object.defineProperty(document, 'elementFromPoint', {
      value: jest.fn(() => null),
      configurable: true,
      writable: true,
    });
    draggable = new Draggable(containers, {
      draggable: '.draggable-source',
      delay: 0,
      distance: 0,
      concurrentTouch: true,
    });
  });

  afterEach(() => {
    draggable.destroy();
    sandbox.remove();
    delete document.elementFromPoint;
  });

  async function startConcurrentDrags() {
    touchStart(itemA1, 1);
    waitForDragDelay();
    waitForRequestAnimationFrame();
    await waitForPromisesToResolve();

    touchStart(itemB1, 2, [firstPointer]);
    waitForDragDelay();
    waitForRequestAnimationFrame();
    await waitForPromisesToResolve();
  }

  it('runs two fully independent sessions with their own sources and mirrors', async () => {
    const events = recordEvents(draggable);

    await startConcurrentDrags();

    expect(draggable.dragSessions.size).toBe(2);
    expect(draggable.isDragging()).toBe(true);

    const sessions = [...draggable.dragSessions.values()];
    expect(sessions[0].originalSource).toBe(itemA1);
    expect(sessions[1].originalSource).toBe(itemB1);
    expect(sessions[0].source).not.toBe(sessions[1].source);
    expect(sessions[0].mirror).not.toBe(sessions[1].mirror);
    expect(sessions[0].mirror).toBeInstanceOf(HTMLElement);
    expect(sessions[1].mirror).toBeInstanceOf(HTMLElement);
    expect(document.querySelectorAll('.draggable-mirror')).toHaveLength(2);

    const startEvents = events.filter(({type}) => type === 'drag:start');
    expect(startEvents).toHaveLength(2);
    expect(startEvents[0].event.sessionId).not.toBe(
      startEvents[1].event.sessionId,
    );

    // Mirror events carry the same stable session id as their drag session
    const mirrorEvents = events.filter(({type}) => type === 'mirror:created');
    expect(mirrorEvents).toHaveLength(2);
    expect(mirrorEvents[0].event.sessionId).toBe(
      startEvents[0].event.sessionId,
    );
    expect(mirrorEvents[1].event.sessionId).toBe(
      startEvents[1].event.sessionId,
    );
    expect(mirrorEvents[0].event.mirror).not.toBe(mirrorEvents[1].event.mirror);

    touchEnd(itemA1, 1, [secondPointer]);
    touchEnd(itemB1, 2);
  });

  it('attributes every public event to the session that produced it', async () => {
    const events = recordEvents(draggable);

    await startConcurrentDrags();

    jest
      .spyOn(document, 'elementFromPoint')
      .mockImplementation(() => containerB);

    const moveCountBefore = events.filter(
      ({type}) => type === 'drag:move',
    ).length;

    touchMove(itemA1, 1, {
      activeTouches: [secondPointer],
    });
    touchMove(itemB1, 2);

    const sessionIds = [...draggable.dragSessions.keys()];

    // Only the two newest move events correspond to the explicit touch moves
    const moveEvents = events
      .filter(({type}) => type === 'drag:move')
      .slice(moveCountBefore);
    expect(moveEvents).toHaveLength(2);
    expect(moveEvents[0].event.sessionId).toBe(sessionIds[0]);
    expect(moveEvents[0].event.originalSource).toBe(itemA1);
    expect(moveEvents[1].event.sessionId).toBe(sessionIds[1]);
    expect(moveEvents[1].event.originalSource).toBe(itemB1);

    const overContainerEvents = events.filter(
      ({type}) => type === 'drag:over:container',
    );
    overContainerEvents.forEach(({event}) => {
      expect(event.sessionId).toStrictEqual(expect.any(String));
      expect(sessionIds).toContain(event.sessionId);
    });

    touchEnd(itemA1, 1, [secondPointer]);
    touchEnd(itemB1, 2);

    const stopEvents = events.filter(({type}) => type === 'drag:stop');
    const stoppedEvents = events.filter(({type}) => type === 'drag:stopped');

    expect(stopEvents.map(({event}) => event.sessionId)).toStrictEqual(
      sessionIds,
    );
    expect(stoppedEvents.map(({event}) => event.sessionId)).toStrictEqual(
      sessionIds,
    );
  });

  it('releases one finger without ending the other session', async () => {
    await startConcurrentDrags();

    const remainingSession = [...draggable.dragSessions.values()][1];

    touchEnd(itemA1, 1, [secondPointer]);

    expect(draggable.dragSessions.size).toBe(1);
    expect(draggable.isDragging()).toBe(true);
    expect([...draggable.dragSessions.values()][0]).toBe(remainingSession);
    expect(document.querySelectorAll('.draggable-mirror')).toHaveLength(1);
    expect(document.body.classList.contains('draggable--is-dragging')).toBe(
      true,
    );

    touchEnd(itemB1, 2);

    expect(draggable.dragSessions.size).toBe(0);
    expect(draggable.isDragging()).toBe(false);
    expect(document.body.classList.contains('draggable--is-dragging')).toBe(
      false,
    );
    expect(document.querySelectorAll('.draggable-mirror')).toHaveLength(0);
  });

  it('supports ending the two sessions in either order', async () => {
    await startConcurrentDrags();
    const sessionIds = [...draggable.dragSessions.keys()];

    touchEnd(itemB1, 2, [firstPointer]);
    touchEnd(itemA1, 1);

    expect(draggable.dragSessions.size).toBe(0);
    expect(sessionIds).toHaveLength(2);

    // Fresh run with the reverse release order
    await startConcurrentDrags();
    const reversedIds = [...draggable.dragSessions.keys()];

    touchEnd(itemA1, 1, [secondPointer]);
    touchEnd(itemB1, 2);

    expect(draggable.dragSessions.size).toBe(0);
    expect(reversedIds).toHaveLength(2);
    expect(reversedIds).not.toStrictEqual(sessionIds);
  });

  it('refuses a second grab of an occupied source without faking a mirror', async () => {
    const events = recordEvents(draggable);

    touchStart(itemA1, 1);
    waitForDragDelay();
    waitForRequestAnimationFrame();
    await waitForPromisesToResolve();

    // Second finger on the same occupied source must be rejected
    touchStart(itemA1, 2, [firstPointer]);
    waitForDragDelay();

    expect(events.filter(({type}) => type === 'drag:start')).toHaveLength(1);
    expect(draggable.dragSessions.size).toBe(1);
    expect(document.querySelectorAll('.draggable-mirror')).toHaveLength(1);

    // Moving the rejected finger must not produce additional events
    const moveCountBefore = events.filter(
      ({type}) => type === 'drag:move',
    ).length;

    touchMove(itemA1, 2, {
      activeTouches: [firstPointer],
    });

    expect(events.filter(({type}) => type === 'drag:move')).toHaveLength(
      moveCountBefore,
    );

    touchEnd(itemA1, 1);
  });

  it('only cancels the session whose container gets destroyed in a callback', async () => {
    await startConcurrentDrags();

    const [firstSession, secondSession] = draggable.dragSessions.values();

    draggable.on('drag:move', (event) => {
      if (event.sessionId === firstSession.sessionId) {
        draggable.removeContainer(containerA);
      }
    });

    touchMove(itemA1, 1, {
      activeTouches: [secondPointer],
    });

    // First session is canceled, second session keeps running
    expect(draggable.dragSessions.has(firstSession.sessionId)).toBe(false);
    expect(draggable.dragSessions.has(secondSession.sessionId)).toBe(true);
    expect(draggable.isDragging()).toBe(true);

    // The surviving session still owns its original source and mirror
    expect(secondSession.originalSource.style.display).toBe('none');
    expect(secondSession.mirror.parentNode).not.toBeNull();

    touchEnd(itemB1, 2);
    expect(draggable.dragSessions.size).toBe(0);
  });

  it('only cancels the affected session when a callback detaches a container', async () => {
    await startConcurrentDrags();

    const [firstSession, secondSession] = draggable.dragSessions.values();

    draggable.on('drag:move', (event) => {
      if (event.sessionId === firstSession.sessionId) {
        containerA.remove();
      }
    });

    touchMove(itemA1, 1, {
      activeTouches: [secondPointer],
    });

    expect(draggable.dragSessions.has(firstSession.sessionId)).toBe(false);
    expect(draggable.dragSessions.has(secondSession.sessionId)).toBe(true);
    expect(draggable.isDragging()).toBe(true);

    // The surviving session is fully functional: its own move still fires
    const moveHandler = jest.fn();
    draggable.on('drag:move', moveHandler);
    touchMove(itemB1, 2);
    expect(moveHandler).toHaveBeenCalledTimes(1);
    expect(moveHandler.mock.calls[0][0].sessionId).toBe(
      secondSession.sessionId,
    );

    touchEnd(itemB1, 2);
    expect(draggable.dragSessions.size).toBe(0);
  });

  it('cancels every remaining session when the draggable instance is destroyed', async () => {
    await startConcurrentDrags();

    const originalSources = [itemA1, itemB1];

    draggable.destroy();

    expect(draggable.dragSessions.size).toBe(0);
    expect(document.querySelectorAll('.draggable-mirror')).toHaveLength(0);
    originalSources.forEach((source) => {
      expect(source.style.display).toBe('');
      expect(source.parentNode).not.toBeNull();
    });
  });

  it('resolves over-container from the element below another sessions mirror', async () => {
    await startConcurrentDrags();

    const mirror = [...draggable.dragSessions.values()][0].mirror;
    const callResults = [mirror, containerB];
    let callCount = 0;

    jest
      .spyOn(document, 'elementFromPoint')
      .mockImplementation(() => callResults[callCount++]);

    const overHandler = jest.fn();
    draggable.on('drag:over:container', overHandler);

    touchMove(itemA1, 1, {
      activeTouches: [secondPointer],
    });

    expect(overHandler).toHaveBeenCalled();
    expect(overHandler.mock.calls[0][0].overContainer).toBe(containerB);
    expect(mirror.style.visibility).toBe('');

    touchEnd(itemA1, 1, [secondPointer]);
    touchEnd(itemB1, 2);
  });

  it('keeps mouse driven events without a session id', () => {
    const mouseInstance = new Draggable(containers, {
      draggable: '.draggable-source',
      delay: 0,
      exclude: {sensors: [Draggable.Sensors.TouchSensor]},
    });

    const events = [];
    mouseInstance.on('drag:start', (event) => events.push(event));

    clickMouse(itemA1);
    waitForDragDelay();

    expect(events[0].sessionId).toBeNull();

    mouseInstance.destroy();
  });
});
