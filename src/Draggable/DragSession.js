let dragSessionSequence = 0;

/**
 * Holds every state value that used to live directly on the Draggable
 * instance for a single drag. Multiple sessions can run side by side in
 * concurrent touch mode without overwriting each others source, mirror or
 * candidate container.
 * @class DragSession
 * @module Draggable
 */
export default class DragSession {
  /**
   * DragSession constructor.
   * @constructs DragSession
   * @param {Object} options
   * @param {String|null} options.sessionId - Stable id provided by the sensor
   * @param {HTMLElement} options.originalSource - Real source element
   * @param {HTMLElement} options.sourceContainer - Container the drag started in
   */
  constructor({sessionId, originalSource, sourceContainer}) {
    /**
     * Stable identifier shared with the sensor event of this drag. Touch
     * sessions expose their touch session id here; mouse sessions keep null
     * so mouse driven events stay unchanged.
     * @property sensorSessionId
     * @type {String|null}
     */
    this.sensorSessionId = sessionId || null;

    /**
     * Unique internal key, also used as the public id for touch sessions
     * @property sessionId
     * @type {String}
     */
    this.sessionId = sessionId || `drag-${++dragSessionSequence}`;

    /**
     * Draggables original source element
     * @property originalSource
     * @type {HTMLElement}
     */
    this.originalSource = originalSource;

    /**
     * Container the drag started in
     * @property sourceContainer
     * @type {HTMLElement}
     */
    this.sourceContainer = sourceContainer;

    /**
     * Visible drag source, a clone of the original source
     * @property source
     * @type {HTMLElement|null}
     */
    this.source = null;

    /**
     * Mirror element created by the Mirror plugin
     * @property mirror
     * @type {HTMLElement|null}
     */
    this.mirror = null;

    /**
     * Current drag state of this session only
     * @property dragging
     * @type {Boolean}
     */
    this.dragging = false;

    /**
     * Container currently dragged over
     * @property currentOverContainer
     * @type {HTMLElement|null}
     */
    this.currentOverContainer = null;

    /**
     * Draggable element currently dragged over
     * @property currentOver
     * @type {HTMLElement|null}
     */
    this.currentOver = null;

    /**
     * Timeout id for the placed class cleanup
     * @property placedTimeoutID
     * @type {Number|null}
     */
    this.placedTimeoutID = null;
  }
}
