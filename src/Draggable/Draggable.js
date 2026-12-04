import {closest} from 'shared/utils';

import {Announcement, Focusable, Mirror, Scrollable} from './Plugins';
import Emitter from './Emitter';
import {MouseSensor, TouchSensor} from './Sensors';
import DragSession from './DragSession';
import {
  DraggableInitializedEvent,
  DraggableDestroyEvent,
} from './DraggableEvent';
import {
  DragStartEvent,
  DragMoveEvent,
  DragOutContainerEvent,
  DragOutEvent,
  DragOverContainerEvent,
  DragOverEvent,
  DragStopEvent,
  DragPressureEvent,
  DragStoppedEvent,
} from './DragEvent';

const onDragStart = Symbol('onDragStart');
const onDragMove = Symbol('onDragMove');
const onDragStop = Symbol('onDragStop');
const onDragPressure = Symbol('onDragPressure');
const dragStop = Symbol('dragStop');
const getSessionForEvent = Symbol('getSessionForEvent');
const cancelSession = Symbol('cancelSession');
const syncLegacyState = Symbol('syncLegacyState');

/**
 * @const {Object} defaultAnnouncements
 * @const {Function} defaultAnnouncements['drag:start']
 * @const {Function} defaultAnnouncements['drag:stop']
 */
const defaultAnnouncements = {
  'drag:start': (event) =>
    `Picked up ${
      event.source.textContent.trim() || event.source.id || 'draggable element'
    }`,
  'drag:stop': (event) =>
    `Released ${
      event.source.textContent.trim() || event.source.id || 'draggable element'
    }`,
};

const defaultClasses = {
  'container:dragging': 'draggable-container--is-dragging',
  'source:dragging': 'draggable-source--is-dragging',
  'source:placed': 'draggable-source--placed',
  'container:placed': 'draggable-container--placed',
  'body:dragging': 'draggable--is-dragging',
  'draggable:over': 'draggable--over',
  'container:over': 'draggable-container--over',
  'source:original': 'draggable--original',
  mirror: 'draggable-mirror',
};

export const defaultOptions = {
  draggable: '.draggable-source',
  handle: null,
  delay: {},
  distance: 0,
  placedTimeout: 800,
  plugins: [],
  sensors: [],
  /**
   * When true the TouchSensor runs one independent session per pointer, so
   * two fingers can drag different content blocks at the same time. Mouse
   * and the default single touch behavior are left untouched.
   * @property concurrentTouch
   * @type {Boolean}
   */
  concurrentTouch: false,
  exclude: {
    plugins: [],
    sensors: [],
  },
};

/**
 * This is the core draggable library that does the heavy lifting
 * @class Draggable
 * @module Draggable
 */
export default class Draggable {
  /**
   * Default plugins draggable uses
   * @static
   * @property {Object} Plugins
   * @property {Announcement} Plugins.Announcement
   * @property {Focusable} Plugins.Focusable
   * @property {Mirror} Plugins.Mirror
   * @property {Scrollable} Plugins.Scrollable
   * @type {Object}
   */
  static Plugins = {Announcement, Focusable, Mirror, Scrollable};

  /**
   * Default sensors draggable uses
   * @static
   * @property {Object} Sensors
   * @property {MouseSensor} Sensors.MouseSensor
   * @property {TouchSensor} Sensors.TouchSensor
   * @type {Object}
   */
  static Sensors = {MouseSensor, TouchSensor};

  /**
   * Draggable constructor.
   * @constructs Draggable
   * @param {HTMLElement[]|NodeList|HTMLElement} containers - Draggable containers
   * @param {Object} options - Options for draggable
   */
  constructor(containers = [document.body], options = {}) {
    /**
     * Draggable containers
     * @property containers
     * @type {HTMLElement[]}
     */
    if (containers instanceof NodeList || containers instanceof Array) {
      this.containers = [...containers];
    } else if (containers instanceof HTMLElement) {
      this.containers = [containers];
    } else {
      throw new Error(
        'Draggable containers are expected to be of type `NodeList`, `HTMLElement[]` or `HTMLElement`',
      );
    }

    this.options = {
      ...defaultOptions,
      ...options,
      classes: {
        ...defaultClasses,
        ...(options.classes || {}),
      },
      announcements: {
        ...defaultAnnouncements,
        ...(options.announcements || {}),
      },
      exclude: {
        plugins: (options.exclude && options.exclude.plugins) || [],
        sensors: (options.exclude && options.exclude.sensors) || [],
      },
    };

    /**
     * Draggables event emitter
     * @property emitter
     * @type {Emitter}
     */
    this.emitter = new Emitter();

    /**
     * Active drag sessions keyed by their stable session id
     * @property dragSessions
     * @type {Map<string, DragSession>}
     */
    this.dragSessions = new Map();

    /**
     * Current drag state, true while at least one session is dragging
     * @property dragging
     * @type {Boolean}
     */
    this.dragging = false;

    /**
     * Active plugins
     * @property plugins
     * @type {Plugin[]}
     */
    this.plugins = [];

    /**
     * Active sensors
     * @property sensors
     * @type {Sensor[]}
     */
    this.sensors = [];

    this[onDragStart] = this[onDragStart].bind(this);
    this[onDragMove] = this[onDragMove].bind(this);
    this[onDragStop] = this[onDragStop].bind(this);
    this[onDragPressure] = this[onDragPressure].bind(this);
    this[dragStop] = this[dragStop].bind(this);

    document.addEventListener('drag:start', this[onDragStart], true);
    document.addEventListener('drag:move', this[onDragMove], true);
    document.addEventListener('drag:stop', this[onDragStop], true);
    document.addEventListener('drag:pressure', this[onDragPressure], true);

    const defaultPlugins = Object.values(Draggable.Plugins).filter(
      (Plugin) => !this.options.exclude.plugins.includes(Plugin),
    );
    const defaultSensors = Object.values(Draggable.Sensors).filter(
      (sensor) => !this.options.exclude.sensors.includes(sensor),
    );

    this.addPlugin(...[...defaultPlugins, ...this.options.plugins]);
    this.addSensor(...[...defaultSensors, ...this.options.sensors]);

    const draggableInitializedEvent = new DraggableInitializedEvent({
      draggable: this,
    });

    this.on('mirror:created', ({mirror, dragEvent, sensorEvent}) => {
      const session =
        this.dragSessions.get(dragEvent && dragEvent.sessionId) ||
        this[getSessionForEvent]({sensorEvent});

      if (session) {
        session.mirror = mirror;
      }

      this.mirror = mirror;
    });
    this.on('mirror:destroy', ({dragEvent, sensorEvent}) => {
      const session =
        this.dragSessions.get(dragEvent && dragEvent.sessionId) ||
        this[getSessionForEvent]({sensorEvent});

      if (session) {
        session.mirror = null;
      }

      // Point the legacy instance property at another surviving mirror
      const remainingSession = [...this.dragSessions.values()].find(
        (dragSession) => dragSession !== session && dragSession.mirror,
      );

      this.mirror = remainingSession ? remainingSession.mirror : null;
    });

    this.trigger(draggableInitializedEvent);
  }

  /**
   * Destroys Draggable instance. This removes all internal event listeners and
   * deactivates sensors and plugins. Any running drag session is torn down.
   */
  destroy() {
    document.removeEventListener('drag:start', this[onDragStart], true);
    document.removeEventListener('drag:move', this[onDragMove], true);
    document.removeEventListener('drag:stop', this[onDragStop], true);
    document.removeEventListener('drag:pressure', this[onDragPressure], true);

    // Final instance destruction cleans up every remaining session at once.
    [...this.dragSessions.values()].forEach((session) =>
      this[cancelSession](session),
    );

    const draggableDestroyEvent = new DraggableDestroyEvent({
      draggable: this,
    });

    this.trigger(draggableDestroyEvent);

    this.removePlugin(...this.plugins.map((plugin) => plugin.constructor));
    this.removeSensor(...this.sensors.map((sensor) => sensor.constructor));
  }

  /**
   * Adds plugin to this draggable instance. This will end up calling the attach method of the plugin
   * @param {...typeof Plugin} plugins - Plugins that you want attached to draggable
   * @return {Draggable}
   * @example draggable.addPlugin(CustomA11yPlugin, CustomMirrorPlugin)
   */
  addPlugin(...plugins) {
    const activePlugins = plugins.map((Plugin) => new Plugin(this));

    activePlugins.forEach((plugin) => plugin.attach());
    this.plugins = [...this.plugins, ...activePlugins];

    return this;
  }

  /**
   * Removes plugins that are already attached to this draggable instance. This will end up calling
   * the detach method of the plugin
   * @param {...typeof Plugin} plugins - Plugins that you want detached from draggable
   * @return {Draggable}
   * @example draggable.removePlugin(MirrorPlugin, CustomMirrorPlugin)
   */
  removePlugin(...plugins) {
    const removedPlugins = this.plugins.filter((plugin) =>
      plugins.includes(plugin.constructor),
    );

    removedPlugins.forEach((plugin) => plugin.detach());
    this.plugins = this.plugins.filter(
      (plugin) => !plugins.includes(plugin.constructor),
    );

    return this;
  }

  /**
   * Adds sensors to this draggable instance. This will end up calling the attach method of the sensor
   * @param {...typeof Sensor} sensors - Sensors that you want attached to draggable
   * @return {Draggable}
   * @example draggable.addSensor(ForceTouchSensor, CustomSensor)
   */
  addSensor(...sensors) {
    const activeSensors = sensors.map(
      (Sensor) => new Sensor(this.containers, this.options),
    );

    activeSensors.forEach((sensor) => sensor.attach());
    this.sensors = [...this.sensors, ...activeSensors];

    return this;
  }

  /**
   * Removes sensors that are already attached to this draggable instance. This will end up calling
   * the detach method of the sensor
   * @param {...typeof Sensor} sensors - Sensors that you want attached to draggable
   * @return {Draggable}
   * @example draggable.removeSensor(TouchSensor, DragSensor)
   */
  removeSensor(...sensors) {
    const removedSensors = this.sensors.filter((sensor) =>
      sensors.includes(sensor.constructor),
    );

    removedSensors.forEach((sensor) => sensor.detach());
    this.sensors = this.sensors.filter(
      (sensor) => !sensors.includes(sensor.constructor),
    );

    return this;
  }

  /**
   * Adds container to this draggable instance
   * @param {...HTMLElement} containers - Containers you want to add to draggable
   * @return {Draggable}
   * @example draggable.addContainer(document.body)
   */
  addContainer(...containers) {
    this.containers = [...this.containers, ...containers];
    this.sensors.forEach((sensor) => sensor.addContainer(...containers));
    return this;
  }

  /**
   * Removes container from this draggable instance. Sessions dragging inside
   * a removed container are canceled while sessions in other containers keep
   * running.
   * @param {...HTMLElement} containers - Containers you want to remove from draggable
   * @return {Draggable}
   * @example draggable.removeContainer(document.body)
   */
  removeContainer(...containers) {
    this.containers = this.containers.filter(
      (container) => !containers.includes(container),
    );
    this.sensors.forEach((sensor) => sensor.removeContainer(...containers));

    [...this.dragSessions.values()].forEach((session) => {
      if (containers.includes(session.sourceContainer)) {
        this[cancelSession](session);
      }
    });

    return this;
  }

  /**
   * Adds listener for draggable events
   * @param {String} type - Event name
   * @param {...Function} callbacks - Event callbacks
   * @return {Draggable}
   * @example draggable.on('drag:start', (dragEvent) => dragEvent.cancel());
   */
  on(type, ...callbacks) {
    this.emitter.on(type, ...callbacks);
    return this;
  }

  /**
   * Removes listener from draggable
   * @param {String} type - Event name
   * @param {Function} callback - Event callback
   * @return {Draggable}
   * @example draggable.off('drag:start', handlerFunction);
   */
  off(type, callback) {
    this.emitter.off(type, callback);
    return this;
  }

  /**
   * Triggers draggable event
   * @param {AbstractEvent} event - Event instance
   * @return {Draggable}
   * @example draggable.trigger(event);
   */
  trigger(event) {
    this.emitter.trigger(event);
    return this;
  }

  /**
   * Returns class name for class identifier
   * @param {String} name - Name of class identifier
   * @return {String|null}
   */
  getClassNameFor(name) {
    return this.getClassNamesFor(name)[0];
  }

  /**
   * Returns class names for class identifier
   * @return {String[]}
   */
  getClassNamesFor(name) {
    const classNames = this.options.classes[name];

    if (classNames instanceof Array) {
      return classNames;
    } else if (typeof classNames === 'string' || classNames instanceof String) {
      return [classNames];
    } else {
      return [];
    }
  }

  /**
   * Returns true if this draggable instance is currently dragging
   * @return {Boolean}
   */
  isDragging() {
    return Boolean(this.dragging);
  }

  /**
   * Returns the active drag session matching a session id, or the most
   * recently started session when no id is given
   * @param {String} [sessionId] - Stable session id from a drag event
   * @return {DragSession|undefined}
   */
  getSession(sessionId) {
    if (sessionId !== undefined && sessionId !== null) {
      return this.dragSessions.get(sessionId);
    }

    return this.getActiveSession();
  }

  /**
   * Returns the most recently started active session
   * @return {DragSession|undefined}
   */
  getActiveSession() {
    return [...this.dragSessions.values()].pop();
  }

  /**
   * Returns all draggable elements
   * @return {HTMLElement[]}
   */
  getDraggableElements() {
    return this.containers.reduce((current, container) => {
      return [...current, ...this.getDraggableElementsForContainer(container)];
    }, []);
  }

  /**
   * Returns draggable elements for a given container, excluding the mirrors
   * and original source elements of every active session
   * @param {HTMLElement} container
   * @return {HTMLElement[]}
   */
  getDraggableElementsForContainer(container) {
    const allDraggableElements = container.querySelectorAll(
      this.options.draggable,
    );
    const occupiedSources = new Set();
    const mirrors = new Set();

    this.dragSessions.forEach((session) => {
      if (session.originalSource) {
        occupiedSources.add(session.originalSource);
      }

      if (session.mirror) {
        mirrors.add(session.mirror);
      }
    });

    return [...allDraggableElements].filter((childElement) => {
      return !occupiedSources.has(childElement) && !mirrors.has(childElement);
    });
  }

  /**
   * Cancel dragging immediately. Cancels the most recently started session;
   * other concurrent sessions keep running.
   */
  cancel() {
    const session = this.getActiveSession();

    if (session) {
      this[cancelSession](session);
    }
  }

  /**
   * Drag start handler
   * @private
   * @param {Event} event - DOM Drag event
   */
  [onDragStart](event) {
    const sensorEvent = getSensorEvent(event);
    const {target, container, originalSource, sessionId} = sensorEvent;

    if (!this.containers.includes(container)) {
      return;
    }

    if (
      this.options.handle &&
      target &&
      !closest(target, this.options.handle)
    ) {
      sensorEvent.cancel();
      return;
    }

    // Defense in depth: the touch sensor already rejects occupied sources, but
    // custom sensors can reach this path too.
    if (this.isSourceOccupied(originalSource)) {
      sensorEvent.cancel();
      return;
    }

    const session = new DragSession({
      sessionId,
      originalSource,
      sourceContainer: container,
    });

    this.dragSessions.set(session.sessionId, session);

    if (this.lastPlacedSource && this.lastPlacedContainer) {
      clearTimeout(this.placedTimeoutID);
      this.lastPlacedSource.classList.remove(
        ...this.getClassNamesFor('source:placed'),
      );
      this.lastPlacedContainer.classList.remove(
        ...this.getClassNamesFor('container:placed'),
      );
    }

    session.source = originalSource.cloneNode(true);
    originalSource.parentNode.insertBefore(session.source, originalSource);
    originalSource.style.display = 'none';

    const dragStartEvent = new DragStartEvent({
      source: session.source,
      originalSource,
      sourceContainer: container,
      sensorEvent,
      sessionId: session.sensorSessionId,
    });

    this.trigger(dragStartEvent);

    session.dragging = !dragStartEvent.canceled();

    if (dragStartEvent.canceled()) {
      session.source.remove();
      originalSource.style.display = null;
      this.dragSessions.delete(session.sessionId);

      // Keep the historical instance properties (including the removed source
      // clone) available after a canceled start.
      this.dragging = false;
      this.source = session.source;
      this.originalSource = session.originalSource;
      this.mirror = session.mirror;
      this.currentOverContainer = null;
      this.currentOver = null;
      this.sourceContainer = session.sourceContainer;
      return;
    }

    this.dragging = true;
    this[syncLegacyState](session);

    originalSource.classList.add(...this.getClassNamesFor('source:original'));
    session.source.classList.add(...this.getClassNamesFor('source:dragging'));
    container.classList.add(...this.getClassNamesFor('container:dragging'));
    document.body.classList.add(...this.getClassNamesFor('body:dragging'));
    applyUserSelect(document.body, 'none');

    requestAnimationFrame(() => {
      const oldSensorEvent = getSensorEvent(event);
      const newSensorEvent = oldSensorEvent.clone({target: session.source});

      this[onDragMove]({
        ...event,
        detail: newSensorEvent,
      });
    });
  }

  /**
   * Drag move handler
   * @private
   * @param {Event} event - DOM Drag event
   */
  [onDragMove](event) {
    const session = this[getSessionForEvent](event);

    if (!session || !session.dragging) {
      return;
    }

    const sensorEvent = getSensorEvent(event);
    const {container} = sensorEvent;
    let target = sensorEvent.target;

    // A container removed mid-drag (via removeContainer or detached from the
    // DOM) only cancels the session it belonged to; the remaining sessions
    // keep receiving their own move events.
    if (
      !this.containers.includes(session.sourceContainer) ||
      !session.sourceContainer.isConnected
    ) {
      this[cancelSession](session);
      return;
    }

    const dragMoveEvent = new DragMoveEvent({
      source: session.source,
      originalSource: session.originalSource,
      sourceContainer: container,
      sensorEvent,
      sessionId: session.sensorSessionId,
    });

    this.trigger(dragMoveEvent);

    // A callback may have destroyed a container (or canceled this session)
    // while the event was dispatching.
    if (!this.dragSessions.has(session.sessionId)) {
      return;
    }

    if (
      !this.containers.includes(session.sourceContainer) ||
      !session.sourceContainer.isConnected
    ) {
      this[cancelSession](session);
      return;
    }

    if (dragMoveEvent.canceled()) {
      sensorEvent.cancel();
    }

    target = closest(target, this.options.draggable);
    const withinCorrectContainer = closest(sensorEvent.target, this.containers);
    const overContainer = sensorEvent.overContainer || withinCorrectContainer;
    const isLeavingContainer =
      session.currentOverContainer &&
      overContainer !== session.currentOverContainer;
    const isLeavingDraggable =
      session.currentOver && target !== session.currentOver;
    const isOverContainer =
      overContainer && session.currentOverContainer !== overContainer;
    const isOverDraggable =
      withinCorrectContainer && target && session.currentOver !== target;

    if (isLeavingDraggable) {
      const dragOutEvent = new DragOutEvent({
        source: session.source,
        originalSource: session.originalSource,
        sourceContainer: container,
        sensorEvent,
        sessionId: session.sensorSessionId,
        over: session.currentOver,
        overContainer: session.currentOverContainer,
      });

      session.currentOver.classList.remove(
        ...this.getClassNamesFor('draggable:over'),
      );
      session.currentOver = null;

      this.trigger(dragOutEvent);
    }

    if (isLeavingContainer) {
      const dragOutContainerEvent = new DragOutContainerEvent({
        source: session.source,
        originalSource: session.originalSource,
        sourceContainer: container,
        sensorEvent,
        sessionId: session.sensorSessionId,
        overContainer: session.currentOverContainer,
      });

      session.currentOverContainer.classList.remove(
        ...this.getClassNamesFor('container:over'),
      );
      session.currentOverContainer = null;

      this.trigger(dragOutContainerEvent);
    }

    if (isOverContainer) {
      overContainer.classList.add(...this.getClassNamesFor('container:over'));

      const dragOverContainerEvent = new DragOverContainerEvent({
        source: session.source,
        originalSource: session.originalSource,
        sourceContainer: container,
        sensorEvent,
        sessionId: session.sensorSessionId,
        overContainer,
      });

      session.currentOverContainer = overContainer;

      this.trigger(dragOverContainerEvent);
    }

    if (isOverDraggable) {
      target.classList.add(...this.getClassNamesFor('draggable:over'));

      const dragOverEvent = new DragOverEvent({
        source: session.source,
        originalSource: session.originalSource,
        sourceContainer: container,
        sensorEvent,
        sessionId: session.sensorSessionId,
        overContainer,
        over: target,
      });

      session.currentOver = target;

      this.trigger(dragOverEvent);
    }
  }

  /**
   * Drag stop handler
   * @private
   * @param {Event} event - DOM Drag event
   */
  [dragStop](event) {
    const session = this[getSessionForEvent](event);

    if (!session || !session.dragging) {
      return;
    }

    this.stopSession(session, event ? event.sensorEvent : null);
  }

  /**
   * Stops a single drag session and restores its original source. Other
   * concurrent sessions are left untouched.
   * @private
   * @param {DragSession} session - Session to stop
   * @param {SensorEvent|null} sensorEvent - Sensor event that caused the stop
   */
  stopSession(session, sensorEvent) {
    session.dragging = false;

    const dragStopEvent = new DragStopEvent({
      source: session.source,
      originalSource: session.originalSource,
      sensorEvent,
      sourceContainer: session.sourceContainer,
      sessionId: session.sensorSessionId,
    });

    this.trigger(dragStopEvent);

    if (!dragStopEvent.canceled() && session.source.parentNode) {
      session.source.parentNode.insertBefore(
        session.originalSource,
        session.source,
      );
    }

    session.source.remove();
    session.originalSource.style.display = '';

    session.source.classList.remove(
      ...this.getClassNamesFor('source:dragging'),
    );
    session.originalSource.classList.remove(
      ...this.getClassNamesFor('source:original'),
    );
    session.originalSource.classList.add(
      ...this.getClassNamesFor('source:placed'),
    );
    session.sourceContainer.classList.add(
      ...this.getClassNamesFor('container:placed'),
    );

    // Another concurrent session may still be dragging in the same container
    const containerStillInUse = [...this.dragSessions.values()].some(
      (remainingSession) =>
        remainingSession !== session &&
        remainingSession.sourceContainer === session.sourceContainer,
    );

    if (!containerStillInUse) {
      session.sourceContainer.classList.remove(
        ...this.getClassNamesFor('container:dragging'),
      );
    }

    if (session.currentOver) {
      session.currentOver.classList.remove(
        ...this.getClassNamesFor('draggable:over'),
      );
    }

    if (session.currentOverContainer) {
      session.currentOverContainer.classList.remove(
        ...this.getClassNamesFor('container:over'),
      );
    }

    this.lastPlacedSource = session.originalSource;
    this.lastPlacedContainer = session.sourceContainer;

    this.placedTimeoutID = setTimeout(() => {
      if (this.lastPlacedSource) {
        this.lastPlacedSource.classList.remove(
          ...this.getClassNamesFor('source:placed'),
        );
      }

      if (this.lastPlacedContainer) {
        this.lastPlacedContainer.classList.remove(
          ...this.getClassNamesFor('container:placed'),
        );
      }

      this.lastPlacedSource = null;
      this.lastPlacedContainer = null;
    }, this.options.placedTimeout);

    const dragStoppedEvent = new DragStoppedEvent({
      source: session.source,
      originalSource: session.originalSource,
      sensorEvent,
      sourceContainer: session.sourceContainer,
      sessionId: session.sensorSessionId,
    });

    this.dragSessions.delete(session.sessionId);

    // Body level state is shared by every session, so it is only released once
    // the final concurrent session has ended.
    if (this.dragSessions.size === 0) {
      document.body.classList.remove(...this.getClassNamesFor('body:dragging'));
      applyUserSelect(document.body, '');
    }

    // Keep the historical instance properties alive through drag:stopped
    // callbacks, then point them at the remaining session (if any).
    this.source = session.source;
    this.originalSource = session.originalSource;
    this.mirror = session.mirror;
    this.sourceContainer = session.sourceContainer;

    this.trigger(dragStoppedEvent);
    this[syncLegacyState]();
  }

  /**
   * Drag stop handler
   */
  [onDragStop](event) {
    this[dragStop](event);
  }

  /**
   * Drag pressure handler
   * @private
   * @param {Event} event - DOM Drag event
   */
  [onDragPressure](event) {
    const session = this[getSessionForEvent](event);

    if (!session || !session.dragging) {
      return;
    }

    const sensorEvent = getSensorEvent(event);
    const source =
      session.source ||
      closest(sensorEvent.originalEvent.target, this.options.draggable);

    const dragPressureEvent = new DragPressureEvent({
      sensorEvent,
      source,
      pressure: sensorEvent.pressure,
      sessionId: session.sensorSessionId,
    });

    this.trigger(dragPressureEvent);
  }

  /**
   * Returns true when the element or one of its ancestors/descendants is
   * currently owned by another drag session
   * @param {HTMLElement} source - Candidate source element
   * @return {Boolean}
   */
  isSourceOccupied(source) {
    return [...this.dragSessions.values()].some((session) => {
      const occupiedSource = session.originalSource;

      return (
        occupiedSource === source ||
        occupiedSource.contains(source) ||
        source.contains(occupiedSource)
      );
    });
  }

  /**
   * Resolves the drag session for a DOM drag event. Events carrying an
   * explicit (touch) session id must match a live session; a missing id
   * (mouse driven events) falls back to the most recently started session.
   * @private
   * @param {Event} event - DOM Drag event
   * @return {DragSession|undefined}
   */
  [getSessionForEvent](event) {
    const sensorEvent = getSensorEvent(event);
    const sessionId = sensorEvent && sensorEvent.sessionId;

    if (sessionId) {
      return this.dragSessions.get(sessionId);
    }

    return this.getActiveSession();
  }

  /**
   * Tears down a single session without affecting the others. Used when a
   * container is destroyed and when the draggable instance is destroyed.
   * @private
   * @param {DragSession} session
   */
  [cancelSession](session) {
    if (!session || !session.dragging) {
      return;
    }

    this.stopSession(session, null);
  }

  /**
   * Keeps the historical instance properties (source, originalSource, ...)
   * pointing at the most recent session for existing consumers.
   * @private
   * @param {DragSession} [session]
   */
  [syncLegacyState](session = this.getActiveSession()) {
    this.dragging = [...this.dragSessions.values()].some(
      (dragSession) => dragSession.dragging,
    );

    if (!session) {
      this.source = null;
      this.originalSource = null;
      this.mirror = null;
      this.currentOverContainer = null;
      this.currentOver = null;
      this.sourceContainer = null;
      return;
    }

    this.source = session.source;
    this.originalSource = session.originalSource;
    this.mirror = session.mirror;
    this.currentOverContainer = session.currentOverContainer;
    this.currentOver = session.currentOver;
    this.sourceContainer = session.sourceContainer;
  }
}

function getSensorEvent(event) {
  return event && event.detail;
}

function applyUserSelect(element, value) {
  element.style.webkitUserSelect = value;
  element.style.mozUserSelect = value;
  element.style.msUserSelect = value;
  element.style.oUserSelect = value;
  element.style.userSelect = value;
}
