import { createDocument, FakeElement } from './dom-fixture.mjs';

// morphdom checks `result instanceof HTMLElement`. The fake element class is
// assigned here so the replacement-element path behaves like a browser.
globalThis.HTMLElement = FakeElement;
if (!globalThis.document) {
  globalThis.document = createDocument();
}

export { createDocument, FakeElement };
