import {
  createSandbox,
  waitForDragDelay,
  multiTouchStart,
  multiTouchMove,
  multiTouchRelease,
  DRAG_DELAY,
} from 'helper';

import TouchSensor from '..';

const sampleMarkup = `
  <ul>
    <li class="draggable" id="item-1">First item</li>
    <li class="draggable" id="item-2">Second item</li>
    <li class="draggable" id="item-3">
      Third item
      <span class="draggable draggable-child">Nested handle</span>
    </li>
  </ul>
`;

const firstPointer = {identifier: 1, pageX: 0, pageY: 0};
const secondPointer = {identifier: 2, pageX: 0, pageY: 0};

describe('TouchSensor concurrent touch', () => {
  let sandbox;
  let touchSensor;
  let containers;
  let firstItem;
  let secondItem;
  let thirdItem;
  let nestedItem;

  function setup(optionsParam = {}) {
    const options = {
      draggable: '.draggable',
      delay: 0,
      distance: 0,
      concurrentTouch: true,
      ...optionsParam,
    };

    sandbox = createSandbox(sampleMarkup);
    containers = sandbox.querySelectorAll('ul');
    firstItem = sandbox.querySelector('#item-1');
    secondItem = sandbox.querySelector('#item-2');
    thirdItem = sandbox.querySelector('#item-3');
    nestedItem = sandbox.querySelector('.draggable-child');
    touchSensor = new TouchSensor(containers, options);
    touchSensor.attach();
  }

  function teardown() {
    touchSensor.detach();
    sandbox.remove();
  }

  function sensorEvents() {
    const events = [];

    ['drag:start', 'drag:move', 'drag:stop'].forEach((type) => {
      document.addEventListener(type, (event) => {
        events.push({type, detail: event.detail});
      });
    });

    return events;
  }

  beforeEach(() => {
    setup();

    // jsdom does not implement elementFromPoint; default every hit test to the
    // second item. Individual tests can override it.
    Object.defineProperty(document, 'elementFromPoint', {
      value: jest.fn(() => secondItem),
      configurable: true,
      writable: true,
    });
  });

  afterEach(() => {
    delete document.elementFromPoint;
    teardown();
  });

  it('starts an independent session for every pointer with a stable session id', () => {
    const events = sensorEvents();

    multiTouchStart(firstItem, {identifier: 1});
    waitForDragDelay();
    multiTouchStart(secondItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    const startEvents = events.filter((event) => event.type === 'drag:start');

    expect(startEvents).toHaveLength(2);
    expect(startEvents[0].detail.sessionId).toStrictEqual(expect.any(String));
    expect(startEvents[1].detail.sessionId).toStrictEqual(expect.any(String));
    expect(startEvents[0].detail.sessionId).not.toBe(
      startEvents[1].detail.sessionId,
    );
    expect(startEvents[0].detail.originalSource).toBe(firstItem);
    expect(startEvents[1].detail.originalSource).toBe(secondItem);
    expect(touchSensor.touchSessions.size).toBe(2);

    multiTouchRelease(firstItem, {identifier: 1});
    multiTouchRelease(secondItem, {identifier: 2});
  });

  it('keeps one finger dragging when the other finger is released', () => {
    const events = sensorEvents();

    multiTouchStart(firstItem, {identifier: 1});
    waitForDragDelay();
    multiTouchStart(secondItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    const firstSessionId = events[0].detail.sessionId;
    const secondSessionId = events[1].detail.sessionId;

    multiTouchRelease(firstItem, {
      identifier: 1,
      activeTouches: [secondPointer],
    });

    expect(touchSensor.touchSessions.size).toBe(1);
    expect([...touchSensor.touchSessions.values()][0].sessionId).toBe(
      secondSessionId,
    );

    // The remaining finger still drives its own move and stop events
    multiTouchMove(secondItem, {identifier: 2, pageX: 12, pageY: 34});

    const moveEvents = events.filter((event) => event.type === 'drag:move');
    expect(moveEvents).toHaveLength(1);
    expect(moveEvents[0].detail.sessionId).toBe(secondSessionId);

    multiTouchRelease(secondItem, {identifier: 2, pageX: 12, pageY: 34});

    const stopEvents = events.filter((event) => event.type === 'drag:stop');
    expect(stopEvents).toHaveLength(2);
    expect(stopEvents[0].detail.sessionId).toBe(firstSessionId);
    expect(stopEvents[1].detail.sessionId).toBe(secondSessionId);
  });

  it('does not stop another session when a finger is canceled', () => {
    const events = sensorEvents();

    multiTouchStart(firstItem, {identifier: 1});
    waitForDragDelay();
    multiTouchStart(secondItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    multiTouchRelease(firstItem, {
      identifier: 1,
      type: 'touchcancel',
      activeTouches: [secondPointer],
    });

    expect(touchSensor.touchSessions.size).toBe(1);

    multiTouchMove(secondItem, {identifier: 2, pageX: 5, pageY: 5});
    multiTouchRelease(secondItem, {identifier: 2});

    const stopEvents = events.filter((event) => event.type === 'drag:stop');
    expect(stopEvents).toHaveLength(2);
    expect(stopEvents[0].detail.sessionId).toBe(events[0].detail.sessionId);
    expect(stopEvents[1].detail.sessionId).toBe(events[1].detail.sessionId);
  });

  it('supports releasing sessions in either order', () => {
    const events = sensorEvents();

    multiTouchStart(firstItem, {identifier: 1});
    waitForDragDelay();
    multiTouchStart(secondItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    const firstSessionId = events[0].detail.sessionId;
    const secondSessionId = events[1].detail.sessionId;

    // Second finger released first
    multiTouchRelease(secondItem, {
      identifier: 2,
      activeTouches: [firstPointer],
    });
    multiTouchRelease(firstItem, {identifier: 1});

    let stopEvents = events.filter((event) => event.type === 'drag:stop');
    expect(stopEvents.map((event) => event.detail.sessionId)).toStrictEqual([
      secondSessionId,
      firstSessionId,
    ]);

    // Run the reverse order with fresh sessions
    events.splice(0, events.length);

    multiTouchStart(firstItem, {identifier: 3});
    waitForDragDelay();
    multiTouchStart(secondItem, {
      identifier: 4,
      activeTouches: [{identifier: 3, pageX: 0, pageY: 0}],
    });
    waitForDragDelay();

    const thirdSessionId = events[0].detail.sessionId;
    const fourthSessionId = events[1].detail.sessionId;

    multiTouchRelease(firstItem, {
      identifier: 3,
      activeTouches: [{identifier: 4, pageX: 0, pageY: 0}],
    });
    multiTouchRelease(secondItem, {identifier: 4});

    stopEvents = events.filter((event) => event.type === 'drag:stop');
    expect(stopEvents.map((event) => event.detail.sessionId)).toStrictEqual([
      thirdSessionId,
      fourthSessionId,
    ]);
  });

  it('rejects a second grab of the same node without starting a drag', () => {
    const events = sensorEvents();

    multiTouchStart(firstItem, {identifier: 1});
    waitForDragDelay();
    multiTouchStart(firstItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    const startEvents = events.filter((event) => event.type === 'drag:start');
    expect(startEvents).toHaveLength(1);
    expect(touchSensor.touchSessions.size).toBe(1);

    multiTouchRelease(firstItem, {identifier: 1});
  });

  it('rejects grabbing a descendant of an occupied node', () => {
    const events = sensorEvents();

    multiTouchStart(thirdItem, {identifier: 1});
    waitForDragDelay();
    multiTouchStart(nestedItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    expect(events.filter((event) => event.type === 'drag:start')).toHaveLength(
      1,
    );
    expect(touchSensor.touchSessions.size).toBe(1);

    multiTouchRelease(thirdItem, {identifier: 1});
  });

  it('rejects grabbing an ancestor of an occupied node', () => {
    const events = sensorEvents();

    multiTouchStart(nestedItem, {identifier: 1});
    waitForDragDelay();

    // The first session owns the nested draggable; grabbing its ancestor
    // through another finger must be refused as well.
    multiTouchStart(thirdItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    expect(events.filter((event) => event.type === 'drag:start')).toHaveLength(
      1,
    );

    multiTouchRelease(nestedItem, {identifier: 1});
  });

  it('ignores mirrors of other sessions during hit testing', () => {
    multiTouchStart(firstItem, {identifier: 1});
    waitForDragDelay();

    const mirror = document.createElement('div');
    mirror.classList.add('draggable-mirror');
    document.body.appendChild(mirror);

    const sensorMoveEvents = [];
    const listener = (event) => sensorMoveEvents.push(event.detail);
    document.addEventListener('drag:move', listener);

    const elementFromPointCalls = [];
    const originalElementFromPoint = document.elementFromPoint;

    document.elementFromPoint = () => {
      elementFromPointCalls.push('called');

      // First lookup hits the mirror, after the sensor hides it the real
      // element underneath is returned.
      return elementFromPointCalls.length === 1 ? mirror : secondItem;
    };

    // Raw dispatch so the test harness does not stub elementFromPoint
    const event = document.createEvent('Event');
    event.initEvent('touchmove', true, true);
    const touch = {identifier: 1, pageX: 40, pageY: 60};
    Object.defineProperty(event, 'touches', {value: [touch]});
    Object.defineProperty(event, 'changedTouches', {value: [touch]});
    firstItem.dispatchEvent(event);

    document.removeEventListener('drag:move', listener);
    document.elementFromPoint = originalElementFromPoint;

    expect(sensorMoveEvents[0].target).toBe(secondItem);
    expect(mirror.style.visibility).toBe('');

    mirror.remove();
    multiTouchRelease(firstItem, {identifier: 1});
  });

  it('cleans up every session when the sensor is detached', () => {
    multiTouchStart(firstItem, {identifier: 1});
    waitForDragDelay();
    multiTouchStart(secondItem, {identifier: 2, activeTouches: [firstPointer]});
    waitForDragDelay();

    expect(touchSensor.touchSessions.size).toBe(2);

    touchSensor.detach();

    expect(touchSensor.touchSessions.size).toBe(0);
  });

  describe('with delay', () => {
    beforeEach(() => {
      teardown();
      setup({delay: DRAG_DELAY});
    });

    it('starts both sessions after their own independent delays', () => {
      const events = sensorEvents();

      multiTouchStart(firstItem, {identifier: 1});
      multiTouchStart(secondItem, {
        identifier: 2,
        activeTouches: [firstPointer],
      });

      // Neither session has passed the delay yet
      expect(
        events.filter((event) => event.type === 'drag:start'),
      ).toHaveLength(0);
      expect(touchSensor.touchSessions.size).toBe(2);

      waitForDragDelay();

      const startEvents = events.filter((event) => event.type === 'drag:start');
      expect(startEvents).toHaveLength(2);
      expect(touchSensor.touchSessions.size).toBe(2);
      expect(
        [...touchSensor.touchSessions.values()].every(
          (session) => session.dragging,
        ),
      ).toBe(true);

      multiTouchRelease(firstItem, {
        identifier: 1,
        activeTouches: [secondPointer],
      });
      multiTouchRelease(secondItem, {identifier: 2});
    });

    it('releasing one finger during the others delay only drops its session', () => {
      const events = sensorEvents();

      multiTouchStart(firstItem, {identifier: 1});
      multiTouchStart(secondItem, {
        identifier: 2,
        activeTouches: [firstPointer],
      });
      multiTouchRelease(firstItem, {
        identifier: 1,
        activeTouches: [secondPointer],
      });

      expect(touchSensor.touchSessions.size).toBe(1);
      waitForDragDelay();

      const startEvents = events.filter((event) => event.type === 'drag:start');
      expect(startEvents).toHaveLength(1);
      expect(startEvents[0].detail.originalSource).toBe(secondItem);

      multiTouchRelease(secondItem, {identifier: 2});
    });
  });

  describe('default single touch mode', () => {
    beforeEach(() => {
      teardown();
      setup({concurrentTouch: false});
    });

    it('ignores additional fingers until the first finger is released', () => {
      const events = sensorEvents();

      multiTouchStart(firstItem, {identifier: 1});
      waitForDragDelay();
      multiTouchStart(secondItem, {
        identifier: 2,
        activeTouches: [firstPointer],
      });
      waitForDragDelay();

      const startEvents = events.filter((event) => event.type === 'drag:start');
      expect(startEvents).toHaveLength(1);
      expect(startEvents[0].detail.originalSource).toBe(firstItem);
      expect(touchSensor.touchSessions.size).toBe(1);

      multiTouchRelease(firstItem, {identifier: 1});

      // After release the sensor accepts a fresh grab again
      multiTouchStart(secondItem, {identifier: 3});
      waitForDragDelay();

      expect(
        events.filter((event) => event.type === 'drag:start'),
      ).toHaveLength(2);

      multiTouchRelease(secondItem, {identifier: 3});
    });
  });
});
