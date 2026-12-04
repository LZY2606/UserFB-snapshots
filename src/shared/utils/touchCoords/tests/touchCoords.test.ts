import touchCoords, {touchCoordsByIdentifier} from '../touchCoords';

function createTouchEvent(
  touches: object[] = [],
  changedTouches: object[] = [],
) {
  return {touches, changedTouches} as unknown as TouchEvent;
}

describe('touchCoords', () => {
  it('returns the first active touch', () => {
    const touch = {identifier: 0, pageX: 12, pageY: 34};
    const event = createTouchEvent([touch], []);

    expect(touchCoords(event)).toBe(touch);
  });

  it('falls back to the first changed touch', () => {
    const touch = {identifier: 1, pageX: 1, pageY: 2};
    const event = createTouchEvent([], [touch]);

    expect(touchCoords(event)).toBe(touch);
  });
});

describe('touchCoordsByIdentifier', () => {
  const firstTouch = {identifier: 0, pageX: 1, pageY: 2};
  const secondTouch = {identifier: 1, pageX: 3, pageY: 4};

  it('returns the touch matching the requested identifier', () => {
    const event = createTouchEvent([firstTouch, secondTouch], []);

    expect(touchCoordsByIdentifier(event, 1)).toBe(secondTouch);
    expect(touchCoordsByIdentifier(event, 0)).toBe(firstTouch);
  });

  it('finds a released touch in changedTouches', () => {
    const event = createTouchEvent([firstTouch], [secondTouch]);

    expect(touchCoordsByIdentifier(event, 1)).toBe(secondTouch);
  });

  it('falls back to the first touch when the identifier is missing', () => {
    const event = createTouchEvent([firstTouch], [secondTouch]);

    expect(touchCoordsByIdentifier(event, 9)).toBe(firstTouch);
  });
});
