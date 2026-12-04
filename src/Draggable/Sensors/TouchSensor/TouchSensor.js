import {closest, distance as euclideanDistance} from 'shared/utils';

import Sensor from '../Sensor';
import {
  DragStartSensorEvent,
  DragMoveSensorEvent,
  DragStopSensorEvent,
} from '../SensorEvent';

import TouchSession from './TouchSession';

const onTouchStart = Symbol('onTouchStart');
const onTouchEnd = Symbol('onTouchEnd');
const onTouchMove = Symbol('onTouchMove');
const startDrag = Symbol('startDrag');
const onDistanceChange = Symbol('onDistanceChange');
const finishSession = Symbol('finishSession');
const getElementFromPoint = Symbol('getElementFromPoint');
const isSourceOccupied = Symbol('isSourceOccupied');

/**
 * Prevents scrolling when set to true
 * @var {Boolean} preventScrolling
 */
let preventScrolling = false;

// WebKit requires cancelable `touchmove` events to be added as early as possible
window.addEventListener(
  'touchmove',
  (event) => {
    if (!preventScrolling) {
      return;
    }

    // Prevent scrolling
    event.preventDefault();
  },
  {passive: false},
);

/**
 * This sensor picks up native browser touch events and dictates drag operations.
 *
 * By default it keeps the historical single-touch behavior: only one finger
 * can drive a drag at a time. When `concurrentTouch: true` is passed through
 * the draggable options every finger runs in its own {@link TouchSession},
 * allowing multiple content blocks to be dragged simultaneously.
 * @class TouchSensor
 * @module TouchSensor
 * @extends Sensor
 */
export default class TouchSensor extends Sensor {
  /**
   * TouchSensor constructor.
   * @constructs TouchSensor
   * @param {HTMLElement[]|NodeList|HTMLElement} containers - Containers
   * @param {Object} options - Options
   */
  constructor(containers = [], options = {}) {
    super(containers, options);

    /**
     * Closest scrollable container so accidental scroll can cancel long touch
     * @property currentScrollableParent
     * @type {HTMLElement}
     */
    this.currentScrollableParent = null;

    /**
     * All touch sessions keyed by their native touch identifier. Pending
     * sessions (delay/distance phase) and dragging sessions live side by side;
     * `session.dragging` tells them apart.
     * @property touchSessions
     * @type {Map<string|number, TouchSession>}
     */
    this.touchSessions = new Map();

    /**
     * Fallback key sequence for synthetic touch events without an identifier
     * @property nextSessionKey
     * @type {Number}
     * @private
     */
    this.nextSessionKey = 0;

    this[onTouchStart] = this[onTouchStart].bind(this);
    this[onTouchEnd] = this[onTouchEnd].bind(this);
    this[onTouchMove] = this[onTouchMove].bind(this);
    this[startDrag] = this[startDrag].bind(this);
    this[onDistanceChange] = this[onDistanceChange].bind(this);
    this[finishSession] = this[finishSession].bind(this);
  }

  /**
   * Attaches sensors event listeners to the DOM
   */
  attach() {
    document.addEventListener('touchstart', this[onTouchStart]);
    document.addEventListener('touchend', this[onTouchEnd]);
    document.addEventListener('touchcancel', this[onTouchEnd]);
    document.addEventListener('touchmove', this[onTouchMove]);
  }

  /**
   * Detaches sensors event listeners to the DOM
   */
  detach() {
    document.removeEventListener('touchstart', this[onTouchStart]);
    document.removeEventListener('touchend', this[onTouchEnd]);
    document.removeEventListener('touchcancel', this[onTouchEnd]);
    document.removeEventListener('touchmove', this[onTouchMove]);

    [...this.touchSessions.values()].forEach((session) =>
      this[finishSession](session),
    );
  }

  /**
   * Touch start handler
   * @private
   * @param {Event} event - Touch start event
   */
  [onTouchStart](event) {
    const container = closest(event.target, this.containers);

    if (!container) {
      return;
    }

    if (
      this.options.handle &&
      event.target &&
      !closest(event.target, this.options.handle)
    ) {
      return;
    }

    const originalSource = closest(event.target, this.options.draggable);

    if (!originalSource) {
      return;
    }

    const {concurrentTouch = false} = this.options;

    // Default single touch mode: the first finger owns the sensor until it is
    // released, exactly like the historical implementation.
    if (!concurrentTouch && this.touchSessions.size > 0) {
      return;
    }

    // Concurrent mode: refuse to grab a node (or its ancestors/descendants)
    // that another session already owns. No mirror is created for a rejected
    // grab, so the UI cannot pretend the second drag succeeded.
    if (concurrentTouch && this[isSourceOccupied](originalSource)) {
      return;
    }

    const touch = getChangedTouch(event);
    const sessionKey = this.getSessionKey(touch);

    // A touch identifier already driving a session cannot start another one;
    // this also guards against reused identifiers from stray events.
    if (this.touchSessions.has(sessionKey)) {
      return;
    }

    const session = new TouchSession({
      touch,
      startEvent: event,
      container,
      originalSource,
    });

    this.touchSessions.set(sessionKey, session);
    this.syncLegacyState(session);

    container.addEventListener('contextmenu', onContextMenu);

    const {distance = 0} = this.options;

    if (distance) {
      preventScrolling = true;
    }

    session.tapTimeout = window.setTimeout(() => {
      if (session.finished) {
        return;
      }

      this[onDistanceChange](session, {
        touches: [{pageX: session.pageX, pageY: session.pageY}],
      });
    }, this.delay.touch);

    this.syncLegacyState(session);
  }

  /**
   * Start the drag for a specific session
   * @private
   * @param {TouchSession} session - Session that starts dragging
   */
  [startDrag](session) {
    const startEvent = session.startEvent;
    const container = session.currentContainer;
    const touch = session.getTouch(startEvent);
    const originalSource = session.originalSource;

    const dragStartEvent = new DragStartSensorEvent({
      clientX: touch.pageX,
      clientY: touch.pageY,
      target: startEvent.target,
      container,
      originalSource,
      originalEvent: startEvent,
      sessionId: session.sessionId,
    });

    this.trigger(container, dragStartEvent);

    session.dragging = !dragStartEvent.canceled();

    if (!session.dragging) {
      this[finishSession](session);
      return;
    }

    preventScrolling = true;
    this.syncLegacyState(session);
  }

  /**
   * Touch move handler. Routes the native event to every session whose
   * pointer it contains, so one fingers movement never drives another
   * sessions drag.
   * @private
   * @param {Event} event - Touch move event
   */
  [onTouchMove](event) {
    if (this.touchSessions.size === 0) {
      return;
    }

    [...this.touchSessions.values()].forEach((session) => {
      if (!session.belongsToEvent(event)) {
        return;
      }

      if (session.dragging) {
        const touch = session.getTouch(event);
        const {pageX, pageY} = touch;
        const target = this[getElementFromPoint](pageX, pageY);

        const dragMoveEvent = new DragMoveSensorEvent({
          clientX: pageX,
          clientY: pageY,
          target,
          container: session.currentContainer,
          originalEvent: event,
          sessionId: session.sessionId,
        });

        this.trigger(session.currentContainer, dragMoveEvent);
      } else if (!session.ignored) {
        this[onDistanceChange](session, event);
      }
    });
  }

  /**
   * Touch move handler prior to drag start.
   * @private
   * @param {TouchSession} session - Session evaluating the gesture
   * @param {Event} event - Touch move event
   */
  [onDistanceChange](session, event) {
    const {distance} = this.options;
    const {delay} = this;
    const start = session.getTouch(session.startEvent);
    const current = session.getTouch(event);
    const timeElapsed = Date.now() - session.onTouchStartAt;
    const distanceTravelled = euclideanDistance(
      start.pageX,
      start.pageY,
      current.pageX,
      current.pageY,
    );

    session.pageX = current.pageX;
    session.pageY = current.pageY;
    this.syncLegacyState(session);

    clearTimeout(session.tapTimeout);

    if (timeElapsed < delay.touch) {
      // moved during delay
      session.ignored = true;
    } else if (distanceTravelled >= distance) {
      this[startDrag](session);
    }
  }

  /**
   * Touch end handler. Only the session belonging to the released/canceled
   * finger is stopped; every other session keeps dragging.
   * @private
   * @param {Event} event - Touch end event
   */
  [onTouchEnd](event) {
    if (this.touchSessions.size === 0) {
      return;
    }

    [...this.touchSessions.values()].forEach((session) => {
      if (!session.belongsToEvent(event)) {
        return;
      }

      if (session.dragging) {
        const touch = session.getTouch(event);
        const {pageX, pageY} = touch;
        const target = this[getElementFromPoint](pageX, pageY);

        event.preventDefault();

        const dragStopEvent = new DragStopSensorEvent({
          clientX: pageX,
          clientY: pageY,
          target,
          container: session.currentContainer,
          originalEvent: event,
          sessionId: session.sessionId,
        });

        this.trigger(session.currentContainer, dragStopEvent);
      }

      this[finishSession](session);
    });
  }

  /**
   * Cleans up a single session without touching the other active sessions
   * @private
   * @param {TouchSession} session - Session to tear down
   */
  [finishSession](session) {
    if (session.finished) {
      return;
    }

    session.finished = true;
    clearTimeout(session.tapTimeout);

    if (session.currentContainer) {
      session.currentContainer.removeEventListener(
        'contextmenu',
        onContextMenu,
      );
    }

    this.touchSessions.delete(this.getSessionKeyFor(session));

    if (this.touchSessions.size === 0) {
      preventScrolling = false;
      this.dragging = false;
      this.currentContainer = null;
      this.originalSource = null;
      this.startEvent = null;
      this.pageX = null;
      this.pageY = null;
      return;
    }

    this.syncLegacyState([...this.touchSessions.values()][0]);

    const {distance = 0} = this.options;
    preventScrolling = [...this.touchSessions.values()].some(
      (remainingSession) => remainingSession.dragging || Boolean(distance),
    );
  }

  /**
   * Hit testing must pass through every sessions mirror: mirrors are visual
   * only and must never become drop targets. Real browsers already skip them
   * via `pointer-events: none`, this additionally covers overridden styles
   * and synthetic test environments.
   * @private
   * @param {Number} pageX - Pointer x coordinate
   * @param {Number} pageY - Pointer y coordinate
   * @return {HTMLElement|null}
   */
  [getElementFromPoint](pageX, pageY) {
    if (typeof document.elementFromPoint !== 'function') {
      return null;
    }

    const x = pageX - window.scrollX;
    const y = pageY - window.scrollY;
    let target = document.elementFromPoint(x, y);

    if (!target) {
      return target;
    }

    const hiddenMirrors = [];
    let mirror = closest(target, this.getMirrorSelector());

    while (mirror && !hiddenMirrors.includes(mirror)) {
      hiddenMirrors.push(mirror);
      mirror.style.visibility = 'hidden';
      target = document.elementFromPoint(x, y);
      mirror = target ? closest(target, this.getMirrorSelector()) : null;
    }

    hiddenMirrors.forEach((mirrorElement) => {
      mirrorElement.style.visibility = '';
    });

    return target;
  }

  /**
   * Returns true when the source element or one of its ancestors/descendants
   * is already owned by another session.
   * @private
   * @param {HTMLElement} source - Candidate source element
   * @return {Boolean}
   */
  [isSourceOccupied](source) {
    return [...this.touchSessions.values()].some((session) => {
      const occupiedSource = session.originalSource;

      return (
        occupiedSource === source ||
        occupiedSource.contains(source) ||
        source.contains(occupiedSource)
      );
    });
  }

  /**
   * Returns the map key for a native touch
   * @param {Touch} touch - Native touch object
   * @return {number|string}
   */
  getSessionKey(touch) {
    if (touch && touch.identifier !== undefined && touch.identifier !== null) {
      return touch.identifier;
    }

    return `anonymous-${this.nextSessionKey++}`;
  }

  /**
   * Returns the map key of an existing session
   * @private
   * @param {TouchSession} session
   * @return {number|string}
   */
  getSessionKeyFor(session) {
    if (session.identifier !== undefined && session.identifier !== null) {
      return session.identifier;
    }

    return [...this.touchSessions.keys()].find(
      (key) => this.touchSessions.get(key) === session,
    );
  }

  /**
   * Builds a selector matching all mirror class names from draggable options
   * @private
   * @return {String}
   */
  getMirrorSelector() {
    const mirrorClass = this.options.classes && this.options.classes.mirror;
    let classNames;

    if (Array.isArray(mirrorClass)) {
      classNames = mirrorClass;
    } else if (mirrorClass) {
      classNames = [mirrorClass];
    } else {
      classNames = ['draggable-mirror'];
    }

    return classNames.map((className) => `.${className}`).join(',');
  }

  /**
   * Mirrors session state on the legacy sensor instance properties so existing
   * consumers keep working outside of concurrent mode.
   * @private
   * @param {TouchSession} session
   */
  syncLegacyState(session) {
    this.dragging = session.dragging;
    this.currentContainer = session.currentContainer;
    this.originalSource = session.originalSource;
    this.startEvent = session.startEvent;
    this.onTouchStartAt = session.onTouchStartAt;
    this.tapTimeout = session.tapTimeout;
    this.touchMoved = session.touchMoved;
    this.pageX = session.pageX;
    this.pageY = session.pageY;
  }
}

/**
 * Returns the first changed touch of a native event
 * @param {TouchEvent} event
 * @return {Touch|undefined}
 */
function getChangedTouch(event) {
  const {touches, changedTouches} = event;
  return (changedTouches && changedTouches[0]) || (touches && touches[0]);
}

function onContextMenu(event) {
  event.preventDefault();
  event.stopPropagation();
}
