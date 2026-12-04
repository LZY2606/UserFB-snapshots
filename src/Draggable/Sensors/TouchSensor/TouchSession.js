import {touchCoordsByIdentifier} from 'shared/utils';

let sessionSequence = 0;

/**
 * A single touch drag session. Every pointer that passes the sensor delay and
 * distance requirements gets its own session, so concurrent fingers never
 * share an original source, mirror, candidate container or canceled state.
 * @class TouchSession
 * @module TouchSensor
 */
export default class TouchSession {
  /**
   * TouchSession constructor.
   * @constructs TouchSession
   * @param {Object} options
   * @param {Touch} options.touch - Native touch that started this session
   * @param {Event} options.startEvent - Native touchstart event
   * @param {HTMLElement} options.container - Container the touch started in
   * @param {HTMLElement} options.originalSource - Draggable source element
   */
  constructor({touch, startEvent, container, originalSource}) {
    /**
     * Stable identifier exposed on every sensor and drag event of this session
     * @property sessionId
     * @type {String}
     */
    this.sessionId = `touch-${++sessionSequence}`;

    /**
     * Native touch identifier, used to follow the same finger across events
     * @property identifier
     * @type {Number}
     */
    this.identifier = touch ? touch.identifier : undefined;

    /**
     * Native event of the initial touchstart
     * @property startEvent
     * @type {Event}
     */
    this.startEvent = startEvent;

    /**
     * Container the touch started in
     * @property currentContainer
     * @type {HTMLElement}
     */
    this.currentContainer = container;

    /**
     * Draggables original source element owned by this session
     * @property originalSource
     * @type {HTMLElement}
     */
    this.originalSource = originalSource;

    /**
     * Timestamp of the initial touchstart
     * @property onTouchStartAt
     * @type {Number}
     */
    this.onTouchStartAt = Date.now();

    /**
     * Latest page coordinates of this touch
     * @property pageX
     * @type {Number}
     */
    this.pageX = touch ? touch.pageX : null;

    /**
     * Latest page coordinates of this touch
     * @property pageY
     * @type {Number}
     */
    this.pageY = touch ? touch.pageY : null;

    /**
     * TimeoutID for the delay drag
     * @property tapTimeout
     * @type {Number}
     */
    this.tapTimeout = null;

    /**
     * Indicates if the touch moved during the tap timeout
     * @property touchMoved
     * @type {Boolean}
     */
    this.touchMoved = false;

    /**
     * Drag state of this session only
     * @property dragging
     * @type {Boolean}
     */
    this.dragging = false;

    /**
     * Set to true once the session has been canceled or released, so late
     * native events cannot resurrect it
     * @property finished
     * @type {Boolean}
     */
    this.finished = false;

    /**
     * Set to true when the touch moved during the delay, which disqualifies
     * the gesture from starting a drag
     * @property ignored
     * @type {Boolean}
     */
    this.ignored = false;
  }

  /**
   * Returns the touch object belonging to this session from a native event
   * @param {TouchEvent} event - Native touch event
   * @return {Touch|undefined}
   */
  getTouch(event) {
    return touchCoordsByIdentifier(event, this.identifier);
  }

  /**
   * Returns true when the native event concerns this sessions touch. Only
   * `changedTouches` identify the pointers an event applies to, so a touchend
   * for one finger never matches the still active sessions of other fingers.
   * @param {TouchEvent} event - Native touch event
   * @return {Boolean}
   */
  belongsToEvent(event) {
    const {touches = [], changedTouches = []} = event;
    const relevantTouches = changedTouches.length ? changedTouches : touches;

    if (this.identifier === undefined || this.identifier === null) {
      return true;
    }

    return relevantTouches.some(
      (touch) => touch.identifier === this.identifier,
    );
  }
}
