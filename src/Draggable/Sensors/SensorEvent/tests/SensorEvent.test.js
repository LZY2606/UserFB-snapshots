import {
  DragStartSensorEvent,
  DragMoveSensorEvent,
  DragStopSensorEvent,
  SensorEvent,
} from '../SensorEvent';

const baseOptions = {
  clientX: 10,
  clientY: 20,
  target: document.createElement('div'),
  container: document.createElement('div'),
  originalSource: document.createElement('div'),
  originalEvent: new Event('touchstart'),
};

describe('SensorEvent session id', () => {
  it('exposes the stable session id of a touch session', () => {
    const event = new DragStartSensorEvent({
      ...baseOptions,
      sessionId: 'touch-7',
    });

    expect(event.sessionId).toBe('touch-7');
  });

  it('returns null when no session id was provided, e.g. mouse events', () => {
    const moveEvent = new DragMoveSensorEvent({...baseOptions});
    const stopEvent = new DragStopSensorEvent({...baseOptions});

    expect(moveEvent.sessionId).toBeNull();
    expect(stopEvent.sessionId).toBeNull();
  });

  it('keeps the session id when cloning a sensor event', () => {
    const event = new SensorEvent({
      ...baseOptions,
      sessionId: 'touch-2',
    });

    const clone = event.clone({target: document.createElement('span')});

    expect(clone.sessionId).toBe('touch-2');
  });
});
