## Touch Sensor

_Draggable uses this sensor by default_

Picks up browser touch events and triggers the events below on a source container.

- `drag:start`
- `drag:move`
- `drag:stop`

### API

**`new TouchSensor(containers: HTMLElement[]|NodeList|HTMLElement, options: Object): TouchSensor`**  
To create a touch sensor, specify the containers it should pay attention to. Sensors will always
trigger sensor events on container element.

**`touchSensor.attach(): void`**  
Attaches sensors to the DOM

**`touchSensor.detach(): void`**  
Detaches sensors to the DOM

### Options

**`draggable {String}`**  
A css selector for draggable elements within the `containers` specified.

**`delay {Number}`**  
This value will delay touch start.

**`distance {Number}`**  
The distance you want the pointer to have moved before drag starts.

**`handle {String}`**  
Specify a css selector for a handle element if you don't want to allow drag action on the entire element.

**`concurrentTouch {Boolean}`**  
Defaults to `false`, keeping the single touch behavior where only one finger can drive a drag.
When set to `true` every pointer runs in its own session with its own original source, mirror and
canceled state, so multiple fingers can drag different content blocks at the same time. A grab is
rejected when the target node, or one of its ancestors or descendants, is already owned by another
session. Every sensor event exposes a stable `sessionId`; releasing or canceling one finger never
ends another session's drag.
