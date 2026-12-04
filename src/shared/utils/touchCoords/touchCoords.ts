/**
 * Returns the first touch event found in touches or changedTouches of a touch events.
 * @param {TouchEvent} event a touch event
 * @return {Touch} a touch object
 */
export default function touchCoords(event: TouchEvent) {
  const {touches, changedTouches} = event;
  return (touches && touches[0]) || (changedTouches && changedTouches[0]);
}

/**
 * Returns the touch matching the given identifier, falling back to the first
 * available touch. Used to keep concurrent touch sessions tied to the pointer
 * that started them.
 * @param {TouchEvent} event a touch event
 * @param {Number|undefined} identifier the Touch#identifier to look for
 * @return {Touch|undefined} a touch object
 */
export function touchCoordsByIdentifier(
  event: TouchEvent,
  identifier?: number,
) {
  const {touches = [], changedTouches = []} = event;
  const allTouches = [...touches, ...changedTouches];

  if (identifier !== undefined && identifier !== null) {
    const identifiedTouch = allTouches.find(
      (touch) => touch.identifier === identifier,
    );

    if (identifiedTouch) {
      return identifiedTouch;
    }
  }

  return touches[0] || changedTouches[0];
}
